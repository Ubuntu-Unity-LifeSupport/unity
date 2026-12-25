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

#include <gmock/gmock.h>
using namespace testing;

#include "lockscreen/LockScreenAbstractPromptView.h"
#include "lockscreen/LockScreenController.h"

#include <Nux/NuxTimerTickSource.h>
#include <NuxCore/AnimationController.h>
#include <UnityCore/GLibDBusServer.h>


#include "lockscreen/LockScreenSettings.h"
#include "lockscreen/ScreenSaverDBusManager.h"
#include "unity-shared/DashStyle.h"
#include "unity-shared/InputMonitor.h"
#include "unity-shared/PanelStyle.h"
#include "unity-shared/UScreen.h"
#include "mock_key_grabber.h"
#include "mock_screensaver_owner.h"
#include "test_mock_session_manager.h"
#include "test_standalone_wm.h"
#include "test_uscreen_mock.h"
#include "test_utils.h"

namespace unity
{
namespace lockscreen
{
namespace
{

const unsigned ANIMATION_DURATION = 400 * 1000; // in microseconds
const unsigned BLANK_ANIMATION_DURATION = 10000 * 1000;
const unsigned LOCK_ANIMATION_DURATION = 400 * 1000;
const unsigned TICK_DURATION =  10 * 1000;

}


struct MockShield : BaseShield
{
  MockShield()
    : BaseShield(nullptr, nullptr, nux::ObjectPtr<AbstractUserPromptView>(), 0, false)
  {}

  MOCK_CONST_METHOD0(IsIndicatorOpen, bool());
  MOCK_METHOD0(ActivatePanel, void());
  MOCK_CONST_METHOD0(HasGrab, bool());
  MOCK_METHOD0(ShowPrimaryView, void());
};

struct ShieldFactoryMock : ShieldFactoryInterface
{
  nux::ObjectPtr<BaseShield> CreateShield(session::Manager::Ptr const&,
                                          menu::Manager::Ptr const&,
                                          Accelerators::Ptr const&,
                                          nux::ObjectPtr<AbstractUserPromptView> const&,
                                          int, bool) override
  {
    return nux::ObjectPtr<BaseShield>(new MockShield());
  }
};

struct TestLockScreenController : Test
{
  TestLockScreenController()
    : animation_controller(tick_source)
    , session_manager(std::make_shared<NiceMock<session::MockManager>>())
    , key_grabber(std::make_shared<key::MockGrabber::Nice>())
    , dbus_manager(std::make_shared<DBusManager>(session_manager))
    , systemd_wrapper(std::make_shared<SystemdWrapper>())
    , upstart_wrapper(std::make_shared<UpstartWrapper>())
    , shield_factory(std::make_shared<ShieldFactoryMock>())
    , controller(dbus_manager, session_manager, key_grabber, systemd_wrapper, upstart_wrapper, shield_factory)
  {}

  struct ControllerWrap : Controller
  {
    ControllerWrap(DBusManager::Ptr const& dbus_manager,
                   session::Manager::Ptr const& session_manager,
                   key::Grabber::Ptr const& key_grabber,
                   SystemdWrapper::Ptr const& systemd_wrapper,
                   UpstartWrapper::Ptr const& upstart_wrapper,
                   ShieldFactoryInterface::Ptr const& shield_factory)
      : Controller(dbus_manager, session_manager, key_grabber, systemd_wrapper, upstart_wrapper, shield_factory, /* test_mode */ true)
    {}

    using Controller::shields_;
    using Controller::blank_window_;
    using Controller::suspend_inhibitor_manager_;
    using Controller::idle_rearm_wait_;
    using Controller::idle_stage_late_;
    using Controller::idle_settle_;
    using Controller::idle_answer_late_;
    using Controller::idle_armed_recent_;
  };

  nux::NuxTimerTickSource tick_source;
  nux::animation::AnimationController animation_controller;

  MockUScreen uscreen;
  unity::input::Monitor im;
  unity::dash::Style dash_style;
  unity::panel::Style panel_style;
  unity::lockscreen::Settings lockscreen_settings;
  session::MockManager::Ptr session_manager;
  key::MockGrabber::Ptr key_grabber;
  DBusManager::Ptr dbus_manager;
  unity::SystemdWrapper::Ptr systemd_wrapper;
  unity::UpstartWrapper::Ptr upstart_wrapper;

  ShieldFactoryMock::Ptr shield_factory;
  ControllerWrap controller;
};

TEST_F(TestLockScreenController, Construct)
{
  EXPECT_TRUE(controller.shields_.empty());
}

TEST_F(TestLockScreenController, DisconnectUScreenSignalsOnDestruction)
{
  size_t before = uscreen.changed.size();
  {
    Controller dummy(dbus_manager, session_manager, key_grabber);
  }
  ASSERT_EQ(before, uscreen.changed.size());

  std::vector<nux::Geometry> monitors;
  uscreen.changed.emit(0, monitors);
}

TEST_F(TestLockScreenController, DisconnectSessionManagerSignalsOnDestruction)
{
  size_t before = session_manager->unlock_requested.size();
  {
    Controller dummy(dbus_manager, session_manager, key_grabber);
  }
  ASSERT_EQ(before, session_manager->unlock_requested.size());

  session_manager->unlock_requested.emit();
}

TEST_F(TestLockScreenController, UScreenChangedIgnoredOnScreenUnlocked)
{
  uscreen.SetupFakeMultiMonitor(/*primary*/ 0, /*emit_change*/ true);
  EXPECT_TRUE(controller.shields_.empty());
}

TEST_F(TestLockScreenController, LockScreenOnSingleMonitor)
{
  session_manager->lock_requested.emit();

  Utils::WaitUntilMSec([this]{ return controller.shields_.size() == 1; });
  Utils::WaitUntilMSec([this]{ return uscreen.GetMonitors().at(0) == controller.shields_.at(0)->GetGeometry(); });
}

TEST_F(TestLockScreenController, LockScreenOnMultiMonitor)
{
  uscreen.SetupFakeMultiMonitor();

  session_manager->lock_requested.emit();

  Utils::WaitUntilMSec([this]{ return controller.shields_.size() == monitors::MAX; });
  ASSERT_EQ(monitors::MAX, controller.shields_.size());

  for (unsigned int i=0; i < monitors::MAX; ++i)
  {
    Utils::WaitUntilMSec([this, i]{ return uscreen.GetMonitors().at(i) == controller.shields_.at(i)->GetGeometry(); });
    EXPECT_EQ(uscreen.GetMonitors().at(i), controller.shields_.at(i)->GetAbsoluteGeometry());
  }
}

TEST_F(TestLockScreenController, SwitchToMultiMonitor)
{
  session_manager->lock_requested.emit();

  Utils::WaitUntilMSec([this]{ return controller.shields_.size() == 1; });
  ASSERT_EQ(1u, controller.shields_.size());

  Utils::WaitUntilMSec([this]{ return uscreen.GetMonitors().at(0) == controller.shields_.at(0)->GetGeometry(); });
  EXPECT_EQ(uscreen.GetMonitors().at(0), controller.shields_.at(0)->GetGeometry());

  uscreen.SetupFakeMultiMonitor(/* primary */ 0, /* emit_change */ true);
  ASSERT_EQ(monitors::MAX, controller.shields_.size());

  for (unsigned int i=0; i < monitors::MAX; ++i)
  {
    ASSERT_EQ(uscreen.GetMonitors().at(i), controller.shields_.at(i)->GetAbsoluteGeometry());
  }
}

TEST_F(TestLockScreenController, SwitchToSingleMonitor)
{
  uscreen.SetupFakeMultiMonitor(/* primary */ 0, /* emit_change */ true);
  session_manager->lock_requested.emit();

  Utils::WaitUntilMSec([this]{ return controller.shields_.size() == monitors::MAX; });
  ASSERT_EQ(monitors::MAX, controller.shields_.size());

  for (unsigned int i=0; i < monitors::MAX; ++i)
  {
    Utils::WaitUntilMSec([this, i]{ return uscreen.GetMonitors().at(i) == controller.shields_.at(i)->GetGeometry(); });
    ASSERT_EQ(uscreen.GetMonitors().at(i), controller.shields_.at(i)->GetAbsoluteGeometry());
  }

  uscreen.Reset(/* emit_change */ true);

  ASSERT_EQ(1u, controller.shields_.size());
  EXPECT_EQ(uscreen.GetMonitors().at(0), controller.shields_.at(0)->GetGeometry());
}

TEST_F(TestLockScreenController, UnlockScreenOnSingleMonitor)
{
  session_manager->lock_requested.emit();

  Utils::WaitUntilMSec([this]{ return controller.shields_.size() == 1; });
  ASSERT_EQ(1u, controller.shields_.size());

  session_manager->unlock_requested.emit();
  tick_source.tick(ANIMATION_DURATION);

  EXPECT_TRUE(controller.shields_.empty());
}

TEST_F(TestLockScreenController, UnlockScreenOnMultiMonitor)
{
  uscreen.SetupFakeMultiMonitor(/* primary */ 0, /* emit_change */ true);
  session_manager->lock_requested.emit();

  Utils::WaitUntilMSec([this]{ return controller.shields_.size() == monitors::MAX; });
  ASSERT_EQ(monitors::MAX, controller.shields_.size());

  session_manager->unlock_requested.emit();
  tick_source.tick(ANIMATION_DURATION);

  EXPECT_TRUE(controller.shields_.empty());
}

TEST_F(TestLockScreenController, ShieldHasGrabAfterBlank)
{

  // Lock...
  session_manager->lock_requested.emit();
  Utils::WaitUntilMSec([this]{ return controller.shields_.size() == 1; });
  ASSERT_EQ(1u, controller.shields_.size());

  // ...and let the screen blank.
  session_manager->presence_status_changed.emit(true);
  tick_source.tick(BLANK_ANIMATION_DURATION);

  ASSERT_TRUE(controller.blank_window_->GetOpacity() == 1.0);
  ASSERT_FALSE(controller.blank_window_->OwnsPointerGrab());

  // Wake the screen
  dbus_manager->simulate_activity.emit();

  EXPECT_TRUE(controller.shields_.at(0)->OwnsPointerGrab());
}

// Another screen locker owns org.gnome.Test.ScreenSaver before Unity asks for it.
struct TestLockScreenControllerOtherLocker : Test
{
  TestLockScreenControllerOtherLocker()
    : animation_controller(tick_source)
    , owner(std::make_shared<MockScreenSaverOwner>("org.gnome.Test.ScreenSaver"))
    , session_manager(std::make_shared<NiceMock<session::MockManager>>())
    , key_grabber(std::make_shared<key::MockGrabber::Nice>())
    , dbus_manager(std::make_shared<TestDBusManager>(session_manager))
    , systemd_wrapper(std::make_shared<SystemdWrapper>())
    , upstart_wrapper(std::make_shared<UpstartWrapper>())
    , shield_factory(std::make_shared<ShieldFactoryMock>())
    , controller(dbus_manager, session_manager, key_grabber, systemd_wrapper, upstart_wrapper, shield_factory)
    , locked_hint(false)
    , logind_session_ready(false)
  {
    lockscreen_settings.lock_on_blank = true;
    lockscreen_settings.lock_delay = 0;
    lockscreen_settings.lock_on_suspend = true;

    session_manager->logind_locked_hint.SetGetterFunction([this] { return locked_hint; });
    session_manager->logind_session_ready.SetGetterFunction([this] { return logind_session_ready; });
    ON_CALL(*session_manager, PromptLockScreen()).WillByDefault(Invoke([this] {
      session_manager->prompt_lock_requested.emit();
    }));

    Utils::WaitUntilMSec([this] { return dbus_manager->name_state() == DBusManager::NameState::OTHER; });
  }

