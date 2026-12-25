// -*- Mode: C++; indent-tabs-mode: nil; tab-width: 2 -*-
/*
 * Copyright (C) 2013,2015 Canonical Ltd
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
 * Authored by: Marco Trevisan (Treviño) <marco.trevisan@canonical.com>
 */

#include <gmock/gmock.h>
#include <UnityCore/GLibDBusProxy.h>
#include <UnityCore/GLibDBusServer.h>
#include <UnityCore/GnomeSessionManager.h>
#include <UnityCore/Variant.h>
#include "test_utils.h"

using namespace unity;
using namespace unity::glib;

namespace
{
namespace
{
const std::string TEST_SERVER_NAME = "com.canonical.Unity.Test.GnomeManager";

const std::string SHELL_INTERFACE = "org.gnome.SessionManager.EndSessionDialog";
const std::string SHELL_OBJECT_PATH = "/org/gnome/SessionManager/EndSessionDialog";

const std::string UPOWER_PATH = "/org/freedesktop/UPower";
const std::string LOGIND_MANAGER_PATH = "/org/freedesktop/login1";
const std::string LOGIND_SESSION_PATH = "/org/freedesktop/login1/session/id0";
const std::string CONSOLE_KIT_PATH = "/org/freedesktop/ConsoleKit/Manager";
const std::string SESSION_MANAGER_PATH = "/org/gnome/SessionManager";
const std::string SESSION_MANAGER_PRESENCE_PATH = "/org/gnome/SessionManager/Presence";
const std::string DISPLAY_MANAGER_SEAT_PATH = "/org/freedesktop/DisplayManager/Seat0";

const std::string SESSION_OPTIONS = "com.canonical.indicator.session";
const std::string SUPPRESS_DIALOGS_KEY = "suppress-logout-restart-shutdown";

const std::string GNOME_LOCKDOWN_OPTIONS = "org.gnome.desktop.lockdown";
const std::string DISABLE_LOCKSCREEN_KEY = "disable-lock-screen";
}

namespace introspection
{
const std::string UPOWER =
R"(<node>
  <interface name="org.freedesktop.UPower">
    <method name="Suspend"/>
    <method name="Hibernate"/>
    <method name="HibernateAllowed">
      <arg type="b" name="hibernate_allowed" direction="out"/>
    </method>
    <method name="SuspendAllowed">
      <arg type="b" name="suspend_allowed" direction="out"/>
    </method>
  </interface>
</node>)";

const std::string LOGIND_MANAGER =
R"(<node>
  <interface name="org.freedesktop.login1.Manager">
    <method name="GetSession">
      <arg type="s" name="result" direction="out"/>
    </method>
    <method name="CanSuspend">
      <arg type="s" name="result" direction="out"/>
    </method>
    <method name="CanHibernate">
      <arg type="s" name="result" direction="out"/>
    </method>
    <method name="PowerOff">
      <arg type="b" name="interactive" direction="in"/>
    </method>
    <method name="Reboot">
      <arg type="b" name="interactive" direction="in"/>
    </method>
    <method name="Suspend">
      <arg type="b" name="interactive" direction="in"/>
    </method>
    <method name="Hibernate">
      <arg type="b" name="interactive" direction="in"/>
    </method>
    <method name="TerminateSession">
      <arg type="s" name="id" direction="in"/>
    </method>
  </interface>
</node>)";

const std::string LOGIND_SESSION =
R"(<node>
  <interface name="org.freedesktop.login1.Session">
    <method name="SetLockedHint">
      <arg type="b" name="locked" direction="in"/>
    </method>
    <property name="LockedHint" type="b" access="read"/>
    <signal name="Lock" />
    <signal name="Unlock" />
  </interface>
</node>)";

const std::string CONSOLE_KIT =
R"(<node>
  <interface name="org.freedesktop.ConsoleKit.Manager">
    <method name="Stop"/>
    <method name="Restart"/>
    <method name="CloseSession">
      <arg type="s" name="cookie" direction="in"/>
    </method>
  </interface>
</node>)";

const std::string SESSION_MANAGER =
R"(<node>
  <interface name="org.gnome.SessionManager">
    <method name="Logout">
      <arg type="u" name="type" direction="in"/>
    </method>
    <method name="Reboot"/>
    <method name="Shutdown"/>
    <method name="CanShutdown">
      <arg type="b" name="can_shutdown" direction="out"/>
    </method>
  </interface>
</node>
)";

const std::string SESSION_MANAGER_PRESENCE =
R"(<node>
  <interface name="org.gnome.SessionManager.Presence">
    <property name="status" type="u" access="read"/>
    <signal name="StatusChanged">
      <arg name="new_status" type="u" />
    </signal>
  </interface>
</node>
)";

const std::string DISPLAY_MANAGER_SEAT =
R"(<node>
  <interface name="org.freedesktop.DisplayManager.Seat">
    <method name="SwitchToGreeter"/>
  </interface>
</node>
)";
}

struct MockGnomeSessionManager : session::GnomeManager {
  MockGnomeSessionManager()
    : GnomeManager(GnomeManager::TestMode())
  {}
};

struct TestGnomeSessionManager : testing::Test
{
  static void SetUpTestCase()
  {
    can_shutdown_ = (g_random_int() % 2) ? true : false;
    can_suspend_ = (g_random_int() % 2) ? true : false;
    can_hibernate_ = (g_random_int() % 2) ? true : false;

    bool shutdown_called = false;
    bool hibernate_called = false;
    bool suspend_called = false;

    upower_ = std::make_shared<DBusServer>();
    upower_->AddObjects(introspection::UPOWER, UPOWER_PATH);
    upower_->GetObjects().front()->SetMethodsCallsHandler([&] (std::string const& method, GVariant*) -> GVariant* {
      if (method == "SuspendAllowed")
      {
        suspend_called = true;
        return g_variant_new("(b)", can_suspend_ ? TRUE : FALSE);
      }
      else if (method == "HibernateAllowed")
      {
        hibernate_called = true;
        return g_variant_new("(b)", can_hibernate_ ? TRUE : FALSE);
      }

      return nullptr;
    });

    logind_ = std::make_shared<DBusServer>();
    logind_->AddObjects(introspection::LOGIND_MANAGER, LOGIND_MANAGER_PATH);
    logind_->AddObjects(introspection::LOGIND_SESSION, LOGIND_SESSION_PATH);
    logind_->GetObject("org.freedesktop.login1.Session")->SetPropertyGetter([] (std::string const& property) -> GVariant* {
      if (property == "LockedHint")
        return g_variant_new_boolean(locked_hint_ ? TRUE : FALSE);

      return nullptr;
    });
    logind_->GetObjects().front()->SetMethodsCallsHandler([&] (std::string const& method, GVariant*) -> GVariant* {
      if (method == "GetSession")
      {
        return g_variant_new("(o)", "id0");
      }
      else if (method == "CanSuspend")
      {
        suspend_called = true;
        return g_variant_new("(s)", can_suspend_ ? "yes" : "no");
      }
      else if (method == "CanHibernate")
      {
        hibernate_called = true;
        return g_variant_new("(s)", can_hibernate_ ? "yes" : "no");
      }

      return nullptr;
    });

    console_kit_ = std::make_shared<DBusServer>();
    console_kit_->AddObjects(introspection::CONSOLE_KIT, CONSOLE_KIT_PATH);

    session_manager_ = std::make_shared<DBusServer>();
    session_manager_->AddObjects(introspection::SESSION_MANAGER, SESSION_MANAGER_PATH);
    session_manager_->AddObjects(introspection::SESSION_MANAGER_PRESENCE, SESSION_MANAGER_PRESENCE_PATH);
    session_manager_->GetObject("org.gnome.SessionManager.Presence")->SetPropertyGetter([] (std::string const& property) -> GVariant* {
      if (property == "status")
        return g_variant_new_uint32(presence_status_);

      return nullptr;
    });
    session_manager_->GetObjects().front()->SetMethodsCallsHandler([&] (std::string const& method, GVariant*) -> GVariant* {
      if (method == "CanShutdown")
      {
        shutdown_called = true;
        return g_variant_new("(b)", can_shutdown_ ? TRUE : FALSE);
      }

      return nullptr;
    });

    display_manager_seat_ = std::make_shared<DBusServer>();
    display_manager_seat_->AddObjects(introspection::DISPLAY_MANAGER_SEAT, DISPLAY_MANAGER_SEAT_PATH);

    manager = std::make_shared<MockGnomeSessionManager>();
    shell_proxy_ = std::make_shared<DBusProxy>(TEST_SERVER_NAME, SHELL_OBJECT_PATH, SHELL_INTERFACE);

    // We need to wait until the session manager has setup its internal values.
    Utils::WaitUntilMSec(hibernate_called);
    Utils::WaitUntilMSec(suspend_called);
    Utils::WaitUntilMSec(shutdown_called);
    EXPECT_TRUE(hibernate_called);
    EXPECT_TRUE(suspend_called);
    EXPECT_TRUE(shutdown_called);
    Utils::WaitForTimeoutMSec(100);
  }

