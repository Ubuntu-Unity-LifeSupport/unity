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
 * Authored by: Marco Trevisan (Treviño) <marco@ubuntu.com>
 *
 */

#include <gmock/gmock.h>

#include <Nux/Nux.h>
#include "PanelStyle.h"
#include "test_standalone_wm.h"
#include "unity-shared/DecorationStyle.h"
#include "unity-shared/SecondClickShield.h"
#include "unity-shared/WindowButtons.h"
#include "unity-shared/WindowButtonPriv.h"

namespace unity
{
namespace
{

struct TestWindowButtons : public testing::Test
{
  StandaloneWindow::Ptr AddFakeWindowToWM(Window xid)
  {
    auto fake_window = std::make_shared<StandaloneWindow>(xid);
    wm->AddStandaloneWindow(fake_window);

    return fake_window;
  }

  internal::WindowButton* GetWindowButtonByType(panel::WindowButtonType type)
  {
    for (auto* area : wbuttons.GetChildren())
    {
      auto button = dynamic_cast<internal::WindowButton*>(area);

      if (button && button->GetType() == type)
        return button;
    }

    return nullptr;
  }

  struct MockWindowButtons : WindowButtons
  {
    MOCK_METHOD0(QueueDraw, void());
  };

  panel::Style panel_style;
  testing::NiceMock<MockWindowButtons> wbuttons;
  testwrapper::StandaloneWM wm;
};

TEST_F(TestWindowButtons, Construction)
{
  EXPECT_EQ(wbuttons.monitor(), 0);
  EXPECT_EQ(wbuttons.controlled_window(), 0);
  EXPECT_EQ(wbuttons.opacity(), 1.0f);
  EXPECT_EQ(wbuttons.focused(), true);

  ASSERT_NE(GetWindowButtonByType(panel::WindowButtonType::CLOSE), nullptr);
  ASSERT_NE(GetWindowButtonByType(panel::WindowButtonType::MINIMIZE), nullptr);
  ASSERT_NE(GetWindowButtonByType(panel::WindowButtonType::MAXIMIZE), nullptr);
  ASSERT_NE(GetWindowButtonByType(panel::WindowButtonType::UNMAXIMIZE), nullptr);

  ASSERT_EQ(GetWindowButtonByType(panel::WindowButtonType::CLOSE)->GetParentObject(), &wbuttons);
  ASSERT_EQ(GetWindowButtonByType(panel::WindowButtonType::MINIMIZE)->GetParentObject(), &wbuttons);
  ASSERT_EQ(GetWindowButtonByType(panel::WindowButtonType::MAXIMIZE)->GetParentObject(), &wbuttons);
  ASSERT_EQ(GetWindowButtonByType(panel::WindowButtonType::UNMAXIMIZE)->GetParentObject(), &wbuttons);
}

TEST_F(TestWindowButtons, OpacitySet)
{
  wbuttons.opacity = 0.555f;
  EXPECT_EQ(wbuttons.opacity(), 0.555f);

  wbuttons.opacity = -0.355f;
  EXPECT_EQ(wbuttons.opacity(), 0.0f);

  wbuttons.opacity = 5.355f;
  EXPECT_EQ(wbuttons.opacity(), 1.0f);
}

TEST_F(TestWindowButtons, ChangingOpacityQueuesDraw)
{
  EXPECT_CALL(wbuttons, QueueDraw()).Times(1);
  wbuttons.opacity = 0.555f;

  EXPECT_CALL(wbuttons, QueueDraw()).Times(0);
  wbuttons.opacity = 0.555f;
}

TEST_F(TestWindowButtons, ChangingFocusedQueuesDraw)
{
  EXPECT_CALL(wbuttons, QueueDraw()).Times(1);
  wbuttons.focused = false;

  EXPECT_CALL(wbuttons, QueueDraw()).Times(0);
  wbuttons.focused = false;

  EXPECT_CALL(wbuttons, QueueDraw()).Times(1);
  wbuttons.focused = true;
}

TEST_F(TestWindowButtons, ChangingControlledWindowUpdatesCloseButton)
{
  Window xid = 12345;
  auto fake_win = AddFakeWindowToWM(xid);
  ASSERT_TRUE(fake_win->closable);
  wbuttons.controlled_window = xid;
  EXPECT_TRUE(GetWindowButtonByType(panel::WindowButtonType::CLOSE)->enabled());

  xid = 54321;
  fake_win = AddFakeWindowToWM(xid);
  fake_win->closable = false;
  wbuttons.controlled_window = xid;
  EXPECT_FALSE(GetWindowButtonByType(panel::WindowButtonType::CLOSE)->enabled());
}

TEST_F(TestWindowButtons, ChangingControlledWindowUpdatesMinimizeButton)
{
  Window xid = 12345;
  auto fake_win = AddFakeWindowToWM(xid);
  ASSERT_TRUE(fake_win->minimizable);
  wbuttons.controlled_window = xid;
  EXPECT_TRUE(GetWindowButtonByType(panel::WindowButtonType::MINIMIZE)->enabled());

  xid = 54321;
  fake_win = AddFakeWindowToWM(xid);
  fake_win->minimizable = false;
  wbuttons.controlled_window = xid;
  EXPECT_FALSE(GetWindowButtonByType(panel::WindowButtonType::MINIMIZE)->enabled());
}


XEvent Press(Time when, int x, int y, unsigned button = Button1)
{
  XEvent event = {};
  event.xbutton.type = ButtonPress;
  event.xbutton.button = button;
  event.xbutton.time = when;
  event.xbutton.x_root = x;
  event.xbutton.y_root = y;
  return event;
}

struct TestWindowButtonsDoubleClick : TestWindowButtons
{
  TestWindowButtonsDoubleClick()
    : overlay_buttons(new testing::NiceMock<MockWindowButtons>())
    , time(decoration::Style::Get()->DoubleClickMaxTimeDelta())
    , closed(0)
  {
    AddFakeWindowToWM(12345);
    wbuttons.controlled_window = 12345;
    wbuttons.close_clicked.connect([this] { ++closed; });
  }