  struct TestDBusManager : DBusManager
  {
    TestDBusManager(session::Manager::Ptr const& session_manager)
      : DBusManager(session_manager, DBusManager::TestMode())
    {}
  };

  void SetLogindLockedHint(bool hint)
  {
    locked_hint = hint;
    logind_session_ready = true;
    session_manager->logind_session_ready.changed.emit(true);
  }

  // The main loop does not run for this long; what is due meanwhile waits.
  void HoldTheLoop(unsigned msec)
  {
    g_usleep(msec * 1000);
  }

  // Runs once, among the sources of the default priority, in the order it was added.
  void Queue(std::function<void()> const& what)
  {
    queued.push_back(glib::Source::UniquePtr(new glib::Idle([what] {
      what();
      return false;
    }, glib::Source::Priority::DEFAULT)));
  }

  void IdleWithALongLockDelay()
  {
    lockscreen_settings.lock_delay = 60;
    session_manager->presence_status_changed.emit(true);
    Utils::WaitUntilMSec([this] { return owner->set_active.size() == 1; });
    ASSERT_EQ(1u, owner->set_active.size());
    lockscreen_settings.lock_delay = 0;
  }

  std::vector<glib::Source::UniquePtr> queued;

  nux::NuxTimerTickSource tick_source;
  nux::animation::AnimationController animation_controller;

  MockUScreen uscreen;
  unity::input::Monitor im;
  unity::dash::Style dash_style;
  unity::panel::Style panel_style;
  unity::lockscreen::Settings lockscreen_settings;
  MockScreenSaverOwner::Ptr owner;
  session::MockManager::Ptr session_manager;
  key::MockGrabber::Ptr key_grabber;
  DBusManager::Ptr dbus_manager;
  unity::SystemdWrapper::Ptr systemd_wrapper;
  unity::UpstartWrapper::Ptr upstart_wrapper;

  ShieldFactoryMock::Ptr shield_factory;
  TestLockScreenController::ControllerWrap controller;
  bool locked_hint;
  bool logind_session_ready;
};

TEST_F(TestLockScreenControllerOtherLocker, IdleBlanksThroughTheOwnerThenLocks)
{
  lockscreen_settings.lock_delay = 1;

  session_manager->presence_status_changed.emit(true);
  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 1; });
  ASSERT_EQ(1u, owner->set_active.size());
  EXPECT_TRUE(owner->set_active[0]);
  EXPECT_FALSE(controller.blank_window_);

  Utils::WaitForTimeoutMSec(500);
  EXPECT_EQ(0u, owner->locks);

  Utils::WaitUntilMSec([this] { return owner->locks == 1; }, true, 2000);
  EXPECT_EQ(1u, owner->locks);
  EXPECT_TRUE(controller.shields_.empty());
  EXPECT_FALSE(controller.blank_window_);
}

TEST_F(TestLockScreenControllerOtherLocker, IdleDoesNotLockWhenLockingIsOff)
{
  lockscreen_settings.lock_on_blank = false;

  session_manager->presence_status_changed.emit(true);
  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 1; });

  Utils::WaitForTimeoutMSec(300);
  EXPECT_EQ(1u, owner->set_active.size());
  EXPECT_EQ(0u, owner->locks);
}

TEST_F(TestLockScreenControllerOtherLocker, IdleDoesNotLockWhenUnityCannotLock)
{
  ON_CALL(*session_manager, PromptLockScreen()).WillByDefault(Return());

  session_manager->presence_status_changed.emit(true);
  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 1; });

  Utils::WaitForTimeoutMSec(300);
  EXPECT_EQ(0u, owner->locks);
}

TEST_F(TestLockScreenControllerOtherLocker, ActivityBeforeTheDelayCancelsTheLock)
{
  lockscreen_settings.lock_delay = 1;

  session_manager->presence_status_changed.emit(true);
  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 1; });
  session_manager->presence_status_changed.emit(false);

  Utils::WaitForTimeoutMSec(1500);
  EXPECT_EQ(0u, owner->locks);
}

TEST_F(TestLockScreenControllerOtherLocker, OwnerUnblankingCancelsTheLock)
{
  lockscreen_settings.lock_delay = 1;

  session_manager->presence_status_changed.emit(true);
  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 1; });
  owner->EmitActiveChanged(true);
  owner->EmitActiveChanged(false);

  Utils::WaitForTimeoutMSec(1500);
  EXPECT_EQ(0u, owner->locks);
}

TEST_F(TestLockScreenControllerOtherLocker, UnlockDropsThePendingIdleLock)
{
  lockscreen_settings.lock_delay = 1;
  controller.idle_rearm_wait_ = 60000;

  session_manager->presence_status_changed.emit(true);
  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 1; });
  session_manager->unlock_requested.emit();

  Utils::WaitForTimeoutMSec(2500);
  EXPECT_EQ(0u, owner->locks);
}