  void SetUp()
  {
    ASSERT_NE(manager, nullptr);
    Utils::WaitUntilMSec([] { return upower_->IsConnected(); });
    Utils::WaitUntilMSec([] { return logind_->IsConnected(); });
    Utils::WaitUntilMSec([] { return console_kit_->IsConnected(); });
    Utils::WaitUntilMSec([] { return session_manager_->IsConnected(); });
    Utils::WaitUntilMSec([] { return display_manager_seat_->IsConnected(); });
    Utils::WaitUntilMSec([] { return shell_proxy_->IsConnected();});
    ASSERT_TRUE(shell_proxy_->IsConnected());
    EnableInteractiveShutdown(true);

    // reset default logind methods, to avoid tests clobbering each other
    logind_->GetObjects().front()->SetMethodsCallsHandler([&] (std::string const& method, GVariant*) -> GVariant* {
      if (method == "CanSuspend")
        return g_variant_new("(s)", can_suspend_ ? "yes" : "no");
      else if (method == "CanHibernate")
        return g_variant_new("(s)", can_hibernate_ ? "yes" : "no");
      return nullptr;
    });
  }

  void TearDown()
  {
    logind_->GetObject("org.freedesktop.login1.Session")->SetMethodsCallsHandler(nullptr);
    manager->writes_locked_hint = false;
    manager->is_locked = false;
    manager->have_other_open_sessions.changed.clear();
    manager->is_session_active.changed.clear();
    manager->lock_requested.clear();
    manager->unlock_requested.clear();
    manager->prompt_lock_requested.clear();
    manager->logind_lock_requested.clear();
    manager->locked.clear();
    manager->unlocked.clear();
    manager->logout_requested.clear();
    manager->reboot_requested.clear();
    manager->shutdown_requested.clear();
    manager->presence_status_changed.clear();
    manager->screensaver_requested.clear();
    manager->cancel_requested.clear();
    shell_proxy_->DisconnectSignal();

    // By calling this we reset the internal pending action status
    bool cancelled = false;
    shell_proxy_->Connect("Canceled", [&cancelled] (GVariant*) { cancelled = true; });
    manager->CancelAction();
    Utils::WaitUntilMSec(cancelled);
    shell_proxy_->DisconnectSignal("Canceled");
  }

  static void TearDownTestCase()
  {
    bool cancelled = false;
    bool closed = false;
    shell_proxy_->Connect("Canceled", [&cancelled] (GVariant*) { cancelled = true; });
    shell_proxy_->Connect("Closed", [&closed] (GVariant*) { closed = true; });

    manager.reset();

    Utils::WaitUntilMSec(cancelled);
    Utils::WaitUntilMSec(closed);
    EXPECT_TRUE(cancelled);
    EXPECT_TRUE(closed);

    shell_proxy_.reset();
    upower_.reset();
    logind_.reset();
    console_kit_.reset();
    session_manager_.reset();
    display_manager_seat_.reset();
  }

  bool SettingsAvailable()
  {
    bool available = false;
    gchar** schemas = nullptr;

    g_settings_schema_source_list_schemas(g_settings_schema_source_get_default(), TRUE, &schemas, nullptr);

    for (unsigned i = 0; schemas[i]; ++i)
    {
      if (g_strcmp0(schemas[i], SESSION_OPTIONS.c_str()) == 0)
      {
        available = true;
        break;
      }
    }

    g_strfreev(schemas);

    return available;
  }

  void EnableInteractiveShutdown(bool enable)
  {
    ASSERT_TRUE(SettingsAvailable());
    glib::Object<GSettings> setting(g_settings_new(SESSION_OPTIONS.c_str()));
    g_settings_set_boolean(setting, SUPPRESS_DIALOGS_KEY.c_str(), enable ? FALSE : TRUE);
  }

  void DisableScreenLocking(bool disable)
  {
    glib::Object<GSettings> setting(g_settings_new(GNOME_LOCKDOWN_OPTIONS.c_str()));
    g_settings_set_boolean(setting, DISABLE_LOCKSCREEN_KEY.c_str(), disable ? TRUE : FALSE);
  }

  enum class Action : unsigned
  {
    LOGOUT = 0,
    SHUTDOWN,
    REBOOT
  };

  void ShellOpenAction(Action action)
  {
    shell_proxy_->Call("Open", g_variant_new("(uuuao)", action, 0, 0, nullptr));
  }

  void ShellOpenActionWithInhibitor(Action action)
  {
    GVariantBuilder builder;
    g_variant_builder_init(&builder, G_VARIANT_TYPE ("ao"));
    g_variant_builder_add(&builder, "o", "/any/inhibitor/object");
    shell_proxy_->Call("Open", g_variant_new("(uuuao)", action, 0, 0, &builder));
  }

  static bool can_shutdown_;
  static unsigned presence_status_;
  static bool can_suspend_;
  static bool can_hibernate_;
  static bool locked_hint_;

  static session::Manager::Ptr manager;
  static DBusServer::Ptr upower_;
  static DBusServer::Ptr console_kit_;
  static DBusServer::Ptr logind_;
  static DBusServer::Ptr session_manager_;
  static DBusServer::Ptr display_manager_seat_;
  static DBusProxy::Ptr shell_proxy_;
};

session::Manager::Ptr TestGnomeSessionManager::manager;
DBusServer::Ptr TestGnomeSessionManager::upower_;
DBusServer::Ptr TestGnomeSessionManager::console_kit_;
DBusServer::Ptr TestGnomeSessionManager::logind_;
DBusServer::Ptr TestGnomeSessionManager::session_manager_;
DBusServer::Ptr TestGnomeSessionManager::display_manager_seat_;
DBusProxy::Ptr TestGnomeSessionManager::shell_proxy_;
bool TestGnomeSessionManager::can_shutdown_;
unsigned TestGnomeSessionManager::presence_status_ = 0;
bool TestGnomeSessionManager::can_suspend_;
bool TestGnomeSessionManager::can_hibernate_;
bool TestGnomeSessionManager::locked_hint_ = false;

TEST_F(TestGnomeSessionManager, CanShutdown)
{
  EXPECT_EQ(manager->CanShutdown(), can_shutdown_);
}

TEST_F(TestGnomeSessionManager, CanHibernate)
{
  EXPECT_EQ(manager->CanHibernate(), can_hibernate_);
}

TEST_F(TestGnomeSessionManager, CanSuspend)
{
  EXPECT_EQ(manager->CanSuspend(), can_suspend_);
}

TEST_F(TestGnomeSessionManager, RealName)
{
  const char* name = g_get_real_name();

  if (!name || g_strcmp0(name, "Unknown") == 0)
    EXPECT_TRUE(manager->RealName().empty());
  else
    EXPECT_EQ(manager->RealName(), name);
}

TEST_F(TestGnomeSessionManager, UserName)
{
  EXPECT_EQ(manager->UserName(), g_get_user_name());
}

TEST_F(TestGnomeSessionManager, HostName)
{
  EXPECT_EQ(manager->HostName(), g_get_host_name());
}

TEST_F(TestGnomeSessionManager, SwitchToGreeter)
{
  bool switch_called = false;

  display_manager_seat_->GetObjects().front()->SetMethodsCallsHandler([&] (std::string const& method, GVariant*) {
    if (method == "SwitchToGreeter")
      switch_called = true;

    return static_cast<GVariant*>(nullptr);
  });

  manager->SwitchToGreeter();

  Utils::WaitUntilMSec(switch_called);
  EXPECT_TRUE(switch_called);
}

