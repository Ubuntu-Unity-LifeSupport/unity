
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
* Authored by: Marco Trevisan (Treviño) <marco@ubuntu.com>
*/

#ifndef UNITY_GNOME_SESSION_MANAGER_IMPL_H
#define UNITY_GNOME_SESSION_MANAGER_IMPL_H

#include "GnomeSessionManager.h"
#include "GLibDBusProxy.h"
#include "GLibDBusServer.h"

namespace unity
{
namespace session
{

namespace shell
{
  enum class Action : unsigned
  {
    LOGOUT = 0,
    SHUTDOWN,
    REBOOT,
    NONE
  };
}

struct GnomeManager::Impl
{
  Impl(GnomeManager* parent, bool test_mode = false);
  ~Impl();

  void SetupLogin1Proxy(std::string const& session_path);
  void SyncLockedHint();

  void RequestDialog(shell::Action action, bool inhibitors);
  void ConfirmLogout();
  void ConfirmReboot();
  void ConfirmShutdown();
  void CancelAction();
  void QueryPresenceIdle(Manager::PresenceAnswerCallback const&);
  void ClosedDialog();
  bool HasInhibitors();
  bool IsSessionManager(std::string const& sender);
  void EnsureCancelPendingAction();
  void LockScreen(bool prompt);
  void UserIconFile(std::function<void(std::string const&)> const& callback);

  GVariant* OnShellMethodCall(std::string const& method, GVariant* parameters, std::string const& sender, std::string const&);
  void CallGnomeSessionMethod(std::string const& method, GVariant* parameters = nullptr,
                              glib::DBusProxy::CallFinishedCallback const& cb = nullptr);
  void CallUPowerMethod(std::string const& method, glib::DBusProxy::ReplyCallback const& cb = nullptr);
  void CallLogindMethod(std::string const& method, GVariant* parameters = nullptr, glib::DBusProxy::CallFinishedCallback const& cb = nullptr);
  void CallConsoleKitMethod(std::string const& method, GVariant* parameters = nullptr);
  void CallDisplayManagerSeatMethod(std::string const& method, GVariant* parameters = nullptr);
  bool InteractiveMode();
  void UpdateHaveOtherOpenSessions();

  bool IsUserInGroup(std::string const& user_name, std::string const& group_name);
  bool AutomaticLogin();

  GnomeManager* manager_;
  bool test_mode_;
  bool can_shutdown_;
  bool can_suspend_;
  bool can_hibernate_;

  // What the pending action is waiting for. OWN: we asked the session
  // manager for it, and its Open is the confirmation. OWN_INHIBITED: that
  // Open listed inhibitors the user had not seen, and our dialog shows them.
  // EXTERNAL: someone else asked the session manager, and our dialog waits
  // for the user. Only the user confirms an external request.
  enum class PendingKind { OWN, OWN_INHIBITED, EXTERNAL };

  shell::Action pending_action_;
  PendingKind pending_kind_;
  bool inhibitors_shown_;
  bool locked_hint_written_;
  bool locked_hint_set_;
  glib::DBusServer shell_server_;
  glib::DBusObject::Ptr shell_object_;
  glib::DBusProxy::Ptr login_proxy_;
  glib::DBusProxy::Ptr presence_proxy_;
  glib::DBusProxy::Ptr presence_properties_proxy_;
  glib::DBusProxy::Ptr dm_proxy_;
  glib::DBusProxy::Ptr dm_seat_proxy_;

  glib::Cancellable cancellable_;
  int open_sessions_;
};

} // namespace session
} // namespace unity

#endif //UNITY_GNOME_SESSION_MANAGER_IMPL_H