TEST_F(TestLockScreenControllerOtherLocker, UnlockThatWaitsBehindADueIdleLockWins)
{
  lockscreen_settings.lock_delay = 1;
  controller.idle_rearm_wait_ = 60000;

  session_manager->presence_status_changed.emit(true);
  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 1; });

  Queue([this] { session_manager->unlock_requested.emit(); });
  HoldTheLoop(2100);

  Utils::WaitForTimeoutMSec(700);
  EXPECT_EQ(0u, owner->locks);
}

TEST_F(TestLockScreenControllerOtherLocker, LockedHintClearedDropsThePendingIdleLock)
{
  lockscreen_settings.lock_delay = 1;
  controller.idle_rearm_wait_ = 60000;

  session_manager->presence_status_changed.emit(true);
  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 1; });
  session_manager->logind_locked_hint.changed.emit(false);

  Utils::WaitForTimeoutMSec(2500);
  EXPECT_EQ(0u, owner->locks);
}

TEST_F(TestLockScreenControllerOtherLocker, SessionLockedWhenTheIdleLockIsDueIsLeftAlone)
{
  lockscreen_settings.lock_delay = 1;

  session_manager->presence_status_changed.emit(true);
  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 1; });
  locked_hint = true;

  Utils::WaitForTimeoutMSec(2500);
  EXPECT_EQ(0u, owner->locks);
}

TEST_F(TestLockScreenControllerOtherLocker, IdleLockThatIsLateStillLocks)
{
  lockscreen_settings.lock_delay = 1;

  session_manager->presence_status_changed.emit(true);
  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 1; });
  HoldTheLoop(2100);

  Utils::WaitUntilMSec([this] { return owner->locks == 1; }, true, 2000);
  Utils::WaitForTimeoutMSec(300);
  EXPECT_EQ(1u, owner->locks);
}

TEST_F(TestLockScreenControllerOtherLocker, NewIdleBehindADueIdleLockLocksOnce)
{
  lockscreen_settings.lock_delay = 1;

  session_manager->presence_status_changed.emit(true);
  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 1; });

  Queue([this] { session_manager->presence_status_changed.emit(true); });
  HoldTheLoop(2100);

  Utils::WaitUntilMSec([this] { return owner->locks >= 1; }, true, 3000);
  Utils::WaitForTimeoutMSec(500);
  EXPECT_EQ(1u, owner->locks);
  EXPECT_EQ(2u, owner->set_active.size());
}

TEST_F(TestLockScreenControllerOtherLocker, ControllerGoneWithAnIdleLockPending)
{
  lockscreen_settings.lock_delay = 1;

  {
    Controller other(dbus_manager, session_manager, key_grabber);
    session_manager->presence_status_changed.emit(true);
    Utils::WaitUntilMSec([this] { return owner->set_active.size() == 2; });
    ASSERT_EQ(2u, owner->set_active.size());
  }

  Utils::WaitUntilMSec([this] { return owner->locks >= 1; }, true, 3000);
  Utils::WaitForTimeoutMSec(500);
  EXPECT_EQ(1u, owner->locks);
}

TEST_F(TestLockScreenControllerOtherLocker, UnlockThenActivityInsideTheWaitDoesNothing)
{
  controller.idle_rearm_wait_ = 300;
  IdleWithALongLockDelay();

  session_manager->unlock_requested.emit();
  session_manager->presence_status_changed.emit(false);

  Utils::WaitForTimeoutMSec(1800);
  EXPECT_EQ(1u, owner->set_active.size());
  EXPECT_EQ(0u, owner->locks);
}

TEST_F(TestLockScreenControllerOtherLocker, UnlockAndStillIdleAfterTheWaitBlanksAndLocks)
{
  // As in use, the re-arm's wait is longer than the settle time.
  controller.idle_rearm_wait_ = 300;
  controller.idle_settle_ = 100;
  IdleWithALongLockDelay();

  session_manager->unlock_requested.emit();
  Utils::WaitForTimeoutMSec(150);
  EXPECT_EQ(1u, owner->set_active.size());

  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 2; }, true, 1500);
  Utils::WaitUntilMSec([this] { return owner->locks == 1; }, true, 2500);
  Utils::WaitForTimeoutMSec(300);
  EXPECT_EQ(2u, owner->set_active.size());
  EXPECT_EQ(1u, owner->locks);
}

// A new idle inside the settle time after the unlock is acted on at its end.
TEST_F(TestLockScreenControllerOtherLocker, UnlockThenANewIdleInsideTheWaitBlanksOnce)
{
  controller.idle_rearm_wait_ = 500;
  controller.idle_settle_ = 300;
  IdleWithALongLockDelay();

  session_manager->unlock_requested.emit();
  session_manager->presence_status_changed.emit(false);
  session_manager->presence_status_changed.emit(true);

  Utils::WaitUntilMSec([this] { return owner->locks == 1; }, true, 2500);
  Utils::WaitForTimeoutMSec(1000);
  EXPECT_EQ(2u, owner->set_active.size());
  EXPECT_EQ(1u, owner->locks);
}

TEST_F(TestLockScreenControllerOtherLocker, WhatWaitedBeforeTheIdleLockWasDueRunsBeforeItLocks)
{
  lockscreen_settings.lock_delay = 1;
  controller.idle_rearm_wait_ = 60000;
  unsigned ran = 0;

  session_manager->presence_status_changed.emit(true);
  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 1; });

  Queue([&ran] { ++ran; });
  Queue([&ran] { ++ran; });
  Queue([this, &ran] { ++ran; session_manager->unlock_requested.emit(); });
  HoldTheLoop(2100);

  Utils::WaitForTimeoutMSec(700);
  EXPECT_EQ(3u, ran);
  EXPECT_EQ(0u, owner->locks);
}

TEST_F(TestLockScreenControllerOtherLocker, IdleLockDoesNotWaitForIdlePriorityWork)
{
  lockscreen_settings.lock_delay = 1;
  bool idle_work_done = false;
  bool idle_work_done_at_lock = true;
  unsigned prompts = 0;

  ON_CALL(*session_manager, PromptLockScreen()).WillByDefault(Invoke([&] {
    ++prompts;
    idle_work_done_at_lock = idle_work_done;
    session_manager->prompt_lock_requested.emit();
  }));

  session_manager->presence_status_changed.emit(true);
  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 1; });

  glib::Idle idle_work([&idle_work_done] { idle_work_done = true; return false; }, glib::Source::Priority::DEFAULT_IDLE);
  HoldTheLoop(2100);

  Utils::WaitUntilMSec([&prompts] { return prompts == 1; }, true, 2000);
  EXPECT_EQ(1u, prompts);
  EXPECT_FALSE(idle_work_done_at_lock);
}

TEST_F(TestLockScreenControllerOtherLocker, RearmThatIsLateDecidesAfterWhatWaited)
{
  controller.idle_rearm_wait_ = 200;
  IdleWithALongLockDelay();

  session_manager->unlock_requested.emit();
  Queue([this] { session_manager->presence_status_changed.emit(false); });
  HoldTheLoop(500);

  Utils::WaitForTimeoutMSec(1800);
  EXPECT_EQ(1u, owner->set_active.size());
  EXPECT_EQ(0u, owner->locks);
}

TEST_F(TestLockScreenControllerOtherLocker, UnlockAndLockedHintClearedTogetherRearmOnce)
{
  // As in use, the re-arm's wait is longer than the settle time.
  controller.idle_rearm_wait_ = 300;
  controller.idle_settle_ = 100;
  IdleWithALongLockDelay();

  session_manager->unlock_requested.emit();
  session_manager->logind_locked_hint.changed.emit(false);

  Utils::WaitUntilMSec([this] { return owner->locks == 1; }, true, 3000);
  Utils::WaitForTimeoutMSec(1000);
  EXPECT_EQ(2u, owner->set_active.size());
  EXPECT_EQ(1u, owner->locks);
}

TEST_F(TestLockScreenControllerOtherLocker, RearmDroppedWhenTheSessionIsLocked)
{
  controller.idle_rearm_wait_ = 300;
  IdleWithALongLockDelay();

  session_manager->unlock_requested.emit();
  locked_hint = true;
  session_manager->logind_locked_hint.changed.emit(true);

  Utils::WaitForTimeoutMSec(1800);
  EXPECT_EQ(1u, owner->set_active.size());
  EXPECT_EQ(0u, owner->locks);
}

TEST_F(TestLockScreenControllerOtherLocker, RearmDroppedWhenTheOwnerGoes)
{
  controller.idle_rearm_wait_ = 300;
  IdleWithALongLockDelay();

  session_manager->unlock_requested.emit();
  owner->Exit();
  Utils::WaitUntilMSec([this] { return dbus_manager->name_state() == DBusManager::NameState::OWNER; });

  Utils::WaitForTimeoutMSec(1200);
  EXPECT_FALSE(controller.blank_window_);
  EXPECT_TRUE(controller.shields_.empty());
}