TEST_F(TestGnomeSessionManager, ScreenSaverActivate)
{
  bool signal_emitted = false;
  bool signal_value = false;

  manager->screensaver_requested.connect([&signal_emitted, &signal_value] (bool value) {
    signal_emitted = true;
    signal_value = value;
  });

  manager->ScreenSaverActivate();

  Utils::WaitUntilMSec(signal_emitted);
  ASSERT_TRUE(signal_emitted);
  ASSERT_TRUE(signal_value);
}


TEST_F(TestGnomeSessionManager, ScreenSaverDeactivate)
{
  bool signal_emitted = false;
  bool signal_value = true;

  manager->screensaver_requested.connect([&signal_emitted, &signal_value] (bool value) {
    signal_emitted = true;
    signal_value = value;
  });

  manager->ScreenSaverDeactivate();

  Utils::WaitUntilMSec(signal_emitted);
  ASSERT_FALSE(signal_value);
}

TEST_F(TestGnomeSessionManager, LockScreen)
{
  bool lock_emitted = false;

  manager->lock_requested.connect([&lock_emitted]()
  {
    lock_emitted = true;
  });

  manager->LockScreen();

  Utils::WaitUntilMSec(lock_emitted);
  EXPECT_TRUE(lock_emitted);
}

TEST_F(TestGnomeSessionManager, PromptLockScreen)
{
  bool signal_emitted = false;

  manager->prompt_lock_requested.connect([&signal_emitted]() {
    signal_emitted = true;
  });

  manager->PromptLockScreen();

  Utils::WaitUntilMSec(signal_emitted);
  EXPECT_TRUE(signal_emitted);
}

TEST_F(TestGnomeSessionManager, Logout)
{
  bool logout_called = false;

  session_manager_->GetObjects().front()->SetMethodsCallsHandler([&] (std::string const& method, GVariant* par) -> GVariant* {
    if (method == "Logout")
    {
      logout_called = true;
      EXPECT_EQ(Variant(par).GetUInt32(), 1u);
    }

    return nullptr;
  });

  manager->Logout();

  Utils::WaitUntilMSec(logout_called);
  EXPECT_TRUE(logout_called);
}

TEST_F(TestGnomeSessionManager, LogoutFallbackLogind)
{
  // This makes the standard call to return an error.
  session_manager_->GetObjects().front()->SetMethodsCallsHandler(nullptr);
  g_setenv("XDG_SESSION_ID", "logind-id0", TRUE);
  g_unsetenv("XDG_SESSION_COOKIE");

  bool logout_called = false;

  logind_->GetObjects().front()->SetMethodsCallsHandler([&] (std::string const& method, GVariant* par) -> GVariant* {
    if (method == "TerminateSession")
    {
      logout_called = true;
      EXPECT_EQ(Variant(par).GetString(), "logind-id0");
    }

    return nullptr;
  });

  manager->Logout();

  Utils::WaitUntilMSec(logout_called);
  EXPECT_TRUE(logout_called);
}

TEST_F(TestGnomeSessionManager, LogoutFallbackConsolekit)
{
  // This makes the standard call to return an error.
  session_manager_->GetObjects().front()->SetMethodsCallsHandler(nullptr);
  // disable logind
  logind_->GetObjects().front()->SetMethodsCallsHandler(nullptr);

  g_setenv("XDG_SESSION_COOKIE", "ck-session-cookie", TRUE);
  g_setenv("XDG_SESSION_ID", "logind-id0", TRUE);

  bool logout_called = false;

  console_kit_->GetObjects().front()->SetMethodsCallsHandler([&] (std::string const& method, GVariant* par) -> GVariant* {
    if (method == "CloseSession")
    {
      logout_called = true;
      EXPECT_EQ(Variant(par).GetString(), "ck-session-cookie");
    }

    return nullptr;
  });

  manager->Logout();

  Utils::WaitUntilMSec(logout_called);
  EXPECT_TRUE(logout_called);
}

TEST_F(TestGnomeSessionManager, LogoutFallbackConsolekitOnNoID)
{
  // This makes the standard call to return an error.
  session_manager_->GetObjects().front()->SetMethodsCallsHandler(nullptr);
  g_setenv("XDG_SESSION_COOKIE", "ck-session-cookie", TRUE);
  g_unsetenv("XDG_SESSION_ID");

  bool logout_called = false;

  console_kit_->GetObjects().front()->SetMethodsCallsHandler([&] (std::string const& method, GVariant* par) -> GVariant* {
    if (method == "CloseSession")
    {
      logout_called = true;
      EXPECT_EQ(Variant(par).GetString(), "ck-session-cookie");
    }

    return nullptr;
  });

  manager->Logout();

  Utils::WaitUntilMSec(logout_called);
  EXPECT_TRUE(logout_called);
}

TEST_F(TestGnomeSessionManager, Reboot)
{
  bool reboot_called = false;

  session_manager_->GetObjects().front()->SetMethodsCallsHandler([&] (std::string const& method, GVariant*) -> GVariant* {
    if (method == "Reboot")
      reboot_called = true;

    return nullptr;
  });

  manager->Reboot();

  Utils::WaitUntilMSec(reboot_called);
  EXPECT_TRUE(reboot_called);
}

TEST_F(TestGnomeSessionManager, RebootFallbackLogind)
{
  // This makes the standard call to return an error.
  session_manager_->GetObjects().front()->SetMethodsCallsHandler(nullptr);

  bool reboot_called = false;

  logind_->GetObjects().front()->SetMethodsCallsHandler([&] (std::string const& method, GVariant*) -> GVariant* {
    if (method == "Reboot")
      reboot_called = true;

    return nullptr;
  });

  manager->Reboot();

  Utils::WaitUntilMSec(reboot_called);
  EXPECT_TRUE(reboot_called);
}

TEST_F(TestGnomeSessionManager, RebootFallbackConsoleKit)
{
  // This makes the standard call to return an error.
  session_manager_->GetObjects().front()->SetMethodsCallsHandler(nullptr);
  // disable logind
  logind_->GetObjects().front()->SetMethodsCallsHandler(nullptr);

  bool reboot_called = false;

  console_kit_->GetObjects().front()->SetMethodsCallsHandler([&] (std::string const& method, GVariant*) -> GVariant* {
    if (method == "Restart")
      reboot_called = true;

    return nullptr;
  });

  manager->Reboot();

  Utils::WaitUntilMSec(reboot_called);
  EXPECT_TRUE(reboot_called);
}

TEST_F(TestGnomeSessionManager, Shutdown)
{
  bool shutdown_called = false;

  session_manager_->GetObjects().front()->SetMethodsCallsHandler([&] (std::string const& method, GVariant*) -> GVariant* {
    if (method == "Shutdown")
      shutdown_called = true;

    return nullptr;
  });

  manager->Shutdown();

  Utils::WaitUntilMSec(shutdown_called);
  EXPECT_TRUE(shutdown_called);
}

TEST_F(TestGnomeSessionManager, ShutdownFallbackLogind)
{
  // This makes the standard call to return an error.
  session_manager_->GetObjects().front()->SetMethodsCallsHandler(nullptr);

  bool shutdown_called = false;

  logind_->GetObjects().front()->SetMethodsCallsHandler([&] (std::string const& method, GVariant*) -> GVariant* {
    if (method == "PowerOff")
      shutdown_called = true;

    return nullptr;
  });

  manager->Shutdown();

  Utils::WaitUntilMSec(shutdown_called);
  EXPECT_TRUE(shutdown_called);
}

TEST_F(TestGnomeSessionManager, ShutdownFallbackConsoleKit)
{
  // This makes the standard call to return an error.
  session_manager_->GetObjects().front()->SetMethodsCallsHandler(nullptr);
  // disable logind
  logind_->GetObjects().front()->SetMethodsCallsHandler(nullptr);

  bool shutdown_called = false;

  console_kit_->GetObjects().front()->SetMethodsCallsHandler([&] (std::string const& method, GVariant*) -> GVariant* {
    if (method == "Stop")
      shutdown_called = true;

    return nullptr;
  });

  manager->Shutdown();

  Utils::WaitUntilMSec(shutdown_called);
  EXPECT_TRUE(shutdown_called);
}

TEST_F(TestGnomeSessionManager, SuspendUPower)
{
  bool suspend_called = false;

  // disable logind
  logind_->GetObjects().front()->SetMethodsCallsHandler(nullptr);

  upower_->GetObjects().front()->SetMethodsCallsHandler([&] (std::string const& method, GVariant*) -> GVariant* {
    if (method == "Suspend")
      suspend_called = true;

    return nullptr;
  });

  manager->Suspend();

  Utils::WaitUntilMSec(suspend_called);
  EXPECT_TRUE(suspend_called);
}

