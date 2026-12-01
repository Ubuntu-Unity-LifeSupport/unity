// -*- Mode: C++; indent-tabs-mode: nil; tab-width: 2 -*-
/*
* Copyright (C) 2014 Canonical Ltd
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

#include <gtest/gtest.h>
using namespace testing;


#include "lockscreen/LockScreenSettings.h"
#include "lockscreen/ScreenSaverDBusManager.h"
#include "lockscreen/ScreenSaverDBusManagerImpl.h"
#include "mock_screensaver_owner.h"
#include "test_mock_session_manager.h"
#include "test_utils.h"

#include "GLibDBusProxy.h"
#include "Variant.h"

namespace unity
{
namespace lockscreen
{

struct TestScreenSaverDBusManager : Test
{
  TestScreenSaverDBusManager()
    : session_manager(std::make_shared<session::MockManager>())
    , sc_dbus_manager(std::make_shared<WrapperDBusManager>(session_manager))
  {
    gs_proxy = std::make_shared<glib::DBusProxy>("org.gnome.Test.ScreenSaver",
                                                 "/org/gnome/ScreenSaver",
                                                 "org.gnome.ScreenSaver");

    Utils::WaitUntilMSec([this] { return gs_proxy->IsConnected(); });
  }

  struct WrapperDBusManager : DBusManager
  {
    WrapperDBusManager(session::Manager::Ptr const& session_manager)
      : DBusManager(session_manager, DBusManager::TestMode())
    {}

    using DBusManager::impl_;
  };

  unity::lockscreen::Settings lockscreen_settings;
  session::MockManager::Ptr session_manager;
  WrapperDBusManager::Ptr sc_dbus_manager;
  glib::DBusProxy::Ptr gs_proxy;
};

TEST_F(TestScreenSaverDBusManager, Contructor)
{
  EXPECT_FALSE(sc_dbus_manager->active());
}

TEST_F(TestScreenSaverDBusManager, ContructorLegacy)
{
  lockscreen_settings.use_legacy = true;
  auto sc_dbus_manager_tmp = std::make_shared<WrapperDBusManager>(session_manager);

  ASSERT_EQ(nullptr, sc_dbus_manager_tmp->impl_->server_.get());
}

TEST_F(TestScreenSaverDBusManager, ContructorNoLegacy)
{
  lockscreen_settings.use_legacy = false;
  auto sc_dbus_manager_tmp = std::make_shared<WrapperDBusManager>(session_manager);

  ASSERT_NE(nullptr, sc_dbus_manager_tmp->impl_->server_.get());
}

TEST_F(TestScreenSaverDBusManager, Lock)
{
  EXPECT_CALL(*session_manager, LockScreen())
    .Times(1);

  bool call_finished = false;
  gs_proxy->Call("Lock", nullptr, [&call_finished](GVariant*) {
    call_finished = true;
  });

  Utils::WaitUntil(call_finished);
}

TEST_F(TestScreenSaverDBusManager, SetActiveTrue)
{
  EXPECT_CALL(*session_manager, ScreenSaverActivate())
    .Times(1);

  bool call_finished = false;
  gs_proxy->Call("SetActive", g_variant_new("(b)", TRUE), [&call_finished](GVariant*) {
    call_finished = true;
  });

  Utils::WaitUntil(call_finished);
}

TEST_F(TestScreenSaverDBusManager, SetActiveFalse)
{
  EXPECT_CALL(*session_manager, ScreenSaverDeactivate())
    .Times(1);

  bool call_finished = false;
  gs_proxy->Call("SetActive", g_variant_new("(b)", FALSE), [&call_finished](GVariant*) {
    call_finished = true;
  });

  Utils::WaitUntil(call_finished);
}

TEST_F(TestScreenSaverDBusManager, GetActive)
{
  bool call_finished = false;
  bool active = false;

  auto get_active_cb = [&call_finished, &active](GVariant* value) {
    call_finished = true;
    active = glib::Variant(value).GetBool();
  };

  gs_proxy->Call("GetActive", nullptr, get_active_cb);

  Utils::WaitUntil(call_finished);
  ASSERT_FALSE(active);

  /* simulate SetActive */
  sc_dbus_manager->active = true;

  call_finished = false;
  gs_proxy->Call("GetActive", nullptr, get_active_cb);

  Utils::WaitUntil(call_finished);
  ASSERT_TRUE(active);
}

