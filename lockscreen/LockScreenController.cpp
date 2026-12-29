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

#include "LockScreenController.h"

#include <UnityCore/DBusIndicators.h>
#include <UnityCore/GLibDBusProxy.h>
#include <NuxCore/Logger.h>

#include "LockScreenAbstractPromptView.h"
#include "LockScreenPromptFactory.h"
#include "LockScreenShield.h"
#include "LockScreenSettings.h"
#include "UserAuthenticatorPam.h"
#include "unity-shared/AnimationUtils.h"
#include "unity-shared/InputMonitor.h"
#include "unity-shared/UnitySettings.h"
#include "unity-shared/UScreen.h"
#include "unity-shared/WindowManager.h"

namespace unity
{
namespace lockscreen
{
namespace
{
const unsigned int IDLE_FADE_DURATION = 10000;
const unsigned int LOCK_FADE_DURATION = 400;
const unsigned int POST_LOCK_SCREENSAVER_WAIT = 2;
const unsigned int LOCK_CONFIRM_TIMEOUT = 2000;
const unsigned int IDLE_REARM_WAIT = 5000;
const gint64 IDLE_STAGE_LATE = G_USEC_PER_SEC;
const unsigned int IDLE_STAGE_MAX_LATE_ROUNDS = 3;
// After the session is shown again or unlocked the session manager needs time
// to notice it: its "no longer idle" came up to 1.6 s after the return and up
// to 1.9 s after logind's Unlock in the measurements.
const unsigned int IDLE_SETTLE = 3000;
const gint64 IDLE_ANSWER_LATE = G_USEC_PER_SEC;
const unsigned int IDLE_ANSWER_MAX_LATE_ROUNDS = 3;
// A lock armed this shortly before unity learns that the session was just
// shown again was armed on an answer from before the return.
const gint64 IDLE_ARMED_RECENT = G_USEC_PER_SEC;
const std::string SYSTEMD_LOCK_TARGET = "unity-screen-locked.target";
const unsigned int TAKEOVER_GRAB_RETRY = 100;
const unsigned int LOCK_GUARD_DISARM_TIMEOUT = 200;
const char* LOCK_GUARD_NAME = "com.canonical.Unity.LockGuard";
const char* LOCK_GUARD_PATH = "/com/canonical/Unity/LockGuard";

std::string LockGuardUnit(std::string const& session_id)
{
  return session_id.empty() ? std::string() : "unity-lock-guard@" + session_id + ".service";
}

void CallSystemdUser(const char* method, std::string const& unit)
{
  GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);

  if (!bus)
    return;