TEST_F(TestGnomeSessionManager, SuspendLogind)
{
  bool suspend_called = false;

  logind_->GetObjects().front()->SetMethodsCallsHandler([&] (std::string const& method, GVariant*) -> GVariant* {
    if (method == "Suspend")
      suspend_called = true;

    return nullptr;
  });

  manager->Suspend();

  Utils::WaitUntilMSec(suspend_called);
  EXPECT_TRUE(suspend_called);
}

TEST_F(TestGnomeSessionManager, HibernateUPower)
{
  bool hibernate_called = false;

  // disable logind
  logind_->GetObjects().front()->SetMethodsCallsHandler(nullptr);

  upower_->GetObjects().front()->SetMethodsCallsHandler([&] (std::string const& method, GVariant*) -> GVariant* {
    if (method == "Hibernate")
      hibernate_called = true;

    return nullptr;
  });

  manager->Hibernate();

  Utils::WaitUntilMSec(hibernate_called);
  EXPECT_TRUE(hibernate_called);
}

TEST_F(TestGnomeSessionManager, HibernateLogind)
{
  bool hibernate_called = false;

  logind_->GetObjects().front()->SetMethodsCallsHandler([&] (std::string const& method, GVariant*) -> GVariant* {
    if (method == "Hibernate")
      hibernate_called = true;

    return nullptr;
  });

  manager->Hibernate();

  Utils::WaitUntilMSec(hibernate_called);
  EXPECT_TRUE(hibernate_called);
}

TEST_F(TestGnomeSessionManager, CancelAction)
{
  bool cancelled = false;

  shell_proxy_->Connect("Canceled", [&cancelled] (GVariant*) { cancelled = true; });
  manager->CancelAction();

  Utils::WaitUntilMSec(cancelled);
  EXPECT_TRUE(cancelled);
}

TEST_F(TestGnomeSessionManager, LogoutRequested)
{
  bool logout_requested = false;
  bool cancelled = false;

  manager->logout_requested.connect([&logout_requested] (bool inhibitors) {
    logout_requested = true;
    EXPECT_FALSE(inhibitors);
  });

  shell_proxy_->Connect("Canceled", [&cancelled] (GVariant*) { cancelled = true; });

  ShellOpenAction(Action::LOGOUT);

  Utils::WaitUntilMSec(logout_requested);
  EXPECT_TRUE(logout_requested);

  Utils::WaitUntilMSec(cancelled);
  EXPECT_TRUE(cancelled);
}

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"

struct InteractiveMode : TestGnomeSessionManager, testing::WithParamInterface<bool> {};
INSTANTIATE_TEST_CASE_P(TestGnomeSessionManager, InteractiveMode, testing::Bool());

TEST_P(/*TestGnomeSessionManager*/InteractiveMode, LogoutRequestedInhibitors)
{
  EnableInteractiveShutdown(GetParam());

  bool logout_requested = false;
  bool cancelled = false;

  manager->logout_requested.connect([&logout_requested] (bool inhibitors) {
    logout_requested = true;
    EXPECT_TRUE(inhibitors);
  });

  shell_proxy_->Connect("Canceled", [&cancelled] (GVariant*) { cancelled = true; });

  ShellOpenActionWithInhibitor(Action::LOGOUT);

  Utils::WaitUntilMSec(logout_requested);
  EXPECT_TRUE(logout_requested);

  Utils::WaitForTimeoutMSec(10);
  EXPECT_FALSE(cancelled);
}

TEST_F(TestGnomeSessionManager, ImmediateLogout)
{
  EnableInteractiveShutdown(false);
  bool logout_requested = false;
  bool confirmed = false;
  bool closed = false;

  manager->logout_requested.connect([&logout_requested] (bool inhibitors) {
    logout_requested = true;
    EXPECT_FALSE(inhibitors);
  });

  shell_proxy_->Connect("ConfirmedLogout", [&confirmed] (GVariant*) { confirmed = true; });
  shell_proxy_->Connect("Closed", [&closed] (GVariant*) { closed = true; });

  ShellOpenAction(Action::LOGOUT);

  Utils::WaitForTimeoutMSec(100);
  EXPECT_FALSE(logout_requested);

  Utils::WaitUntilMSec(confirmed);
  EXPECT_TRUE(confirmed);

  Utils::WaitUntilMSec(closed);
  EXPECT_TRUE(closed);
}

TEST_F(TestGnomeSessionManager, SimulateRealLogout)
{
  bool confirmed = false;
  bool closed = false;

  session_manager_->GetObjects().front()->SetMethodsCallsHandler([this] (std::string const& method, GVariant*) -> GVariant* {
    if (method == "Logout")
      ShellOpenAction(Action::LOGOUT);

    return nullptr;
  });

  manager->Logout();

  shell_proxy_->Connect("ConfirmedLogout", [&confirmed] (GVariant*) { confirmed = true; });
  shell_proxy_->Connect("Closed", [&closed] (GVariant*) { closed = true; });

  Utils::WaitUntilMSec(confirmed);
  EXPECT_TRUE(confirmed);

  Utils::WaitUntilMSec(closed);
  EXPECT_TRUE(closed);
}

TEST_F(TestGnomeSessionManager, ShutdownRequested)
{
  bool shutdown_requested = false;
  bool cancelled = false;

  manager->shutdown_requested.connect([&shutdown_requested] (bool inhibitors) {
    shutdown_requested = true;
    EXPECT_FALSE(inhibitors);
  });

  shell_proxy_->Connect("Canceled", [&cancelled] (GVariant*) { cancelled = true; });

  ShellOpenAction(Action::SHUTDOWN);

  Utils::WaitUntilMSec(shutdown_requested);
  EXPECT_TRUE(shutdown_requested);

  Utils::WaitUntilMSec(cancelled);
  EXPECT_TRUE(cancelled);
}

TEST_P(/*TestGnomeSessionManager*/InteractiveMode, ShutdownRequestedInhibitors)
{
  bool shutdown_requested = false;
  bool cancelled = false;

  manager->shutdown_requested.connect([&shutdown_requested] (bool inhibitors) {
    shutdown_requested = true;
    EXPECT_TRUE(inhibitors);
  });

  shell_proxy_->Connect("Canceled", [&cancelled] (GVariant*) { cancelled = true; });

  ShellOpenActionWithInhibitor(Action::SHUTDOWN);

  Utils::WaitUntilMSec(shutdown_requested);
  EXPECT_TRUE(shutdown_requested);

  Utils::WaitForTimeoutMSec(10);
  EXPECT_FALSE(cancelled);
}

TEST_F(TestGnomeSessionManager, ImmediateShutdown)
{
  EnableInteractiveShutdown(false);
  bool shutdown_requested = false;
  bool confirmed = false;
  bool closed = false;

  manager->shutdown_requested.connect([&shutdown_requested] (bool inhibitors) {
    shutdown_requested = true;
    EXPECT_FALSE(inhibitors);
  });

  shell_proxy_->Connect("ConfirmedShutdown", [&confirmed] (GVariant*) { confirmed = true; });
  shell_proxy_->Connect("Closed", [&closed] (GVariant*) { closed = true; });

  ShellOpenAction(Action::SHUTDOWN);

  Utils::WaitForTimeoutMSec(100);
  EXPECT_FALSE(shutdown_requested);

  Utils::WaitUntilMSec(confirmed);
  EXPECT_TRUE(confirmed);

  Utils::WaitUntilMSec(closed);
  EXPECT_TRUE(closed);
}

TEST_F(TestGnomeSessionManager, SimulateRealShutdown)
{
  bool confirmed = false;
  bool closed = false;

  session_manager_->GetObjects().front()->SetMethodsCallsHandler([this] (std::string const& method, GVariant*) -> GVariant* {
    if (method == "Shutdown")
      ShellOpenAction(Action::SHUTDOWN);

    return nullptr;
  });

  manager->Shutdown();

  shell_proxy_->Connect("ConfirmedShutdown", [&confirmed] (GVariant*) { confirmed = true; });
  shell_proxy_->Connect("Closed", [&closed] (GVariant*) { closed = true; });

  Utils::WaitUntilMSec(confirmed);
  EXPECT_TRUE(confirmed);

  Utils::WaitUntilMSec(closed);
  EXPECT_TRUE(closed);
}

