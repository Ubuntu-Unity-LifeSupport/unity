// -*- Mode: C++; indent-tabs-mode: nil; tab-width: 2 -*-
/*
 * Copyright (C) 2027 Ubuntu Unity Life Support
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
 */

#include "CallWhenReady.h"

#include <NuxCore/Logger.h>
#include <UnityCore/Variant.h>
#include <time.h>

namespace unity
{
namespace
{
DECLARE_LOGGER(logger, "unity.callwhenready");

const unsigned PAUSE_MS = 100;

// Unlike g_get_monotonic_time() this counts the time the machine is suspended.
gint64 NowMs()
{
  timespec now;
  clock_gettime(CLOCK_BOOTTIME, &now);
  return static_cast<gint64>(now.tv_sec) * 1000 + now.tv_nsec / 1000000;
}
}

// What an answer needs to know. The caller may be gone when it comes, which the
// cancellable tells.
struct CallWhenReady::Reply
{
  Reply(CallWhenReady* caller)
    : caller(caller)
    , cancellable(caller->cancellable_)
  {}

  bool Wanted()
  {
    return !g_cancellable_is_cancelled(cancellable);
  }

  CallWhenReady* caller;
  glib::Object<GCancellable> cancellable;
  std::string owner;
};

CallWhenReady::CallWhenReady(std::string const& name, std::string const& path,
                             std::string const& interface, unsigned timeout_ms)
  : name_(name)
  , path_(path)
  , interface_(interface)
  , timeout_ms_(timeout_ms)
  , deadline_(0)
{}

CallWhenReady::~CallWhenReady()
{
  Stop();
}

bool CallWhenReady::IsWaiting() const
{
  return static_cast<bool>(cancellable_);
}

void CallWhenReady::Call(std::string const& method)
{
  if (IsWaiting())
    return;

  method_ = method;
  deadline_ = NowMs() + timeout_ms_;
  cancellable_ = glib::Object<GCancellable>(g_cancellable_new());
  limit_.reset(new glib::Timeout(timeout_ms_, [this] {
    LOG_WARNING(logger) << name_ << " was not ready for " << interface_ << "." << method_ << " in time, not called";
    Finish();
    return false;
  }));

  g_bus_get(G_BUS_TYPE_SESSION, cancellable_, OnBus, new Reply(this));
}

void CallWhenReady::Stop()
{
  if (cancellable_)
    g_cancellable_cancel(cancellable_);

  cancellable_ = nullptr;
  limit_.reset();
  pause_.reset();
}

void CallWhenReady::Finish()
{
  Stop();
  finished.emit();
}

void CallWhenReady::OnBus(GObject*, GAsyncResult* result, gpointer data)
{
  std::unique_ptr<Reply> reply(static_cast<Reply*>(data));
  glib::Error error;
  glib::Object<GDBusConnection> bus(g_bus_get_finish(result, &error));

  if (!reply->Wanted())
    return;

  if (!bus)
  {
    LOG_WARNING(logger) << "No session bus: " << error;
    reply->caller->Finish();
    return;
  }

  reply->caller->bus_ = bus;
  reply->caller->AskOwner();
}

void CallWhenReady::AskOwner()
{
  g_dbus_connection_call(bus_, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                         "GetNameOwner", g_variant_new("(s)", name_.c_str()), G_VARIANT_TYPE("(s)"),
                         G_DBUS_CALL_FLAGS_NONE, -1, cancellable_, OnOwner, new Reply(this));
}

void CallWhenReady::OnOwner(GObject* bus, GAsyncResult* result, gpointer data)
{
  std::unique_ptr<Reply> reply(static_cast<Reply*>(data));
  glib::Error error;
  glib::Variant answer(g_dbus_connection_call_finish(G_DBUS_CONNECTION(bus), result, &error), glib::StealRef());

  if (!reply->Wanted())
    return;

  if (!answer)
  {
    reply->caller->AskAgain();
    return;
  }

  const gchar* owner = nullptr;
  g_variant_get(answer, "(&s)", &owner);
  reply->caller->AskInterface(owner);
}

// The answer is an error as long as the program has not got the interface. This
// and the call itself go to the owner's unique name: another instance that
// takes the name meanwhile has to be asked first.
void CallWhenReady::AskInterface(std::string const& owner)
{
  auto* reply = new Reply(this);
  reply->owner = owner;

  g_dbus_connection_call(bus_, owner.c_str(), path_.c_str(), "org.freedesktop.DBus.Properties",
                         "GetAll", g_variant_new("(s)", interface_.c_str()), G_VARIANT_TYPE("(a{sv})"),
                         G_DBUS_CALL_FLAGS_NO_AUTO_START, -1, cancellable_, OnInterface, reply);
}

void CallWhenReady::OnInterface(GObject* bus, GAsyncResult* result, gpointer data)
{
  std::unique_ptr<Reply> reply(static_cast<Reply*>(data));
  glib::Error error;
  glib::Variant answer(g_dbus_connection_call_finish(G_DBUS_CONNECTION(bus), result, &error), glib::StealRef());

  if (!reply->Wanted())
    return;

  if (answer)
    reply->caller->Send(reply->owner);
  else
    reply->caller->AskAgain();
}

void CallWhenReady::AskAgain()
{
  pause_.reset(new glib::Timeout(PAUSE_MS, [this] {
    AskOwner();
    return false;
  }));
}

void CallWhenReady::Send(std::string const& owner)
{
  // After a suspend the answer can come before the timer, whose clock stood still.
  if (NowMs() >= deadline_)
  {
    LOG_WARNING(logger) << name_ << " was ready for " << interface_ << "." << method_ << " too late, not called";
    Finish();
    return;
  }

  g_dbus_connection_call(bus_, owner.c_str(), path_.c_str(), interface_.c_str(), method_.c_str(),
                         nullptr, nullptr, G_DBUS_CALL_FLAGS_NO_AUTO_START, -1, nullptr, OnSent, nullptr);
  Finish();
}

void CallWhenReady::OnSent(GObject* bus, GAsyncResult* result, gpointer)
{
  glib::Error error;
  glib::Variant answer(g_dbus_connection_call_finish(G_DBUS_CONNECTION(bus), result, &error), glib::StealRef());

  if (error)
  {
    LOG_WARNING(logger) << "The call failed: " << error;
  }
}

}
