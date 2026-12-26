/*
 * Copyright 2012 Canonical Ltd.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 3, as published
 * by the  Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranties of
 * MERCHANTABILITY, SATISFACTORY QUALITY or FITNESS FOR A PARTICULAR
 * PURPOSE.  See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * version 3 along with this program.  If not, see
 * <http://www.gnu.org/licenses/>
 *
 * Authored by: Andrea Azzarone <azzaronea@gmail.com>
 *
 */

#include <gtest/gtest.h>
 
#include "UnityshellPrivate.h"
#include "DeltaRestrainment-Inl.h"

using namespace unity;

namespace
{
const unsigned int RectangleWidth = 100;
const unsigned int RectangleHeight = 200;
const unsigned int RectangleX = 50;
const unsigned int RectangleY = 25;

const nux::Geometry Rectangle =
{
  RectangleX,
  RectangleY,
  RectangleWidth,
  RectangleHeight
};

const nux::Point2D<int> PointTL (RectangleX, RectangleY);
const nux::Point2D<int> PointBR (RectangleX + RectangleWidth,
                                 RectangleY + RectangleHeight);

}

TEST(DeltaRestrainment, RestrainOutWidth)
{
  int x = 1;
  int y = 0;

  util::restrainDelta(x, y, Rectangle, PointBR);

  EXPECT_EQ (x, 0);
  EXPECT_EQ (y, 0);
}

TEST(DeltaRestrainment, RestrainOutHeight)
{
  int x = 0;
  int y = 1;

  util::restrainDelta(x, y, Rectangle, PointBR);

  EXPECT_EQ (x, 0);
  EXPECT_EQ (y, 0);
}

TEST(DeltaRestrainment, RestrainOutX)
{
  int x = -1;
  int y = 0;

  util::restrainDelta(x, y, Rectangle, PointTL);

  EXPECT_EQ (x, 0);
  EXPECT_EQ (y, 0);
}

TEST(DeltaRestrainment, RestrainOutY)
{
  int x = 0;
  int y = -1;

  util::restrainDelta(x, y, Rectangle, PointTL);

  EXPECT_EQ (x, 0);
  EXPECT_EQ (y, 0);
}

TEST(TestUnityshellPrivate, TestShortcutForKeycode)
{
  // The key codes of a us layout; 'x' has no key.
  auto keycode_of = [] (char c) -> unsigned {
    switch (c)
    {
      case 'a': return 38;
      case 'f': return 41;
      case 'm': return 58;
      default: return 0;
    }
  };
  std::vector<char> shortcuts = {'a', 'f', 'x', 'm'};

  EXPECT_EQ(impl::ShortcutForKeycode(shortcuts, 38, keycode_of), 'a');
  EXPECT_EQ(impl::ShortcutForKeycode(shortcuts, 41, keycode_of), 'f');
  EXPECT_EQ(impl::ShortcutForKeycode(shortcuts, 58, keycode_of), 'm');

  // A key that carries no shortcut.
  EXPECT_EQ(impl::ShortcutForKeycode(shortcuts, 24, keycode_of), 0);

  // Key code 0 is "no key": a shortcut without a key must not match it.
  EXPECT_EQ(impl::ShortcutForKeycode(shortcuts, 0, keycode_of), 0);

  EXPECT_EQ(impl::ShortcutForKeycode({}, 38, keycode_of), 0);

  // Only ASCII shortcuts are looked up.
  int calls = 0;
  auto counting = [&calls] (char) -> unsigned { ++calls; return 38; };
  EXPECT_EQ(impl::ShortcutForKeycode({static_cast<char>(0xd1)}, 38, counting), 0);
  EXPECT_EQ(calls, 0);
}

TEST(TestUnityshellPrivate, TestCreateActionString)
{
  EXPECT_EQ(impl::CreateActionString("<Super>", 'a'), "<Super>a");
  EXPECT_EQ(impl::CreateActionString("<Super>", '1'), "<Super>1");

  EXPECT_EQ(impl::CreateActionString("<Alt>", 'a'), "<Alt>a");
  EXPECT_EQ(impl::CreateActionString("<Alt>", '1'), "<Alt>1");

  EXPECT_EQ(impl::CreateActionString("<Super>", '1', impl::ActionModifiers::USE_NUMPAD), "<Super>KP_1");

  EXPECT_EQ(impl::CreateActionString("<Super>", '1', impl::ActionModifiers::USE_SHIFT), "<Super><Shift>1");

  EXPECT_EQ(impl::CreateActionString("<Super>", '1', impl::ActionModifiers::USE_SHIFT_NUMPAD), "<Super><Shift>KP_1");
}


// UNITY-20261220-002: the lock stamp names its session; only a stamp of an ended session is dropped.
namespace
{
using impl::LockStampAction;
using impl::LockStampRead;
using impl::LockStampSession;
using impl::LockedHintValue;

impl::LockStampDecision Decide(bool automatic, LockStampRead read, std::string const& stamp, std::string const& current,
                               LockStampSession stamped = LockStampSession::UNKNOWN,
                               LockedHintValue hint = LockedHintValue::UNKNOWN)
{
  return impl::DecideLockStamp(automatic, read, stamp, current, stamped, hint);
}

void ExpectDecision(impl::LockStampDecision d, LockStampAction action, int row)
{
  EXPECT_EQ(d.action, action);
  EXPECT_EQ(d.row, row);
}
}

TEST(TestUnityshellPrivate, LockStampNoStamp)
{
  ExpectDecision(Decide(false, LockStampRead::MISSING, "", "5"), LockStampAction::NONE, 0);
  ExpectDecision(Decide(true, LockStampRead::MISSING, "", "5"), LockStampAction::NONE, 0);
}