TEST_F(TestGnomeSessionManager, StalePendingActionDoesNotBlockRequests)
{
  bool shutdown_called = false;
  bool reboot_requested = false;
  bool cancelled = false;

  // A session manager that shows its own dialog and never calls Open back,
  // so the shutdown we ask for stays pending if that dialog is cancelled.
  session_manager_->GetObjects().front()->SetMethodsCallsHandler([&] (std::string const& method, GVariant*) -> GVariant* {
    if (method == "Shutdown")
      shutdown_called = true;

    return nullptr;
  });

  manager->Shutdown();
  Utils::WaitUntilMSec(shutdown_called);
  ASSERT_TRUE(shutdown_called);

  manager->reboot_requested.connect([&reboot_requested] (bool inhibitors) {
    reboot_requested = true;
    EXPECT_FALSE(inhibitors);
  });

  shell_proxy_->Connect("Canceled", [&cancelled] (GVariant*) { cancelled = true; });

  ShellOpenAction(Action::REBOOT);

  Utils::WaitUntilMSec(reboot_requested);
  EXPECT_TRUE(reboot_requested);

  Utils::WaitUntilMSec(cancelled);
  EXPECT_TRUE(cancelled);
}

TEST_F(TestGnomeSessionManager, PendingActionIsNotConfirmedByOtherCallers)
{
  bool reboot_called = false;
  bool reboot_requested = false;
  bool confirmed = false;

  // A session manager that shows its own dialog and never calls Open back.
  session_manager_->GetObjects().front()->SetMethodsCallsHandler([&] (std::string const& method, GVariant*) -> GVariant* {
    if (method == "Reboot")
      reboot_called = true;

    return nullptr;
  });

  manager->Reboot();
  Utils::WaitUntilMSec(reboot_called);
  ASSERT_TRUE(reboot_called);

  manager->reboot_requested.connect([&reboot_requested] (bool) { reboot_requested = true; });
  shell_proxy_->Connect("ConfirmedReboot", [&confirmed] (GVariant*) { confirmed = true; });

  // The same action, requested from a connection other than the session
  // manager's, like the session indicator does: a new request, not the
  // confirmation of the pending one.
  glib::Error error;
  glib::String address(g_dbus_address_get_for_bus_sync(G_BUS_TYPE_SESSION, nullptr, &error));
  ASSERT_FALSE(error);
  glib::Object<GDBusConnection> other(g_dbus_connection_new_for_address_sync(address,
    static_cast<GDBusConnectionFlags>(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION),
    nullptr, nullptr, &error));
  ASSERT_FALSE(error);

  g_dbus_connection_call(other, TEST_SERVER_NAME.c_str(), SHELL_OBJECT_PATH.c_str(), SHELL_INTERFACE.c_str(), "Open",
                         g_variant_new("(uuuao)", Action::REBOOT, 0, 0, nullptr), nullptr,
                         G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr, nullptr);

  Utils::WaitUntilMSec(reboot_requested);
  EXPECT_TRUE(reboot_requested);

  Utils::WaitForTimeoutMSec(100);
  EXPECT_FALSE(confirmed);
}

TEST_F(TestGnomeSessionManager, UnseenInhibitorsAreShownBeforeConfirming)
{
  bool reboot_requested = false;
  bool confirmed = false;

  // The session manager carries out the reboot we asked for, finds an
  // inhibitor and asks us again, listing it.
  session_manager_->GetObjects().front()->SetMethodsCallsHandler([this] (std::string const& method, GVariant*) -> GVariant* {
    if (method == "Reboot")
      ShellOpenActionWithInhibitor(Action::REBOOT);

    return nullptr;
  });

  manager->reboot_requested.connect([&reboot_requested] (bool inhibitors) {
    reboot_requested = true;
    EXPECT_TRUE(inhibitors);
  });
  shell_proxy_->Connect("ConfirmedReboot", [&confirmed] (GVariant*) { confirmed = true; });

  // Confirmed in a dialog that showed no inhibitors.
  manager->Reboot();

  Utils::WaitUntilMSec(reboot_requested);
  EXPECT_TRUE(reboot_requested);

  Utils::WaitForTimeoutMSec(100);
  EXPECT_FALSE(confirmed);
}

TEST_F(TestGnomeSessionManager, SeenInhibitorsAreConfirmed)
{
  bool reboot_requested = false;
  bool confirmed = false;

  session_manager_->GetObjects().front()->SetMethodsCallsHandler([this] (std::string const& method, GVariant*) -> GVariant* {
    if (method == "Reboot")
      ShellOpenActionWithInhibitor(Action::REBOOT);

    return nullptr;
  });

  manager->reboot_requested.connect([&reboot_requested] (bool) { reboot_requested = true; });
  shell_proxy_->Connect("ConfirmedReboot", [&confirmed] (GVariant*) { confirmed = true; });

  // A dialog listing the inhibitors is shown...
  ShellOpenActionWithInhibitor(Action::REBOOT);
  Utils::WaitUntilMSec(reboot_requested);
  ASSERT_TRUE(reboot_requested);

  // ...and the user confirms it anyway.
  manager->Reboot();

  Utils::WaitUntilMSec(confirmed);
  EXPECT_TRUE(confirmed);
}

TEST_F(TestGnomeSessionManager, InhibitorsSeenThenCancelledAreShownAgain)
{
  int reboot_requested = 0;
  bool confirmed = false;

  session_manager_->GetObjects().front()->SetMethodsCallsHandler([this] (std::string const& method, GVariant*) -> GVariant* {
    if (method == "Reboot")
      ShellOpenActionWithInhibitor(Action::REBOOT);

    return nullptr;
  });

  manager->reboot_requested.connect([&reboot_requested] (bool) { ++reboot_requested; });
  shell_proxy_->Connect("ConfirmedReboot", [&confirmed] (GVariant*) { confirmed = true; });

  ShellOpenActionWithInhibitor(Action::REBOOT);
  Utils::WaitUntilMSec([&reboot_requested] { return reboot_requested == 1; });
  ASSERT_EQ(reboot_requested, 1);

  // Dismissed; later a reboot is confirmed in a dialog without inhibitors.
  manager->CancelAction();
  manager->Reboot();

  Utils::WaitUntilMSec([&reboot_requested] { return reboot_requested == 2; });
  EXPECT_EQ(reboot_requested, 2);

  Utils::WaitForTimeoutMSec(100);
  EXPECT_FALSE(confirmed);
}

TEST_F(TestGnomeSessionManager, RebootRequested)
{
  bool reboot_requested = false;
  bool cancelled = false;

  manager->reboot_requested.connect([&reboot_requested] (bool inhibitors) {
    reboot_requested = true;
    EXPECT_FALSE(inhibitors);
  });

  shell_proxy_->Connect("Canceled", [&cancelled] (GVariant*) { cancelled = true; });

  ShellOpenAction(Action::REBOOT);

  Utils::WaitUntilMSec(reboot_requested);
  EXPECT_TRUE(reboot_requested);

  Utils::WaitUntilMSec(cancelled);
  EXPECT_TRUE(cancelled);
}

TEST_P(/*TestGnomeSessionManager*/InteractiveMode, RebootRequestedInhibitors)
{
  bool reboot_requested = false;
  bool cancelled = false;

  manager->reboot_requested.connect([&reboot_requested] (bool inhibitors) {
    reboot_requested = true;
    EXPECT_TRUE(inhibitors);
  });

  shell_proxy_->Connect("Canceled", [&cancelled] (GVariant*) { cancelled = true; });

  ShellOpenActionWithInhibitor(Action::REBOOT);

  Utils::WaitUntilMSec(reboot_requested);
  EXPECT_TRUE(reboot_requested);

  Utils::WaitForTimeoutMSec(10);
  EXPECT_FALSE(cancelled);
}

#pragma GCC diagnostic pop

