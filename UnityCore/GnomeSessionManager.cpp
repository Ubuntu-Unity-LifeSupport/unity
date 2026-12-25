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

#include "GnomeSessionManagerImpl.h"

#include <NuxCore/Logger.h>
#include "Variant.h"

#include <grp.h>

namespace unity
{
namespace session
{
DECLARE_LOGGER(logger, "unity.session.gnome");

// Private implementation
namespace shell
{
const std::string DBUS_NAME = "org.gnome.Shell";
const std::string DBUS_INTERFACE = "org.gnome.SessionManager.EndSessionDialog";
const std::string DBUS_OBJECT_PATH = "/org/gnome/SessionManager/EndSessionDialog";
const std::string INTROSPECTION_XML =
R"(<node>
  <interface name="org.gnome.SessionManager.EndSessionDialog">
    <method name="Open">
      <arg type="u" name="type" direction="in">
      </arg>
      <arg type="u" name="arg_1" direction="in">
      </arg>
      <arg type="u" name="max_wait" direction="in">
      </arg>
      <arg type="ao" name="inhibitors" direction="in">
      </arg>
    </method>
    <method name="Close">
    </method>
    <signal name="ConfirmedLogout">
    </signal>
    <signal name="ConfirmedReboot">
    </signal>
    <signal name="ConfirmedShutdown">
    </signal>
    <signal name="Canceled">
    </signal>
    <signal name="Closed">
    </signal>
  </interface>
</node>)";
}

namespace testing
{
const std::string DBUS_NAME = "com.canonical.Unity.Test.GnomeManager";
}

namespace
{
const std::string SESSION_OPTIONS = "com.canonical.indicator.session";
// Longer than one slow paint of the shell. A caller whose loop stood for longer
// than this gets "no answer" whatever the session manager did (shown by a
// test), so the caller asks again before it acts on that.
const int PRESENCE_QUERY_TIMEOUT = 3000;
const std::string SUPPRESS_DIALOGS_KEY = "suppress-logout-restart-shutdown";

const std::string GNOME_LOCKDOWN_OPTIONS = "org.gnome.desktop.lockdown";
const std::string DISABLE_LOCKSCREEN_KEY = "disable-lock-screen";

GDBusProxyFlags DEFAULT_CALL_FLAGS = static_cast<GDBusProxyFlags>(G_DBUS_PROXY_FLAGS_DO_NOT_LOAD_PROPERTIES|G_DBUS_PROXY_FLAGS_DO_NOT_CONNECT_SIGNALS|G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START_AT_CONSTRUCTION);

// The session manager answered, and said no: it is already ending the session,
// or policy forbids the action. Going around it through logind would override
// both - and inhibitors with them.
bool SessionManagerRefused(glib::Error const& err)
{
  glib::String name(g_dbus_error_get_remote_error(const_cast<glib::Error&>(err)));
  std::string const& n = name.Str();
  return n == "org.gnome.SessionManager.NotInRunning" || n == "org.gnome.SessionManager.LockedDown";
}
}

GnomeManager::Impl::Impl(GnomeManager* manager, bool test_mode)
  : manager_(manager)
  , test_mode_(test_mode)
  , can_shutdown_(true)
  , can_suspend_(false)
  , can_hibernate_(false)
  , pending_action_(shell::Action::NONE)
  , pending_kind_(PendingKind::OWN)
  , inhibitors_shown_(false)
  , locked_hint_written_(false)
  , locked_hint_set_(false)
  , shell_server_(test_mode_ ? testing::DBUS_NAME : shell::DBUS_NAME)
  , open_sessions_(0)
{
  shell_server_.AddObjects(shell::INTROSPECTION_XML, shell::DBUS_OBJECT_PATH);
  shell_object_ = shell_server_.GetObject(shell::DBUS_INTERFACE);
  shell_object_->SetMethodsCallsHandlerFull(sigc::mem_fun(this, &Impl::OnShellMethodCall));

  manager_->is_locked = false;
  manager_->is_locked.changed.connect([this] (bool locked) {
    SyncLockedHint();
    locked ? manager_->locked.emit() : manager_->unlocked.emit();
  });

  manager_->writes_locked_hint = false;
  // Unity taking over from another locker reports its own lock, never "unlocked".
  manager_->writes_locked_hint.changed.connect([this] (bool) {
    if (manager_->is_locked())
      SyncLockedHint();
  });

  {
    std::string session_id = test_mode_ ? "id0" : glib::gchar_to_string(g_getenv("XDG_SESSION_ID"));

    if (!session_id.empty())
    {
      CallLogindMethod("GetSession", g_variant_new("(s)", session_id.c_str()), [this, session_id] (GVariant* variant, glib::Error const& err) {
        std::string session_path;

        if (!err && variant)
          session_path = glib::Variant(variant).GetObjectPath();

        if (session_path.empty())
          session_path = "/org/freedesktop/login1/session/" + session_id;

        SetupLogin1Proxy(session_path);
      });
    }
    else
    {
      auto proxy = std::make_shared<glib::DBusProxy>("org.freedesktop.login1",
                                                     "/org/freedesktop/login1/user/self",
                                                     "org.freedesktop.login1.User",
                                                     G_BUS_TYPE_SYSTEM);

      proxy->GetProperty("Display", [this, proxy] (GVariant *variant) {
        if (!variant || g_variant_n_children(variant) < 2)
          return;

        glib::Variant tmp(g_variant_get_child_value(variant, 1), glib::StealRef());
        SetupLogin1Proxy(tmp.GetObjectPath());
      }, cancellable_);
    }
  }

  {
    presence_proxy_ = std::make_shared<glib::DBusProxy>(test_mode_ ? testing::DBUS_NAME : "org.gnome.SessionManager",
                                                        "/org/gnome/SessionManager/Presence",
                                                        "org.gnome.SessionManager.Presence",
                                                        G_BUS_TYPE_SESSION,
                                                        G_DBUS_PROXY_FLAGS_DO_NOT_LOAD_PROPERTIES);

    presence_proxy_->Connect("StatusChanged", [this](GVariant* variant) {
      enum class PresenceStatus : unsigned
      {
        AVAILABLE = 0,
        INVISIBLE,
        BUSY,
        IDLE
      };

      auto status = PresenceStatus(glib::Variant(variant).GetUInt32());
      manager_->presence_status_changed.emit(status == PresenceStatus::IDLE);
    });

    presence_properties_proxy_ = std::make_shared<glib::DBusProxy>(test_mode_ ? testing::DBUS_NAME : "org.gnome.SessionManager",
                                                                   "/org/gnome/SessionManager/Presence",
                                                                   "org.freedesktop.DBus.Properties",
                                                                   G_BUS_TYPE_SESSION,
                                                                   static_cast<GDBusProxyFlags>(G_DBUS_PROXY_FLAGS_DO_NOT_LOAD_PROPERTIES |
                                                                                                G_DBUS_PROXY_FLAGS_DO_NOT_CONNECT_SIGNALS |
                                                                                                G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START));
  }

  {
    dm_proxy_ = std::make_shared<glib::DBusProxy>("org.freedesktop.DisplayManager",
                                                  "/org/freedesktop/DisplayManager",
                                                  "org.freedesktop.DisplayManager",
                                                  G_BUS_TYPE_SYSTEM);

    dm_proxy_->Connect("SessionAdded", sigc::hide(sigc::mem_fun(this, &Impl::UpdateHaveOtherOpenSessions)));
    dm_proxy_->Connect("SessionRemoved", sigc::hide(sigc::mem_fun(this, &Impl::UpdateHaveOtherOpenSessions)));

    UpdateHaveOtherOpenSessions();

    manager_->have_other_open_sessions.SetGetterFunction([this]() {
      return open_sessions_ > 1;
    });
  }

  {
    dm_seat_proxy_ = std::make_shared<glib::DBusProxy>("org.freedesktop.Accounts",
                                                       ("/org/freedesktop/Accounts/User" + std::to_string(getuid())).c_str(),
                                                       "org.freedesktop.Accounts.User",
                                                       G_BUS_TYPE_SYSTEM,
                                                       G_DBUS_PROXY_FLAGS_DO_NOT_CONNECT_SIGNALS);
  }

  CallLogindMethod("CanHibernate", nullptr, [this] (GVariant* variant, glib::Error const& err) {
    if (err)
    {
      // fall back to upower
      CallUPowerMethod("HibernateAllowed", [this] (GVariant* variant) {
        can_hibernate_ = glib::Variant(variant).GetBool();
        LOG_INFO(logger) << "Can hibernate (upower): " << can_hibernate_;
      });
    }
    else
    {
      can_hibernate_ = glib::Variant(variant).GetString() == "yes";
      LOG_INFO(logger) << "Can hibernate (logind): " << can_hibernate_;
    }
  });

  CallLogindMethod("CanSuspend", nullptr, [this] (GVariant* variant, glib::Error const& err) {
    if (err)
    {
      // fall back to upower
      CallUPowerMethod("SuspendAllowed", [this] (GVariant* variant) {
        can_suspend_ = glib::Variant(variant).GetBool();
        LOG_INFO(logger) << "Can suspend (upower): " << can_suspend_;
      });
    }
    else
    {
      can_suspend_ = glib::Variant(variant).GetString() == "yes";
      LOG_INFO(logger) << "Can suspend (logind): " << can_suspend_;
    }
  });

  CallGnomeSessionMethod("CanShutdown", nullptr, [this] (GVariant* variant, glib::Error const& e) {
    if (!e)
    {
      can_shutdown_ = glib::Variant(variant).GetBool();
      LOG_INFO(logger) << "Can shutdown: " << can_shutdown_;
    }
  });
}

GnomeManager::Impl::~Impl()
{
  CancelAction();
  ClosedDialog();
}

void GnomeManager::Impl::SetupLogin1Proxy(std::string const& session_path)
{
  login_proxy_ = std::make_shared<glib::DBusProxy>(test_mode_ ? testing::DBUS_NAME : "org.freedesktop.login1",
                                                   session_path,
                                                   "org.freedesktop.login1.Session",
                                                   test_mode_ ? G_BUS_TYPE_SESSION : G_BUS_TYPE_SYSTEM,
                                                   G_DBUS_PROXY_FLAGS_GET_INVALIDATED_PROPERTIES);

  login_proxy_->Connect("Lock", [this](GVariant*){
    manager_->logind_lock_requested.emit();
  });

  login_proxy_->Connect("Unlock", [this](GVariant*){
    manager_->unlock_requested.emit();
  });

  login_proxy_->ConnectProperty("Active", [this] (GVariant* variant) {
    bool active = glib::Variant(variant).GetBool();
    manager_->is_session_active.changed.emit(active);
    if (active)
      manager_->screensaver_requested.emit(false);
  });

  manager_->is_session_active.SetGetterFunction([this] {
    return login_proxy_->GetProperty("Active").GetBool();
  });

  manager_->logind_session_ready.SetGetterFunction([this] {
    return login_proxy_->IsConnected();
  });

  manager_->logind_locked_hint.SetGetterFunction([this] {
    return login_proxy_->GetProperty("LockedHint").GetBool();
  });

  login_proxy_->ConnectProperty("LockedHint", [this] (GVariant* variant) {
    manager_->logind_locked_hint.changed.emit(glib::Variant(variant).GetBool());
  });

  manager_->wrote_locked_hint.SetGetterFunction([this] {
    return locked_hint_written_ && locked_hint_set_;
  });

  login_proxy_->connected.connect([this] {
    manager_->logind_session_ready.changed.emit(true);
  });

  // A lock taken before the session was found is reported now.
  if (manager_->is_locked())
    SyncLockedHint();
}

void GnomeManager::Impl::SyncLockedHint()
{
  if (!login_proxy_)
    return;

  bool locked = manager_->is_locked();

  // In legacy mode another locker owns the hint: leave it alone, except for
  // clearing a "locked" Unity wrote itself before the switch, once unlocked.
  if (!manager_->writes_locked_hint() && (!locked_hint_set_ || locked))
    return;

  // Write changes only: a switch back from legacy mode must not overwrite the
  // other locker's hint with a value Unity has already written.
  if (locked_hint_written_ && locked == locked_hint_set_)
    return;

  locked_hint_written_ = true;
  locked_hint_set_ = locked;
  login_proxy_->CallBegin("SetLockedHint", g_variant_new("(b)", locked ? TRUE : FALSE),
                          [locked] (GVariant*, glib::Error const& err) {
    if (err)
    {
      LOG_WARN(logger) << "Failed to set logind LockedHint to " << locked << ": " << err.Message();
    }
  });
}

bool GnomeManager::Impl::InteractiveMode()
{
  bool schema_found = false;
  gchar** schemas = nullptr;

  g_settings_schema_source_list_schemas(g_settings_schema_source_get_default(), TRUE, &schemas, nullptr);

  for (unsigned i = 0; schemas[i]; ++i)
  {
    if (g_strcmp0(schemas[i], SESSION_OPTIONS.c_str()) == 0)
    {
      schema_found = true;
      break;
    }
  }

  g_strfreev(schemas);

  if (!schema_found)
    return true;

  glib::Object<GSettings> setting(g_settings_new(SESSION_OPTIONS.c_str()));
  return g_settings_get_boolean(setting, SUPPRESS_DIALOGS_KEY.c_str()) != TRUE;
}

GVariant* GnomeManager::Impl::OnShellMethodCall(std::string const& method, GVariant* parameters, std::string const& sender, std::string const&)
{
  LOG_DEBUG(logger) << "Called method '" << method << "'";

  if (method == "Open")
  {
    // This method is called both when the session manager was invoked from
    // any external caller (such as the gnome-session) and when we call the
    // gnome-session methods internally (in the GnomeManager).
    // So, in the first case we just ignore the request informing our clients,
    // while in the second case, we know what we requested and we can immediately
    // proceed with the requested action.

    shell::Action action;
    unsigned arg1, timeout_length;
    GVariantIter *inhibitors;
    g_variant_get(parameters, "(uuuao)", &action, &arg1, &timeout_length, &inhibitors);
    bool has_inibitors = (g_variant_iter_n_children(inhibitors) > 0);
    g_variant_iter_free(inhibitors);

    LOG_INFO(logger) << "Got Open request for action " << unsigned(action)
                     << " with inhibitors " << has_inibitors;

    // A bus call: only when the caller matters.
    bool from_session_manager = pending_action_ != shell::Action::NONE &&
                                (pending_action_ == action || pending_kind_ != PendingKind::OWN) &&
                                IsSessionManager(sender);

    if (pending_action_ != shell::Action::NONE &&
        (pending_action_ != action || !from_session_manager))
    {
      // Only the session manager calling back with the action we asked it for
      // confirms a pending action. Anything else means it never called back:
      // it showed a dialog of its own which was then cancelled. The pending
      // action is stale. Kept, it would make us ignore every request for
      // another action, and take a request for the same one from any caller
      // as the confirmation - and the session indicator carries out a
      // confirmed action at once, with no dialog shown.
      LOG_INFO(logger) << "Dropping stale pending action " << unsigned(pending_action_);

      // The session manager is still waiting on the dialog of an external or
      // inhibited request; a Canceled now would cancel the request it is
      // opening. Another caller replaces that request, so it is cancelled.
      if (pending_kind_ == PendingKind::OWN || !from_session_manager)
        CancelAction();
      else
        pending_action_ = shell::Action::NONE;
    }

    if (pending_action_ == shell::Action::NONE)
    {
      if (!InteractiveMode() && !has_inibitors)
      {
        // If we're in non-interactive mode and we don't have inhibitors,
        // We must immediately proceed with the requested action.
        LOG_INFO(logger) << "Not using interactive mode, proceeding with requested action...";
        pending_action_ = action;
        pending_kind_ = PendingKind::OWN;
      }
    }

    if (pending_action_ == shell::Action::NONE)
    {
      if (has_inibitors)
      {
        // If there are inhibitors we need to use the "standard" way
        // otherwise the action will be postponed until an inhibitor is closed
        pending_action_ = action;
        pending_kind_ = PendingKind::EXTERNAL;
      }
      else
      {
        CancelAction();
      }

      RequestDialog(action, has_inibitors);
    }
    else if (pending_kind_ == PendingKind::EXTERNAL ||
             (pending_kind_ == PendingKind::OWN_INHIBITED && has_inibitors))
    {
      // The session manager asks again for a dialog that is already up (it
      // does so whenever an answer or an inhibitor changes): bring the dialog
      // up to date, but only the user confirms.
      LOG_INFO(logger) << "Refreshing the end-session dialog for action " << unsigned(action);

      if (has_inibitors != inhibitors_shown_)
        RequestDialog(action, has_inibitors);
    }
    else if (pending_kind_ == PendingKind::OWN && has_inibitors && !inhibitors_shown_)
    {
      // The session manager found inhibitors while carrying out the action we
      // asked for, and the dialog the user confirmed did not list them - the
      // session indicator never passes any. Show them before going ahead; if
      // the user confirms, we ask again and the inhibitors have been seen.
      LOG_INFO(logger) << "Pending action " << unsigned(action) << " is inhibited, asking the user";
      pending_kind_ = PendingKind::OWN_INHIBITED;
      RequestDialog(action, has_inibitors);
    }
    else if (pending_action_ == action)
    {
      inhibitors_shown_ = false;

      switch (action)
      {
        case shell::Action::LOGOUT:
          ConfirmLogout();
          ClosedDialog();
          break;
        case shell::Action::SHUTDOWN:
          ConfirmShutdown();
          ClosedDialog();
          break;
        case shell::Action::REBOOT:
          ConfirmReboot();
          ClosedDialog();
          break;
        default:
          break;
      }
    }
  }
  else if (method == "Close")
  {
    // The session manager ended the request without our answer: forget it.
    // Hide our dialog only if it is the one the session manager waited on.
    bool session_manager_dialog = pending_action_ != shell::Action::NONE &&
                                  pending_kind_ != PendingKind::OWN;

    pending_action_ = shell::Action::NONE;
    pending_kind_ = PendingKind::OWN;
    inhibitors_shown_ = false;

    if (session_manager_dialog)
      manager_->cancel_requested.emit();

    ClosedDialog();
  }

  return nullptr;
}

void GnomeManager::Impl::RequestDialog(shell::Action action, bool inhibitors)
{
  inhibitors_shown_ = inhibitors;

  switch (action)
  {
    case shell::Action::LOGOUT:
      manager_->logout_requested.emit(inhibitors);
      break;
    case shell::Action::SHUTDOWN:
      manager_->shutdown_requested.emit(inhibitors);
      break;
    case shell::Action::REBOOT:
      manager_->reboot_requested.emit(inhibitors);
      break;
    default:
      break;
  }
}

void GnomeManager::Impl::ConfirmLogout()
{
  pending_action_ = shell::Action::NONE;
  shell_object_->EmitSignal("ConfirmedLogout");
}

void GnomeManager::Impl::ConfirmReboot()
{
  pending_action_ = shell::Action::NONE;
  shell_object_->EmitSignal("ConfirmedReboot");
}

void GnomeManager::Impl::ConfirmShutdown()
{
  pending_action_ = shell::Action::NONE;
  shell_object_->EmitSignal("ConfirmedShutdown");
}

void GnomeManager::Impl::QueryPresenceIdle(Manager::PresenceAnswerCallback const& callback)
{
  if (!callback)
    return;

  if (!presence_properties_proxy_)
  {
    callback(PresenceAnswer::NO_ANSWER);
    return;
  }

  // The property is read from the session manager itself, with the call's own
  // timeout: the proxy keeps no copy of it.
  presence_properties_proxy_->CallBegin("Get", g_variant_new("(ss)", "org.gnome.SessionManager.Presence", "status"),
                                        [callback] (GVariant* reply, glib::Error const& err) {
    const unsigned PRESENCE_STATUS_IDLE = 3;

    if (err || !reply || !g_variant_is_of_type(reply, G_VARIANT_TYPE("(v)")))
    {
      callback(PresenceAnswer::NO_ANSWER);
      return;
    }

    GVariant* raw_status = nullptr;
    g_variant_get(reply, "(v)", &raw_status);
    glib::Variant status(raw_status, glib::StealRef());

    if (!status || !g_variant_is_of_type(status, G_VARIANT_TYPE_UINT32))
    {
      callback(PresenceAnswer::NO_ANSWER);
      return;
    }

    callback(status.GetUInt32() == PRESENCE_STATUS_IDLE ? PresenceAnswer::IDLE : PresenceAnswer::NOT_IDLE);
  }, nullptr, G_DBUS_CALL_FLAGS_NO_AUTO_START, PRESENCE_QUERY_TIMEOUT);
}

void GnomeManager::Impl::CancelAction()
{
  pending_action_ = shell::Action::NONE;
  shell_object_->EmitSignal("Canceled");
}

void GnomeManager::Impl::ClosedDialog()
{
  shell_object_->EmitSignal("Closed");
}

void GnomeManager::Impl::EnsureCancelPendingAction()
{
  if (pending_action_ == shell::Action::NONE)
    return;

  CancelAction();
}

void GnomeManager::Impl::CallGnomeSessionMethod(std::string const& method, GVariant* parameters,
                                                glib::DBusProxy::CallFinishedCallback const& cb)
{
  auto proxy = std::make_shared<glib::DBusProxy>(test_mode_ ? testing::DBUS_NAME : "org.gnome.SessionManager",
                                                 "/org/gnome/SessionManager", "org.gnome.SessionManager",
                                                 G_BUS_TYPE_SESSION, DEFAULT_CALL_FLAGS);

  // By passing the proxy to the lambda we ensure that it will be smartly handled
  proxy->CallBegin(method, parameters, [proxy, cb] (GVariant* ret, glib::Error const& e) {
    if (e)
    {
      LOG_ERROR(logger) << "Gnome Session call failed: " << e.Message();
    }

    if (cb)
      cb(ret, e);
  }, cancellable_);
}

void GnomeManager::Impl::CallUPowerMethod(std::string const& method, glib::DBusProxy::ReplyCallback const& cb)
{
  auto proxy = std::make_shared<glib::DBusProxy>(test_mode_ ? testing::DBUS_NAME : "org.freedesktop.UPower",
                                                 "/org/freedesktop/UPower", "org.freedesktop.UPower",
                                                 test_mode_ ? G_BUS_TYPE_SESSION : G_BUS_TYPE_SYSTEM,
                                                 DEFAULT_CALL_FLAGS);

  proxy->CallBegin(method, nullptr, [proxy, cb] (GVariant *ret, glib::Error const& e) {
    if (e)
    {
      LOG_ERROR(logger) << "UPower call failed: " << e.Message();
    }
    else if (cb)
    {
      cb(ret);
    }
  }, cancellable_);
}

void GnomeManager::Impl::CallLogindMethod(std::string const& method, GVariant* parameters, glib::DBusProxy::CallFinishedCallback const& cb)
{
  auto proxy = std::make_shared<glib::DBusProxy>(test_mode_ ? testing::DBUS_NAME : "org.freedesktop.login1",
                                                 "/org/freedesktop/login1",
                                                 "org.freedesktop.login1.Manager",
                                                 test_mode_ ? G_BUS_TYPE_SESSION : G_BUS_TYPE_SYSTEM,
                                                 DEFAULT_CALL_FLAGS);

  // By passing the proxy to the lambda we ensure that it will be smartly handled
  proxy->CallBegin(method, parameters, [proxy, cb, method] (GVariant* ret, glib::Error const& e) {
    if (e)
    {
      LOG_ERROR(logger) << "logind " << method << " call failed: " << e.Message();
    }

    if (cb)
    {
      cb(ret, e);
    }
  }, cancellable_);
}

void GnomeManager::Impl::CallConsoleKitMethod(std::string const& method, GVariant* parameters)
{
  auto proxy = std::make_shared<glib::DBusProxy>(test_mode_ ? testing::DBUS_NAME : "org.freedesktop.ConsoleKit",
                                                 "/org/freedesktop/ConsoleKit/Manager",
                                                 "org.freedesktop.ConsoleKit.Manager",
                                                 test_mode_ ? G_BUS_TYPE_SESSION : G_BUS_TYPE_SYSTEM,
                                                 DEFAULT_CALL_FLAGS);

  // By passing the proxy to the lambda we ensure that it will be smartly handled
  proxy->CallBegin(method, parameters, [this, proxy] (GVariant*, glib::Error const& e) {
    if (e)
    {
      LOG_ERROR(logger) << "Fallback call failed: " << e.Message();
    }
  }, cancellable_);
}

void GnomeManager::Impl::CallDisplayManagerSeatMethod(std::string const& method, GVariant* parameters)
{
  const char* xdg_seat_path = test_mode_ ? "/org/freedesktop/DisplayManager/Seat0" : g_getenv("XDG_SEAT_PATH");

  auto proxy = std::make_shared<glib::DBusProxy>(test_mode_ ? testing::DBUS_NAME : "org.freedesktop.DisplayManager",
                                                 glib::gchar_to_string(xdg_seat_path),
                                                 "org.freedesktop.DisplayManager.Seat",
                                                 test_mode_ ? G_BUS_TYPE_SESSION : G_BUS_TYPE_SYSTEM,
                                                 DEFAULT_CALL_FLAGS);
  proxy->CallBegin(method, parameters, [this, proxy] (GVariant*, glib::Error const& e) {
    if (e)
    {
      LOG_ERROR(logger) << "DisplayManager Seat call failed: " << e.Message();
    }
  }, cancellable_);
}

void GnomeManager::Impl::LockScreen(bool prompt)
{
  EnsureCancelPendingAction();

  if (!manager_->CanLock())
  {
    manager_->ScreenSaverActivate();
    return;
  }

  prompt ? manager_->prompt_lock_requested.emit() : manager_->lock_requested.emit();
}

void GnomeManager::Impl::UpdateHaveOtherOpenSessions()
{
  dm_proxy_->GetProperty("Sessions", [this](GVariant* variant) {
      GVariantIter *sessions;
      g_variant_get(variant, "ao", &sessions);
      int open_sessions = g_variant_iter_n_children(sessions);

      if (open_sessions_ != open_sessions)
      {
        open_sessions_ = open_sessions;
        manager_->have_other_open_sessions.changed.emit(open_sessions_);
      }
  });
}

bool GnomeManager::Impl::IsSessionManager(std::string const& sender)
{
  glib::Error error;
  glib::Object<GDBusConnection> bus(g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error));