TEST_F(TestLockScreenControllerOtherLocker, StallRightAfterTheIdleLockWasDueDoesNotLockAheadOfAnUnlock)
{
  lockscreen_settings.lock_delay = 1;
  controller.idle_rearm_wait_ = 60000;
  controller.idle_stage_late_ = 200 * 1000;

  session_manager->presence_status_changed.emit(true);
  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 1; });

  // Runs in the pass in which the idle lock becomes due, and holds the loop there.
  Queue([this] {
    HoldTheLoop(400);
    Queue([this] { session_manager->unlock_requested.emit(); });
  });
  HoldTheLoop(2100);

  Utils::WaitForTimeoutMSec(1500);
  EXPECT_EQ(0u, owner->locks);
}

TEST_F(TestLockScreenControllerOtherLocker, IdleLockHeldBackByStallsLocksInTheEnd)
{
  lockscreen_settings.lock_delay = 1;
  controller.idle_stage_late_ = 200 * 1000;
  unsigned stalls = 0;
  unsigned stalls_at_lock = 0;
  unsigned prompts = 0;

  ON_CALL(*session_manager, PromptLockScreen()).WillByDefault(Invoke([&] {
    ++prompts;
    stalls_at_lock = stalls;
    session_manager->prompt_lock_requested.emit();
  }));

  session_manager->presence_status_changed.emit(true);
  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 1; });

  std::function<void()> stall = [&] {
    ++stalls;
    HoldTheLoop(300);
    if (stalls < 6)
      Queue(stall);
  };
  Queue(stall);
  HoldTheLoop(2100);

  Utils::WaitUntilMSec([&prompts] { return prompts == 1; }, true, 5000);
  EXPECT_EQ(1u, prompts);
  // Held back three times, then it locks although it is late again.
  EXPECT_EQ(4u, stalls_at_lock);
  Utils::WaitUntilMSec([&stalls] { return stalls == 6; }, true, 3000);
  Utils::WaitForTimeoutMSec(300);
  EXPECT_EQ(1u, prompts);
}

TEST_F(TestLockScreenControllerOtherLocker, IdleIsIgnoredWhileTheSessionIsLocked)
{
  SetLogindLockedHint(true);
  Utils::WaitUntilMSec([this] { return owner->locks == 1; });

  session_manager->presence_status_changed.emit(true);

  Utils::WaitForTimeoutMSec(300);
  EXPECT_TRUE(owner->set_active.empty());
  EXPECT_EQ(1u, owner->locks);
}

TEST_F(TestLockScreenControllerOtherLocker, LockedSessionIsLockedThroughTheOwner)
{
  SetLogindLockedHint(true);
  Utils::WaitUntilMSec([this] { return owner->locks == 1; });
  EXPECT_EQ(1u, owner->locks);
  EXPECT_TRUE(controller.shields_.empty());
}

TEST_F(TestLockScreenControllerOtherLocker, UnlockedSessionIsNotLockedThroughTheOwner)
{
  SetLogindLockedHint(false);

  Utils::WaitForTimeoutMSec(300);
  EXPECT_EQ(0u, owner->locks);
}

TEST_F(TestLockScreenControllerOtherLocker, LegacyIdleBlanksAndLocks)
{
  lockscreen_settings.use_legacy = true;

  session_manager->presence_status_changed.emit(true);
  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 1; });
  Utils::WaitUntilMSec([this] { return owner->locks == 1; }, true, 2000);
  EXPECT_EQ(1u, owner->locks);
  EXPECT_FALSE(controller.blank_window_);
}

TEST_F(TestLockScreenControllerOtherLocker, SuspendIsLeftToTheOwner)
{
  EXPECT_CALL(*session_manager, PromptLockScreen()).Times(0);

  controller.suspend_inhibitor_manager_->about_to_suspend.emit();

  Utils::WaitForTimeoutMSec(300);
  EXPECT_FALSE(controller.IsPaintInhibited());
  EXPECT_EQ(0u, owner->locks);
  EXPECT_TRUE(controller.shields_.empty());
}

TEST_F(TestLockScreenControllerOtherLocker, LogindLockIsLeftToTheOwner)
{
  EXPECT_CALL(*session_manager, PromptLockScreen()).Times(0);

  session_manager->logind_lock_requested.emit();

  Utils::WaitForTimeoutMSec(300);
  EXPECT_EQ(0u, owner->locks);
  EXPECT_TRUE(controller.shields_.empty());
}

TEST_F(TestLockScreenControllerOtherLocker, LockRequestsAreForwardedOnce)
{
  session_manager->lock_requested.emit();
  Utils::WaitUntilMSec([this] { return owner->locks == 1; });

  session_manager->prompt_lock_requested.emit();
  Utils::WaitUntilMSec([this] { return owner->locks == 2; });

  Utils::WaitForTimeoutMSec(200);
  EXPECT_EQ(2u, owner->locks);
  EXPECT_TRUE(controller.shields_.empty());
  EXPECT_FALSE(controller.blank_window_);
}

TEST_F(TestLockScreenControllerOtherLocker, ScreenSaverActivationIsForwarded)
{
  session_manager->screensaver_requested.emit(true);
  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 1; });
  EXPECT_TRUE(owner->set_active[0]);

  Utils::WaitForTimeoutMSec(200);
  EXPECT_FALSE(controller.blank_window_);
}

TEST_F(TestLockScreenControllerOtherLocker, UnityLocksItselfOnceTheOwnerExits)
{
  owner->Exit();
  Utils::WaitUntilMSec([this] { return dbus_manager->name_state() == DBusManager::NameState::OWNER; });

  session_manager->lock_requested.emit();
  Utils::WaitUntilMSec([this] { return controller.shields_.size() == 1; });
  EXPECT_EQ(1u, controller.shields_.size());
}

TEST_F(TestLockScreenControllerOtherLocker, TakeoverWhileLockedLocks)
{
  SetLogindLockedHint(true);

  owner->Exit();
  Utils::WaitUntilMSec([this] { return controller.shields_.size() == 1; });
  EXPECT_EQ(1u, controller.shields_.size());
}

TEST_F(TestLockScreenControllerOtherLocker, TakeoverBeforeTheSessionIsKnownLocks)
{
  owner->Exit();
  Utils::WaitUntilMSec([this] { return dbus_manager->name_state() == DBusManager::NameState::OWNER; });
  Utils::WaitForTimeoutMSec(100);
  EXPECT_TRUE(controller.shields_.empty());

  SetLogindLockedHint(true);
  Utils::WaitUntilMSec([this] { return controller.shields_.size() == 1; });
  EXPECT_EQ(1u, controller.shields_.size());
}

TEST_F(TestLockScreenControllerOtherLocker, TakeoverWhileUnlockedDoesNotLock)
{
  SetLogindLockedHint(false);

  owner->Exit();
  Utils::WaitUntilMSec([this] { return dbus_manager->name_state() == DBusManager::NameState::OWNER; });
  Utils::WaitForTimeoutMSec(200);
  EXPECT_TRUE(controller.shields_.empty());
}

TEST_F(TestLockScreenControllerOtherLocker, LogindLockWhileUnknownIsReplayed)
{
  owner->Exit();
  lockscreen_settings.use_legacy = true;
  lockscreen_settings.use_legacy = false;
  ASSERT_EQ(DBusManager::NameState::UNKNOWN, dbus_manager->name_state());

  session_manager->logind_lock_requested.emit();
  Utils::WaitUntilMSec([this] { return controller.shields_.size() == 1; });
  EXPECT_EQ(1u, controller.shields_.size());
}

TEST_F(TestLockScreenControllerOtherLocker, LogindUnlockWhileUnknownDropsTheLock)
{
  owner->Exit();
  lockscreen_settings.use_legacy = true;
  lockscreen_settings.use_legacy = false;
  ASSERT_EQ(DBusManager::NameState::UNKNOWN, dbus_manager->name_state());

  session_manager->logind_lock_requested.emit();
  session_manager->unlock_requested.emit();
  Utils::WaitUntilMSec([this] { return dbus_manager->name_state() == DBusManager::NameState::OWNER; });

  Utils::WaitForTimeoutMSec(200);
  EXPECT_TRUE(controller.shields_.empty());
}