  ~TestWindowButtonsDoubleClick()
  {
    nux::GetGraphicsDisplay()->GetCurrentEvent().x11_timestamp = 0;
  }

  void CloseOverlayAt(Time when, Time held = 0)
  {
    for (auto* area : overlay_buttons->GetChildren())
    {
      auto button = dynamic_cast<internal::WindowButton*>(area);

      if (button && button->GetType() == panel::WindowButtonType::CLOSE)
      {
        button->overlay_mode = true;
        button->enabled = true;
        Click(button, when, held);
      }
    }
  }

  void ClickCloseAt(Time when, Time held = 0)
  {
    Click(GetWindowButtonByType(panel::WindowButtonType::CLOSE), when, held);
  }

  void Click(internal::WindowButton* button, Time when, Time held)
  {
    SecondClickShield::Default().HandleEvent(Press(when, 10, 10), true);
    nux::GetGraphicsDisplay()->GetCurrentEvent().x11_timestamp = when + held;
    button->click.emit(button);
  }

  nux::ObjectPtr<testing::NiceMock<MockWindowButtons>> overlay_buttons;
  unsigned time;
  int closed;
};

TEST_F(TestWindowButtonsDoubleClick, SecondClickDoesNotCloseTheWindow)
{
  CloseOverlayAt(1000);
  ClickCloseAt(1000 + time - 1);
  EXPECT_EQ(closed, 0);
}

TEST_F(TestWindowButtonsDoubleClick, LaterClickClosesTheWindow)
{
  CloseOverlayAt(1000);
  ClickCloseAt(1000 + time);
  EXPECT_EQ(closed, 1);
}

TEST_F(TestWindowButtonsDoubleClick, HeldSecondClickDoesNotCloseTheWindow)
{
  CloseOverlayAt(1000);
  ClickCloseAt(1000 + time - 1, time);
  EXPECT_EQ(closed, 0);
}

TEST_F(TestWindowButtonsDoubleClick, HeldFirstClickKeepsTheWindow)
{
  CloseOverlayAt(1000, time);
  ClickCloseAt(1000 + 2 * time - 1);
  EXPECT_EQ(closed, 0);
}

TEST_F(TestWindowButtonsDoubleClick, EveryLaterClickClosesTheWindow)
{
  CloseOverlayAt(1000);
  ClickCloseAt(100000);
  ClickCloseAt(100001);
  EXPECT_EQ(closed, 2);
}

struct TestSecondClickShieldPress : testing::Test
{
  TestSecondClickShieldPress()
    : shield(SecondClickShield::Default())
  {
    shield.Remove();
  }