  if (error)
  {
    LOG_ERROR(logger) << "Impossible to get the session bus, to check the caller: " << error;
    return false;
  }

  glib::Variant owner(g_dbus_connection_call_sync(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                                                  "GetNameOwner", g_variant_new("(s)", test_mode_ ? testing::DBUS_NAME.c_str() : "org.gnome.SessionManager"),
                                                  G_VARIANT_TYPE("(s)"), G_DBUS_CALL_FLAGS_NONE, 500, cancellable_, &error));

  if (error)
  {
    LOG_WARNING(logger) << "Impossible to get the session manager owner: " << error;
    return false;
  }

  return owner.GetString() == sender;
}

bool GnomeManager::Impl::HasInhibitors()
{
  glib::Error error;
  glib::Object<GDBusConnection> bus(g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error));

  if (error)
  {
    LOG_ERROR(logger) << "Impossible to get the session bus, to fetch the inhibitors: " << error;
    return false;
  }

  enum class Inhibited : unsigned
  {
    LOGOUT = 1,
    USER_SWITCH = 2,
    SUSPEND = 4,
    IDLE_SET = 8
  };

  glib::Variant inhibitors(g_dbus_connection_call_sync(bus, test_mode_ ? testing::DBUS_NAME.c_str() : "org.gnome.SessionManager",
                                                       "/org/gnome/SessionManager", "org.gnome.SessionManager",
                                                       "IsInhibited", g_variant_new("(u)", Inhibited::LOGOUT), nullptr,
                                                       G_DBUS_CALL_FLAGS_NONE, 500, cancellable_, &error));

  if (error)
  {
    LOG_ERROR(logger) << "Impossible to get the inhibitors: " << error;
    return false;
  }

  return inhibitors.GetBool();
}