TEST_F(TestLockScreenControllerOtherLocker, LockWhileUnknownIsForwardedToTheOwner)
{
  lockscreen_settings.use_legacy = true;
  lockscreen_settings.use_legacy = false;
  ASSERT_EQ(DBusManager::NameState::UNKNOWN, dbus_manager->name_state());

  session_manager->prompt_lock_requested.emit();
  Utils::WaitUntilMSec([this] { return owner->locks == 1; });
  EXPECT_EQ(1u, owner->locks);
  EXPECT_TRUE(controller.shields_.empty());
}

TEST_F(TestLockScreenControllerOtherLocker, ScreenSaverActivationWhileUnknownIsReplayed)
{
  lockscreen_settings.use_legacy = true;
  lockscreen_settings.use_legacy = false;
  ASSERT_EQ(DBusManager::NameState::UNKNOWN, dbus_manager->name_state());

  session_manager->screensaver_requested.emit(true);
  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 1; });
  EXPECT_FALSE(controller.blank_window_);
}


// Unity owns org.gnome.Test.ScreenSaver; another screen locker replaces it.
struct TestLockScreenControllerReplaced : Test
{
  TestLockScreenControllerReplaced()
    : animation_controller(tick_source)
    , session_manager(std::make_shared<NiceMock<session::MockManager>>())
    , key_grabber(std::make_shared<key::MockGrabber::Nice>())
    , dbus_manager(std::make_shared<TestLockScreenControllerOtherLocker::TestDBusManager>(session_manager))
    , systemd_wrapper(std::make_shared<SystemdWrapper>())
    , upstart_wrapper(std::make_shared<UpstartWrapper>())
    , shield_factory(std::make_shared<ShieldFactoryMock>())
    , controller(dbus_manager, session_manager, key_grabber, systemd_wrapper, upstart_wrapper, shield_factory)
    , locked_hint(false)
    , logind_session_ready(false)
    , wrote_locked_hint(false)
  {
    lockscreen_settings.lock_on_blank = true;
    lockscreen_settings.lock_delay = 0;

    session_manager->logind_locked_hint.SetGetterFunction([this] { return locked_hint; });
    session_manager->logind_session_ready.SetGetterFunction([this] { return logind_session_ready; });
    session_manager->wrote_locked_hint.SetGetterFunction([this] { return wrote_locked_hint; });

    Utils::WaitUntilMSec([this] { return dbus_manager->name_state() == DBusManager::NameState::OWNER; });
  }

  void Replace()
  {
    owner = std::make_shared<MockScreenSaverOwner>("org.gnome.Test.ScreenSaver", G_BUS_NAME_OWNER_FLAGS_REPLACE);
    Utils::WaitUntilMSec([this] { return dbus_manager->name_state() == DBusManager::NameState::OTHER; });
  }

  void OwnerWritesLockedHint()
  {
    locked_hint = true;
    session_manager->logind_locked_hint.changed.emit(true);
  }

  // Unity's lock stays pending while something else holds the screen grab.
  void StartPendingLock()
  {
    wm->SetScreenGrabbed(true);
    session_manager->lock_requested.emit();
    Utils::WaitForTimeoutMSec(100);
    ASSERT_TRUE(controller.shields_.empty());
  }

  nux::NuxTimerTickSource tick_source;
  nux::animation::AnimationController animation_controller;

  MockUScreen uscreen;
  unity::input::Monitor im;
  unity::dash::Style dash_style;
  unity::panel::Style panel_style;
  unity::lockscreen::Settings lockscreen_settings;
  testwrapper::StandaloneWM wm;
  MockScreenSaverOwner::Ptr owner;
  session::MockManager::Ptr session_manager;
  key::MockGrabber::Ptr key_grabber;
  DBusManager::Ptr dbus_manager;
  unity::SystemdWrapper::Ptr systemd_wrapper;
  unity::UpstartWrapper::Ptr upstart_wrapper;

  ShieldFactoryMock::Ptr shield_factory;
  TestLockScreenController::ControllerWrap controller;
  bool locked_hint;
  bool logind_session_ready;
  bool wrote_locked_hint;
};

TEST_F(TestLockScreenControllerReplaced, LockedUnityKeepsItsShields)
{
  session_manager->lock_requested.emit();
  Utils::WaitUntilMSec([this] { return controller.shields_.size() == 1; });

  Replace();

  Utils::WaitForTimeoutMSec(300);
  EXPECT_EQ(1u, controller.shields_.size());
  EXPECT_EQ(0u, owner->locks);
}

TEST_F(TestLockScreenControllerReplaced, UnlockOfUnitysOwnLockIsNotFollowedByABlank)
{
  controller.idle_rearm_wait_ = 200;

  session_manager->lock_requested.emit();
  Utils::WaitUntilMSec([this] { return controller.shields_.size() == 1; });
  tick_source.tick(LOCK_ANIMATION_DURATION);
  Replace();

  // Longer than Unity waits before it blanks a screen it has just locked.
  Utils::WaitForTimeoutMSec(3200);

  session_manager->unlock_requested.emit();
  tick_source.tick(2 * LOCK_ANIMATION_DURATION);

  Utils::WaitForTimeoutMSec(1200);
  EXPECT_TRUE(owner->set_active.empty());
  EXPECT_EQ(0u, owner->locks);
}

TEST_F(TestLockScreenControllerReplaced, UnlockWithoutAnotherLockerIsNotFollowedByABlank)
{
  controller.idle_rearm_wait_ = 200;

  session_manager->presence_status_changed.emit(true);
  ASSERT_TRUE(controller.blank_window_);
  session_manager->unlock_requested.emit();
  ASSERT_FALSE(controller.blank_window_);

  Utils::WaitForTimeoutMSec(1200);
  EXPECT_FALSE(controller.blank_window_);
  EXPECT_TRUE(controller.shields_.empty());
}

TEST_F(TestLockScreenControllerReplaced, RearmDoesNothingOnceLegacyModeIsOff)
{
  controller.idle_rearm_wait_ = 200;
  EXPECT_CALL(*session_manager, PromptLockScreen()).Times(0);

  session_manager->presence_status_changed.emit(true);
  ASSERT_TRUE(controller.blank_window_);

  lockscreen_settings.use_legacy = true;
  session_manager->unlock_requested.emit();
  ASSERT_FALSE(controller.blank_window_);
  lockscreen_settings.use_legacy = false;

  Utils::WaitForTimeoutMSec(1200);
  EXPECT_FALSE(controller.blank_window_);
  EXPECT_TRUE(controller.shields_.empty());
}

TEST_F(TestLockScreenControllerReplaced, LockedUnityForwardsNothing)
{
  session_manager->lock_requested.emit();
  Utils::WaitUntilMSec([this] { return controller.shields_.size() == 1; });
  Replace();

  session_manager->lock_requested.emit();
  session_manager->prompt_lock_requested.emit();
  session_manager->presence_status_changed.emit(true);

  Utils::WaitForTimeoutMSec(300);
  EXPECT_EQ(0u, owner->locks);
  EXPECT_TRUE(owner->set_active.empty());
  EXPECT_EQ(1u, controller.shields_.size());
}

// Only a LockedHint change that comes after the forwarded Lock confirms it,
// never the value the hint had when Unity forwarded it.
TEST_F(TestLockScreenControllerReplaced, PendingLockBecomesTheOwnersLock)
{
  StartPendingLock();
  Replace();
  Utils::WaitUntilMSec([this] { return owner->locks == 1; });
  EXPECT_EQ(1u, owner->locks);

  wm->SetScreenGrabbed(false);
  Utils::WaitForTimeoutMSec(300);
  EXPECT_TRUE(controller.shields_.empty());

  OwnerWritesLockedHint();
  Utils::WaitForTimeoutMSec(2500);
  EXPECT_TRUE(controller.shields_.empty());
  EXPECT_FALSE(controller.blank_window_);
  EXPECT_EQ(1u, owner->locks);
}

TEST_F(TestLockScreenControllerReplaced, BlankWithoutLockDoesNotConfirm)
{
  StartPendingLock();
  Replace();
  Utils::WaitUntilMSec([this] { return owner->locks == 1; });
  wm->SetScreenGrabbed(false);

  owner->EmitActiveChanged(true);

  Utils::WaitUntilMSec([this] { return controller.shields_.size() == 1; }, true, 3000);
  EXPECT_EQ(1u, controller.shields_.size());
}

