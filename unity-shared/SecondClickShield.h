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

#ifndef UNITY_SECOND_CLICK_SHIELD_H
#define UNITY_SECOND_CLICK_SHIELD_H

#include <X11/Xlib.h>
#include <UnityCore/GLibSource.h>

namespace unity
{

// An overlay closes at the first click of a double click, and the second one would reach the window below it.
// A small invisible window takes it instead, for the time of a double click from the moment the overlay closes.
class SecondClickShield
{
public:
  static SecondClickShield& Default();

  // Milliseconds left for a second press, 0 if there are none.
  static unsigned TimeLeft(Time press, Time now, unsigned double_click_time);

  // The last press of a mouse button, wherever it was.
  Time LastPressTime() const;
  // Whether that press was on an overlay, which then gets a shield if it closes.
  bool IsArmed() const;

  // Returns true if the event is the shield's own, nobody else may see it then.
  bool HandleEvent(XEvent const& event, bool on_overlay);

  void Raise();
  void Remove();
  // To be called before nux closes its connection to the X server, and with it the window.
  void Destroy();

private:
  SecondClickShield();

  void OnPress(XButtonEvent const& press, bool on_overlay);
  int DistanceAt(int x, int y) const;

  Window window_;
  bool armed_;
  bool second_;
  XButtonEvent press_;
  glib::Source::UniquePtr timeout_;
};

}

#endif
