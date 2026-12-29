// -*- Mode: C++; indent-tabs-mode: nil; tab-width: 2 -*-
/*
 * Copyright (C) 2013 Canonical Ltd
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 *
 * Authored by: Andrea Azzarone <andrea.azzarone@canonical.com>
 */

// Kindly inspired by user_authenticator_linux.cc of chromium project
// In the future would be nice to have something less static. For the moment
// let's just fallcback to lightdm.

#include "UserAuthenticatorPam.h"
#include "unity-shared/UnitySettings.h"
#include "UnityCore/GLibWrapper.h"

#include <NuxCore/Logger.h>

#include <atomic>
#include <cstring>
#include <security/pam_appl.h>
#include <vector>

namespace unity
{
namespace lockscreen
{
namespace
{
DECLARE_LOGGER(logger, "unity.lockscreen");
}

struct UserAuthenticatorPam::Attempt
{
  UserAuthenticatorPam* owner = nullptr; // main thread only
  std::string username;
  bool check_account_type = false;
  std::atomic<bool> running{true};
  std::atomic<bool> cancelled{false};

  // authentication thread only
  bool first_prompt = true;
  pam_handle* handle = nullptr;
};

UserAuthenticatorPam::~UserAuthenticatorPam()
{
  if (!attempt_)
    return;

  // Not waiting for the thread: PAM may block for long
  attempt_->owner = nullptr;
  attempt_->cancelled = true;
}

bool UserAuthenticatorPam::AuthenticateStart(std::string const& username,
                                             AuthenticateEndCallback const& authenticate_cb)
{
  if (attempt_ && attempt_->running)
  {
    LOG_ERROR(logger) << "Unable to start authentication because another one has already been started";
    return false;
  }

  if (attempt_)
    attempt_->owner = nullptr;

  attempt_ = std::make_shared<Attempt>();
  attempt_->owner = this;
  attempt_->username = username;
  attempt_->check_account_type = unity::Settings::Instance().pam_check_account_type();
  authenticate_cb_ = authenticate_cb;

  glib::Error error;
  auto* thread_attempt = new AttemptPtr(attempt_);
  g_autoptr(GThread) thread = g_thread_try_new(nullptr, AuthenticationThreadFunc, thread_attempt, &error);

  if (!thread || error)
  {
    LOG_ERROR(logger) << "Unable to create a new thread for PAM authentication: " << error.Message();
    attempt_->running = false;
    delete thread_attempt;
  }

  return !error;
}

void UserAuthenticatorPam::AuthenticateCancel()
{
  if (!attempt_ || !attempt_->running)
  {
    LOG_DEBUG(logger) << "Unable to cancel authentication because none has been started";
    return;
  }

  LOG_DEBUG(logger) << "Cancelling the authentication";
  attempt_->cancelled = true;
}

// Calls the function in the main thread, if the owner is still there then.
void UserAuthenticatorPam::CallOwner(AttemptPtr const& attempt, std::function<void(UserAuthenticatorPam*)> const& func)
{
  struct Call
  {
    AttemptPtr attempt;
    std::function<void(UserAuthenticatorPam*)> func;
  };

  g_timeout_add_full(G_PRIORITY_DEFAULT, 0, [] (gpointer data) -> gboolean {
    auto* call = static_cast<Call*>(data);

    if (call->attempt->owner)
      call->func(call->attempt->owner);

    return G_SOURCE_REMOVE;
  }, new Call{attempt, func}, [] (gpointer data) { delete static_cast<Call*>(data); });
}

gpointer UserAuthenticatorPam::AuthenticationThreadFunc(gpointer data)
{
  std::unique_ptr<AttemptPtr> attempt_ptr(static_cast<AttemptPtr*>(data));
  auto const& attempt = *attempt_ptr;

  if (!InitPam(attempt_ptr.get()) || !attempt->handle)
  {
    attempt->running = false;
    CallOwner(attempt, [] (UserAuthenticatorPam* self) { self->start_failed.emit(); });
    return nullptr;
  }

  int status = pam_authenticate(attempt->handle, 0);

  if (status == PAM_SUCCESS)
  {
    int status2 = pam_acct_mgmt(attempt->handle, 0);

    if (status2 == PAM_NEW_AUTHTOK_REQD)
      status2 = pam_chauthtok(attempt->handle, PAM_CHANGE_EXPIRED_AUTHTOK);

    if (attempt->check_account_type)
      status = status2;

    pam_setcred(attempt->handle, PAM_REINITIALIZE_CRED);
  }

  pam_end(attempt->handle, status);
  attempt->running = false;

  if (!attempt->cancelled)
    CallOwner(attempt, [status] (UserAuthenticatorPam* self) { self->authenticate_cb_(status == PAM_SUCCESS); });

  return nullptr;
}

bool UserAuthenticatorPam::InitPam(AttemptPtr* attempt_ptr)
{
  auto& attempt = **attempt_ptr;
  pam_conv conversation;
  conversation.conv = ConversationFunction;
  conversation.appdata_ptr = static_cast<void*>(attempt_ptr);

  int ret = pam_start("unity", attempt.username.c_str(),
                      &conversation, &attempt.handle);

  if (ret != PAM_SUCCESS)
  {
    LOG_ERROR(logger) << "Unable to start pam: " << pam_strerror(attempt.handle, ret);
    return false;
  }

  return true;
}

int UserAuthenticatorPam::ConversationFunction(int num_msg,
                                               const pam_message** msg,
                                               pam_response** resp,
                                               void* appdata_ptr)
{
  if (num_msg <= 0)
    return PAM_CONV_ERR;

  auto* tmp_response = static_cast<pam_response*>(calloc(num_msg, sizeof(pam_response)));

  if (!tmp_response)
    return PAM_CONV_ERR;

  auto const& attempt = *static_cast<AttemptPtr*>(appdata_ptr);

  if (!attempt->first_prompt)
    CallOwner(attempt, [] (UserAuthenticatorPam* self) { self->clear_prompts.emit(); });

  attempt->first_prompt = false;

  bool raise_error = false;
  int count;
  std::vector<PromiseAuthCodePtr> promises;

  for (count = 0; count < num_msg && !raise_error; ++count)
  {
    switch (msg[count]->msg_style)
    {
      case PAM_PROMPT_ECHO_ON:
      {
        auto promise = std::make_shared<std::promise<std::string>>();
        promises.push_back(promise);

        std::string message(msg[count]->msg);
        CallOwner(attempt, [message, promise] (UserAuthenticatorPam* self) { self->echo_on_requested.emit(message, promise); });
        break;
      }
      case PAM_PROMPT_ECHO_OFF:
      {
        auto promise = std::make_shared<std::promise<std::string>>();
        promises.push_back(promise);

        std::string message(msg[count]->msg);
        CallOwner(attempt, [message, promise] (UserAuthenticatorPam* self) { self->echo_off_requested.emit(message, promise); });
        break;
      }
      case PAM_TEXT_INFO:
      {
        std::string message(msg[count]->msg);
        CallOwner(attempt, [message] (UserAuthenticatorPam* self) { self->message_requested.emit(message); });
        break;
      }
      default:
      {
        std::string message(msg[count]->msg);
        CallOwner(attempt, [message] (UserAuthenticatorPam* self) { self->error_requested.emit(message); });
      }
    }
  }

  int i = 0;

  for (auto const& promise : promises)
  {
    auto future = promise->get_future();
    pam_response* resp_item = &tmp_response[i++];
    resp_item->resp_retcode = 0;
    resp_item->resp = nullptr;

    std::future_status status;
    do
    {
        status = future.wait_for(std::chrono::seconds(1));
        if (status == std::future_status::ready)
          resp_item->resp = strdup(future.get().c_str());
    } while (status != std::future_status::ready && !attempt->cancelled);

    if (!resp_item->resp || attempt->cancelled)
    {
      raise_error = true;
      break;
    }
  }

  if (raise_error)
  {
    for (int i = 0; i < count; ++i)
      free(tmp_response[i].resp);

    free(tmp_response);
    return PAM_CONV_ERR;
  }
  else
  {
    *resp = tmp_response;
    return PAM_SUCCESS;
  }
}

}  // lockscreen
} // unity