TEST_F(TestLockScreenControllerReplaced, ActiveOwnerConfirmsWithTheHint)
{
  StartPendingLock();
  Replace();
  owner->EmitActiveChanged(true);
  Utils::WaitUntilMSec([this] { return owner->locks == 1; });
  wm->SetScreenGrabbed(false);

  OwnerWritesLockedHint();
  Utils::WaitForTimeoutMSec(2500);
  EXPECT_TRUE(controller.shields_.empty());
}

TEST_F(TestLockScreenControllerReplaced, OwnerExitingBeforeConfirmingLeavesUnitysLock)
{
  StartPendingLock();
  Replace();
  Utils::WaitUntilMSec([this] { return owner->locks == 1; });

  owner->Exit();
  Utils::WaitUntilMSec([this] { return dbus_manager->name_state() == DBusManager::NameState::OWNER; });
  wm->SetScreenGrabbed(false);

  Utils::WaitUntilMSec([this] { return controller.shields_.size() == 1; });
  EXPECT_EQ(1u, controller.shields_.size());
}

TEST_F(TestLockScreenControllerReplaced, LegacyWhileLockIsPendingLocks)
{
  StartPendingLock();
  lockscreen_settings.use_legacy = true;
  ASSERT_EQ(DBusManager::NameState::OTHER, dbus_manager->name_state());
  wm->SetScreenGrabbed(false);

  Utils::WaitUntilMSec([this] { return controller.shields_.size() == 1; }, true, 3000);
  EXPECT_EQ(1u, controller.shields_.size());
}

TEST_F(TestLockScreenControllerReplaced, OwnHintIsNotForwarded)
{
  locked_hint = true;
  wrote_locked_hint = true;
  logind_session_ready = true;

  Replace();

  Utils::WaitForTimeoutMSec(300);
  EXPECT_EQ(0u, owner->locks);
}

// The session manager is asked before an idle message is acted on, and the
// test decides when and what it answers.
struct TestLockScreenControllerAsks : TestLockScreenControllerOtherLocker
{
  TestLockScreenControllerAsks()
  {
    lockscreen_settings.lock_delay = 0;
    ON_CALL(*session_manager, QueryPresenceIdle(_)).WillByDefault(Invoke([this] (session::Manager::PresenceAnswerCallback const& cb) {
      questions.push_back(cb);
    }));
  }

  void WaitForQuestions(unsigned count, unsigned msec = 1000)
  {
    Utils::WaitUntilMSec([this, count] { return questions.size() >= count; }, true, msec);
    ASSERT_EQ(count, questions.size());
  }

  void Settle(unsigned msec = 300)
  {
    Utils::WaitForTimeoutMSec(msec);
  }

  // The answer to question number index (from 0). A question that was never
  // asked is a failure of the test, not an access out of range.
  void Answer(unsigned index, session::PresenceAnswer answer)
  {
    if (index >= questions.size())
    {
      ADD_FAILURE() << "question " << index << " was not asked (" << questions.size() << " asked)";
      return;
    }

    questions[index](answer);
  }

  std::vector<session::Manager::PresenceAnswerCallback> questions;
};

TEST_F(TestLockScreenControllerAsks, IdleBlanksOnlyOnTheAnswerIdle)
{
  session_manager->presence_status_changed.emit(true);
  WaitForQuestions(1);
  Settle();
  EXPECT_TRUE(owner->set_active.empty());
  EXPECT_EQ(0u, owner->locks);

  Answer(0, session::PresenceAnswer::IDLE);
  Utils::WaitUntilMSec([this] { return owner->locks == 1; }, true, 1500);
  ASSERT_EQ(1u, owner->set_active.size());
  EXPECT_TRUE(owner->set_active[0]);
  EXPECT_EQ(1u, owner->locks);
  EXPECT_EQ(1u, questions.size());
}

TEST_F(TestLockScreenControllerAsks, AnswerNotIdleBlanksNothing)
{
  session_manager->presence_status_changed.emit(true);
  WaitForQuestions(1);

  Answer(0, session::PresenceAnswer::NOT_IDLE);
  Settle(600);
  EXPECT_TRUE(owner->set_active.empty());
  EXPECT_EQ(0u, owner->locks);
  EXPECT_EQ(1u, questions.size());
}

// Fails closed, but not on the first "no answer": a loop that stood for longer
// than the call's timeout gives one although the reply is there.
TEST_F(TestLockScreenControllerAsks, NoAnswerFourTimesArmsAsBefore)
{
  session_manager->presence_status_changed.emit(true);

  for (unsigned round = 0; round < 3; ++round)
  {
    WaitForQuestions(round + 1);
    Answer(round, session::PresenceAnswer::NO_ANSWER);
    EXPECT_TRUE(owner->set_active.empty());
  }

  WaitForQuestions(4);
  Answer(3, session::PresenceAnswer::NO_ANSWER);
  Utils::WaitUntilMSec([this] { return owner->locks == 1; }, true, 1500);
  EXPECT_EQ(1u, owner->set_active.size());
  EXPECT_EQ(1u, owner->locks);
  EXPECT_EQ(4u, questions.size());
}

TEST_F(TestLockScreenControllerAsks, NoAnswerThenNotIdleBlanksNothing)
{
  session_manager->presence_status_changed.emit(true);
  WaitForQuestions(1);
  Answer(0, session::PresenceAnswer::NO_ANSWER);
  WaitForQuestions(2);

  Answer(1, session::PresenceAnswer::NOT_IDLE);
  Settle(600);
  EXPECT_TRUE(owner->set_active.empty());
  EXPECT_EQ(0u, owner->locks);
  EXPECT_EQ(2u, questions.size());
}

TEST_F(TestLockScreenControllerAsks, NoAnswerThenIdleArms)
{
  session_manager->presence_status_changed.emit(true);
  WaitForQuestions(1);
  Answer(0, session::PresenceAnswer::NO_ANSWER);
  WaitForQuestions(2);

  Answer(1, session::PresenceAnswer::IDLE);
  Utils::WaitUntilMSec([this] { return owner->locks == 1; }, true, 1500);
  EXPECT_EQ(1u, owner->set_active.size());
  EXPECT_EQ(1u, owner->locks);
}

TEST_F(TestLockScreenControllerAsks, AnswerAfterNoLongerIdleIsIgnored)
{
  session_manager->presence_status_changed.emit(true);
  WaitForQuestions(1);
  session_manager->presence_status_changed.emit(false);

  Answer(0, session::PresenceAnswer::IDLE);
  Settle(600);
  EXPECT_TRUE(owner->set_active.empty());
  EXPECT_EQ(0u, owner->locks);
  EXPECT_EQ(1u, questions.size());
}

TEST_F(TestLockScreenControllerAsks, AnswerAfterALockIsIgnored)
{
  session_manager->presence_status_changed.emit(true);
  WaitForQuestions(1);
  locked_hint = true;
  session_manager->logind_locked_hint.changed.emit(true);

  Answer(0, session::PresenceAnswer::IDLE);
  Settle(600);
  EXPECT_TRUE(owner->set_active.empty());
  EXPECT_EQ(0u, owner->locks);
}

TEST_F(TestLockScreenControllerAsks, IdleInsideTheSettleTimeAfterAnUnlockWaitsForItsEnd)
{
  controller.idle_settle_ = 500;
  controller.idle_rearm_wait_ = 60000;

  session_manager->unlock_requested.emit();
  session_manager->presence_status_changed.emit(true);

  Settle(250);
  EXPECT_TRUE(questions.empty());
  EXPECT_TRUE(owner->set_active.empty());

  WaitForQuestions(1, 1500);
  EXPECT_TRUE(owner->set_active.empty());

  Answer(0, session::PresenceAnswer::NOT_IDLE);
  Settle(400);
  EXPECT_TRUE(owner->set_active.empty());
  EXPECT_EQ(0u, owner->locks);
}

TEST_F(TestLockScreenControllerAsks, IdleInsideTheSettleTimeAfterAnUnlockLocksWhenStillIdleAtItsEnd)
{
  controller.idle_settle_ = 300;
  controller.idle_rearm_wait_ = 60000;

  session_manager->unlock_requested.emit();
  session_manager->presence_status_changed.emit(true);
  WaitForQuestions(1, 1500);

  Answer(0, session::PresenceAnswer::IDLE);
  Utils::WaitUntilMSec([this] { return owner->locks == 1; }, true, 1500);
  EXPECT_EQ(1u, owner->set_active.size());
  EXPECT_EQ(1u, owner->locks);
}