  g_dbus_connection_call(bus, "org.freedesktop.systemd1", "/org/freedesktop/systemd1",
                         "org.freedesktop.systemd1.Manager", method, g_variant_new("(ss)", unit.c_str(), "replace"),
                         nullptr, G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr, nullptr);
  g_object_unref(bus);
}

class BlankWindow : public nux::BaseWindow
{
public:
  BlankWindow() : nux::BaseWindow("UnityScreensaver") {}
  bool AcceptKeyNavFocus() override { return true; }
  bool InspectKeyEvent(unsigned int, unsigned int, const char*) override { return true; };
};

DECLARE_LOGGER(logger, "unity.lockscreen");
}

Controller::Controller(DBusManager::Ptr const& dbus_manager,
                       session::Manager::Ptr const& session_manager,
                       key::Grabber::Ptr const& key_grabber,
                       SystemdWrapper::Ptr const& systemd_wrapper,
                       UpstartWrapper::Ptr const& upstart_wrapper,
                       ShieldFactoryInterface::Ptr const& shield_factory,
                       bool test_mode)
  : opacity([this] { return fade_animator_.GetCurrentValue(); })
  , dbus_manager_(dbus_manager)
  , session_manager_(session_manager)
  , key_grabber_(key_grabber)
  , systemd_wrapper_(systemd_wrapper)
  , upstart_wrapper_(upstart_wrapper)
  , shield_factory_(shield_factory)
  , suspend_inhibitor_manager_(std::make_shared<SuspendInhibitorManager>())
  , user_authenticator_(std::make_shared<UserAuthenticatorPam>())
  , fade_animator_(unity::Settings::Instance().low_gfx() ? 0 : LOCK_FADE_DURATION)
  , blank_window_animator_(IDLE_FADE_DURATION)
  , test_mode_(test_mode)
  , prompt_activation_(false)
  , is_paint_inhibited_(false)
  , buffer_cleared_(true)
  , presence_idle_(false)
  , owner_was_active_(false)
  , idle_rearm_wait_(IDLE_REARM_WAIT)
  , idle_stage_late_(IDLE_STAGE_LATE)
  , idle_stage_(IdleStage::LOCK)
  , idle_stage_created_(0)
  , idle_stage_late_rounds_(0)
  , idle_settle_(IDLE_SETTLE)
  , idle_answer_late_(IDLE_ANSWER_LATE)
  , idle_settle_until_(0)
  , idle_armed_at_(0)
  , idle_armed_recent_(IDLE_ARMED_RECENT)
  , idle_generation_(0)
  , session_active_(true)
  , idle_alive_(std::make_shared<bool>(true))
  , pending_prompt_lock_(false)
  , pending_screensaver_(false)
  , lock_on_takeover_(false)
  , forward_lock_on_other_(false)
  , lock_forwarded_(false)
  , takeover_lock_pending_(false)
  , lock_taken_over_(false)
  , shield_focus_armed_(false)
  , shield_focus_capped_(false)
  , shield_focus_reasserts_(0)
  , shield_focus_period_start_(0)
  , last_hand_over_request_(0)
{
  auto* uscreen = UScreen::GetDefault();
  uscreen_connection_ = uscreen->changed.connect([this] (int, std::vector<nux::Geometry> const& monitors) {
    EnsureShields(monitors);
    EnsureBlankWindow();
    AssertShieldFocus(false);
  });
  uscreen_connection_->block();

  hidden_window_connection_ = nux::GetWindowCompositor().sigHiddenViewWindow.connect([this] (nux::BaseWindow*) {
    // Another view (i.e. the shutdown dialog) might have taken the role of AlwaysOnFront window
    nux::GetWindowCompositor().SetAlwaysOnFrontWindow(primary_shield_.GetPointer());
  });
  hidden_window_connection_->block();

  suspend_inhibitor_manager_->connected.connect(sigc::mem_fun(this, &Controller::SyncInhibitor));
  suspend_inhibitor_manager_->about_to_suspend.connect([this] () {
    if (!IsDelegating() && Settings::Instance().lock_on_suspend())
    {
      InhibitPaint();
      session_manager_->PromptLockScreen();
    }
  });
  suspend_inhibitor_manager_->resumed.connect([this] () {
    UninhibitPaint();
  });

  Settings::Instance().lock_on_suspend.changed.connect(sigc::hide(sigc::mem_fun(this, &Controller::SyncInhibitor)));
  Settings::Instance().use_legacy.changed.connect(sigc::hide(sigc::mem_fun(this, &Controller::SyncInhibitor)));
  unity::Settings::Instance().low_gfx.changed.connect(sigc::track_obj([this] (bool low_gfx) {
    fade_animator_.SetDuration(low_gfx ? 0 : LOCK_FADE_DURATION);
  }, *this));

  dbus_manager_->simulate_activity.connect(sigc::mem_fun(this, &Controller::SimulateActivity));
  dbus_manager_->name_state.changed.connect(sigc::hide(sigc::mem_fun(this, &Controller::OnNameStateChanged)));
  session_manager_->logind_lock_requested.connect(sigc::mem_fun(this, &Controller::OnLogindLockRequested));
  session_manager_->logind_session_ready.changed.connect(sigc::hide(sigc::mem_fun(this, &Controller::LockOnTakeover)));
  session_manager_->logind_session_ready.changed.connect(sigc::hide(sigc::mem_fun(this, &Controller::ForwardLockOnOther)));
  session_manager_->logind_locked_hint.changed.connect(sigc::mem_fun(this, &Controller::OnLogindLockedHintChanged));
  session_manager_->screensaver_requested.connect(sigc::mem_fun(this, &Controller::OnScreenSaverActivationRequest));
  session_manager_->lock_requested.connect(sigc::bind(sigc::mem_fun(this, &Controller::OnLockRequested), false));
  session_manager_->prompt_lock_requested.connect(sigc::bind(sigc::mem_fun(this, &Controller::OnLockRequested), true));
  session_manager_->unlock_requested.connect(sigc::mem_fun(this, &Controller::OnUnlockRequested));
  session_manager_->locked.connect([this] {
    lock_taken_over_ = lock_taken_over_ || takeover_lock_pending_;
    takeover_lock_pending_ = false;
    takeover_grab_timeout_.reset();
    StartLockGuard();
  });
  session_manager_->presence_status_changed.connect(sigc::mem_fun(this, &Controller::OnPresenceStatusChanged));
  session_manager_->is_session_active.changed.connect(sigc::hide(sigc::mem_fun(this, &Controller::SyncInhibitor)));
  session_manager_->is_session_active.changed.connect(sigc::mem_fun(this, &Controller::OnSessionActiveChanged));

  fade_animator_.updated.connect([this](double value) {
    std::for_each(shields_.begin(), shields_.end(), [value](nux::ObjectPtr<Shield> const& shield) {
      shield->SetOpacity(value);
    });

    opacity.changed.emit(value);
  });

  fade_animator_.finished.connect([this] {
    SyncInhibitor();

    if (animation::GetDirection(fade_animator_) == animation::Direction::BACKWARD)
    {
      auto events_cb = sigc::track_obj(sigc::mem_fun(this, &Controller::OnLockScreenInputEvent), *primary_shield_);
      input::Monitor::Get().UnregisterClient(events_cb);
      primary_shield_connections_.Clear();
      uscreen_connection_->block();
      hidden_window_connection_->block();
      session_manager_->is_locked = false;

      std::for_each(shields_.begin(), shields_.end(), [](nux::ObjectPtr<Shield> const& shield) {
        shield->RemoveLayout();
      });

      shields_.clear();
      EnsureFocusLeftShields();

      upstart_wrapper_->Emit("desktop-unlock");
      systemd_wrapper_->Stop(SYSTEMD_LOCK_TARGET);
      accelerator_controller_.reset();
      menu_manager_.reset();
    }
    else if (!prompt_activation_)
    {
      screensaver_post_lock_timeout_.reset(new glib::TimeoutSeconds(POST_LOCK_SCREENSAVER_WAIT, [this] {
        if (IsDelegating())
          DropPendingIdleLock("locked");
        else
          ShowBlankWindow();

        return false;
      }));
    }
  });

  blank_window_animator_.updated.connect([this](double value) {
    if (blank_window_)
      blank_window_->SetOpacity(value);
  });

  blank_window_animator_.finished.connect([this] {
    bool shown = blank_window_animator_.GetCurrentValue() == 1.0;
    BlankWindowGrabEnable(shown);
    dbus_manager_->active = shown;
    lockscreen_delay_timeout_.reset();

    if (shown && Settings::Instance().lock_on_blank())
    {
      int lock_delay = Settings::Instance().lock_delay();

      lockscreen_delay_timeout_.reset(new glib::TimeoutSeconds(lock_delay, [this] {
        session_manager_->PromptLockScreen();
        return false;
      }));
    }
  });

  OnNameStateChanged();
}

void Controller::ActivatePanel()
{
  if (primary_shield_.IsValid())
    primary_shield_->ActivatePanel();
}

void Controller::ResetPostLockScreenSaver()
{
  screensaver_post_lock_timeout_.reset();
  HideBlankWindow();
}

void Controller::OnPrimaryShieldMotion(int x, int y)
{
  if (!primary_shield_->GetAbsoluteGeometry().IsPointInside(x, y))
  {
    for (auto const& shield : shields_)
    {
      if (!shield->GetAbsoluteGeometry().IsPointInside(x, y))
        continue;

      primary_shield_->primary = false;
      primary_shield_ = shield;
      shield->primary = true;
      nux::GetWindowCompositor().SetAlwaysOnFrontWindow(primary_shield_.GetPointer());
      SetupPrimaryShieldConnections();
      break;
    }
  }
}

void Controller::OnLockScreenInputEvent(XEvent const& event)
{
  switch (event.type)
  {
    case MotionNotify:
    case ButtonPress:
      if (primary_shield_->IsIndicatorOpen())
        break;
    case ButtonRelease:
      OnPrimaryShieldMotion(event.xmotion.x_root, event.xmotion.y_root);
      break;
  }

  ResetPostLockScreenSaver();
}

void Controller::SetupPrimaryShieldConnections()
{
  if (!primary_shield_.IsValid())
    return;

  primary_shield_connections_.Clear();

  auto events_cb = sigc::track_obj(sigc::mem_fun(this, &Controller::OnLockScreenInputEvent), *primary_shield_);
  input::Monitor::Get().RegisterClient(input::Events::INPUT, events_cb);

  if (!session_manager_->is_locked())
  {
    primary_shield_connections_.Add(primary_shield_->grabbed.connect([this] {
      session_manager_->is_locked = true;
    }));

    primary_shield_connections_.Add(primary_shield_->grab_failed.connect([this] {
      if (!session_manager_->is_locked())
      {
        // A session that is (or may be) locked stays locked: keep trying instead of giving up.
        bool unlocked_for_sure = session_manager_->logind_session_ready() && !session_manager_->logind_locked_hint();

        if (takeover_lock_pending_ || !unlocked_for_sure)
        {
          LOG_WARN(logger) << "Impossible to get the grab to lock the screen: retrying";
          takeover_lock_pending_ = true;
          RetryTakeoverGrab();
          return;
        }

        LOG_ERROR(logger) << "Impossible to get the grab to lock the screen";
        session_manager_->unlock_requested.emit();
      }
    }));
  }
}

void Controller::EnsureShields(std::vector<nux::Geometry> const& monitors)
{
  int num_monitors = monitors.size();
  int shields_size = shields_.size();
  int primary = UScreen::GetDefault()->GetMonitorWithMouse();

  // Keep a reference of the old prompt_view
  nux::ObjectPtr<AbstractUserPromptView> prompt_view(prompt_view_.GetPointer());

  shields_.resize(num_monitors);

  if (!prompt_view)
  {
    prompt_view = test_mode_ ? nux::ObjectPtr<AbstractUserPromptView>() : PromptFactory::CreatePrompt(session_manager_, user_authenticator_);
    prompt_view_ = prompt_view.GetPointer();
  }

  for (int i = 0; i < num_monitors; ++i)
  {
    auto& shield = shields_[i];
    bool is_new = false;

    if (i >= shields_size)
    {
      shield = shield_factory_->CreateShield(session_manager_, menu_manager_, accelerator_controller_->GetAccelerators(), prompt_view, i, i == primary);
      is_new = true;
    }

    auto old_geo = shield->GetGeometry();
    auto new_geo = monitors[i];

    shield->SetGeometry(new_geo);
    shield->SetMinMaxSize(new_geo.width, new_geo.height);
    shield->primary = false;
    shield->monitor = i;

    // XXX: manually emit nux::Area::geometry_changed beucase nux can fail to emit it.
    if (old_geo != new_geo)
      shield->geometry_changed.emit(shield.GetPointer(), new_geo);

    if (is_new && fade_animator_.GetCurrentValue() > 0)
    {
      shield->SetOpacity(fade_animator_.GetCurrentValue());
      shield->ShowWindow(true);
    }
  }

  primary_shield_ = shields_[primary];
  primary_shield_->primary = true;
  SetupPrimaryShieldConnections();
}

void Controller::EnsureBlankWindow()
{
  auto const& screen_geo = UScreen::GetDefault()->GetScreenGeometry();

  if (!blank_window_)
  {
    blank_window_ = new BlankWindow();
    blank_window_->SetBackgroundLayer(new nux::ColorLayer(nux::color::Black, true));
    blank_window_->SetOpacity(blank_window_animator_.GetCurrentValue());
    blank_window_->ShowWindow(true);
    nux::GetWindowCompositor().SetAlwaysOnFrontWindow(blank_window_.GetPointer());
  }

  blank_window_->SetGeometry(screen_geo);
  blank_window_->SetMinMaxSize(screen_geo.width, screen_geo.height);
}

void Controller::ShowBlankWindow()
{
  if (blank_window_ && blank_window_->GetOpacity() == 1.0)
    return;

  EnsureBlankWindow();
  animation::StartOrReverse(blank_window_animator_, animation::Direction::FORWARD);
}

void Controller::HideBlankWindow()
{
  if (!blank_window_)
    return;

  blank_window_->ShowWindow(false);
  animation::SetValue(blank_window_animator_, animation::Direction::BACKWARD);

  if (prompt_activation_)
    BlankWindowGrabEnable(false);

  blank_window_.Release();
  lockscreen_delay_timeout_.reset();
}

void Controller::OnBlankWindowInputEvent(XEvent const&)
{
  if (!lockscreen_timeout_)
    HideBlankWindow();
}

void Controller::BlankWindowGrabEnable(bool grab)
{
  if (!blank_window_)
    return;

  if (grab)
  {
    if (!primary_shield_.IsValid())
    {
      blank_window_->EnableInputWindow(true);
      blank_window_->GrabPointer();
      blank_window_->GrabKeyboard();
    }

    input::Monitor::Get().RegisterClient(input::Events::INPUT, sigc::mem_fun(this, &Controller::OnBlankWindowInputEvent));
    nux::GetWindowCompositor().SetAlwaysOnFrontWindow(blank_window_.GetPointer());
  }
  else
  {
    input::Monitor::Get().UnregisterClient(sigc::mem_fun(this, &Controller::OnBlankWindowInputEvent));

    if (primary_shield_.IsValid())
    {
      primary_shield_->GrabPointer();
      primary_shield_->GrabKeyboard();
    }
    else
    {
      blank_window_->UnGrabPointer();
      blank_window_->UnGrabKeyboard();
    }
  }
}

bool Controller::IsDelegating() const
{
  return Settings::Instance().use_legacy() || dbus_manager_->name_state() == DBusManager::NameState::OTHER;
}

void Controller::CallScreenSaver(std::string const& method, GVariant* parameters)
{
  // The owner's proxy keeps SetActive and Lock in order.
  if (owner_proxy_)
  {
    owner_proxy_->CallBegin(method, parameters, [] (GVariant*, glib::Error const&) {});
    return;
  }

  auto proxy = std::make_shared<glib::DBusProxy>(dbus_manager_->Name(), "/org/gnome/ScreenSaver", "org.gnome.ScreenSaver");
  proxy->CallBegin(method, parameters, [proxy] (GVariant*, glib::Error const&) {});
}

void Controller::OnNameStateChanged()
{
  auto state = dbus_manager_->name_state();

  DropIdleRearm("owner changed");

  if (state != DBusManager::NameState::OTHER)
  {
    owner_proxy_.reset();
  }
  else if (!owner_proxy_)
  {
    owner_proxy_ = std::make_shared<glib::DBusProxy>(dbus_manager_->Name(), "/org/gnome/ScreenSaver", "org.gnome.ScreenSaver");
    owner_proxy_->Connect("ActiveChanged", [this] (GVariant* variant) {
      if (glib::Variant(variant).GetBool())
        owner_was_active_ = true;
      else if (owner_was_active_)
      {
        DropPendingIdleLock("owner inactive");
        // The locker un-blanked: on input, or at an unlock. The session
        // manager needs its time to notice either.
        StartIdleSettleTime();
        IdleKnowledgeChanged(true);
      }
    });
  }

  if (state == DBusManager::NameState::OWNER)
  {
    lock_on_takeover_ = true;
    LockOnTakeover();
  }

  if (state == DBusManager::NameState::OTHER)
  {
    if (lockscreen_timeout_ && !lock_forwarded_)
      ForwardPendingLock();

    forward_lock_on_other_ = true;
    ForwardLockOnOther();
  }
  else if (lock_forwarded_)
  {
    lock_forwarded_ = false;
    lock_confirm_timeout_.reset();
  }

  if (state != DBusManager::NameState::UNKNOWN)
  {
    if (pending_screensaver_)
    {
      pending_screensaver_ = false;
      OnScreenSaverActivationRequest(true);
    }

    if (pending_prompt_lock_)
    {
      pending_prompt_lock_ = false;
      OnLockRequested(true);
    }
  }

  // Another owner: what was asked of the old one, or about to be, is void.
  // If the session is still believed idle the question is put again.
  IdleKnowledgeChanged(true);

  SyncInhibitor();
}

void Controller::LockOnTakeover()
{
  if (!lock_on_takeover_ || !session_manager_->logind_session_ready())
    return;

  lock_on_takeover_ = false;

  // The session Unity took over is locked by the previous locker: keep it locked.
  if (dbus_manager_->name_state() == DBusManager::NameState::OWNER && session_manager_->logind_locked_hint())
  {
    takeover_lock_pending_ = true;
    session_manager_->PromptLockScreen();
  }
}

// The owner did not lock the session left locked by an earlier Unity.
void Controller::ForwardLockOnOther()
{
  if (!forward_lock_on_other_ || !session_manager_->logind_session_ready())
    return;

  forward_lock_on_other_ = false;

  if (dbus_manager_->name_state() == DBusManager::NameState::OTHER && !IsLocked() && !lock_forwarded_ &&
      session_manager_->logind_locked_hint() && !session_manager_->wrote_locked_hint())
  {
    CallScreenSaver("Lock");
  }
}

// A lock Unity has not finished becomes the new owner's lock, once the owner
// reports it in logind's LockedHint; until then Unity keeps its blank window.
void Controller::ForwardPendingLock()
{
  lock_forwarded_ = true;
  lock_confirm_timeout_.reset(new glib::Timeout(LOCK_CONFIRM_TIMEOUT, [this] {
    lock_forwarded_ = false;
    lock_confirm_timeout_.reset();
    return false;
  }));

  owner_proxy_->CallBegin("Lock", nullptr, [this] (GVariant*, glib::Error const& err) {
    if (err && lock_forwarded_)
    {
      lock_forwarded_ = false;
      lock_confirm_timeout_.reset();
    }
  });
}

void Controller::OnLogindLockedHintChanged(bool locked)
{
  if (locked)
  {
    DropIdleRearm("locked");
    IdleKnowledgeChanged(false);
  }
  else
  {
    OnSessionUnlocked("hint");
  }

  if (!locked || !lock_forwarded_)
    return;

  lock_forwarded_ = false;
  lock_confirm_timeout_.reset();
  lockscreen_timeout_.reset();
  HideBlankWindow();
}

void Controller::OnLogindLockRequested()
{
  // Another locker gets logind's Lock itself.
  if (IsDelegating())
    return;

  session_manager_->PromptLockScreen();
}

void Controller::OnLockRequested(bool prompt)
{
  if (IsLocked())
  {
    LOG_DEBUG(logger) << "Failed to lock screen: the screen is already locked.";
    return;
  }

  if (IsDelegating())
  {
    CallScreenSaver("Lock");
    return;
  }

  if (dbus_manager_->name_state() == DBusManager::NameState::UNKNOWN)
  {
    pending_prompt_lock_ = true;
    return;
  }

  if (prompt)
  {
    EnsureBlankWindow();
    BlankWindowGrabEnable(true);
    blank_window_->SetOpacity(1.0);
  }

  prompt_activation_ = prompt;

  lockscreen_timeout_.reset(new glib::Timeout(30, [this] {
    if (lock_forwarded_)
      return true;

    bool grabbed_by_blank = (blank_window_ && blank_window_->OwnsKeyboardGrab());

    if (!grabbed_by_blank && WindowManager::Default().IsScreenGrabbed())
    {
      RequestLockGuardHandOver();
      HideBlankWindow();
      LOG_DEBUG(logger) << "Failed to lock the screen: the screen is already grabbed.";
      return true; // keep trying
    }

    if (!prompt_activation_)
      HideBlankWindow();

    LockScreen();

    if (prompt_activation_)
    {
      animation::Skip(fade_animator_);
      HideBlankWindow();
    }

    lockscreen_timeout_.reset();
    return false;
  }));
}

void Controller::OnPresenceStatusChanged(bool is_idle)
{
  presence_idle_ = is_idle;
  DropIdleRearm("presence");

  if (IsDelegating())
  {
    DropPendingIdleLock("presence");
    IdleKnowledgeChanged(false);

    if (!is_idle || IsLocked() || session_manager_->logind_locked_hint())
      return;

    if (!AsksBeforeIdleLock())
    {
      ArmDelegatedIdleLock();
      return;
    }

    // The message can be old: unity's loop stands while the session is not
    // shown. It is acted on only on the session manager's present word.
    ScheduleIdleQuestion(IdleStage::LOCK);
    return;
  }

  if (is_idle)
  {
    ShowBlankWindow();
  }
  else if (!lockscreen_timeout_)
  {
    HideBlankWindow();
  }
}

bool Controller::AsksBeforeIdleLock() const
{
  return !Settings::Instance().use_legacy() && dbus_manager_->name_state() == DBusManager::NameState::OTHER;
}

// What unity knew about the session's idleness is void: an answer on its way
// is for the past. With schedule_question a new question takes its place, so
// that a session that is really idle still gets its lock.
void Controller::IdleKnowledgeChanged(bool schedule_question)
{
  ++idle_generation_;
  idle_question_timeout_.reset();

  if (!schedule_question || !presence_idle_ || !AsksBeforeIdleLock())
    return;

  if (IdleLockIsArmed())
    return;

  if (IsLocked() || session_manager_->logind_locked_hint())
    return;

  ScheduleIdleQuestion(IdleStage::LOCK);
}

bool Controller::IdleLockIsArmed() const
{
  return delegated_lock_timeout_ || (idle_stage_source_ && idle_stage_ == IdleStage::LOCK);
}

void Controller::StartIdleSettleTime()
{
  idle_settle_until_ = g_get_monotonic_time() + gint64(idle_settle_) * 1000;
}

// Asks now, or at the end of the settle time. One question is scheduled at a
// time; the re-arm after an unlock goes the same way when its wait is over.
void Controller::ScheduleIdleQuestion(IdleStage purpose)
{
  idle_question_timeout_.reset();

  if (!session_active_)
  {
    LOG_DEBUG(logger) << "Idle lock: not asked, the session is not shown";
    return;
  }

  gint64 now = g_get_monotonic_time();

  if (now >= idle_settle_until_)
  {
    AskIdleQuestion(purpose, 0);
    return;
  }

  unsigned wait = (idle_settle_until_ - now + 999) / 1000;
  LOG_DEBUG(logger) << "Idle lock: settling, asked in " << wait << " ms";

  idle_question_timeout_.reset(new glib::Timeout(wait, [this, purpose] {
    // Out of the way first: the answer can come inside the call.
    glib::Source::UniquePtr self(std::move(idle_question_timeout_));
    AskIdleQuestion(purpose, 0);
    return false;
  }));
}

void Controller::AskIdleQuestion(IdleStage purpose, unsigned late_rounds)
{
  std::weak_ptr<bool> alive = idle_alive_;
  unsigned generation = idle_generation_;
  gint64 asked = g_get_monotonic_time();

  LOG_DEBUG(logger) << "Idle lock: asked";

  session_manager_->QueryPresenceIdle([this, alive, generation, asked, purpose, late_rounds] (session::PresenceAnswer answer) {
    if (alive.expired())
      return;

    OnIdleAnswer(generation, asked, purpose, late_rounds, answer);
  });
}

void Controller::OnIdleAnswer(unsigned generation, gint64 asked, IdleStage purpose, unsigned late_rounds,
                              session::PresenceAnswer answer)
{
  if (generation != idle_generation_)
  {
    LOG_DEBUG(logger) << "Idle lock: stale answer ignored";
    return;
  }

  if (answer == session::PresenceAnswer::NOT_IDLE)
  {
    LOG_DEBUG(logger) << "Idle lock: not idle any more, not armed";
    return;
  }

  if (answer == session::PresenceAnswer::NO_ANSWER)
  {
    // A loop that stood for longer than the call's timeout gives "no answer"
    // although the reply is there: asked again before it counts. Then it
    // fails closed: an idle lock on doubtful information is the safe side.
    if (late_rounds < IDLE_ANSWER_MAX_LATE_ROUNDS)
    {
      LOG_DEBUG(logger) << "Idle lock: no answer, asked again";
      AskIdleQuestion(purpose, late_rounds + 1);
      return;
    }

    LOG_DEBUG(logger) << "Idle lock: no answer, armed";
  }
  else if (g_get_monotonic_time() - asked > idle_answer_late_)
  {
    // The loop was held up: the answer may be as old as a message.
    if (late_rounds < IDLE_ANSWER_MAX_LATE_ROUNDS)
    {
      LOG_DEBUG(logger) << "Idle lock: late answer, asked again";
      AskIdleQuestion(purpose, late_rounds + 1);
      return;
    }

    LOG_DEBUG(logger) << "Idle lock: late answers, armed";
  }

  if (!IsDelegating() || !presence_idle_ || IsLocked() || session_manager_->logind_locked_hint())
  {
    LOG_DEBUG(logger) << "Idle lock: not armed, the state changed";
    return;
  }

  // One arming per idleness: a second one would blank again and start the
  // lock delay anew.
  if (IdleLockIsArmed())
  {
    LOG_DEBUG(logger) << "Idle lock: already armed";
    return;
  }

  if (purpose == IdleStage::REARM)
  {
    LOG_DEBUG(logger) << "Idle lock: armed again after an unlock";
  }

  DropIdleRearm("armed");
  idle_armed_at_ = g_get_monotonic_time();
  ArmDelegatedIdleLock();
}

void Controller::OnSessionActiveChanged(bool active)
{
  session_active_ = active;

  if (active)
  {
    StartIdleSettleTime();

    // The answer was handled before unity learned that the session had just
    // been shown: it was for the time before the return.
    if (IdleLockIsArmed() && g_get_monotonic_time() - idle_armed_at_ < idle_armed_recent_)
      DropPendingIdleLock("armed before the return was seen");
  }

  IdleKnowledgeChanged(active);
}

void Controller::ArmDelegatedIdleLock()
{
  owner_was_active_ = false;
  CallScreenSaver("SetActive", g_variant_new("(b)", TRUE));

  if (Settings::Instance().lock_on_blank())
  {
    // Locks even if the blank failed: SetActive gives no answer to check.
    delegated_lock_timeout_.reset(new glib::TimeoutSeconds(Settings::Instance().lock_delay(), [this] {
      StartIdleStage(IdleStage::LOCK);
      delegated_lock_timeout_.reset();
      return false;
    }));
  }
}

void Controller::DropPendingIdleLock(const char* reason)
{
  bool stage = idle_stage_source_ && idle_stage_ == IdleStage::LOCK;

  if (delegated_lock_timeout_ || stage)
  {
    LOG_DEBUG(logger) << "Idle lock dropped: " << reason;
  }

  delegated_lock_timeout_.reset();

  if (stage)
    idle_stage_source_.reset();
}

void Controller::DropIdleRearm(const char* reason)
{
  bool stage = idle_stage_source_ && idle_stage_ == IdleStage::REARM;

  if (idle_rearm_timeout_ || stage)
  {
    LOG_DEBUG(logger) << "Idle re-arm dropped: " << reason;
  }

  idle_rearm_timeout_.reset();

  if (stage)
    idle_stage_source_.reset();
}

void Controller::OnSessionUnlocked(const char* reason)
{
  DropPendingIdleLock(reason);

  // The re-arm below is the question that stays scheduled after an unlock.
  StartIdleSettleTime();
  IdleKnowledgeChanged(false);

  if (!IsDelegating() || !presence_idle_ || idle_rearm_timeout_ ||
      (idle_stage_source_ && idle_stage_ == IdleStage::REARM))
    return;

  idle_rearm_timeout_.reset(new glib::Timeout(idle_rearm_wait_, [this] {
    StartIdleStage(IdleStage::REARM);
    idle_rearm_timeout_.reset();
    return false;
  }));
}

// A timer of the idle lock never decides by itself: what it wants is done by
// this source, which the loop runs after the sources that were ready before it.
void Controller::StartIdleStage(IdleStage stage)
{
  idle_stage_ = stage;
  idle_stage_late_rounds_ = 0;
  QueueIdleStage();
}

void Controller::QueueIdleStage()
{
  idle_stage_created_ = g_get_monotonic_time();
  idle_stage_source_.reset(new glib::Idle([this] {
    RunIdleStage();
    return false;
  }, glib::Source::Priority::DEFAULT));
}

void Controller::RunIdleStage()
{
  if (g_get_monotonic_time() - idle_stage_created_ > idle_stage_late_)
  {
    if (idle_stage_late_rounds_ < IDLE_STAGE_MAX_LATE_ROUNDS)
    {
      ++idle_stage_late_rounds_;
      LOG_DEBUG(logger) << "Idle lock: late, queued again";
      QueueIdleStage();
      return;
    }

    LOG_DEBUG(logger) << "Idle lock: late again, deciding now";
  }

  auto stage = idle_stage_;
  idle_stage_source_.reset();

  if (stage == IdleStage::REARM && !IsDelegating())
  {
    LOG_DEBUG(logger) << "Idle re-arm dropped: not delegating";
    return;
  }

  if (!presence_idle_)
  {
    LOG_DEBUG(logger) << "Idle lock dropped: presence";
    return;
  }

  if (IsLocked() || session_manager_->logind_locked_hint())
  {
    LOG_DEBUG(logger) << "Idle lock dropped: locked at fire";
    return;
  }

  if (stage == IdleStage::REARM)
  {
    if (AsksBeforeIdleLock())
    {
      if (IdleLockIsArmed())
      {
        LOG_DEBUG(logger) << "Idle re-arm dropped: already armed";
        return;
      }

      ScheduleIdleQuestion(IdleStage::REARM);
      return;
    }

    LOG_DEBUG(logger) << "Idle lock: armed again after an unlock";
    ArmDelegatedIdleLock();
    return;
  }

  LOG_DEBUG(logger) << "Idle lock: locks";
  session_manager_->PromptLockScreen();
}

void Controller::OnScreenSaverActivationRequest(bool activate)
{
  if (IsDelegating())
  {
    // SetActive(FALSE) will unlock the screen. This used to cause security issues (see lp:1552537).
    if (activate)
      CallScreenSaver("SetActive", g_variant_new("(b)", TRUE));

    return;
  }

  if (dbus_manager_->name_state() == DBusManager::NameState::UNKNOWN)
  {
    pending_screensaver_ = activate;
    return;
  }

  // It looks we need to do this after a small delay, not to get the screen back on
  screensaver_activation_timeout_.reset(new glib::Timeout(100, [this, activate] {
    if (dbus_manager_->active() == activate)
      return false;

    if (activate)
    {
      ShowBlankWindow();
      animation::Skip(blank_window_animator_);
    }
    else
    {
      SimulateActivity();
    }

    return false;
  }));
}

void Controller::LockScreen()
{
  menu_manager_ = std::make_shared<menu::Manager>(std::make_shared<indicator::LockScreenDBusIndicators>(), key_grabber_);
  menu_manager_->Indicators()->icon_paths_changed.clear(); // Ignore custom icon themes for lockscreen, see bug #1635625
  upstart_wrapper_->Emit("desktop-lock");
  systemd_wrapper_->Start(SYSTEMD_LOCK_TARGET);

  accelerator_controller_ = std::make_shared<AcceleratorController>(key_grabber_);
  auto activate_key = WindowManager::Default().activate_indicators_key();
  auto accelerator = std::make_shared<Accelerator>(activate_key.second, 0, activate_key.first);
  accelerator->activated.connect(std::bind(std::mem_fn(&Controller::ActivatePanel), this));
  accelerator_controller_->GetAccelerators()->Add(accelerator);

  ShowShields();
}

void Controller::ShowShields()
{
  old_blur_type_ = BackgroundEffectHelper::blur_type;
  BackgroundEffectHelper::blur_type = BLUR_NONE;

  WindowManager::Default().SaveInputFocus();
  EnsureShields(UScreen::GetDefault()->GetMonitors());
  uscreen_connection_->unblock();
  hidden_window_connection_->unblock();

  std::for_each(shields_.begin(), shields_.end(), [] (nux::ObjectPtr<Shield> const& shield) {
    shield->SetOpacity(0.0f);
    shield->ShowWindow(true);
    shield->PushToFront();
  });

  session_manager_->is_locked = primary_shield_->HasGrab();
  nux::GetWindowCompositor().SetAlwaysOnFrontWindow(primary_shield_.GetPointer());

  SetRetainOnExit(true);
  shield_focus_armed_ = true;
  shield_focus_capped_ = false;
  shield_focus_reasserts_ = 0;
  AssertShieldFocus(false);
  animation::StartOrReverse(fade_animator_, animation::Direction::FORWARD);
}

void Controller::SimulateActivity()
{
  HideBlankWindow();
  XResetScreenSaver(nux::GetGraphicsDisplay()->GetX11Display());
}

void Controller::OnUnlockRequested()
{
  OnSessionUnlocked("unlock");
  takeover_lock_pending_ = false;
  lock_taken_over_ = false;
  takeover_grab_timeout_.reset();
  StopLockGuard();
  pending_prompt_lock_ = false;
  lockscreen_timeout_.reset();
  screensaver_post_lock_timeout_.reset();

  HideBlankWindow();
  HideShields();

  user_authenticator_->AuthenticateCancel();
}

void Controller::RetryTakeoverGrab()
{
  if (takeover_grab_timeout_)
    return;

  takeover_grab_timeout_.reset(new glib::Timeout(TAKEOVER_GRAB_RETRY, [this] {
    if (!takeover_lock_pending_ || session_manager_->is_locked())
    {
      takeover_grab_timeout_.reset();
      return false;
    }

    if (primary_shield_.IsValid())
      primary_shield_->RetryGrab();

    return true;
  }));
}

// Unity's own lock only: the guard covers the session while compiz restarts.
void Controller::StartLockGuard()
{
  if (test_mode_ || IsDelegating())
    return;

  // The guard that covered a reload of Unity goes on; only a new lock gets a new one.
  const char* method = lock_taken_over_ ? "StartUnit" : "RestartUnit";

  // The same session Unity follows: XDG_SESSION_ID, else the user's display session (unity7.service has no
  // XDG_SESSION_ID).
  const char* session = g_getenv("XDG_SESSION_ID");

  if (session && *session)
  {
    lock_guard_unit_ = LockGuardUnit(session);
    CallSystemdUser(method, lock_guard_unit_);
    return;
  }

  auto proxy = std::make_shared<glib::DBusProxy>("org.freedesktop.login1", "/org/freedesktop/login1/user/self",
                                                 "org.freedesktop.login1.User", G_BUS_TYPE_SYSTEM);
  proxy->GetProperty("Display", [this, proxy, method] (GVariant* variant) {
    if (!variant || g_variant_n_children(variant) < 2 || !session_manager_->is_locked())
      return;

    glib::Variant id(g_variant_get_child_value(variant, 0), glib::StealRef());
    lock_guard_unit_ = LockGuardUnit(id.GetString());

    if (!lock_guard_unit_.empty())
      CallSystemdUser(method, lock_guard_unit_);
  }, lock_guard_cancellable_);
}

// Called on an authenticated unlock only.
void Controller::StopLockGuard()
{
  if (test_mode_)
    return;

  auto const unit = lock_guard_unit_;

  auto* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);

