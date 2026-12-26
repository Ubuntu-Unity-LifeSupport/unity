// -*- Mode: C++; indent-tabs-mode: nil; tab-width: 2 -*-
/*
 * Copyright (C) 2012 Canonical Ltd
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
 * Authored by: Andrea Azzarone <azzaronea@gmail.com>
 */

#include "UnityshellPrivate.h"

namespace unity
{
namespace impl
{

std::string CreateActionString(std::string const& modifiers,
                               char shortcut,
                               ActionModifiers flag)
{
  std::string ret(modifiers);

  if (flag == ActionModifiers::USE_SHIFT || flag == ActionModifiers::USE_SHIFT_NUMPAD)
    ret += "<Shift>";
  if (flag == ActionModifiers::USE_NUMPAD || flag == ActionModifiers::USE_SHIFT_NUMPAD)
    ret += "KP_";

  ret += shortcut;

  return ret;
}

char ShortcutForKeycode(std::vector<char> const& shortcuts,
                        unsigned keycode,
                        std::function<unsigned(char)> const& keycode_of)
{
  if (!keycode)
    return 0;

  for (char shortcut : shortcuts)
  {
    if (static_cast<unsigned char>(shortcut) < 0x80 && keycode_of(shortcut) == keycode)
      return shortcut;
  }

  return 0;
}

bool IsPlainSessionId(std::string const& id)
{
  if (id.empty() || id.size() > 64)
    return false;

  for (char c : id)
  {
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')))
      return false;
  }

  return true;
}

namespace
{
// ":0.0" and ":0" name the same display; nothing else is normalised.
std::string WithoutScreen(std::string const& display)
{
  auto colon = display.rfind(':');
  auto dot = display.rfind('.');

  if (colon != std::string::npos && dot != std::string::npos && dot > colon + 1 && dot + 1 < display.size() &&
      display.find_first_not_of("0123456789", dot + 1) == std::string::npos)
    return display.substr(0, dot);

  return display;
}
}

bool SameXDisplay(std::string const& a, std::string const& b)
{
  if (a.empty() || b.empty())
    return false;

  return WithoutScreen(a) == WithoutScreen(b);
}

// Rows as in UNITY-20261220-002 DESIGN.md: any doubt prompts; a stamp is dropped only for a session that is gone.
LockStampDecision DecideLockStamp(bool automatic_login, LockStampRead read, std::string const& stamp_id,
                                  std::string const& current_id, LockStampSession stamped_session,
                                  LockedHintValue current_locked_hint)
{
  if (read == LockStampRead::MISSING)
    return {LockStampAction::NONE, 0};

  if (automatic_login)
    return {LockStampAction::PROMPT, 1};

  if (read == LockStampRead::UNREADABLE)
    return {LockStampAction::PROMPT, 2};

  if (stamp_id.empty())
    return {LockStampAction::PROMPT, 3};

  if (!IsPlainSessionId(stamp_id))
    return {LockStampAction::PROMPT, 4};

  if (!IsPlainSessionId(current_id))
    return {LockStampAction::PROMPT, 5};

  if (stamp_id == current_id)
    return {LockStampAction::PROMPT, 6};

  if ((stamped_session == LockStampSession::GONE || stamped_session == LockStampSession::CLOSING) &&
      current_locked_hint == LockedHintValue::NO)
    return {LockStampAction::REMOVE, 7};

  return {LockStampAction::PROMPT, 8};
}

} // namespace impl
} // namespace unity