TEST_F(TestLockScreenControllerAsks, IdleInsideTheSettleTimeAfterTheSessionIsShownWaitsForItsEnd)
{
  controller.idle_settle_ = 500;

  session_manager->is_session_active.changed.emit(true);
  session_manager->presence_status_changed.emit(true);

  Settle(250);
  EXPECT_TRUE(questions.empty());
  EXPECT_TRUE(owner->set_active.empty());

  WaitForQuestions(1, 1500);
  Answer(0, session::PresenceAnswer::NOT_IDLE);
  Settle(400);
  EXPECT_TRUE(owner->set_active.empty());
}

TEST_F(TestLockScreenControllerAsks, TheSettleTimeIsCountedFromTheLastReturn)
{
  // Wide margins: with 500 ms this test failed by chance on a busy machine.
  controller.idle_settle_ = 1200;

  session_manager->is_session_active.changed.emit(true);
  session_manager->presence_status_changed.emit(true);
  Settle(600);
  session_manager->is_session_active.changed.emit(false);
  session_manager->is_session_active.changed.emit(true);

  // 1400 ms after the first return, 800 ms after the second.
  Settle(800);
  EXPECT_TRUE(questions.empty());
  WaitForQuestions(1, 2500);
}

// The order the first design lost: the old idle is handled and asked about,
// then the session is seen shown again; the answer is void, and a user who is
// really away must still get the lock.
TEST_F(TestLockScreenControllerAsks, AQuestionVoidedByTheReturnIsAskedAgainAtTheSettleEnd)
{
  controller.idle_settle_ = 300;

  session_manager->presence_status_changed.emit(true);
  WaitForQuestions(1);
  session_manager->is_session_active.changed.emit(true);

  Answer(0, session::PresenceAnswer::IDLE);
  Settle(150);
  EXPECT_TRUE(owner->set_active.empty());

  WaitForQuestions(2, 1500);
  Answer(1, session::PresenceAnswer::IDLE);
  Utils::WaitUntilMSec([this] { return owner->locks == 1; }, true, 1500);
  EXPECT_EQ(1u, owner->set_active.size());
  EXPECT_EQ(1u, owner->locks);
}

TEST_F(TestLockScreenControllerAsks, AQuestionVoidedByAnUnlockIsAskedAgainByTheRearm)
{
  controller.idle_settle_ = 100;
  controller.idle_rearm_wait_ = 300;

  session_manager->presence_status_changed.emit(true);
  WaitForQuestions(1);
  session_manager->unlock_requested.emit();

  Answer(0, session::PresenceAnswer::IDLE);
  Settle(150);
  EXPECT_TRUE(owner->set_active.empty());

  WaitForQuestions(2, 2000);
  Answer(1, session::PresenceAnswer::IDLE);
  Utils::WaitUntilMSec([this] { return owner->locks == 1; }, true, 1500);
  EXPECT_EQ(1u, owner->set_active.size());
  EXPECT_EQ(1u, owner->locks);
}

TEST_F(TestLockScreenControllerAsks, NothingIsAskedWhileTheSessionIsNotShown)
{
  controller.idle_settle_ = 800;

  session_manager->is_session_active.changed.emit(false);
  session_manager->presence_status_changed.emit(true);
  Settle(500);
  EXPECT_TRUE(questions.empty());
  EXPECT_TRUE(owner->set_active.empty());

  // A wide margin: this check failed once with 100 ms of a 200 ms settle time
  // on a busy machine.
  session_manager->is_session_active.changed.emit(true);
  Settle(200);
  EXPECT_TRUE(questions.empty());
  WaitForQuestions(1, 2500);
}

TEST_F(TestLockScreenControllerAsks, AnswerAfterTheSessionWasHiddenIsIgnored)
{
  session_manager->presence_status_changed.emit(true);
  WaitForQuestions(1);
  session_manager->is_session_active.changed.emit(false);

  Answer(0, session::PresenceAnswer::IDLE);
  Settle(600);
  EXPECT_TRUE(owner->set_active.empty());
  EXPECT_EQ(0u, owner->locks);
  EXPECT_EQ(1u, questions.size());
}

TEST_F(TestLockScreenControllerAsks, ALateIdleAnswerIsAskedAgain)
{
  controller.idle_answer_late_ = 100 * 1000;

  session_manager->presence_status_changed.emit(true);
  WaitForQuestions(1);
  HoldTheLoop(250);

  Answer(0, session::PresenceAnswer::IDLE);
  WaitForQuestions(2);
  EXPECT_TRUE(owner->set_active.empty());

  Answer(1, session::PresenceAnswer::IDLE);
  Utils::WaitUntilMSec([this] { return owner->locks == 1; }, true, 1500);
  EXPECT_EQ(1u, owner->set_active.size());
  EXPECT_EQ(2u, questions.size());
}

TEST_F(TestLockScreenControllerAsks, ALateNotIdleAnswerIsFinal)
{
  controller.idle_answer_late_ = 100 * 1000;

  session_manager->presence_status_changed.emit(true);
  WaitForQuestions(1);
  HoldTheLoop(250);

  Answer(0, session::PresenceAnswer::NOT_IDLE);
  Settle(500);
  EXPECT_EQ(1u, questions.size());
  EXPECT_TRUE(owner->set_active.empty());
  EXPECT_EQ(0u, owner->locks);
}

TEST_F(TestLockScreenControllerAsks, LateIdleAnswersArmAfterThreeMoreRounds)
{
  controller.idle_answer_late_ = 50 * 1000;

  session_manager->presence_status_changed.emit(true);

  for (unsigned round = 0; round < 3; ++round)
  {
    WaitForQuestions(round + 1);
    HoldTheLoop(120);
    Answer(round, session::PresenceAnswer::IDLE);
    EXPECT_TRUE(owner->set_active.empty());
  }

  WaitForQuestions(4);
  HoldTheLoop(120);
  Answer(3, session::PresenceAnswer::IDLE);
  Utils::WaitUntilMSec([this] { return owner->locks == 1; }, true, 1500);
  EXPECT_EQ(1u, owner->set_active.size());
  EXPECT_EQ(4u, questions.size());
}

TEST_F(TestLockScreenControllerAsks, TheRearmAfterAnUnlockAsksAndNotIdleBlanksNothing)
{
  controller.idle_settle_ = 100;
  controller.idle_rearm_wait_ = 300;

  session_manager->presence_status_changed.emit(true);
  WaitForQuestions(1);
  Answer(0, session::PresenceAnswer::IDLE);
  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 1; });
  lockscreen_settings.lock_delay = 60;

  session_manager->unlock_requested.emit();
  WaitForQuestions(2, 2000);
  Answer(1, session::PresenceAnswer::NOT_IDLE);
  Settle(500);
  EXPECT_EQ(1u, owner->set_active.size());
}

TEST_F(TestLockScreenControllerAsks, AnArmedLockIsNotAskedAboutAgainWhenTheSessionIsShown)
{
  controller.idle_settle_ = 200;
  controller.idle_armed_recent_ = 100 * 1000;
  lockscreen_settings.lock_delay = 60;

  session_manager->presence_status_changed.emit(true);
  WaitForQuestions(1);
  Answer(0, session::PresenceAnswer::IDLE);
  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 1; });

  Settle(250);
  session_manager->is_session_active.changed.emit(false);
  session_manager->is_session_active.changed.emit(true);
  Settle(700);
  EXPECT_EQ(1u, questions.size());
  EXPECT_EQ(1u, owner->set_active.size());
}

// The locker un-blanked, on the user's input or at an unlock: unity does not
// blank again at once (the session manager has not yet noticed), and asks at
// the end of a settle time, so that a session that stays idle is not lost.
TEST_F(TestLockScreenControllerAsks, TheLockersUnblankStartsASettleTimeAndAQuestionAtItsEnd)
{
  controller.idle_settle_ = 400;
  lockscreen_settings.lock_delay = 60;

  session_manager->presence_status_changed.emit(true);
  WaitForQuestions(1);
  Answer(0, session::PresenceAnswer::IDLE);
  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 1; });

  owner->EmitActiveChanged(true);
  owner->EmitActiveChanged(false);
  Settle(200);
  EXPECT_EQ(1u, questions.size());
  EXPECT_EQ(1u, owner->set_active.size());

  WaitForQuestions(2, 1500);
  Answer(1, session::PresenceAnswer::NOT_IDLE);
  Settle(400);
  EXPECT_EQ(1u, owner->set_active.size());
  EXPECT_EQ(0u, owner->locks);
}