void GnomeManager::Impl::UserIconFile(std::function<void(std::string const&)> const& callback)
{
  dm_seat_proxy_->GetProperty("IconFile", [this, callback] (GVariant *value) {
    callback(glib::Variant(value).GetString());
  });
}

bool GnomeManager::Impl::IsUserInGroup(std::string const& user_name, std::string const& group_name)
{
  auto group = getgrnam(group_name.c_str());

  if (group && group->gr_mem)
  {
    for (int i = 0; group->gr_mem[i]; ++i)
    {
      if (g_strcmp0(group->gr_mem[i], user_name.c_str()) == 0)
        return true;
    }
  }

  return false;
}

bool GnomeManager::Impl::AutomaticLogin()
{
  glib::Error error;
  glib::Object<GDBusConnection> bus(g_bus_get_sync(G_BUS_TYPE_SYSTEM, nullptr, &error));

  if (error)
  {
    LOG_ERROR(logger) << "Impossible to get the system bus to know if auto-login is enabled: " << error;
    return false;
  }

  glib::Variant user_path(g_dbus_connection_call_sync(bus, "org.freedesktop.Accounts",
                                                      "/org/freedesktop/Accounts", "org.freedesktop.Accounts",
                                                      "FindUserByName", g_variant_new("(s)",g_get_user_name()), nullptr,
                                                      G_DBUS_CALL_FLAGS_NONE, 500, cancellable_, &error));

  if (error)
  {
    LOG_ERROR(logger) << "Impossible to get the user path: " << error;
    return false;
  }

  glib::Variant autologin(g_dbus_connection_call_sync(bus, "org.freedesktop.Accounts",
                                                      user_path.GetObjectPath().c_str(), "org.freedesktop.DBus.Properties",
                                                      "Get", g_variant_new("(ss)", "org.freedesktop.Accounts.User", "AutomaticLogin"), nullptr,
                                                      G_DBUS_CALL_FLAGS_NONE, 500, cancellable_, &error));

  if (error)
  {
    LOG_ERROR(logger) << "Impossible to get the AutomaticLogin property: " << error;
    return false;
  }

  return autologin.GetBool();
}

