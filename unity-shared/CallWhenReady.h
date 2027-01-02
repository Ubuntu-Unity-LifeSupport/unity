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

#ifndef UNITY_SHARED_CALL_WHEN_READY_H
#define UNITY_SHARED_CALL_WHEN_READY_H

#include <boost/noncopyable.hpp>
#include <gio/gio.h>
#include <memory>
#include <sigc++/signal.h>
#include <string>

#include <UnityCore/GLibSource.h>
#include <UnityCore/GLibWrapper.h>

namespace unity
{

// Calls a method, without parameters, of a program on the session bus that may
// still be starting: waits until the program has the interface, then sends the
// call once. Nothing is sent after the time limit, and the program is never
// started by this. For calls that must not come late or twice, which
// glib::DBusProxy does not promise.
class CallWhenReady : boost::noncopyable
{
public:
  CallWhenReady(std::string const& name, std::string const& path,
                std::string const& interface, unsigned timeout_ms);
  ~CallWhenReady();

  // Does nothing while an earlier call still waits.
  void Call(std::string const& method);
  bool IsWaiting() const;

  // The waiting is over, called or not
  sigc::signal<void> finished;

private:
  struct Reply;

  void Stop();
  void Finish();
  void AskOwner();
  void AskInterface(std::string const& owner);
  void AskAgain();
  void Send(std::string const& owner);

  static void OnBus(GObject*, GAsyncResult*, gpointer);
  static void OnOwner(GObject*, GAsyncResult*, gpointer);
  static void OnInterface(GObject*, GAsyncResult*, gpointer);
  static void OnSent(GObject*, GAsyncResult*, gpointer);

  std::string name_;
  std::string path_;
  std::string interface_;
  unsigned timeout_ms_;

  std::string method_;
  gint64 deadline_;
  glib::Object<GDBusConnection> bus_;
  glib::Object<GCancellable> cancellable_;
  glib::Source::UniquePtr limit_;
  glib::Source::UniquePtr pause_;
};

}

#endif