  if (!bus)
    return;

  g_dbus_connection_call(bus, LOCK_GUARD_NAME, LOCK_GUARD_PATH, LOCK_GUARD_NAME, "Disarm", nullptr, nullptr,
                         G_DBUS_CALL_FLAGS_NO_AUTO_START, LOCK_GUARD_DISARM_TIMEOUT, nullptr,
                         [] (GObject* source, GAsyncResult* res, gpointer data) {
    std::unique_ptr<std::string> unit(static_cast<std::string*>(data));
    GVariant* reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, nullptr);

    if (reply)
      g_variant_unref(reply);

    if (!unit->empty())
      CallSystemdUser("StopUnit", *unit);
  }, new std::string(unit));
  g_object_unref(bus);
}

// A guard holding the session after a compiz restart gives the grab to this Unity, at most once a second.
void Controller::RequestLockGuardHandOver()
{
  if (test_mode_ || IsDelegating() || !session_manager_->logind_locked_hint())
    return;

  gint64 now = g_get_monotonic_time();

  if (now - last_hand_over_request_ < G_USEC_PER_SEC)
    return;

  last_hand_over_request_ = now;

  auto* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);

  if (!bus)
    return;

  g_dbus_connection_call(bus, LOCK_GUARD_NAME, LOCK_GUARD_PATH, LOCK_GUARD_NAME, "RequestHandOver", nullptr, nullptr,
                         G_DBUS_CALL_FLAGS_NO_AUTO_START, 1000, nullptr, nullptr, nullptr);
  g_object_unref(bus);
}

