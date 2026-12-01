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
const std::string SYSTEMD_LOCK_TARGET = "unity-screen-locked.target";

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
  , pending_prompt_lock_(false)
  , pending_screensaver_(false)
  , lock_on_takeover_(false)
  , forward_lock_on_other_(false)
  , lock_forwarded_(false)
{
  auto* uscreen = UScreen::GetDefault();
  uscreen_connection_ = uscreen->changed.connect([this] (int, std::vector<nux::Geometry> const& monitors) {
    EnsureShields(monitors);
    EnsureBlankWindow();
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
  session_manager_->presence_status_changed.connect(sigc::mem_fun(this, &Controller::OnPresenceStatusChanged));
  session_manager_->is_session_active.changed.connect(sigc::hide(sigc::mem_fun(this, &Controller::SyncInhibitor)));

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

      upstart_wrapper_->Emit("desktop-unlock");
      systemd_wrapper_->Stop(SYSTEMD_LOCK_TARGET);
      accelerator_controller_.reset();
      menu_manager_.reset();
    }
    else if (!prompt_activation_)
    {
      screensaver_post_lock_timeout_.reset(new glib::TimeoutSeconds(POST_LOCK_SCREENSAVER_WAIT, [this] {
        OnPresenceStatusChanged(true);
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
        delegated_lock_timeout_.reset();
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

  SyncInhibitor();
}

void Controller::LockOnTakeover()
{
  if (!lock_on_takeover_ || !session_manager_->logind_session_ready())
    return;

  lock_on_takeover_ = false;

  // The session Unity took over is locked by the previous locker: keep it locked.
  if (dbus_manager_->name_state() == DBusManager::NameState::OWNER && session_manager_->logind_locked_hint())
    session_manager_->PromptLockScreen();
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

  if (IsDelegating())
  {
    delegated_lock_timeout_.reset();

    if (!is_idle || IsLocked() || session_manager_->logind_locked_hint())
      return;

    owner_was_active_ = false;
    CallScreenSaver("SetActive", g_variant_new("(b)", TRUE));

    if (Settings::Instance().lock_on_blank())
    {
      // Locks even if the blank failed: SetActive gives no answer to check.
      delegated_lock_timeout_.reset(new glib::TimeoutSeconds(Settings::Instance().lock_delay(), [this] {
        if (presence_idle_)
          session_manager_->PromptLockScreen();

        return false;
      }));
    }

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
  animation::StartOrReverse(fade_animator_, animation::Direction::FORWARD);
}

void Controller::SimulateActivity()
{
  HideBlankWindow();
  XResetScreenSaver(nux::GetGraphicsDisplay()->GetX11Display());
}

void Controller::OnUnlockRequested()
{
  pending_prompt_lock_ = false;
  lockscreen_timeout_.reset();
  screensaver_post_lock_timeout_.reset();

  HideBlankWindow();
  HideShields();

  user_authenticator_->AuthenticateCancel();
}

void Controller::HideShields()
{
  if (!IsLocked())
    return;

  std::for_each(shields_.begin(), shields_.end(), [](nux::ObjectPtr<Shield> const& shield) {
    shield->UnGrabPointer();
    shield->UnGrabKeyboard();
  });

  WindowManager::Default().RestoreInputFocus();
  animation::StartOrReverse(fade_animator_, animation::Direction::BACKWARD);

  BackgroundEffectHelper::blur_type = old_blur_type_;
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