TEST(TestUnityshellPrivate, LockStampAutomaticLoginAlwaysPrompts)
{
  ExpectDecision(Decide(true, LockStampRead::READ, "3", "5", LockStampSession::GONE, LockedHintValue::NO),
                 LockStampAction::PROMPT, 1);
  ExpectDecision(Decide(true, LockStampRead::UNREADABLE, "", ""), LockStampAction::PROMPT, 1);
}

TEST(TestUnityshellPrivate, LockStampUnreadablePrompts)
{
  ExpectDecision(Decide(false, LockStampRead::UNREADABLE, "", "5", LockStampSession::GONE, LockedHintValue::NO),
                 LockStampAction::PROMPT, 2);
}

TEST(TestUnityshellPrivate, LockStampEmptyPrompts)
{
  ExpectDecision(Decide(false, LockStampRead::READ, "", "5", LockStampSession::GONE, LockedHintValue::NO),
                 LockStampAction::PROMPT, 3);
}

TEST(TestUnityshellPrivate, LockStampGarbagePrompts)
{
  ExpectDecision(Decide(false, LockStampRead::READ, "3\n", "5", LockStampSession::GONE, LockedHintValue::NO),
                 LockStampAction::PROMPT, 4);
  ExpectDecision(Decide(false, LockStampRead::READ, "../x", "5", LockStampSession::GONE, LockedHintValue::NO),
                 LockStampAction::PROMPT, 4);
  ExpectDecision(Decide(false, LockStampRead::READ, std::string(65, '1'), "5", LockStampSession::GONE,
                        LockedHintValue::NO), LockStampAction::PROMPT, 4);
}

TEST(TestUnityshellPrivate, LockStampCurrentSessionUnknownPrompts)
{
  // Also the case of a session whose Display is not ours: its id is not used.
  ExpectDecision(Decide(false, LockStampRead::READ, "3", "", LockStampSession::GONE, LockedHintValue::NO),
                 LockStampAction::PROMPT, 5);
}

TEST(TestUnityshellPrivate, LockStampSameSessionPrompts)
{
  ExpectDecision(Decide(false, LockStampRead::READ, "5", "5", LockStampSession::GONE, LockedHintValue::NO),
                 LockStampAction::PROMPT, 6);
  ExpectDecision(Decide(false, LockStampRead::READ, "c2", "c2"), LockStampAction::PROMPT, 6);
}

TEST(TestUnityshellPrivate, LockStampEndedSessionRemoved)
{
  ExpectDecision(Decide(false, LockStampRead::READ, "3", "5", LockStampSession::GONE, LockedHintValue::NO),
                 LockStampAction::REMOVE, 7);
  ExpectDecision(Decide(false, LockStampRead::READ, "3", "5", LockStampSession::CLOSING, LockedHintValue::NO),
                 LockStampAction::REMOVE, 7);
}

TEST(TestUnityshellPrivate, LockStampOtherSessionOtherwisePrompts)
{
  // A live other session, a lookup error or a spent deadline, or a current session that may be locked.
  ExpectDecision(Decide(false, LockStampRead::READ, "3", "5", LockStampSession::ALIVE, LockedHintValue::NO),
                 LockStampAction::PROMPT, 8);
  ExpectDecision(Decide(false, LockStampRead::READ, "3", "5", LockStampSession::ERROR, LockedHintValue::NO),
                 LockStampAction::PROMPT, 8);
  ExpectDecision(Decide(false, LockStampRead::READ, "3", "5", LockStampSession::UNKNOWN, LockedHintValue::NO),
                 LockStampAction::PROMPT, 8);
  ExpectDecision(Decide(false, LockStampRead::READ, "3", "5", LockStampSession::GONE, LockedHintValue::YES),
                 LockStampAction::PROMPT, 8);
  ExpectDecision(Decide(false, LockStampRead::READ, "3", "5", LockStampSession::GONE, LockedHintValue::UNKNOWN),
                 LockStampAction::PROMPT, 8);
}

TEST(TestUnityshellPrivate, LockStampSessionIdFormat)
{
  EXPECT_TRUE(impl::IsPlainSessionId("3"));
  EXPECT_TRUE(impl::IsPlainSessionId("c12"));
  EXPECT_TRUE(impl::IsPlainSessionId(std::string(64, 'a')));
  EXPECT_FALSE(impl::IsPlainSessionId(""));
  EXPECT_FALSE(impl::IsPlainSessionId(std::string(65, 'a')));
  EXPECT_FALSE(impl::IsPlainSessionId("3 "));
  EXPECT_FALSE(impl::IsPlainSessionId("_33"));
}

TEST(TestUnityshellPrivate, LockStampSameXDisplay)
{
  EXPECT_TRUE(impl::SameXDisplay(":0", ":0"));
  EXPECT_TRUE(impl::SameXDisplay(":0", ":0.0"));
  EXPECT_TRUE(impl::SameXDisplay(":1.0", ":1"));
  EXPECT_FALSE(impl::SameXDisplay(":0", ":1"));
  EXPECT_FALSE(impl::SameXDisplay(":0", ""));
  EXPECT_FALSE(impl::SameXDisplay("", ""));
  EXPECT_FALSE(impl::SameXDisplay(":10", ":1"));
  EXPECT_FALSE(impl::SameXDisplay("localhost:10.0", ":10"));
  EXPECT_TRUE(impl::SameXDisplay("localhost:10.0", "localhost:10"));
}