void Controller::HideShields()
{
  if (!IsLocked())
    return;

  shield_focus_armed_ = false;
  hidden_shield_windows_.clear();

  for (auto const& shield : shields_)
    hidden_shield_windows_.push_back(shield->GetInputWindowId());

  std::for_each(shields_.begin(), shields_.end(), [](nux::ObjectPtr<Shield> const& shield) {
    shield->CancelRegrab();
    shield->UnGrabPointer();
    shield->UnGrabKeyboard();
  });

  SetRetainOnExit(false);
  WindowManager::Default().RestoreInputFocus();
  WindowManager::Default().EnsureInputFocusOutside(hidden_shield_windows_);
  animation::StartOrReverse(fade_animator_, animation::Direction::BACKWARD);

  BackgroundEffectHelper::blur_type = old_blur_type_;
}

void Controller::SetRetainOnExit(bool retain)
{
  if (test_mode_)
    return;

  XSetCloseDownMode(nux::GetGraphicsDisplay()->GetX11Display(), retain ? RetainTemporary : DestroyAll);
  XFlush(nux::GetGraphicsDisplay()->GetX11Display());
  WindowManager::Default().SetRetainOnExit(retain);
}

bool Controller::IsShieldInputWindow(Window window) const
{
  for (auto const& shield : shields_)
  {
    if (shield.IsValid() && shield->GetInputWindowId() == window)
      return true;
  }

  return false;
}