TEST_F(TestGnomeSessionManager, ImmediateReboot)
{
  EnableInteractiveShutdown(false);
  bool reboot_requested = false;
  bool confirmed = false;
  bool closed = false;

  manager->reboot_requested.connect([&reboot_requested] (bool inhibitors) {
    reboot_requested = true;
    EXPECT_FALSE(inhibitors);
  });

  shell_proxy_->Connect("ConfirmedReboot", [&confirmed] (GVariant*) { confirmed = true; });
  shell_proxy_->Connect("Closed", [&closed] (GVariant*) { closed = true; });

  ShellOpenAction(Action::REBOOT);

  Utils::WaitForTimeoutMSec(100);
  EXPECT_FALSE(reboot_requested);

  Utils::WaitUntilMSec(confirmed);
  EXPECT_TRUE(confirmed);

  Utils::WaitUntilMSec(closed);
  EXPECT_TRUE(closed);
}

TEST_F(TestGnomeSessionManager, SimulateRealReboot)
{
  bool confirmed = false;
  bool closed = false;

  session_manager_->GetObjects().front()->SetMethodsCallsHandler([this] (std::string const& method, GVariant*) -> GVariant* {
    if (method == "Reboot")
      ShellOpenAction(Action::REBOOT);

    return nullptr;
  });

  manager->Reboot();

  shell_proxy_->Connect("ConfirmedReboot", [&confirmed] (GVariant*) { confirmed = true; });
  shell_proxy_->Connect("Closed", [&closed] (GVariant*) { closed = true; });

  Utils::WaitUntilMSec(confirmed);
  EXPECT_TRUE(confirmed);

  Utils::WaitUntilMSec(closed);
  EXPECT_TRUE(closed);
}

TEST_F(TestGnomeSessionManager, CancelRequested)
{
  bool logout_requested = false;
  bool cancel_requested = false;
  bool closed = false;
  bool canceled = false;

  manager->logout_requested.connect([&logout_requested] (bool) { logout_requested = true; });
  manager->cancel_requested.connect([&cancel_requested] { cancel_requested = true; });
  shell_proxy_->Connect("Closed", [&closed] (GVariant*) { closed = true; });

  // The session manager's dialog for an external request is up...
  ShellOpenActionWithInhibitor(Action::LOGOUT);
  Utils::WaitUntilMSec(logout_requested);
  ASSERT_TRUE(logout_requested);

  shell_proxy_->Connect("Canceled", [&canceled] (GVariant*) { canceled = true; });

  // ...and the session manager closes it.
  shell_proxy_->Call("Close");

  Utils::WaitUntilMSec(cancel_requested);
  EXPECT_TRUE(cancel_requested);

  Utils::WaitUntilMSec(closed);
  EXPECT_TRUE(closed);

  Utils::WaitForTimeoutMSec(100);
  EXPECT_FALSE(canceled);
}

TEST_F(TestGnomeSessionManager, CloseWithoutSessionManagerDialogKeepsOurs)
{
  bool reboot_called = false;
  bool cancel_requested = false;
  bool closed = false;
  bool canceled = false;

  // Our own request, whose Open has not come back yet.
  session_manager_->GetObjects().front()->SetMethodsCallsHandler([&] (std::string const& method, GVariant*) -> GVariant* {
    if (method == "Reboot")
      reboot_called = true;

    return nullptr;
  });

  manager->Reboot();
  Utils::WaitUntilMSec(reboot_called);
  ASSERT_TRUE(reboot_called);

  manager->cancel_requested.connect([&cancel_requested] { cancel_requested = true; });
  shell_proxy_->Connect("Closed", [&closed] (GVariant*) { closed = true; });
  shell_proxy_->Connect("Canceled", [&canceled] (GVariant*) { canceled = true; });

  shell_proxy_->Call("Close");

  Utils::WaitUntilMSec(closed);
  EXPECT_TRUE(closed);

  Utils::WaitForTimeoutMSec(100);
  EXPECT_FALSE(cancel_requested);
  EXPECT_FALSE(canceled);
}

TEST_F(TestGnomeSessionManager, CloseForgetsOwnPendingAction)
{
  bool reboot_called = false;
  int reboot_requested = 0;
  bool confirmed = false;

  session_manager_->GetObjects().front()->SetMethodsCallsHandler([&] (std::string const& method, GVariant*) -> GVariant* {
    if (method == "Reboot")
      reboot_called = true;

    return nullptr;
  });

  // Our own request, ended by the session manager without an Open...
  manager->Reboot();
  Utils::WaitUntilMSec(reboot_called);
  ASSERT_TRUE(reboot_called);

  bool closed = false;
  shell_proxy_->Connect("Closed", [&closed] (GVariant*) { closed = true; });
  shell_proxy_->Call("Close");
  Utils::WaitUntilMSec(closed);
  ASSERT_TRUE(closed);

  manager->reboot_requested.connect([&reboot_requested] (bool) { ++reboot_requested; });
  shell_proxy_->Connect("ConfirmedReboot", [&confirmed] (GVariant*) { confirmed = true; });

  // ...so a later request for the same action is shown, not confirmed.
  ShellOpenAction(Action::REBOOT);

  Utils::WaitUntilMSec([&reboot_requested] { return reboot_requested == 1; });
  EXPECT_EQ(reboot_requested, 1);

  Utils::WaitForTimeoutMSec(100);
  EXPECT_FALSE(confirmed);
}

TEST_F(TestGnomeSessionManager, RepeatedExternalOpenDoesNotConfirm)
{
  int logout_requested = 0;
  bool confirmed = false;

  manager->logout_requested.connect([&logout_requested] (bool) { ++logout_requested; });
  shell_proxy_->Connect("ConfirmedLogout", [&confirmed] (GVariant*) { confirmed = true; });

  ShellOpenActionWithInhibitor(Action::LOGOUT);
  Utils::WaitUntilMSec([&logout_requested] { return logout_requested == 1; });
  ASSERT_EQ(logout_requested, 1);

  // Asked again with the same inhibitors: nothing changes.
  ShellOpenActionWithInhibitor(Action::LOGOUT);
  Utils::WaitForTimeoutMSec(100);
  EXPECT_EQ(logout_requested, 1);
  EXPECT_FALSE(confirmed);

  // Asked again without inhibitors: the dialog is brought up to date.
  ShellOpenAction(Action::LOGOUT);
  Utils::WaitUntilMSec([&logout_requested] { return logout_requested == 2; });
  EXPECT_EQ(logout_requested, 2);

  Utils::WaitForTimeoutMSec(100);
  EXPECT_FALSE(confirmed);
}

TEST_F(TestGnomeSessionManager, OwnInhibitedRequestConfirmsOnlyWithoutInhibitors)
{
  int reboot_requested = 0;
  bool confirmed = false;

  session_manager_->GetObjects().front()->SetMethodsCallsHandler([this] (std::string const& method, GVariant*) -> GVariant* {
    if (method == "Reboot")
      ShellOpenActionWithInhibitor(Action::REBOOT);

    return nullptr;
  });

  manager->reboot_requested.connect([&reboot_requested] (bool) { ++reboot_requested; });
  shell_proxy_->Connect("ConfirmedReboot", [&confirmed] (GVariant*) { confirmed = true; });

  // Our request meets inhibitors the user has not seen: they are shown.
  manager->Reboot();
  Utils::WaitUntilMSec([&reboot_requested] { return reboot_requested == 1; });
  ASSERT_EQ(reboot_requested, 1);

  // A late answer asks again, still inhibited: not a confirmation.
  ShellOpenActionWithInhibitor(Action::REBOOT);
  Utils::WaitForTimeoutMSec(100);
  EXPECT_FALSE(confirmed);

  // Nothing inhibits it any more: the user's request goes ahead.
  ShellOpenAction(Action::REBOOT);
  Utils::WaitUntilMSec(confirmed);
  EXPECT_TRUE(confirmed);
}

TEST_F(TestGnomeSessionManager, StaleExternalPendingIsDroppedSilently)
{
  bool logout_requested = false;
  bool reboot_requested = false;
  bool canceled = false;

  manager->logout_requested.connect([&logout_requested] (bool) { logout_requested = true; });
  manager->reboot_requested.connect([&reboot_requested] (bool) { reboot_requested = true; });

  ShellOpenActionWithInhibitor(Action::LOGOUT);
  Utils::WaitUntilMSec(logout_requested);
  ASSERT_TRUE(logout_requested);

  shell_proxy_->Connect("Canceled", [&canceled] (GVariant*) { canceled = true; });

  // Another action: the external logout is stale, but the session manager
  // must not be told Canceled for the request it is opening now.
  ShellOpenActionWithInhibitor(Action::REBOOT);
  Utils::WaitUntilMSec(reboot_requested);
  EXPECT_TRUE(reboot_requested);

  Utils::WaitForTimeoutMSec(100);
  EXPECT_FALSE(canceled);
}

