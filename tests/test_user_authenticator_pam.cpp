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

#include <atomic>
#include <cstring>
#include <memory>
#include <gtest/gtest.h>

#include "lockscreen/UserAuthenticatorPam.h"
#include "test_utils.h"

using unity::lockscreen::PromiseAuthCodePtr;
using unity::lockscreen::UserAuthenticatorPam;

#include <security/pam_appl.h>

// Would be nice to build a testing pam module, but writing the
// pam functions here works just fine for the moment.
struct pam_handle
{
  pam_conv conversation;
};

namespace
{
std::atomic<pam_handle_t*> started_handle{nullptr};
std::atomic<pam_handle_t*> ended_handle{nullptr};
std::atomic<int> end_calls{0};
std::atomic<bool> in_account_check{false};
std::atomic<bool> hold_account_check{false};
}

int pam_start(const char* service, const char* user, const struct pam_conv* conversation, pam_handle_t** pamh)
{
  *pamh = new pam_handle{*conversation};
  started_handle = *pamh;
  return PAM_SUCCESS;
}

int pam_end(pam_handle_t* pamh, int status)
{
  ended_handle = pamh;
  ++end_calls;

  if (pamh == started_handle)
    delete pamh;

  return PAM_SUCCESS;
}

int pam_authenticate(pam_handle_t *pamh, int flags)
{
  struct pam_message msg;
  const struct pam_message *msgp;

  msg.msg_style = PAM_PROMPT_ECHO_OFF;
  msg.msg = "Password:";
  msgp = &msg;

  pam_response* resp = nullptr;

  if (pamh->conversation.conv(1, &msgp, &resp, pamh->conversation.appdata_ptr) != PAM_SUCCESS)
    return PAM_CONV_ERR;

  int ret = strcmp(resp[0].resp, "password") ? PAM_AUTH_ERR : PAM_SUCCESS;
  free(resp[0].resp);
  free(resp);

  return ret;
}

int pam_acct_mgmt(pam_handle_t *pamh, int flags)
{
  in_account_check = true;

  while (hold_account_check)
    g_usleep(1000);

  return PAM_SUCCESS;
}

int pam_setcred(pam_handle_t *pamh, int flags)
{
  return PAM_SUCCESS;
}

namespace
{

struct TestUserAuthenticatorPam : public ::testing::Test
{
  TestUserAuthenticatorPam()
    : user_authenticator_pam_(new (&storage_) UserAuthenticatorPam)
  {
    started_handle = nullptr;
    ended_handle = nullptr;
    end_calls = 0;
    in_account_check = false;
    hold_account_check = false;

    user_authenticator_pam_->echo_off_requested.connect([this] (std::string const&, PromiseAuthCodePtr const& promise) {
      promise_ = promise;
    });
  }

  ~TestUserAuthenticatorPam()
  {
    Destroy();
  }

  // Also overwrites the memory, as something else would sooner or later
  void Destroy()
  {
    if (!user_authenticator_pam_)
      return;

    user_authenticator_pam_->~UserAuthenticatorPam();
    user_authenticator_pam_ = nullptr;
    memset(&storage_, 1, sizeof(storage_));
  }

  bool Start()
  {
    return user_authenticator_pam_->AuthenticateStart("user", [this] (bool success) {
      ++callbacks_;
      authenticated_ = success;
    });
  }

  static bool WaitFor(std::function<bool()> const& check, bool iterate = true)
  {
    for (int i = 0; i < 5000 && !check(); ++i)
    {
      if (iterate)
        while (g_main_context_iteration(nullptr, FALSE));

      g_usleep(1000);
    }

    return check();
  }

  static void Iterate()
  {
    for (int i = 0; i < 50; ++i)
    {
      while (g_main_context_iteration(nullptr, FALSE));
      g_usleep(1000);
    }
  }

  std::aligned_storage<sizeof(UserAuthenticatorPam), alignof(UserAuthenticatorPam)>::type storage_;
  UserAuthenticatorPam* user_authenticator_pam_;
  PromiseAuthCodePtr promise_;
  int callbacks_ = 0;
  bool authenticated_ = false;
};

TEST_F(TestUserAuthenticatorPam, RightPassword)
{
  ASSERT_TRUE(Start());
  EXPECT_FALSE(Start());
  ASSERT_TRUE(WaitFor([this] { return promise_ != nullptr; }));
  promise_->set_value("password");

  ASSERT_TRUE(WaitFor([this] { return callbacks_ > 0; }));
  EXPECT_TRUE(authenticated_);
  EXPECT_EQ(end_calls, 1);
  EXPECT_EQ(ended_handle, started_handle);
}

TEST_F(TestUserAuthenticatorPam, WrongPasswordThenAgain)
{
  ASSERT_TRUE(Start());
  ASSERT_TRUE(WaitFor([this] { return promise_ != nullptr; }));
  promise_->set_value("wrong");
  ASSERT_TRUE(WaitFor([this] { return callbacks_ == 1; }));
  EXPECT_FALSE(authenticated_);

  promise_.reset();
  ASSERT_TRUE(Start());
  ASSERT_TRUE(WaitFor([this] { return promise_ != nullptr; }));
  promise_->set_value("password");
  ASSERT_TRUE(WaitFor([this] { return callbacks_ == 2; }));
  EXPECT_TRUE(authenticated_);
}

TEST_F(TestUserAuthenticatorPam, Cancel)
{
  ASSERT_TRUE(Start());
  ASSERT_TRUE(WaitFor([this] { return promise_ != nullptr; }));
  user_authenticator_pam_->AuthenticateCancel();

  ASSERT_TRUE(WaitFor([] { return end_calls == 1; }));
  Iterate();
  EXPECT_EQ(callbacks_, 0);
}

TEST_F(TestUserAuthenticatorPam, DestroyedWhileWaitingForThePassword)
{
  ASSERT_TRUE(Start());
  ASSERT_TRUE(WaitFor([this] { return promise_ != nullptr; }));
  Destroy();

  ASSERT_TRUE(WaitFor([] { return end_calls > 0; }));
  Iterate();
  EXPECT_EQ(end_calls, 1);
  EXPECT_EQ(ended_handle, started_handle);
  EXPECT_EQ(callbacks_, 0);
}

TEST_F(TestUserAuthenticatorPam, DestroyedWhileThePasswordIsAccepted)
{
  hold_account_check = true;
  ASSERT_TRUE(Start());
  ASSERT_TRUE(WaitFor([this] { return promise_ != nullptr; }));
  promise_->set_value("password");
  ASSERT_TRUE(WaitFor([] { return in_account_check.load(); }));
  Destroy();
  hold_account_check = false;

  ASSERT_TRUE(WaitFor([] { return end_calls > 0; }));
  Iterate();
  EXPECT_EQ(end_calls, 1);
  EXPECT_EQ(ended_handle, started_handle);
  EXPECT_EQ(callbacks_, 0);
}

TEST_F(TestUserAuthenticatorPam, DestroyedBeforeTheAnswerArrives)
{
  ASSERT_TRUE(Start());
  ASSERT_TRUE(WaitFor([this] { return promise_ != nullptr; }));
  promise_->set_value("password");
  ASSERT_TRUE(WaitFor([] { return end_calls > 0; }, false));
  g_usleep(20000);
  Destroy();

  Iterate();
  EXPECT_EQ(callbacks_, 0);
}

}