// While locked, X focus stays on the primary shield with no revert target: if compiz dies, keys go nowhere.
void Controller::AssertShieldFocus(bool from_focus_out)
{
  if (test_mode_ || !shield_focus_armed_ || shield_focus_capped_ || !primary_shield_.IsValid())
    return;

  Display* dpy = nux::GetGraphicsDisplay()->GetX11Display();
  Window target = primary_shield_->GetInputWindowId();
  Window focus;
  int revert;
  XWindowAttributes attrs;

  XGetInputFocus(dpy, &focus, &revert);

  if ((IsShieldInputWindow(focus) && revert == RevertToNone) || !target ||
      !XGetWindowAttributes(dpy, target, &attrs) || attrs.map_state != IsViewable)
    return;

  if (from_focus_out)
  {
    gint64 now = g_get_monotonic_time();

    if (now - shield_focus_period_start_ >= G_USEC_PER_SEC)
    {
      shield_focus_period_start_ = now;
      shield_focus_reasserts_ = 0;
    }

    if (++shield_focus_reasserts_ > 10)
    {
      shield_focus_capped_ = true;
      LOG_WARN(logger) << "The lockscreen keeps losing the input focus; no longer taking it back";
      return;
    }
  }

  XSetInputFocus(dpy, target, RevertToNone, CurrentTime);
  XFlush(dpy);
}