// Public implementation

GnomeManager::GnomeManager()
  : impl_(new Impl(this))
{}

GnomeManager::GnomeManager(GnomeManager::TestMode const& tm)
  : impl_(new Impl(this, true))
{}

GnomeManager::~GnomeManager()
{}

std::string GnomeManager::RealName() const
{
  std::string real_name = glib::gchar_to_string(g_get_real_name());

  if (real_name == "Unknown")
    real_name.clear();

  return real_name;
}

std::string GnomeManager::UserName() const
{
  return glib::gchar_to_string(g_get_user_name());
}

std::string GnomeManager::HostName() const
{
  return glib::gchar_to_string(g_get_host_name());
}

void GnomeManager::UserIconFile(std::function<void(std::string const&)> const& callback) const
{
  impl_->UserIconFile(callback);
}

bool GnomeManager::AutomaticLogin() const
{
  return impl_->AutomaticLogin();
}

void GnomeManager::ScreenSaverActivate()
{
  screensaver_requested.emit(true);
}

void GnomeManager::ScreenSaverDeactivate()
{
  screensaver_requested.emit(false);
}

void GnomeManager::LockScreen()
{
  impl_->LockScreen(/* prompt */ false);
}

void GnomeManager::PromptLockScreen()
{
  impl_->LockScreen(/* prompt */ true);
}