TEST_F(TestScreenSaverDBusManager, GetActiveWhileLocked)
{
  bool call_finished = false;
  bool active = false;

  auto get_active_cb = [&call_finished, &active](GVariant* value) {
    call_finished = true;
    active = glib::Variant(value).GetBool();
  };

  session_manager->is_locked = true;
  ASSERT_FALSE(sc_dbus_manager->active());

  gs_proxy->Call("GetActive", nullptr, get_active_cb);
  Utils::WaitUntil(call_finished);
  ASSERT_TRUE(active);

  session_manager->is_locked = false;

  call_finished = false;
  gs_proxy->Call("GetActive", nullptr, get_active_cb);
  Utils::WaitUntil(call_finished);
  ASSERT_FALSE(active);
}

TEST_F(TestScreenSaverDBusManager, ActiveChangedOnlyOnChange)
{
  std::vector<bool> signals;

  gs_proxy->Connect("ActiveChanged", [&signals](GVariant* value) {
    signals.push_back(glib::Variant(value).GetBool());
  });

  sc_dbus_manager->active = true;
  Utils::WaitUntilMSec([&signals] { return signals.size() == 1; });

  // Locking under the blank window and dropping the blank window while locked
  // change nothing a client can see.
  session_manager->is_locked = true;
  sc_dbus_manager->active = false;
  Utils::WaitForTimeoutMSec(100);
  ASSERT_EQ(1u, signals.size());
  EXPECT_TRUE(signals[0]);

  session_manager->is_locked = false;
  Utils::WaitUntilMSec([&signals] { return signals.size() == 2; });
  ASSERT_EQ(2u, signals.size());
  EXPECT_FALSE(signals[1]);
}

TEST_F(TestScreenSaverDBusManager, WritesLockedHintOnlyAsOwner)
{
  Utils::WaitUntilMSec([this] { return sc_dbus_manager->name_state() == DBusManager::NameState::OWNER; });
  EXPECT_TRUE(session_manager->writes_locked_hint());

  lockscreen_settings.use_legacy = true;
  EXPECT_EQ(DBusManager::NameState::OTHER, sc_dbus_manager->name_state());
  EXPECT_FALSE(session_manager->writes_locked_hint());
}

TEST_F(TestScreenSaverDBusManager, ReplacingLockerTakesTheName)
{
  Utils::WaitUntilMSec([this] { return sc_dbus_manager->name_state() == DBusManager::NameState::OWNER; });

  MockScreenSaverOwner owner("org.gnome.Test.ScreenSaver", G_BUS_NAME_OWNER_FLAGS_REPLACE);
  EXPECT_TRUE(owner.owns_name);
  Utils::WaitUntilMSec([this] { return sc_dbus_manager->name_state() == DBusManager::NameState::OTHER; });
  EXPECT_EQ(DBusManager::NameState::OTHER, sc_dbus_manager->name_state());
  EXPECT_FALSE(session_manager->writes_locked_hint());

  owner.Exit();
  Utils::WaitUntilMSec([this] { return sc_dbus_manager->name_state() == DBusManager::NameState::OWNER; });
  EXPECT_EQ(DBusManager::NameState::OWNER, sc_dbus_manager->name_state());
}

TEST_F(TestScreenSaverDBusManager, WritesLockedHintForItsOwnLock)
{
  Utils::WaitUntilMSec([this] { return sc_dbus_manager->name_state() == DBusManager::NameState::OWNER; });
  session_manager->is_locked = true;

  MockScreenSaverOwner owner("org.gnome.Test.ScreenSaver", G_BUS_NAME_OWNER_FLAGS_REPLACE);
  Utils::WaitUntilMSec([this] { return sc_dbus_manager->name_state() == DBusManager::NameState::OTHER; });
  EXPECT_TRUE(session_manager->writes_locked_hint());

  session_manager->is_locked = false;
  EXPECT_FALSE(session_manager->writes_locked_hint());

  session_manager->is_locked = true;
  EXPECT_TRUE(session_manager->writes_locked_hint());
}

TEST_F(TestScreenSaverDBusManager, LegacyWritesLockedHintOnlyForUnitysLock)
{
  lockscreen_settings.use_legacy = true;
  EXPECT_FALSE(session_manager->writes_locked_hint());

  session_manager->is_locked = true;
  EXPECT_TRUE(session_manager->writes_locked_hint());

  session_manager->is_locked = false;
  EXPECT_FALSE(session_manager->writes_locked_hint());
}