TEST_F(TestGnomeSessionManager, CloseHidesOwnInhibitedDialog)
{
  bool reboot_requested = false;
  bool cancel_requested = false;
  bool canceled = false;

  session_manager_->GetObjects().front()->SetMethodsCallsHandler([this] (std::string const& method, GVariant*) -> GVariant* {
    if (method == "Reboot")
      ShellOpenActionWithInhibitor(Action::REBOOT);

    return nullptr;
  });

  manager->reboot_requested.connect([&reboot_requested] (bool) { reboot_requested = true; });
  manager->cancel_requested.connect([&cancel_requested] { cancel_requested = true; });

  // Our request met inhibitors, and the session manager waits on our dialog...
  manager->Reboot();
  Utils::WaitUntilMSec(reboot_requested);
  ASSERT_TRUE(reboot_requested);

  shell_proxy_->Connect("Canceled", [&canceled] (GVariant*) { canceled = true; });

  // ...which it closes.
  shell_proxy_->Call("Close");

  Utils::WaitUntilMSec(cancel_requested);
  EXPECT_TRUE(cancel_requested);

  Utils::WaitForTimeoutMSec(100);
  EXPECT_FALSE(canceled);

  // The request is forgotten: the same action is shown again, not confirmed.
  bool confirmed = false;
  reboot_requested = false;
  shell_proxy_->Connect("ConfirmedReboot", [&confirmed] (GVariant*) { confirmed = true; });
  ShellOpenAction(Action::REBOOT);

  Utils::WaitUntilMSec(reboot_requested);
  EXPECT_TRUE(reboot_requested);

  Utils::WaitForTimeoutMSec(100);
  EXPECT_FALSE(confirmed);
}

TEST_F(TestGnomeSessionManager, StaleOwnInhibitedPendingIsDroppedSilently)
{
  bool reboot_requested = false;
  bool logout_requested = false;
  bool canceled = false;

  session_manager_->GetObjects().front()->SetMethodsCallsHandler([this] (std::string const& method, GVariant*) -> GVariant* {
    if (method == "Reboot")
      ShellOpenActionWithInhibitor(Action::REBOOT);

    return nullptr;
  });

  manager->reboot_requested.connect([&reboot_requested] (bool) { reboot_requested = true; });
  manager->logout_requested.connect([&logout_requested] (bool) { logout_requested = true; });

  manager->Reboot();
  Utils::WaitUntilMSec(reboot_requested);
  ASSERT_TRUE(reboot_requested);

  shell_proxy_->Connect("Canceled", [&canceled] (GVariant*) { canceled = true; });

  ShellOpenActionWithInhibitor(Action::LOGOUT);
  Utils::WaitUntilMSec(logout_requested);
  EXPECT_TRUE(logout_requested);

  Utils::WaitForTimeoutMSec(100);
  EXPECT_FALSE(canceled);
}

TEST_F(TestGnomeSessionManager, ExternalPendingReplacedByOtherCallerIsCanceled)
{
  bool logout_requested = false;
  bool reboot_requested = false;
  bool canceled = false;

  manager->logout_requested.connect([&logout_requested] (bool) { logout_requested = true; });
  manager->reboot_requested.connect([&reboot_requested] (bool) { reboot_requested = true; });

  ShellOpenActionWithInhibitor(Action::LOGOUT);
  Utils::WaitUntilMSec(logout_requested);
  ASSERT_TRUE(logout_requested);

  shell_proxy_->Connect("Canceled", [&canceled] (GVariant*) { canceled = true; });

  // Another connection than the session manager's asks for another action: the
  // session manager must learn that its request is over.
  glib::Error error;
  glib::String address(g_dbus_address_get_for_bus_sync(G_BUS_TYPE_SESSION, nullptr, &error));
  ASSERT_FALSE(error);
  glib::Object<GDBusConnection> other(g_dbus_connection_new_for_address_sync(address,
    static_cast<GDBusConnectionFlags>(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION),
    nullptr, nullptr, &error));
  ASSERT_FALSE(error);

  GVariantBuilder builder;
  g_variant_builder_init(&builder, G_VARIANT_TYPE("ao"));
  g_variant_builder_add(&builder, "o", "/any/inhibitor/object");
  g_dbus_connection_call(other, TEST_SERVER_NAME.c_str(), SHELL_OBJECT_PATH.c_str(), SHELL_INTERFACE.c_str(), "Open",
                         g_variant_new("(uuuao)", Action::REBOOT, 0, 0, &builder), nullptr,
                         G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr, nullptr);

  Utils::WaitUntilMSec(reboot_requested);
  EXPECT_TRUE(reboot_requested);

  Utils::WaitUntilMSec(canceled);
  EXPECT_TRUE(canceled);
}

TEST_F(TestGnomeSessionManager, ExternalPendingReplacedByOtherCallerIsCanceledFirstWhenNotInteractive)
{
  EnableInteractiveShutdown(false);
  bool reboot_requested = false;
  std::string signals;

  manager->reboot_requested.connect([&reboot_requested] (bool) { reboot_requested = true; });

  ShellOpenActionWithInhibitor(Action::REBOOT);
  Utils::WaitUntilMSec(reboot_requested);
  ASSERT_TRUE(reboot_requested);

  shell_proxy_->Connect("Canceled", [&signals] (GVariant*) { signals += "Canceled "; });
  shell_proxy_->Connect("ConfirmedReboot", [&signals] (GVariant*) { signals += "ConfirmedReboot "; });
  shell_proxy_->Connect("Closed", [&signals] (GVariant*) { signals += "Closed"; });

  glib::Error error;
  glib::String address(g_dbus_address_get_for_bus_sync(G_BUS_TYPE_SESSION, nullptr, &error));
  ASSERT_FALSE(error);
  glib::Object<GDBusConnection> other(g_dbus_connection_new_for_address_sync(address,
    static_cast<GDBusConnectionFlags>(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION),
    nullptr, nullptr, &error));
  ASSERT_FALSE(error);

  // Alone, ConfirmedReboot would be the user's answer to the session
  // manager's request, and would override its inhibitors.
  g_dbus_connection_call(other, TEST_SERVER_NAME.c_str(), SHELL_OBJECT_PATH.c_str(), SHELL_INTERFACE.c_str(), "Open",
                         g_variant_new("(uuuao)", Action::REBOOT, 0, 0, nullptr), nullptr,
                         G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr, nullptr);

  Utils::WaitUntilMSec([&signals] { return signals.find("Closed") != std::string::npos; });
  EXPECT_EQ(signals, "Canceled ConfirmedReboot Closed");
}

TEST_F(TestGnomeSessionManager, CloseWithNothingPendingRequestsNoCancel)
{
  bool cancel_requested = false;
  bool closed = false;

  manager->cancel_requested.connect([&cancel_requested] { cancel_requested = true; });
  shell_proxy_->Connect("Closed", [&closed] (GVariant*) { closed = true; });

  shell_proxy_->Call("Close");

  Utils::WaitUntilMSec(closed);
  EXPECT_TRUE(closed);

  Utils::WaitForTimeoutMSec(100);
  EXPECT_FALSE(cancel_requested);
}

TEST_F(TestGnomeSessionManager, LogindLock)
{
  bool signal_emitted = false;
  bool prompt_lock_emitted = false;

  manager->logind_lock_requested.connect([&signal_emitted]()
  {
    signal_emitted = true;
  });

  manager->prompt_lock_requested.connect([&prompt_lock_emitted]()
  {
    prompt_lock_emitted = true;
  });

  logind_->GetObject("org.freedesktop.login1.Session")->EmitSignal("Lock");

  Utils::WaitUntilMSec(signal_emitted);
  EXPECT_TRUE(signal_emitted);
  EXPECT_FALSE(prompt_lock_emitted);
}

TEST_F(TestGnomeSessionManager, LogindUnLock)
{
  bool unlock_emitted = false;

  manager->unlock_requested.connect([&unlock_emitted]()
  {
    unlock_emitted = true;
  });

  logind_->GetObject("org.freedesktop.login1.Session")->EmitSignal("Unlock");

  Utils::WaitUntilMSec(unlock_emitted);
  EXPECT_TRUE(unlock_emitted);
}