void GnomeManager::Logout()
{
  enum class LogoutMethods : unsigned
  {
    INTERACTIVE = 0,
    NO_CONFIRMATION,
    FORCE_LOGOUT
  };

  auto mode = LogoutMethods::NO_CONFIRMATION;

  impl_->EnsureCancelPendingAction();
  impl_->pending_action_ = shell::Action::LOGOUT;
  impl_->pending_kind_ = Impl::PendingKind::OWN;
  impl_->CallGnomeSessionMethod("Logout", g_variant_new("(u)", mode),
    [this] (GVariant*, glib::Error const& err) {
      if (err)
      {
        LOG_WARNING(logger) << "Got error during call: " << err.Message();

        impl_->pending_action_ = shell::Action::NONE;

        if (SessionManagerRefused(err))
          return;

        // fallback to logind
        const char* session_id = g_getenv("XDG_SESSION_ID");

        auto call_consolekit_lambda = [this] {
          // fallback to ConsoleKit
          const char* cookie = g_getenv("XDG_SESSION_COOKIE");

          if (cookie && cookie[0] != '\0')
            impl_->CallConsoleKitMethod("CloseSession", g_variant_new("(s)", cookie));
        };

        if (session_id && session_id[0] != '\0')
        {
          impl_->CallLogindMethod("TerminateSession", g_variant_new("(s)", session_id), [call_consolekit_lambda] (GVariant*, glib::Error const& err) {
            if (err)
              call_consolekit_lambda();
          });
        }
        else
        {
          call_consolekit_lambda();
        }
      }
  });
}