TEST_F(TestLockScreenControllerAsks, TheLockersUnblankAndStillIdleAtTheSettleEndBlanksAgain)
{
  controller.idle_settle_ = 300;
  lockscreen_settings.lock_delay = 60;

  session_manager->presence_status_changed.emit(true);
  WaitForQuestions(1);
  Answer(0, session::PresenceAnswer::IDLE);
  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 1; });

  owner->EmitActiveChanged(true);
  owner->EmitActiveChanged(false);
  WaitForQuestions(2, 1500);
  Answer(1, session::PresenceAnswer::IDLE);
  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 2; });
  EXPECT_EQ(2u, owner->set_active.size());
}

// An unlock at the greeter: unity sees the unlock and the session shown again.
// If the session manager stays idle there is one arming, not two.
TEST_F(TestLockScreenControllerAsks, UnlockAndShownAgainWithTheSessionManagerStayingIdleArmsOnce)
{
  controller.idle_settle_ = 200;
  controller.idle_rearm_wait_ = 500;
  lockscreen_settings.lock_delay = 60;

  session_manager->presence_status_changed.emit(true);
  WaitForQuestions(1);
  Answer(0, session::PresenceAnswer::NOT_IDLE);

  session_manager->unlock_requested.emit();
  session_manager->is_session_active.changed.emit(true);

  WaitForQuestions(2, 1500);
  Answer(1, session::PresenceAnswer::IDLE);
  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 1; });

  Settle(1200);
  for (unsigned i = 2; i < questions.size(); ++i)
    Answer(i, session::PresenceAnswer::IDLE);

  Settle(400);
  EXPECT_EQ(1u, owner->set_active.size());
}

// The question of the settle end and the question of the re-arm are both on
// their way when the answers come: still one arming.
TEST_F(TestLockScreenControllerAsks, TwoQuestionsOnTheirWayAfterAnUnlockArmOnce)
{
  controller.idle_settle_ = 200;
  controller.idle_rearm_wait_ = 500;
  lockscreen_settings.lock_delay = 60;

  session_manager->presence_status_changed.emit(true);
  WaitForQuestions(1);
  Answer(0, session::PresenceAnswer::NOT_IDLE);

  session_manager->unlock_requested.emit();
  session_manager->is_session_active.changed.emit(true);

  WaitForQuestions(2, 1500);
  WaitForQuestions(3, 2500);
  Answer(1, session::PresenceAnswer::IDLE);
  Answer(2, session::PresenceAnswer::IDLE);

  Utils::WaitUntilMSec([this] { return owner->set_active.size() >= 1; });
  Settle(400);
  EXPECT_EQ(1u, owner->set_active.size());
  EXPECT_EQ(3u, questions.size());
}

// The answer is handled, and unity arms, before it learns that the session
// had just been shown: that lock is dropped and asked about at the settle end.
TEST_F(TestLockScreenControllerAsks, ALockArmedJustBeforeTheReturnWasSeenIsDroppedAndAskedAboutAgain)
{
  controller.idle_settle_ = 300;
  lockscreen_settings.lock_delay = 1;

  session_manager->presence_status_changed.emit(true);
  WaitForQuestions(1);
  Answer(0, session::PresenceAnswer::IDLE);
  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 1; });

  session_manager->is_session_active.changed.emit(true);
  Settle(1500);
  EXPECT_EQ(0u, owner->locks);

  ASSERT_EQ(2u, questions.size());
  Answer(1, session::PresenceAnswer::NOT_IDLE);
  Settle(1300);
  EXPECT_EQ(0u, owner->locks);
  EXPECT_EQ(1u, owner->set_active.size());
}

// ... but a lock that was armed long before stays: it was decided on an
// idleness of its own time.
TEST_F(TestLockScreenControllerAsks, ALockArmedLongBeforeTheReturnStays)
{
  controller.idle_settle_ = 300;
  lockscreen_settings.lock_delay = 2;
  controller.idle_armed_recent_ = 200 * 1000;

  session_manager->presence_status_changed.emit(true);
  WaitForQuestions(1);
  Answer(0, session::PresenceAnswer::IDLE);
  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 1; });

  Settle(500);
  session_manager->is_session_active.changed.emit(true);

  Utils::WaitUntilMSec([this] { return owner->locks == 1; }, true, 3000);
  EXPECT_EQ(1u, owner->locks);
  EXPECT_EQ(1u, questions.size());
}

// The re-arm after an unlock falls inside a later settle time: it waits too.
TEST_F(TestLockScreenControllerAsks, TheRearmInsideALaterSettleTimeWaitsForItsEnd)
{
  controller.idle_settle_ = 700;
  controller.idle_rearm_wait_ = 200;

  session_manager->presence_status_changed.emit(true);
  WaitForQuestions(1);
  Answer(0, session::PresenceAnswer::NO_ANSWER);
  WaitForQuestions(2);
  session_manager->unlock_requested.emit();

  Settle(450);
  EXPECT_EQ(2u, questions.size());
  WaitForQuestions(3, 1500);
}

TEST_F(TestLockScreenControllerAsks, TwoIdleMessagesInARowAskTwiceAndArmOnce)
{
  lockscreen_settings.lock_delay = 60;

  session_manager->presence_status_changed.emit(true);
  session_manager->presence_status_changed.emit(true);
  WaitForQuestions(2);

  Answer(0, session::PresenceAnswer::IDLE);
  Answer(1, session::PresenceAnswer::IDLE);
  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 1; });
  Settle(300);
  EXPECT_EQ(1u, owner->set_active.size());
}

TEST_F(TestLockScreenControllerAsks, LockOnBlankOffBlanksOnTheAnswerAndDoesNotLock)
{
  lockscreen_settings.lock_on_blank = false;

  session_manager->presence_status_changed.emit(true);
  WaitForQuestions(1);
  EXPECT_TRUE(owner->set_active.empty());

  Answer(0, session::PresenceAnswer::IDLE);
  Utils::WaitUntilMSec([this] { return owner->set_active.size() == 1; });
  Settle(400);
  EXPECT_EQ(1u, owner->set_active.size());
  EXPECT_EQ(0u, owner->locks);
}

TEST_F(TestLockScreenControllerAsks, AnAnswerAfterTheControllerIsGoneDoesNothing)
{
  session::Manager::PresenceAnswerCallback late;
  {
    TestLockScreenController::ControllerWrap other(dbus_manager, session_manager, key_grabber, systemd_wrapper, upstart_wrapper, shield_factory);
    unsigned before = questions.size();
    session_manager->presence_status_changed.emit(true);
    ASSERT_GT(questions.size(), before);
    late = questions.back();
  }

  late(session::PresenceAnswer::IDLE);
}

TEST_F(TestLockScreenControllerAsks, LegacyModeDoesNotAsk)
{
  EXPECT_CALL(*session_manager, QueryPresenceIdle(_)).Times(0);
  lockscreen_settings.use_legacy = true;

  session_manager->presence_status_changed.emit(true);
  Settle(500);
}

TEST_F(TestLockScreenController, UnitysOwnLockScreenDoesNotAsk)
{
  EXPECT_CALL(*session_manager, QueryPresenceIdle(_)).Times(0);

  session_manager->presence_status_changed.emit(true);
  Utils::WaitForTimeoutMSec(300);
}

// Unity owned the screen saver's name when the session went idle; then another
// locker takes the name. The question is put again, to the session manager,
// and on "idle" the new owner is asked to blank: nothing is left unasked.
TEST_F(TestLockScreenControllerReplaced, AnOwnerChangeWhileIdlePutsTheQuestionAgain)
{
  unsigned asked = 0;
  ON_CALL(*session_manager, QueryPresenceIdle(_)).WillByDefault(Invoke([&asked] (session::Manager::PresenceAnswerCallback const& cb) {
    ++asked;
    cb(session::PresenceAnswer::IDLE);
  }));

  session_manager->presence_status_changed.emit(true);
  Utils::WaitForTimeoutMSec(200);
  EXPECT_EQ(0u, asked);

  Replace();

  Utils::WaitUntilMSec([this] { return !owner->set_active.empty(); }, true, 1500);
  EXPECT_GE(asked, 1u);
  ASSERT_FALSE(owner->set_active.empty());
  EXPECT_TRUE(owner->set_active[0]);
}

} // lockscreen
} // unity