TEST_F(TestGnomeSessionManager, LogindLockedHint)
{
  Utils::WaitUntilMSec([] { return manager->logind_session_ready(); });
  ASSERT_TRUE(manager->logind_session_ready());
  EXPECT_FALSE(manager->logind_locked_hint());

  locked_hint_ = true;
  logind_->GetObject("org.freedesktop.login1.Session")->EmitPropertyChanged("LockedHint");
  Utils::WaitUntilMSec([] { return manager->logind_locked_hint(); });

  locked_hint_ = false;
  logind_->GetObject("org.freedesktop.login1.Session")->EmitPropertyChanged("LockedHint");
  Utils::WaitUntilMSec([] { return manager->logind_locked_hint(); }, false);
}

TEST_F(TestGnomeSessionManager, NoUnlockedHintWhenStartingToWrite)
{
  std::vector<bool> hints;

  logind_->GetObject("org.freedesktop.login1.Session")->SetMethodsCallsHandler([&hints] (std::string const& method, GVariant* parameters) -> GVariant* {
    if (method == "SetLockedHint")
      hints.push_back(glib::Variant(parameters).GetBool());

    return nullptr;
  });

  // Unity takes over from another locker while unlocked: the other locker's
  // hint is not overwritten with "no".
  manager->writes_locked_hint = true;
  Utils::WaitForTimeoutMSec(100);
  EXPECT_TRUE(hints.empty());

  manager->is_locked = true;
  Utils::WaitUntilMSec([&hints] { return hints.size() == 1; });
  ASSERT_EQ(1u, hints.size());
  EXPECT_TRUE(hints[0]);
}

TEST_F(TestGnomeSessionManager, LockedHintOnlyWhileWriting)
{
  std::vector<bool> hints;

  logind_->GetObject("org.freedesktop.login1.Session")->SetMethodsCallsHandler([&hints] (std::string const& method, GVariant* parameters) -> GVariant* {
    if (method == "SetLockedHint")
      hints.push_back(glib::Variant(parameters).GetBool());

    return nullptr;
  });

  // Legacy mode: the other locker's hint is left alone.
  manager->is_locked = true;
  manager->is_locked = false;
  Utils::WaitForTimeoutMSec(100);
  EXPECT_TRUE(hints.empty());

  manager->is_locked = true;
  manager->writes_locked_hint = true;
  Utils::WaitUntilMSec([&hints] { return hints.size() == 1; });
  ASSERT_EQ(1u, hints.size());
  EXPECT_TRUE(hints[0]);

  // Switched to legacy while locked: Unity's own "locked" is cleared on
  // unlock, and nothing is written after that.
  manager->writes_locked_hint = false;
  Utils::WaitForTimeoutMSec(100);
  EXPECT_EQ(1u, hints.size());

  manager->is_locked = false;
  Utils::WaitUntilMSec([&hints] { return hints.size() == 2; });
  ASSERT_EQ(2u, hints.size());
  EXPECT_FALSE(hints[1]);

  manager->is_locked = true;
  manager->is_locked = false;
  Utils::WaitForTimeoutMSec(100);
  EXPECT_EQ(2u, hints.size());

  // Back from legacy mode while unlocked: "no" was the last value Unity wrote,
  // so it writes nothing over the other locker's hint.
  manager->writes_locked_hint = true;
  Utils::WaitForTimeoutMSec(100);
  EXPECT_EQ(2u, hints.size());

  manager->is_locked = true;
  Utils::WaitUntilMSec([&hints] { return hints.size() == 3; });
  ASSERT_EQ(3u, hints.size());
  EXPECT_TRUE(hints[2]);

  manager->is_locked = false;
  Utils::WaitUntilMSec([&hints] { return hints.size() == 4; });
  ASSERT_EQ(4u, hints.size());
  EXPECT_FALSE(hints[3]);
}

TEST_F(TestGnomeSessionManager, NoLockWhenLockingDisabled)
{
  bool lock_emitted = false;
  bool screensaver_emitted = false;
  bool screensaver_value = false;

  manager->lock_requested.connect([&lock_emitted]() {
    lock_emitted = true;
  });

  manager->screensaver_requested.connect([&screensaver_emitted, &screensaver_value] (bool value) {
    screensaver_emitted = true;
    screensaver_value = value;
  });

  DisableScreenLocking(true);
  manager->LockScreen();

  Utils::WaitUntilMSec(screensaver_emitted);
  EXPECT_TRUE(screensaver_value);
  EXPECT_FALSE(lock_emitted);

  DisableScreenLocking(false);
}

namespace
{
session::PresenceAnswer AskPresence(session::Manager::Ptr const& manager, unsigned hold_the_loop_msec = 0)
{
  bool answered = false;
  auto answer = session::PresenceAnswer::NOT_IDLE;

  manager->QueryPresenceIdle([&answered, &answer] (session::PresenceAnswer a) {
    answered = true;
    answer = a;
  });

  if (hold_the_loop_msec)
    g_usleep(hold_the_loop_msec * 1000);

  Utils::WaitUntilMSec(answered, 3000);
  EXPECT_TRUE(answered);
  return answer;
}
}

TEST_F(TestGnomeSessionManager, QueryPresenceIdleAnswersIdle)
{
  presence_status_ = 3;
  EXPECT_EQ(session::PresenceAnswer::IDLE, AskPresence(manager));
}

TEST_F(TestGnomeSessionManager, QueryPresenceIdleAnswersNotIdle)
{

  for (unsigned status : {0u, 1u, 2u})
  {
    presence_status_ = status;
    EXPECT_EQ(session::PresenceAnswer::NOT_IDLE, AskPresence(manager));
  }
}

// A session manager without the Presence object answers with an error.
TEST_F(TestGnomeSessionManager, QueryPresenceIdleIsNoAnswerOnAnError)
{
  auto presence = session_manager_->GetObject("org.gnome.SessionManager.Presence");
  ASSERT_TRUE(session_manager_->RemoveObject(presence));

  EXPECT_EQ(session::PresenceAnswer::NO_ANSWER, AskPresence(manager));

  ASSERT_TRUE(session_manager_->AddObject(presence, SESSION_MANAGER_PRESENCE_PATH));
  presence_status_ = 3;
  EXPECT_EQ(session::PresenceAnswer::IDLE, AskPresence(manager));
}

// The asker's loop stands for less than the call's timeout (one slow paint of
// the shell) and then gets the true answer. (The test's Presence object lives
// in the same loop, so its reply is made after the hold, not during it.)
TEST_F(TestGnomeSessionManager, QueryPresenceIdleAnswersAfterTheLoopWasHeldForLessThanTheTimeout)
{
  presence_status_ = 3;
  EXPECT_EQ(session::PresenceAnswer::IDLE, AskPresence(manager, 1300));
  presence_status_ = 0;
  EXPECT_EQ(session::PresenceAnswer::NOT_IDLE, AskPresence(manager, 1300));
}

// The asker's loop stands for longer than the timeout: "no answer", whatever
// the session manager would have said (the timeout is dispatched first). It
// must never be a false "not idle"; the controller asks again.
TEST_F(TestGnomeSessionManager, QueryPresenceIdleWithTheLoopHeldLongerThanTheTimeout)
{
  presence_status_ = 3;
  auto answer = AskPresence(manager, 3400);
  EXPECT_NE(session::PresenceAnswer::NOT_IDLE, answer);
  std::cout << "answer after a held loop: " << (answer == session::PresenceAnswer::IDLE ? "IDLE" : "NO_ANSWER") << std::endl;
}

TEST_F(TestGnomeSessionManager, PresenceStatusChanged)
{
  bool signal_emitted = false;
  bool idle = false;

  manager->presence_status_changed.connect([&signal_emitted, &idle] (bool is_idle) {
    signal_emitted = true;
    idle = is_idle;
  });

  session_manager_->GetObject("org.gnome.SessionManager.Presence")->EmitSignal("StatusChanged", g_variant_new("(u)", 3));

  Utils::WaitUntilMSec(signal_emitted);
  ASSERT_TRUE(signal_emitted);
  ASSERT_TRUE(idle);

  signal_emitted = false;

  session_manager_->GetObject("org.gnome.SessionManager.Presence")->EmitSignal("StatusChanged", g_variant_new("(u)", 0));

  Utils::WaitUntilMSec(signal_emitted);
  ASSERT_TRUE(signal_emitted);
  ASSERT_FALSE(idle);
}

} // Namespace