void GnomeManager::Reboot()
{
  impl_->EnsureCancelPendingAction();
  impl_->pending_action_ = shell::Action::REBOOT;
  impl_->pending_kind_ = Impl::PendingKind::OWN;
  impl_->CallGnomeSessionMethod("Reboot", nullptr,
    [this] (GVariant*, glib::Error const& err) {
      if (err)
      {
        LOG_WARNING(logger) << "Got error during call: " << err.Message()
                            << ". Using fallback method";

        impl_->pending_action_ = shell::Action::NONE;

        if (SessionManagerRefused(err))
          return;

        // logind fallback
        impl_->CallLogindMethod("Reboot", g_variant_new("(b)", FALSE), [this] (GVariant* variant, glib::Error const& err) {
         // ConsoleKit fallback
         if (err)
           impl_->CallConsoleKitMethod("Restart");
         });
      }
  });
}

void GnomeManager::Shutdown()
{
  impl_->EnsureCancelPendingAction();
  impl_->pending_action_ = shell::Action::SHUTDOWN;
  impl_->pending_kind_ = Impl::PendingKind::OWN;
  impl_->CallGnomeSessionMethod("Shutdown", nullptr,
    [this] (GVariant*, glib::Error const& err) {
      if (err)
      {
        LOG_WARNING(logger) << "Got error during call: " << err.Message()
                            << ". Using fallback method";

        impl_->pending_action_ = shell::Action::NONE;

        if (SessionManagerRefused(err))
          return;

        // logind fallback
        impl_->CallLogindMethod("PowerOff", g_variant_new("(b)", FALSE), [this] (GVariant* variant, glib::Error const& err) {
         // ConsoleKit fallback
         if (err)
           impl_->CallConsoleKitMethod("Stop");
         });
      }
  });
}

