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

#ifndef UNITYSHELL_UNITYSHELL_PRIVATE_H
#define UNITYSHELL_UNITYSHELL_PRIVATE_H

#include <functional>
#include <string>
#include <vector>

namespace unity
{
namespace impl
{

enum class ActionModifiers
{
  NONE = 0,

  USE_NUMPAD,
  USE_SHIFT,
  USE_SHIFT_NUMPAD
};

std::string CreateActionString(std::string const& modifiers,
                               char shortcut,
                               ActionModifiers flag = ActionModifiers::NONE);

// The shortcut whose key is the pressed one, or 0: for a layout in which that key gives another symbol.
char ShortcutForKeycode(std::vector<char> const& shortcuts,
                        unsigned keycode,
                        std::function<unsigned(char)> const& keycode_of);

// Unity's lock stamp at startup: it names the logind session that was locked.
enum class LockStampRead { MISSING, UNREADABLE, READ };
enum class LockStampSession { UNKNOWN, GONE, CLOSING, ALIVE, ERROR };
enum class LockedHintValue { UNKNOWN, NO, YES };
enum class LockStampAction { NONE, PROMPT, REMOVE };

struct LockStampDecision
{
  LockStampAction action;
  int row;
};

bool IsPlainSessionId(std::string const& id);
bool SameXDisplay(std::string const& a, std::string const& b);
LockStampDecision DecideLockStamp(bool automatic_login, LockStampRead read, std::string const& stamp_id,
                                  std::string const& current_id, LockStampSession stamped_session,
                                  LockedHintValue current_locked_hint);

} // namespace impl
} // namespace unity

#endif // UNITYSHELL_UNITYSHELL_PRIVATE_H