  SecondClickShield& shield;
};

TEST_F(TestSecondClickShieldPress, OnlyAPressOnAnOverlayArms)
{
  shield.HandleEvent(Press(200000, 100, 100), false);
  EXPECT_FALSE(shield.IsArmed());

  shield.HandleEvent(Press(210000, 100, 100), true);
  EXPECT_TRUE(shield.IsArmed());

  shield.HandleEvent(Press(210100, 100, 100), false);
  EXPECT_FALSE(shield.IsArmed());
}

TEST_F(TestSecondClickShieldPress, SecondPressOnTheOverlayDisarms)
{
  shield.HandleEvent(Press(220000, 100, 100), true);
  shield.HandleEvent(Press(220100, 101, 100), true);
  EXPECT_FALSE(shield.IsArmed());

  // the same press, handed on once more
  shield.HandleEvent(Press(220100, 101, 100), true);
  EXPECT_FALSE(shield.IsArmed());
}

TEST_F(TestSecondClickShieldPress, PressElsewhereOnTheOverlayIsAFirstOne)
{
  shield.HandleEvent(Press(230000, 100, 100), true);
  shield.HandleEvent(Press(230100, 200, 100), true);
  EXPECT_TRUE(shield.IsArmed());
}

TEST_F(TestSecondClickShieldPress, SamePressArmsIfEitherOneIsOnTheOverlay)
{
  shield.HandleEvent(Press(250000, 100, 100), false);
  shield.HandleEvent(Press(250000, 100, 100), true);
  EXPECT_TRUE(shield.IsArmed());

  shield.HandleEvent(Press(260000, 100, 100), true);
  shield.HandleEvent(Press(260000, 100, 100), false);
  EXPECT_TRUE(shield.IsArmed());
}

TEST_F(TestSecondClickShieldPress, SamePressTwiceAndWheelChangeNothing)
{
  shield.HandleEvent(Press(240000, 100, 100), true);
  shield.HandleEvent(Press(240000, 100, 100), true);
  shield.HandleEvent(Press(240050, 100, 100, Button4), false);
  EXPECT_TRUE(shield.IsArmed());
  EXPECT_EQ(shield.LastPressTime(), 240000);
}

TEST(TestSecondClickShield, TimeLeft)
{
  EXPECT_EQ(SecondClickShield::TimeLeft(1000, 1000, 400), 400u);
  EXPECT_EQ(SecondClickShield::TimeLeft(1000, 1150, 400), 250u);
  EXPECT_EQ(SecondClickShield::TimeLeft(1000, 1400, 400), 0u);
  EXPECT_EQ(SecondClickShield::TimeLeft(1000, 999, 400), 0u);
  EXPECT_EQ(SecondClickShield::TimeLeft(0xffffffff - 99, 100, 400), 200u);
}

struct TestWindowButton : public testing::Test
{
  TestWindowButton()
    : button(panel::WindowButtonType::CLOSE)
  {}

  struct MockWindowButton : internal::WindowButton
  {
    MockWindowButton(panel::WindowButtonType type)
      : internal::WindowButton(type)
    {}

    MOCK_METHOD0(QueueDraw, void());
  };

  panel::Style panel_style;
  testing::NiceMock<MockWindowButton> button;
};

TEST_F(TestWindowButton, Construction)
{
  EXPECT_EQ(button.GetType(), panel::WindowButtonType::CLOSE);
  EXPECT_TRUE(button.enabled());
  EXPECT_FALSE(button.overlay_mode());
}

TEST_F(TestWindowButton, ChangingOverlayModeQueueDraws)
{
  EXPECT_CALL(button, QueueDraw()).Times(1);
  button.overlay_mode = true;
}

TEST_F(TestWindowButton, EnableProperty)
{
  ASSERT_TRUE(button.enabled());
  EXPECT_EQ(button.enabled(), button.IsViewEnabled());

  EXPECT_CALL(button, QueueDraw()).Times(1);
  button.enabled = false;
  ASSERT_FALSE(button.enabled());
  EXPECT_EQ(button.enabled(), button.IsViewEnabled());

  EXPECT_CALL(button, QueueDraw()).Times(0);
  button.enabled = false;
  ASSERT_FALSE(button.enabled());
  EXPECT_EQ(button.enabled(), button.IsViewEnabled());
}
}
}