void GnomeManager::Suspend()
{
  impl_->EnsureCancelPendingAction();
  impl_->CallLogindMethod("Suspend", g_variant_new("(b)", FALSE), [this] (GVariant* variant, glib::Error const& err) {
    // fallback to UPower
    if (err)
      impl_->CallUPowerMethod("Suspend");
  });
}

void GnomeManager::Hibernate()
{
  impl_->EnsureCancelPendingAction();
  impl_->CallLogindMethod("Hibernate", g_variant_new("(b)", FALSE), [this] (GVariant* variant, glib::Error const& err) {
    // fallback to UPower
    if (err)
      impl_->CallUPowerMethod("Hibernate");
  });
}

void GnomeManager::SwitchToGreeter()
{
  impl_->CallDisplayManagerSeatMethod("SwitchToGreeter");
}

bool GnomeManager::CanLock() const
{
  if (is_locked())
    return true;

  glib::Object<GSettings> lockdown_settings(g_settings_new(GNOME_LOCKDOWN_OPTIONS.c_str()));

  if (g_settings_get_boolean(lockdown_settings, DISABLE_LOCKSCREEN_KEY.c_str()) ||
      UserName().find("guest-") == 0 ||
      impl_->IsUserInGroup(UserName(), "nopasswdlogin"))
  {
    return false;
  }

  return true;
}

bool GnomeManager::CanShutdown() const
{
  return !is_locked() && impl_->can_shutdown_;
}

bool GnomeManager::CanSuspend() const
{
  return impl_->can_suspend_;
}

bool GnomeManager::CanHibernate() const
{
  return impl_->can_hibernate_;
}

bool GnomeManager::HasInhibitors() const
{
  return impl_->HasInhibitors();
}

void GnomeManager::QueryPresenceIdle(PresenceAnswerCallback const& callback)
{
  impl_->QueryPresenceIdle(callback);
}

void GnomeManager::CancelAction()
{
  // The dialog was dismissed: whatever it showed has not been agreed to.
  impl_->inhibitors_shown_ = false;
  impl_->CancelAction();
}

} // namespace session
} // namespace unity
