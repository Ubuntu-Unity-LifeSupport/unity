// -*- Mode: C++; indent-tabs-mode: nil; tab-width: 2 -*-
/*
* Copyright (C) 2013-2014 Canonical Ltd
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

#ifndef UNITY_LOCKSCREEN_CONTROLLER_H
#define UNITY_LOCKSCREEN_CONTROLLER_H

#include <NuxCore/Animation.h>
#include <UnityCore/ConnectionManager.h>
#include <UnityCore/GLibDBusProxy.h>
#include <UnityCore/GLibSource.h>

#include "LockScreenBaseShield.h"
#include "LockScreenShieldFactory.h"
#include "LockScreenAcceleratorController.h"
#include "SuspendInhibitorManager.h"
#include "ScreenSaverDBusManager.h"
#include "UserAuthenticator.h"
#include "unity-shared/BackgroundEffectHelper.h"
#include "unity-shared/SystemdWrapper.h"
#include "unity-shared/UpstartWrapper.h"

namespace unity
{
namespace lockscreen
{

class AbstractUserPromptView;

class Controller : public sigc::trackable
{
public:
  typedef std::shared_ptr<Controller> Ptr;

  Controller(DBusManager::Ptr const&, session::Manager::Ptr const&, key::Grabber::Ptr const&,
             SystemdWrapper::Ptr const& systemd_wrapper = std::make_shared<SystemdWrapper>(),
             UpstartWrapper::Ptr const& upstart_wrapper = std::make_shared<UpstartWrapper>(),
             ShieldFactoryInterface::Ptr const& shield_factory = std::make_shared<ShieldFactory>(),
             bool test_mode = false);

  nux::ROProperty<double> opacity;

  bool IsLocked() const;
  bool HasOpenMenu() const;
  bool IsPaintInhibited() const;
  void MarkBufferHasCleared();
  void OnXEvent(XEvent const&);
  std::vector<Window> LockedShieldInputWindows() const;

private:
  friend class TestLockScreenController;

  void EnsureShields(std::vector<nux::Geometry> const& monitors);
  void EnsureBlankWindow();
  void LockScreen();
  void ShowShields();
  void HideShields();
  void ShowBlankWindow();
  void HideBlankWindow();
  void BlankWindowGrabEnable(bool grab);
  void SimulateActivity();
  void ResetPostLockScreenSaver();
  void SetupPrimaryShieldConnections();
  void ActivatePanel();
  void SyncInhibitor();
  bool IsDelegating() const;
  void CallScreenSaver(std::string const& method, GVariant* parameters = nullptr);
  void LockOnTakeover();
  void ForwardLockOnOther();
  void ForwardPendingLock();
  void OnLogindLockedHintChanged(bool locked);
  enum class IdleStage { LOCK, REARM };
  void ArmDelegatedIdleLock();
  void DropPendingIdleLock(const char* reason);
  void DropIdleRearm(const char* reason);
  void OnSessionUnlocked(const char* reason);
  bool AsksBeforeIdleLock() const;
  void IdleKnowledgeChanged(bool schedule_question);
  void ScheduleIdleQuestion(IdleStage purpose);
  bool IdleLockIsArmed() const;
  void StartIdleSettleTime();
  void AskIdleQuestion(IdleStage purpose, unsigned late_rounds);
  void OnIdleAnswer(unsigned generation, gint64 asked, IdleStage purpose, unsigned late_rounds, session::PresenceAnswer answer);
  void OnSessionActiveChanged(bool active);
  void StartIdleStage(IdleStage stage);
  void QueueIdleStage();
  void RunIdleStage();
  void StartLockGuard();
  void StopLockGuard();
  void RequestLockGuardHandOver();
  void RetryTakeoverGrab();

  void OnNameStateChanged();
  void OnLogindLockRequested();
  void OnLockRequested(bool prompt);
  void OnUnlockRequested();
  void OnPresenceStatusChanged(bool idle);
  void OnScreenSaverActivationRequest(bool activate);
  void OnPrimaryShieldMotion(int x, int y);
  void OnLockScreenInputEvent(XEvent const&);
  void OnBlankWindowInputEvent(XEvent const&);

  void SetRetainOnExit(bool);
  bool IsShieldInputWindow(Window) const;
  void AssertShieldFocus(bool from_focus_out);
  void EnsureFocusLeftShields();
  void InhibitPaint();
  void UninhibitPaint();

  std::vector<nux::ObjectPtr<BaseShield>> shields_;
  nux::ObjectWeakPtr<BaseShield> primary_shield_;
  nux::ObjectWeakPtr<AbstractUserPromptView> prompt_view_;
  nux::ObjectPtr<nux::BaseWindow> blank_window_;

  DBusManager::Ptr dbus_manager_;
  session::Manager::Ptr session_manager_;
  menu::Manager::Ptr menu_manager_;
  key::Grabber::Ptr key_grabber_;
  AcceleratorController::Ptr accelerator_controller_;
  SystemdWrapper::Ptr systemd_wrapper_;
  UpstartWrapper::Ptr upstart_wrapper_;
  ShieldFactoryInterface::Ptr shield_factory_;
  SuspendInhibitorManager::Ptr suspend_inhibitor_manager_;
  UserAuthenticator::Ptr user_authenticator_;

  nux::animation::AnimateValue<double> fade_animator_;
  nux::animation::AnimateValue<double> blank_window_animator_;

  bool test_mode_;
  bool prompt_activation_;
  BlurType old_blur_type_;
  bool is_paint_inhibited_;
  bool buffer_cleared_;
  bool presence_idle_;
  bool owner_was_active_;
  unsigned idle_rearm_wait_;
  gint64 idle_stage_late_;
  IdleStage idle_stage_;
  gint64 idle_stage_created_;
  unsigned idle_stage_late_rounds_;
  unsigned idle_settle_;
  gint64 idle_answer_late_;
  gint64 idle_settle_until_;
  gint64 idle_armed_at_;
  gint64 idle_armed_recent_;
  unsigned idle_generation_;
  bool session_active_;
  std::shared_ptr<bool> idle_alive_;
  bool pending_prompt_lock_;
  bool pending_screensaver_;
  bool lock_on_takeover_;
  bool forward_lock_on_other_;
  bool lock_forwarded_;
  bool takeover_lock_pending_;
  bool lock_taken_over_;
  bool shield_focus_armed_;
  bool shield_focus_capped_;
  unsigned shield_focus_reasserts_;
  gint64 shield_focus_period_start_;
  std::vector<Window> hidden_shield_windows_;
  gint64 last_hand_over_request_;
  std::string lock_guard_unit_;
  glib::Cancellable lock_guard_cancellable_;

  glib::DBusProxy::Ptr owner_proxy_;

  connection::Wrapper uscreen_connection_;
  connection::Wrapper hidden_window_connection_;
  connection::Manager primary_shield_connections_;

  glib::Source::UniquePtr lockscreen_timeout_;
  glib::Source::UniquePtr takeover_grab_timeout_;
  glib::Source::UniquePtr lockscreen_delay_timeout_;
  glib::Source::UniquePtr screensaver_activation_timeout_;
  glib::Source::UniquePtr screensaver_post_lock_timeout_;
  glib::Source::UniquePtr delegated_lock_timeout_;
  glib::Source::UniquePtr idle_rearm_timeout_;
  glib::Source::UniquePtr idle_stage_source_;
  glib::Source::UniquePtr idle_question_timeout_;
  glib::Source::UniquePtr lock_confirm_timeout_;
};

}
}

#endif