void Controller::EnsureFocusLeftShields()
{
  if (test_mode_ || hidden_shield_windows_.empty())
    return;

  XSync(nux::GetGraphicsDisplay()->GetX11Display(), False);
  WindowManager::Default().EnsureInputFocusOutside(hidden_shield_windows_);
  hidden_shield_windows_.clear();
}

std::vector<Window> Controller::LockedShieldInputWindows() const
{
  std::vector<Window> windows;

  if (!shield_focus_armed_)
    return windows;

  for (auto const& shield : shields_)
  {
    if (shield.IsValid())
      windows.push_back(shield->GetInputWindowId());
  }

  return windows;
}

void Controller::OnXEvent(XEvent const& event)
{
  if (!shield_focus_armed_)
    return;

  if (event.type == FocusOut && (event.xfocus.mode == NotifyNormal || event.xfocus.mode == NotifyWhileGrabbed) &&
      IsShieldInputWindow(event.xfocus.window))
  {
    AssertShieldFocus(true);
  }
  else if (event.type == MapNotify && IsShieldInputWindow(event.xmap.window))
  {
    AssertShieldFocus(false);
  }
}

bool Controller::IsLocked() const
{
  return !shields_.empty();
}

bool Controller::HasOpenMenu() const
{
  return primary_shield_.IsValid() ? primary_shield_->IsIndicatorOpen() : false;
}

void Controller::InhibitPaint()
{
  buffer_cleared_ = false;
  is_paint_inhibited_ = true;
}

void Controller::UninhibitPaint()
{
  if (!is_paint_inhibited_)
    return;

  buffer_cleared_ = true;
  is_paint_inhibited_ = false;
  SyncInhibitor();
}

bool Controller::IsPaintInhibited() const
{
  return is_paint_inhibited_;
}

void Controller::MarkBufferHasCleared()
{
  if (buffer_cleared_)
    return;

  buffer_cleared_ = true;
  SyncInhibitor();
}

void Controller::SyncInhibitor()
{
  bool locked = IsLocked() && primary_shield_.IsValid() && primary_shield_->GetOpacity() == 1.0f;
  bool inhibit = session_manager_->is_session_active() &&
                 !locked &&
                 Settings::Instance().lock_on_suspend() &&
                 dbus_manager_->name_state() == DBusManager::NameState::OWNER &&
                 !Settings::Instance().use_legacy();

  if (inhibit)
    suspend_inhibitor_manager_->Inhibit("Unity needs to lock the screen");
  else if (buffer_cleared_)
    suspend_inhibitor_manager_->Uninhibit();
}

} // lockscreen
} // unity