TEST_F(TestScreenSaverDBusManager, LeavingLegacyRequestsTheNameAgain)
{
  Utils::WaitUntilMSec([this] { return sc_dbus_manager->name_state() == DBusManager::NameState::OWNER; });

  lockscreen_settings.use_legacy = true;
  lockscreen_settings.use_legacy = false;
  EXPECT_EQ(DBusManager::NameState::UNKNOWN, sc_dbus_manager->name_state());
  EXPECT_FALSE(session_manager->writes_locked_hint());

  Utils::WaitUntilMSec([this] { return sc_dbus_manager->name_state() == DBusManager::NameState::OWNER; });
  EXPECT_TRUE(session_manager->writes_locked_hint());
}

TEST_F(TestScreenSaverDBusManager, LegacyUnexportsTheObject)
{
  lockscreen_settings.use_legacy = true;

  glib::Object<GDBusConnection> bus(g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr));
  auto proxy = std::make_shared<glib::DBusProxy>(g_dbus_connection_get_unique_name(bus),
                                                 "/org/gnome/ScreenSaver",
                                                 "org.gnome.ScreenSaver");
  bool call_finished = false;
  bool call_failed = false;

  proxy->CallBegin("GetActive", nullptr, [&call_finished, &call_failed] (GVariant*, glib::Error const& err) {
    call_finished = true;
    call_failed = static_cast<bool>(err);
  });

  Utils::WaitUntil(call_finished);
  EXPECT_TRUE(call_failed);
}

TEST_F(TestScreenSaverDBusManager, GetActiveTime)
{
  bool call_finished = false;
  time_t active_time;

  auto get_active_time_cb = [&call_finished, &active_time](GVariant* value) {
    call_finished = true;
    active_time = glib::Variant(value).GetUInt32();
  };

  gs_proxy->Call("GetActiveTime", nullptr, get_active_time_cb);

  Utils::WaitUntil(call_finished);
  ASSERT_EQ(0, active_time);

  /* simulate SetActive */
  sc_dbus_manager->active = true;

  // GetActiveTime counts the number of seconds so we need to wait a while.
  Utils::WaitForTimeout(2);

  call_finished = false;
  gs_proxy->Call("GetActiveTime", nullptr, get_active_time_cb);

  Utils::WaitUntil(call_finished);
  ASSERT_NE(0, active_time);
}

TEST_F(TestScreenSaverDBusManager, ActiveChanged)
{
  bool call_finished = false;
  time_t active;

  gs_proxy->Connect("ActiveChanged", [&call_finished, &active](GVariant* value) {
    call_finished = true;
    active = glib::Variant(value).GetBool();
  });

  /* simulate SetActive */
  sc_dbus_manager->active = true;

  Utils::WaitUntil(call_finished);
  ASSERT_TRUE(active);

  /* simulate SetActive */
  call_finished = false;
  sc_dbus_manager->active = false;

  Utils::WaitUntil(call_finished);
  ASSERT_FALSE(active);
}

struct TestScreenSaverDBusManagerOtherOwner : Test
{
  TestScreenSaverDBusManagerOtherOwner()
    : owner(std::make_shared<MockScreenSaverOwner>("org.gnome.Test.ScreenSaver"))
    , session_manager(std::make_shared<session::MockManager>())
  {
    session_manager->writes_locked_hint.changed.connect([this] (bool writes) {
      writes_locked_hint_changes.push_back(writes);
    });

    sc_dbus_manager = std::make_shared<TestDBusManager>(session_manager);
    Utils::WaitUntilMSec([this] { return sc_dbus_manager->name_state() == DBusManager::NameState::OTHER; });
  }

  struct TestDBusManager : DBusManager
  {
    TestDBusManager(session::Manager::Ptr const& session_manager)
      : DBusManager(session_manager, DBusManager::TestMode())
    {}
  };

  unity::lockscreen::Settings lockscreen_settings;
  MockScreenSaverOwner::Ptr owner;
  session::MockManager::Ptr session_manager;
  std::vector<bool> writes_locked_hint_changes;
  DBusManager::Ptr sc_dbus_manager;
};

TEST_F(TestScreenSaverDBusManagerOtherOwner, WritesNoLockedHint)
{
  EXPECT_EQ(DBusManager::NameState::OTHER, sc_dbus_manager->name_state());
  EXPECT_FALSE(session_manager->writes_locked_hint());
  EXPECT_TRUE(writes_locked_hint_changes.empty());
}

TEST_F(TestScreenSaverDBusManagerOtherOwner, TakesTheNameWhenTheOwnerExits)
{
  owner->Exit();

  Utils::WaitUntilMSec([this] { return sc_dbus_manager->name_state() == DBusManager::NameState::OWNER; });
  EXPECT_TRUE(session_manager->writes_locked_hint());
}

}
}
