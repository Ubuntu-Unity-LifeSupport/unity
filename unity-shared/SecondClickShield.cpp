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

#include "SecondClickShield.h"

#include <cstdlib>
#include <Nux/Nux.h>

#include "DecorationStyle.h"
#include "UnitySettings.h"
#include "UScreen.h"

namespace unity
{
namespace
{
// Milliseconds: how long ago the press may be that has closed an overlay, held or waiting for an answer.
const unsigned MAX_PRESS_AGE = 2000;
}

SecondClickShield& SecondClickShield::Default()
{
  static SecondClickShield instance;
  return instance;
}

SecondClickShield::SecondClickShield()
  : window_(0)
  , armed_(false)
  , second_(false)
  , press_()
{}

unsigned SecondClickShield::TimeLeft(Time press, Time now, unsigned double_click_time)
{
  // X times are 32 bits long and wrap around
  guint32 passed = static_cast<guint32>(now) - static_cast<guint32>(press);
  return passed < double_click_time ? double_click_time - passed : 0;
}

Time SecondClickShield::LastPressTime() const
{
  return press_.time;
}

bool SecondClickShield::IsArmed() const
{
  return armed_;
}

int SecondClickShield::DistanceAt(int x, int y) const
{
  int monitor = UScreen::GetDefault()->GetMonitorAtPosition(x, y);
  return decoration::Style::Get()->DoubleClickMaxDistance() * Settings::Instance().em(monitor)->DPIScale();
}

bool SecondClickShield::HandleEvent(XEvent const& event, bool on_overlay)
{
  if (window_ && event.xany.window == window_)
    return true;

  if (event.type == ButtonPress)
    OnPress(event.xbutton, on_overlay);

  return false;
}

void SecondClickShield::OnPress(XButtonEvent const& press, bool on_overlay)
{
  // the wheel
  if (press.button > Button3)
    return;

  // The same press, seen on the other connection too: one of them may know better where it was.
  if (press.time == press_.time && press.button == press_.button)
  {
    armed_ = armed_ || (on_overlay && !second_);
    return;
  }

  // A second press that the overlay itself has got needs no shield for another one.
  int distance = DistanceAt(press.x_root, press.y_root);
  second_ = armed_ && std::abs(press.x_root - press_.x_root) <= distance && std::abs(press.y_root - press_.y_root) <= distance &&
                TimeLeft(press_.time, press.time, decoration::Style::Get()->DoubleClickMaxTimeDelta());

  press_ = press;
  armed_ = on_overlay && !second_;
}

void SecondClickShield::Raise()
{
  if (!armed_)
    return;

  armed_ = false;

  // Closed by something else than that press
  if (!TimeLeft(press_.time, g_get_monotonic_time() / 1000, MAX_PRESS_AGE))
    return;

  Display* dpy = nux::GetGraphicsDisplay()->GetX11Display();
  Window root, child;
  int x_root, y_root, x, y;
  unsigned buttons = 0;

  // Still pressed: no click, but a drag.
  XQueryPointer(dpy, DefaultRootWindow(dpy), &root, &child, &x_root, &y_root, &x, &y, &buttons);

  if (buttons & (Button1Mask | Button2Mask | Button3Mask))
    return;

  if (!window_)
  {
    XSetWindowAttributes attrib;
    attrib.override_redirect = True;
    attrib.event_mask = ButtonPressMask | ButtonReleaseMask;
    window_ = XCreateWindow(dpy, DefaultRootWindow(dpy), 0, 0, 1, 1, 0, 0, InputOnly, CopyFromParent,
                            CWOverrideRedirect | CWEventMask, &attrib);
  }

  int distance = DistanceAt(press_.x_root, press_.y_root);
  int size = 2 * distance + 1;

  XMoveResizeWindow(dpy, window_, press_.x_root - distance, press_.y_root - distance, size, size);
  XMapRaised(dpy, window_);
  XFlush(dpy);

  // From now on: a long first press must not use up the time for the second one.
  unsigned double_click_time = decoration::Style::Get()->DoubleClickMaxTimeDelta();
  timeout_.reset(new glib::Timeout(double_click_time, [this] { Remove(); return false; }));
}

void SecondClickShield::Remove()
{
  armed_ = false;

  if (!timeout_)
    return;

  timeout_.reset();
  Display* dpy = nux::GetGraphicsDisplay()->GetX11Display();
  XUnmapWindow(dpy, window_);
  XFlush(dpy);
}

void SecondClickShield::Destroy()
{
  timeout_.reset();
  armed_ = false;

  if (!window_)
    return;

  Display* dpy = nux::GetGraphicsDisplay()->GetX11Display();
  XDestroyWindow(dpy, window_);
  XFlush(dpy);
  window_ = 0;
}

}
