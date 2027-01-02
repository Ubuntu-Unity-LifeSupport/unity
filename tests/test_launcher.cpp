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
 * Authored by: Andrea Azzarone <andrea.azzarone@canonical.com>
 *              Marco Trevisan <marco.trevisan@canonical.com>
 */

#include <fstream>
#include <list>
#include <sys/stat.h>
#include <glib/gstdio.h>
#include <gmock/gmock.h>
#include "test_uscreen_mock.h"
using namespace testing;

#include <Nux/Nux.h>
#include <Nux/BaseWindow.h>

#include "launcher/MockLauncherIcon.h"
#include "launcher/Launcher.h"
#include "launcher/PinnablePath.h"
#include "unity-shared/PanelStyle.h"
#include "unity-shared/IconRenderer.h"
#include "unity-shared/UBusMessages.h"
#include "unity-shared/UnitySettings.h"
#include "test_standalone_wm.h"
#include "test_utils.h"

namespace unity
{
namespace launcher
{
namespace
{

const int STARTING_ANIMATION_DURATION = 150;

class MockMockLauncherIcon : public launcher::MockLauncherIcon
{
public:
  typedef nux::ObjectPtr<MockMockLauncherIcon> Ptr;
  typedef testing::NiceMock<MockMockLauncherIcon> Nice;

  MockMockLauncherIcon(IconType type = IconType::APPLICATION)
    : MockLauncherIcon(type)
  {
    ON_CALL(*this, SetQuirk(_, _, _)).WillByDefault(Invoke([this] (ApplicationLauncherIcon::Quirk q, bool v, int m) { MockLauncherIcon::SetQuirk(q, v, m); }));
    ON_CALL(*this, SetQuirk(_, _)).WillByDefault(Invoke([this] (ApplicationLauncherIcon::Quirk q, bool v) { MockLauncherIcon::SetQuirk(q, v); }));
    ON_CALL(*this, SkipQuirkAnimation(_, _)).WillByDefault(Invoke([this] (ApplicationLauncherIcon::Quirk q, int m) { MockLauncherIcon::SkipQuirkAnimation(q, m); }));
  }

  MOCK_METHOD1(ShouldHighlightOnDrag, bool(DndData const&));
  MOCK_METHOD1(Stick, void(bool));
  MOCK_CONST_METHOD0(IsSticky, bool());
  MOCK_METHOD2(PerformScroll, void(ScrollDirection, Time));
  MOCK_METHOD0(HideTooltip, void());
  MOCK_METHOD0(PromptHideTooltip, void());
  MOCK_METHOD3(SetQuirk, void(ApplicationLauncherIcon::Quirk, bool, int));
  MOCK_METHOD2(SetQuirk, void(ApplicationLauncherIcon::Quirk, bool));
  MOCK_METHOD2(SkipQuirkAnimation, void(ApplicationLauncherIcon::Quirk, int));
};

}

class TestLauncher : public Test
{
public:
  class MockLauncher : public Launcher
  {
  public:
    MockLauncher(MockableBaseWindow* parent)
      : Launcher(parent)
    {}

    void SetExternalDragState()
    {
      SetActionState(Launcher::LauncherActionState::ACTION_DRAG_EXTERNAL);
    }

    bool IsExternalDragState()
    {
      return GetActionState() == Launcher::LauncherActionState::ACTION_DRAG_EXTERNAL;
    }

    bool IsIconDragState()
    {
      return GetActionState() == Launcher::LauncherActionState::ACTION_DRAG_ICON;
    }

    bool dragged_icon_painted_away = false;

    void CancelDrag()
    {
      drag_window_->drag_cancel_request.emit();
    }

    bool IsActionStateDragCancelled()
    {
      return GetActionState() == Launcher::LauncherActionState::ACTION_DRAG_ICON_CANCELLED;
    }

    AbstractLauncherIcon::Ptr MouseIconIntersection(int x, int y) const
    {
      for (auto const& icon : *model_)
      {
        if (dragged_icon_painted_away && drag_window_ && icon == drag_icon_)
          continue;

        auto const& center = icon->GetCenter(monitor());

        int absolute_y = y + offset_y_;

        if (absolute_y > center.y - GetIconSize()/2.0f && absolute_y < center.y + GetIconSize()/2.0f)
          return icon;
      }

      return AbstractLauncherIcon::Ptr();
    }

    using Launcher::IconBackgroundIntensity;
    using Launcher::StartIconDrag;
    using Launcher::ShowDragWindow;
    using Launcher::EndIconDrag;
    using Launcher::UpdateDragWindowPosition;
    using Launcher::HideDragWindow;
    using Launcher::ResetMouseDragState;
    using Launcher::DndIsSpecialRequest;
    using Launcher::ProcessDndEnter;
    using Launcher::ProcessDndLeave;
    using Launcher::ProcessDndMove;
    using Launcher::ProcessDndDrop;
    using Launcher::drag_icon_position_;
    using Launcher::icon_under_mouse_;
    using Launcher::IconStartingBlinkValue;
    using Launcher::IconStartingPulseValue;
    using Launcher::HandleBarrierEvent;
    using Launcher::SetHidden;
    using Launcher::HandleUrgentIcon;
    using Launcher::SetUrgentTimer;
    using Launcher::SetIconUnderMouse;
    using Launcher::OnUrgentTimeout;
    using Launcher::IsOverlayOpen;
    using Launcher::sources_;
    using Launcher::animating_urgent_icons_;
    using Launcher::urgent_animation_period_;

    std::string PinnablePathForUri(std::string const& uri) const
    {
      return PinnablePath(uri, pinnable_rules_);
    }

    bool IsDndActive() const
    {
      return hide_machine_.GetQuirk(LauncherHideMachine::EXTERNAL_DND_ACTIVE);
    }

    using Launcher::dnd_hovered_icon_;
    using Launcher::drag_action_;
    using Launcher::dnd_data_;

    PinnableRules pinnable_rules_;
    int offset_y_ = 0;
  };

  TestLauncher()
    : parent_window_(new MockableBaseWindow("TestLauncherWindow"))
    , model_(new LauncherModel)
    , options_(new Options)
    , launcher_(new MockLauncher(parent_window_.GetPointer()))
  {
    launcher_->options = options_;
    launcher_->SetModel(model_);
  }

  std::vector<MockMockLauncherIcon::Ptr> AddMockIcons(unsigned number, AbstractLauncherIcon::IconType type = AbstractLauncherIcon::IconType::APPLICATION)
  {
    std::vector<MockMockLauncherIcon::Ptr> icons;
    int icon_size = launcher_->GetIconSize();
    int monitor = launcher_->monitor();
    auto const& launcher_geo = launcher_->GetGeometry();
    int model_pre_size = model_->Size();

    for (unsigned i = 0; i < number; ++i)
    {
      MockMockLauncherIcon::Ptr icon(new MockMockLauncherIcon::Nice(type));
      icon->SetCenter(nux::Point3(launcher_geo.x + icon_size/2.0f, launcher_geo.y + icon_size/2.0f * (i+1) + 1, 0), monitor);

      icons.push_back(icon);
      model_->AddIcon(icon);
    }

    EXPECT_EQ(icons.size(), number);
    EXPECT_EQ(model_pre_size + number, number);

    return icons;
  }

  panel::Style panel_style;
  MockUScreen uscreen;
  testwrapper::StandaloneWM WM;
  nux::ObjectPtr<MockableBaseWindow> parent_window_;
  LauncherModel::Ptr model_;
  Options::Ptr options_;
  nux::ObjectPtr<MockLauncher> launcher_;
};

struct TestWindowCompositor
{
  static void SetMousePosition(int x, int y)
  {
    nux::GetWindowCompositor()._mouse_position = nux::Point(x, y);
  }
};

TEST_F(TestLauncher, TestMouseWheelScroll)
{
  MockMockLauncherIcon::Ptr icon(new MockMockLauncherIcon::Nice);
  model_->AddIcon(icon);

  launcher_->SetHover(true);
  launcher_->icon_under_mouse_ = icon;

  unsigned long key_flags = 0;

  EXPECT_CALL(*icon, PerformScroll(AbstractLauncherIcon::ScrollDirection::UP, _));
  launcher_->RecvMouseWheel(0, 0, 20, 0, key_flags);

  EXPECT_CALL(*icon, PerformScroll(AbstractLauncherIcon::ScrollDirection::DOWN, _));
  launcher_->RecvMouseWheel(0, 0, -20, 0, key_flags);

  launcher_->SetHover(false);
}

TEST_F(TestLauncher, TestMouseWheelScrollAltPressed)
{
  int initial_scroll_delta;

  launcher_->SetHover(true);
  initial_scroll_delta = launcher_->GetDragDelta();

  unsigned long key_flags = 0;

  launcher_->RecvMouseWheel(0, 0, 20, 0, key_flags);
  EXPECT_EQ((launcher_->GetDragDelta()), initial_scroll_delta);

  key_flags |= nux::NUX_STATE_ALT;

  // scroll down
  launcher_->RecvMouseWheel(0, 0, 20, 0, key_flags);
  EXPECT_EQ((launcher_->GetDragDelta() - initial_scroll_delta), 25);

  // scroll up - alt pressed
  launcher_->RecvMouseWheel(0, 0, -20, 0, key_flags);
  EXPECT_EQ(launcher_->GetDragDelta(), initial_scroll_delta);

  launcher_->SetHover(false);
}

TEST_F(TestLauncher, TestIconBackgroundIntensity)
{
  MockMockLauncherIcon::Ptr first(new MockMockLauncherIcon::Nice);
  model_->AddIcon(first);

  MockMockLauncherIcon::Ptr second(new MockMockLauncherIcon::Nice);
  model_->AddIcon(second);

  MockMockLauncherIcon::Ptr third(new MockMockLauncherIcon::Nice);
  model_->AddIcon(third);

  options_->backlight_mode = BACKLIGHT_NORMAL;
  options_->launch_animation = LAUNCH_ANIMATION_PULSE;

  first->SetQuirk(AbstractLauncherIcon::Quirk::RUNNING, true);
  second->SetQuirk(AbstractLauncherIcon::Quirk::RUNNING, true);
  third->SetQuirk(AbstractLauncherIcon::Quirk::RUNNING, false);

  Utils::WaitForTimeoutMSec(STARTING_ANIMATION_DURATION);

  EXPECT_THAT(launcher_->IconBackgroundIntensity(first), Gt(0.0f));
  EXPECT_THAT(launcher_->IconBackgroundIntensity(second), Gt(0.0f));
  EXPECT_EQ(launcher_->IconBackgroundIntensity(third), 0.0f);
}

TEST_F(TestLauncher, DragLauncherIconCancelRestoresIconOrder)
{
  auto const& icons = AddMockIcons(3);

  auto const& icon1 = icons[0];
  auto const& icon2 = icons[1];
  auto const& icon3 = icons[2];

  // Start dragging icon2
  launcher_->StartIconDrag(icon2);
  launcher_->ShowDragWindow();

  // Moving icon2 at the end
  auto const& center3 = icon3->GetCenter(launcher_->monitor());
  launcher_->UpdateDragWindowPosition(center3.x, center3.y);

  auto it = model_->begin();
  ASSERT_EQ(*it, icon1); it++;
  ASSERT_EQ(*it, icon3); it++;
  ASSERT_EQ(*it, icon2);

  // Moving icon2 at the begin
  auto const& center1 = icon1->GetCenter(launcher_->monitor());
  launcher_->UpdateDragWindowPosition(center1.x, center1.y);

  it = model_->begin();
  ASSERT_EQ(*it, icon2); it++;
  ASSERT_EQ(*it, icon1); it++;
  ASSERT_EQ(*it, icon3);

  bool model_saved = false;
  model_->saved.connect([&model_saved] { model_saved = true; });

  // Emitting the drag cancel request
  launcher_->GetDraggedIcon()->drag_cancel_request.emit();
  EXPECT_TRUE(launcher_->IsActionStateDragCancelled());

  // The icon order should be reset
  it = model_->begin();
  ASSERT_EQ(*it, icon1); it++;
  ASSERT_EQ(*it, icon2); it++;
  ASSERT_EQ(*it, icon3);

  EXPECT_FALSE(model_saved);

  launcher_->HideDragWindow();

  // Let's wait the drag icon animation to be completed
  Utils::WaitPendingEvents();
  EXPECT_EQ(launcher_->GetDraggedIcon(), nullptr);
}

struct TestLauncherPress : TestLauncher
{
  TestLauncherPress()
    : icons(AddMockIcons(3))
    , clicks(0)
  {
    for (unsigned i = 0; i < icons.size(); ++i)
    {
      auto position = icons[i]->GetCenter(launcher_->monitor());
      position.y = launcher_->GetIconSize() * (i + 0.5f);
      icons[i]->SetCenter(position, launcher_->monitor());
      icons[i]->mouse_click.connect([this] (int, int, unsigned long) { ++clicks; });
    }

    center = icons[1]->GetCenter(launcher_->monitor());
  }

  void Press() { launcher_->RecvMouseDown(center.x, center.y, NUX_EVENT_BUTTON1_DOWN, 0); }
  void Release(int y = 0) { launcher_->RecvMouseUp(center.x, center.y + y, NUX_EVENT_BUTTON1_UP, 0); }

  void Move(int dy)
  {
    y_ += dy;
    launcher_->RecvMouseDrag(center.x, center.y + y_, 0, dy, NUX_STATE_BUTTON1_DOWN, 0);
  }

  void PressForLong()
  {
    Press();
    Utils::WaitUntilMSec([this] { return launcher_->IsIconDragState(); }, true, 2000);
    launcher_->dragged_icon_painted_away = true;
  }

  std::vector<MockMockLauncherIcon::Ptr> icons;
  nux::Point3 center;
  int clicks;

private:
  int y_ = 0;
};

TEST_F(TestLauncherPress, ShortPressIsAClick)
{
  Press();
  Release();
  EXPECT_EQ(clicks, 1);
}

TEST_F(TestLauncherPress, LongPressIsAClick)
{
  for (int i = 1; i <= 2; ++i)
  {
    PressForLong();
    EXPECT_NE(launcher_->GetDraggedIcon(), nullptr);

    Release();
    EXPECT_EQ(clicks, i);
    EXPECT_EQ(launcher_->GetDraggedIcon(), nullptr);
    EXPECT_FALSE(launcher_->IsIconDragState());
  }

  // The next short one is a click of its own
  Press();
  EXPECT_FALSE(launcher_->IsIconDragState());
  Release();
  EXPECT_EQ(clicks, 3);
}

TEST_F(TestLauncherPress, ReleaseBeforeTheIconIsPaintedAwayIsAClick)
{
  PressForLong();
  launcher_->dragged_icon_painted_away = false;
  Release();
  EXPECT_EQ(clicks, 1);
}

TEST_F(TestLauncherPress, LongPressOfATremblingHandIsAClick)
{
  int index = model_->IconIndex(icons[1]);
  center.y -= launcher_->GetIconSize() / 2 - 2;
  EXPECT_CALL(*icons[1], Stick(_)).Times(0);
  PressForLong();

  for (int dy : {4, -8, 7, -5, 3})
    Move(dy);

  Release(1);
  EXPECT_EQ(clicks, 1);
  EXPECT_EQ(model_->IconIndex(icons[1]), index);
}

TEST_F(TestLauncherPress, MovedAwayAndBackIsNotAClick)
{
  PressForLong();
  Move(20);
  Move(-20);
  Release();
  EXPECT_EQ(clicks, 0);

  Utils::WaitUntilMSec([this] { return launcher_->GetDraggedIcon(); }, false, 2000);
  PressForLong();
  Release();
  EXPECT_EQ(clicks, 1);
}

TEST_F(TestLauncherPress, CancelledDragIsNotAClick)
{
  PressForLong();
  launcher_->CancelDrag();
  ASSERT_TRUE(launcher_->IsActionStateDragCancelled());
  Release();
  EXPECT_EQ(clicks, 0);
}

TEST_F(TestLauncherPress, AnotherButtonDuringALongPressIsNotAClick)
{
  PressForLong();
  launcher_->RecvMouseUp(center.x, center.y, NUX_EVENT_BUTTON2_UP, 0);
  EXPECT_EQ(clicks, 0);

  Release();
  EXPECT_EQ(clicks, 0);
}

TEST_F(TestLauncherPress, IconRemovedWhileItIsHeld)
{
  PressForLong();
  model_->RemoveIcon(icons[1]);
  EXPECT_EQ(launcher_->GetDraggedIcon(), nullptr);

  Move(20);
  Release();
  EXPECT_EQ(clicks, 0);
  EXPECT_FALSE(launcher_->IsIconDragState());

  // The next press is one like any other
  center = icons[2]->GetCenter(launcher_->monitor());
  PressForLong();
  Release();
  EXPECT_EQ(clicks, 1);
}

TEST_F(TestLauncherPress, ReleaseOverAnotherIconIsNotAClick)
{
  PressForLong();
  auto const& other = icons[2]->GetCenter(launcher_->monitor());
  Release(other.y - center.y);
  EXPECT_EQ(clicks, 0);
}

TEST_F(TestLauncher, DragLauncherIconSavesIconOrderIfPositionHasChanged)
{
  auto const& icons = AddMockIcons(3);

  auto const& icon1 = icons[0];
  auto const& icon2 = icons[1];
  auto const& icon3 = icons[2];

  // Start dragging icon2
  launcher_->StartIconDrag(icon2);
  launcher_->ShowDragWindow();
  ASSERT_EQ(launcher_->drag_icon_position_, model_->IconIndex(icon2));

  // Moving icon2 at the end
  auto const& center3 = icon3->GetCenter(launcher_->monitor());
  launcher_->UpdateDragWindowPosition(center3.x, center3.y);

  EXPECT_CALL(*icon2, Stick(true));

  ASSERT_NE(launcher_->drag_icon_position_, model_->IconIndex(icon2));
  launcher_->EndIconDrag();

  // The icon order should be reset
  auto it = model_->begin();
  ASSERT_EQ(*it, icon1); it++;
  ASSERT_EQ(*it, icon3); it++;
  ASSERT_EQ(*it, icon2);

  // Let's wait the drag icon animation to be completed
  Utils::WaitUntilMSec([this] { return launcher_->GetDraggedIcon(); }, false, 2000);
  EXPECT_EQ(launcher_->GetDraggedIcon(), nullptr);
}

TEST_F(TestLauncher, DragLauncherIconSavesIconOrderIfPositionHasNotChanged)
{
  auto const& icons = AddMockIcons(3);

  auto const& icon1 = icons[0];
  auto const& icon2 = icons[1];
  auto const& icon3 = icons[2];

  // Start dragging icon2
  launcher_->StartIconDrag(icon2);
  launcher_->ShowDragWindow();
  ASSERT_EQ(launcher_->drag_icon_position_, model_->IconIndex(icon2));

  // Moving icon2 at the end
  auto center3 = icon3->GetCenter(launcher_->monitor());
  launcher_->UpdateDragWindowPosition(center3.x, center3.y);

  // Swapping the centers
  icon3->SetCenter(icon2->GetCenter(launcher_->monitor()), launcher_->monitor());
  icon2->SetCenter(center3, launcher_->monitor());

  // Moving icon2 back to the middle
  center3 = icon3->GetCenter(launcher_->monitor());
  launcher_->UpdateDragWindowPosition(center3.x, center3.y);

  bool model_saved = false;
  model_->saved.connect([&model_saved] { model_saved = true; });

  ASSERT_EQ(launcher_->drag_icon_position_, model_->IconIndex(icon2));
  launcher_->EndIconDrag();

  // The icon order should be reset
  auto it = model_->begin();
  ASSERT_EQ(*it, icon1); it++;
  ASSERT_EQ(*it, icon2); it++;
  ASSERT_EQ(*it, icon3);

  EXPECT_FALSE(model_saved);

  // Let's wait the drag icon animation to be completed
  Utils::WaitUntilMSec([this] { return launcher_->GetDraggedIcon(); }, false, 2000);
  EXPECT_EQ(launcher_->GetDraggedIcon(), nullptr);
}

TEST_F(TestLauncher, DragLauncherIconSticksApplicationIcon)
{
  auto const& icons = AddMockIcons(1);

  MockMockLauncherIcon::Ptr app(new MockMockLauncherIcon(AbstractLauncherIcon::IconType::APPLICATION));
  model_->AddIcon(app);

  // Start dragging app icon
  launcher_->StartIconDrag(app);
  launcher_->ShowDragWindow();

  // Moving app icon to the beginning
  auto const& center = icons[0]->GetCenter(launcher_->monitor());
  launcher_->UpdateDragWindowPosition(center.x, center.y);

  EXPECT_CALL(*app, Stick(true));
  launcher_->EndIconDrag();
}

TEST_F(TestLauncher, DragLauncherIconSticksDeviceIcon)
{
  auto const& icons = AddMockIcons(1);

  MockMockLauncherIcon::Ptr device(new MockMockLauncherIcon(AbstractLauncherIcon::IconType::DEVICE));
  model_->AddIcon(device);

  // Start dragging device icon
  launcher_->StartIconDrag(device);
  launcher_->ShowDragWindow();

  // Moving device icon to the beginning
  auto const& center = icons[0]->GetCenter(launcher_->monitor());
  launcher_->UpdateDragWindowPosition(center.x, center.y);

  EXPECT_CALL(*device, Stick(true));
  launcher_->EndIconDrag();
}

TEST_F(TestLauncher, DragLauncherIconHidesOverLauncherEmitsMouseEnter)
{
  bool mouse_entered = false;

  launcher_->mouse_enter.connect([&mouse_entered] (int x, int y, unsigned long, unsigned long) {
    mouse_entered = true;
    EXPECT_EQ(x, 1);
    EXPECT_EQ(y, 2);
  });

  auto const& abs_geo = launcher_->GetAbsoluteGeometry();
  TestWindowCompositor::SetMousePosition(abs_geo.x + 1, abs_geo.y + 2);
  launcher_->HideDragWindow();
  EXPECT_TRUE(mouse_entered);
}

TEST_F(TestLauncher, DragLauncherIconHidesOutsideLauncherEmitsMouseEnter)
{
  bool mouse_entered = false;
  launcher_->mouse_enter.connect([&mouse_entered] (int, int, unsigned long, unsigned long)
                                 { mouse_entered = true; });

  auto const& abs_geo = launcher_->GetAbsoluteGeometry();
  TestWindowCompositor::SetMousePosition(abs_geo.x - 1, abs_geo.y - 2);
  launcher_->HideDragWindow();
  EXPECT_FALSE(mouse_entered);
}

TEST_F(TestLauncher, EdgeBarriersIgnoreEvents)
{
  auto const& launcher_geo = launcher_->GetAbsoluteGeometry();
  auto barrier = std::make_shared<ui::PointerBarrierWrapper>();
  auto event = std::make_shared<ui::BarrierEvent>(0, 0, 0, 100);
  launcher_->SetHidden(true);

  event->x = launcher_geo.x-1;
  event->y = launcher_geo.y;
  EXPECT_EQ(launcher_->HandleBarrierEvent(barrier, event),
            ui::EdgeBarrierSubscriber::Result::IGNORED);

  event->x = launcher_geo.x+launcher_geo.width+1;
  event->y = launcher_geo.y;
  EXPECT_EQ(launcher_->HandleBarrierEvent(barrier, event),
            ui::EdgeBarrierSubscriber::Result::IGNORED);

  options_->reveal_trigger = RevealTrigger::EDGE;
  event->x = launcher_geo.x+launcher_geo.width/2;
  event->y = launcher_geo.y - 1;
  EXPECT_EQ(launcher_->HandleBarrierEvent(barrier, event),
            ui::EdgeBarrierSubscriber::Result::IGNORED);

  options_->reveal_trigger = RevealTrigger::CORNER;
  event->x = launcher_geo.x+launcher_geo.width/2;
  event->y = launcher_geo.y;
  EXPECT_EQ(launcher_->HandleBarrierEvent(barrier, event),
            ui::EdgeBarrierSubscriber::Result::IGNORED);
}

TEST_F(TestLauncher, EdgeBarriersHandlesEvent)
{
  glib::Object<GSettings> gsettings(g_settings_new("com.canonical.Unity.Launcher"));
  auto launcher_geo = launcher_->GetAbsoluteGeometry();
  auto barrier = std::make_shared<ui::PointerBarrierWrapper>();
  auto event = std::make_shared<ui::BarrierEvent>(0, 0, 0, 100);
  launcher_->SetHidden(true);

  g_settings_set_enum(gsettings, "launcher-position", static_cast<int>(LauncherPosition::LEFT));
  options_->reveal_trigger = RevealTrigger::EDGE;

  for (int x = launcher_geo.x; x < launcher_geo.x+launcher_geo.width; ++x)
  {
    for (int y = launcher_geo.y; y < launcher_geo.y+launcher_geo.height; ++y)
    {
      event->x = x;
      event->y = y;
      ASSERT_EQ(launcher_->HandleBarrierEvent(barrier, event),
                ui::EdgeBarrierSubscriber::Result::HANDLED);
    }
  }

  options_->reveal_trigger = RevealTrigger::CORNER;

  for (int x = launcher_geo.x; x < launcher_geo.x+launcher_geo.width; ++x)
  {
    for (int y = launcher_geo.y-10; y < launcher_geo.y; ++y)
    {
      event->x = x;
      event->y = y;
      ASSERT_EQ(launcher_->HandleBarrierEvent(barrier, event),
                ui::EdgeBarrierSubscriber::Result::HANDLED);
    }
  }

  g_settings_set_enum(gsettings, "launcher-position", static_cast<int>(LauncherPosition::BOTTOM));
  launcher_geo = launcher_->GetAbsoluteGeometry();
  options_->reveal_trigger = RevealTrigger::EDGE;
  int panel_height = panel::Style::Instance().PanelHeight(launcher_->monitor());

  for (int y = launcher_geo.y; y < launcher_geo.y+launcher_geo.height; ++y)
  {
    for (int x = launcher_geo.x + panel_height; x < launcher_geo.x+launcher_geo.width; ++x)
    {
      event->x = x;
      event->y = y;
      ASSERT_EQ(launcher_->HandleBarrierEvent(barrier, event),
                ui::EdgeBarrierSubscriber::Result::HANDLED);
    }
  }

  options_->reveal_trigger = RevealTrigger::CORNER;

  for (int y = launcher_geo.y; y < launcher_geo.y+launcher_geo.height; ++y)
  {
    for (int x = launcher_geo.x; x < launcher_geo.x + panel_height; ++x)
    {
      event->x = x;
      event->y = y;
      ASSERT_EQ(launcher_->HandleBarrierEvent(barrier, event),
                ui::EdgeBarrierSubscriber::Result::HANDLED);
    }
  }

  g_settings_reset(gsettings, "launcher-position");
}

TEST_F(TestLauncher, DndIsSpecialRequest)
{
  EXPECT_TRUE(launcher_->DndIsSpecialRequest("MyFile.desktop"));
  EXPECT_TRUE(launcher_->DndIsSpecialRequest("/full/path/to/MyFile.desktop"));
  EXPECT_TRUE(launcher_->DndIsSpecialRequest("application://MyFile.desktop"));
  EXPECT_TRUE(launcher_->DndIsSpecialRequest("file://MyFile.desktop"));
  EXPECT_TRUE(launcher_->DndIsSpecialRequest("file://full/path/to/MyFile.desktop"));
  EXPECT_TRUE(launcher_->DndIsSpecialRequest("device://uuuid"));

  EXPECT_FALSE(launcher_->DndIsSpecialRequest("MyFile.txt"));
  EXPECT_FALSE(launcher_->DndIsSpecialRequest("/full/path/to/MyFile.txt"));
  EXPECT_FALSE(launcher_->DndIsSpecialRequest("file://full/path/to/MyFile.txt"));
}

struct TestLauncherDnd : TestLauncher
{
  TestLauncherDnd()
    : home_(glib::String(g_dir_make_tmp("unity-dnd-XXXXXX", nullptr)).Str())
    , program_(AddFile("foo.desktop", "[Desktop Entry]\nType=Application\nName=Foo\nExec=/bin/sh\n"))
    , text_(AddFile("foo.txt", "foo"))
  {
    launcher_->pinnable_rules_.home = home_;
    // The centers of the icons are absolute, and there's the panel above
    parent_window_->SetGeometry(nux::Geometry(0, 24, 64, 1000));
    launcher_->offset_y_ = 24;
    launcher_->add_request.connect([this] (std::string const& uri, AbstractLauncherIcon::Ptr const& before) {
      requests_.push_back(uri);
      EXPECT_EQ(before, launcher_->dnd_hovered_icon_);
      EXPECT_TRUE(before);
    });
  }

  ~TestLauncherDnd()
  {
    g_unlink(program_.c_str());
    g_unlink(text_.c_str());
    g_rmdir(home_.c_str());
  }

  std::string AddFile(std::string const& name, std::string const& content)
  {
    auto const& path = home_ + "/" + name;
    std::ofstream(path) << content;
    EXPECT_EQ(chmod(path.c_str(), 0755), 0);
    return path;
  }

  MockMockLauncherIcon::Ptr AddIcon(AbstractLauncherIcon::IconType type, bool sticky,
                                    AbstractLauncherIcon::Position position = AbstractLauncherIcon::Position::FLOATING)
  {
    MockMockLauncherIcon::Ptr icon(new MockMockLauncherIcon::Nice(type));
    ON_CALL(*icon, IsSticky()).WillByDefault(Return(sticky));
    icon->position = position;
    icon->SetSortPriority(model_->Size());
    icon->SetQuirk(AbstractLauncherIcon::Quirk::VISIBLE, true);
    icon->SetCenter(nux::Point3(0, launcher_->GetIconSize() * (model_->Size() + 0.5f), 0), launcher_->monitor());
    model_->AddIcon(icon);
    return icon;
  }

  void AddLauncherIcons()
  {
    using IconType = AbstractLauncherIcon::IconType;
    bfb_ = AddIcon(IconType::HOME, true, AbstractLauncherIcon::Position::BEGIN);
    pinned1_ = AddIcon(IconType::APPLICATION, true);
    pinned2_ = AddIcon(IconType::APPLICATION, true);
    running1_ = AddIcon(IconType::APPLICATION, false);
    running2_ = AddIcon(IconType::APPLICATION, false);
    last_ = AddIcon(IconType::EXPO, true);
  }

  void Start(std::string const& path)
  {
    launcher_->DndStarted("file://" + path + "\r\n");
    launcher_->ProcessDndEnter();
  }

  void Move(int y)
  {
    auto const& geo = parent_window_->GetGeometry();
    ASSERT_EQ(geo.y, 24);
    launcher_->ProcessDndMove(geo.x, y, {});
  }

  void Move(MockMockLauncherIcon::Ptr const& icon, int delta = 0) { Move(icon->GetCenter(launcher_->monitor()).y + delta); }

  // The icon before the gap, or the gap if this isn't there
  AbstractLauncherIcon::Ptr BeforeGap() const
  {
    AbstractLauncherIcon::Ptr previous;

    for (auto const& icon : *model_)
    {
      if (icon == launcher_->dnd_hovered_icon_)
        return previous;

      previous = icon;
    }

    return launcher_->dnd_hovered_icon_;
  }

  bool HasGap() const { return bool(launcher_->dnd_hovered_icon_); }

  std::string home_;
  std::string program_;
  std::string text_;
  std::vector<std::string> requests_;
  MockMockLauncherIcon::Ptr bfb_, pinned1_, pinned2_, running1_, running2_, last_;
};

TEST_F(TestLauncherDnd, DropPinsIntoTheGap)
{
  AddLauncherIcons();
  Start(program_);
  EXPECT_FALSE(HasGap());

  Move(pinned2_, -5);
  ASSERT_TRUE(HasGap());
  EXPECT_EQ(BeforeGap(), pinned1_);
  EXPECT_EQ(launcher_->drag_action_, nux::DNDACTION_COPY);
  EXPECT_TRUE(launcher_->IsExternalDragState());

  launcher_->ProcessDndDrop(0, 0);
  ASSERT_EQ(requests_.size(), 1u);
  EXPECT_EQ(requests_.front(), "file://" + program_);
  EXPECT_FALSE(HasGap());
  EXPECT_FALSE(launcher_->IsExternalDragState());
}

TEST_F(TestLauncherDnd, GapOnTheSideOfThePointer)
{
  AddLauncherIcons();
  Start(program_);

  // Small movements over the same half don't move the gap
  for (int delta : {-10, -9, -10, -1})
  {
    Move(pinned2_, delta);
    EXPECT_EQ(BeforeGap(), pinned1_);
  }

  for (int delta : {1, 10, 9, 10})
  {
    Move(pinned2_, delta);
    EXPECT_EQ(BeforeGap(), pinned2_);
  }
}

TEST_F(TestLauncherDnd, GapAboveTheRunningApplications)
{
  AddLauncherIcons();
  Start(program_);

  for (auto const& icon : {running1_, running2_, last_})
  {
    for (int delta : {-5, 5})
    {
      Move(icon, delta);
      EXPECT_EQ(BeforeGap(), pinned2_);
    }
  }

  Move(last_, launcher_->GetIconSize() * 3);
  EXPECT_EQ(BeforeGap(), pinned2_);

  launcher_->ProcessDndDrop(0, 0);
  EXPECT_EQ(requests_.size(), 1u);
}

TEST_F(TestLauncherDnd, GapWithAPinBelowTheRunningApplications)
{
  AddLauncherIcons();
  auto const& pinned3 = AddIcon(AbstractLauncherIcon::IconType::APPLICATION, true);
  Start(program_);

  Move(running1_, -5);
  EXPECT_EQ(BeforeGap(), pinned2_);

  Move(running1_, 5);
  EXPECT_EQ(BeforeGap(), pinned2_);

  Move(running2_, 5);
  EXPECT_EQ(BeforeGap(), running2_);

  Move(pinned3, -5);
  EXPECT_EQ(BeforeGap(), last_);

  Move(pinned3, launcher_->GetIconSize() * 3);
  EXPECT_EQ(BeforeGap(), pinned3);
}

TEST_F(TestLauncherDnd, GapBelowTheIcons)
{
  using IconType = AbstractLauncherIcon::IconType;
  auto const& first = AddIcon(IconType::APPLICATION, true);
  auto const& second = AddIcon(IconType::APPLICATION, true);
  Start(program_);

  Move(second, launcher_->GetIconSize() * 3);
  EXPECT_EQ(BeforeGap(), second);

  Move(first, -5);
  ASSERT_TRUE(HasGap());
  EXPECT_FALSE(BeforeGap());
}

TEST_F(TestLauncherDnd, GapOutOfTheDevices)
{
  using IconType = AbstractLauncherIcon::IconType;
  auto const& pinned = AddIcon(IconType::APPLICATION, true);
  auto const& device1 = AddIcon(IconType::DEVICE, false);
  auto const& device2 = AddIcon(IconType::DEVICE, false);
  Start(program_);

  Move(device1, 5);
  EXPECT_EQ(BeforeGap(), pinned);

  Move(device2, -5);
  EXPECT_EQ(BeforeGap(), device2);
}

TEST_F(TestLauncherDnd, NoGapAboveTheIcons)
{
  AddLauncherIcons();
  Start(program_);

  Move(-launcher_->GetIconSize());
  EXPECT_FALSE(HasGap());
  EXPECT_EQ(launcher_->drag_action_, nux::DNDACTION_NONE);
}

TEST_F(TestLauncherDnd, NoGapOverFixedIcons)
{
  AddLauncherIcons();
  Start(program_);
  Move(pinned2_, -5);
  ASSERT_TRUE(HasGap());

  Move(bfb_);
  EXPECT_FALSE(HasGap());
  EXPECT_EQ(launcher_->drag_action_, nux::DNDACTION_NONE);

  Move(pinned2_, -5);
  EXPECT_TRUE(HasGap());

  Move(bfb_);
  launcher_->ProcessDndDrop(0, 0);
  EXPECT_TRUE(requests_.empty());
}

TEST_F(TestLauncherDnd, NoGapWithoutIcons)
{
  Start(program_);
  Move(100);
  EXPECT_FALSE(HasGap());

  launcher_->ProcessDndDrop(0, 0);
  EXPECT_TRUE(requests_.empty());
}

TEST_F(TestLauncherDnd, OtherFilesChangeNothing)
{
  AddLauncherIcons();

  for (auto const& icon : {bfb_, pinned1_, pinned2_, running1_, running2_, last_})
  {
    EXPECT_CALL(*icon, SetQuirk(_, _)).Times(0);
    EXPECT_CALL(*icon, SetQuirk(_, _, _)).Times(0);
  }

  for (auto const& data : {text_, program_ + "\r\nfile://" + text_, program_ + "\r\nfile://" + home_ + "/bar.desktop", std::string()})
  {
    Start(data);
    EXPECT_FALSE(launcher_->IsDndActive());

    Move(pinned2_, -5);
    EXPECT_FALSE(HasGap());
    EXPECT_FALSE(launcher_->IsExternalDragState());
    EXPECT_EQ(launcher_->drag_action_, nux::DNDACTION_NONE);

    launcher_->ProcessDndDrop(0, 0);
    launcher_->DndFinished();
    EXPECT_TRUE(requests_.empty());
  }
}

TEST_F(TestLauncherDnd, FileChangedDuringTheDrag)
{
  AddLauncherIcons();
  Start(program_);
  Move(pinned2_, -5);
  ASSERT_TRUE(HasGap());

  chmod(program_.c_str(), 0644);
  launcher_->ProcessDndDrop(0, 0);
  EXPECT_TRUE(requests_.empty());
  EXPECT_FALSE(HasGap());
}

TEST_F(TestLauncherDnd, LeaveClosesTheGap)
{
  AddLauncherIcons();
  Start(program_);
  EXPECT_TRUE(launcher_->IsDndActive());
  Move(pinned2_, -5);
  ASSERT_TRUE(HasGap());

  launcher_->ProcessDndLeave();
  EXPECT_FALSE(HasGap());
  EXPECT_FALSE(launcher_->IsExternalDragState());

  // Back again, with the same drag
  launcher_->ProcessDndEnter();
  Move(pinned2_, -5);
  EXPECT_TRUE(HasGap());

  launcher_->ProcessDndLeave();
  launcher_->DndFinished();
  EXPECT_FALSE(HasGap());
  EXPECT_FALSE(launcher_->IsDndActive());
}

TEST_F(TestLauncherDnd, DataOfAnUnannouncedDragIsForgotten)
{
  AddLauncherIcons();
  launcher_->ProcessDndEnter();
  launcher_->dnd_data_.Fill(("file://" + program_).c_str());
  Move(pinned2_, -5);
  EXPECT_TRUE(HasGap());

  launcher_->ProcessDndLeave();
  EXPECT_TRUE(launcher_->dnd_data_.Uris().empty());

  launcher_->ProcessDndEnter();
  Move(pinned2_, -5);
  EXPECT_FALSE(HasGap());
}

TEST_F(TestLauncherDnd, DataOfAnAnnouncedDragIsKept)
{
  AddLauncherIcons();
  Start("/any/text.txt");
  ASSERT_FALSE(launcher_->dnd_data_.Uris().empty());

  launcher_->ProcessDndEnter();
  launcher_->ProcessDndLeave();
  EXPECT_FALSE(launcher_->dnd_data_.Uris().empty());

  launcher_->DndFinished();
  EXPECT_TRUE(launcher_->dnd_data_.Uris().empty());
}

TEST_F(TestLauncherDnd, DropAfterDndFinished)
{
  AddLauncherIcons();
  Start(program_);
  Move(pinned2_, -5);

  launcher_->DndFinished();
  EXPECT_FALSE(launcher_->IsDndActive());
  ASSERT_TRUE(HasGap());

  launcher_->ProcessDndDrop(0, 0);
  EXPECT_EQ(requests_.size(), 1u);
  EXPECT_FALSE(HasGap());
}

TEST_F(TestLauncherDnd, NoDropAfterDndFinished)
{
  AddLauncherIcons();
  Start(program_);
  Move(pinned2_, -5);
  launcher_->DndFinished();
  ASSERT_TRUE(HasGap());

  Utils::WaitUntilMSec([this] { return !HasGap(); }, true, 2000);
  EXPECT_FALSE(launcher_->IsExternalDragState());

  launcher_->ProcessDndDrop(0, 0);
  EXPECT_TRUE(requests_.empty());
}

TEST_F(TestLauncherDnd, NewDragWhileWaitingForTheDrop)
{
  AddLauncherIcons();
  Start(program_);
  Move(pinned2_, -5);
  launcher_->DndFinished();
  ASSERT_TRUE(HasGap());

  Start(text_);
  EXPECT_FALSE(HasGap());
  Move(pinned2_, -5);
  EXPECT_FALSE(HasGap());

  launcher_->DndFinished();
  Start(program_);
  Move(pinned2_, -5);
  Utils::WaitForTimeoutMSec(700);
  EXPECT_TRUE(HasGap());
}

TEST_F(TestLauncherDnd, EdgeReleasesDuringDnd)
{
  auto barrier = std::make_shared<ui::PointerBarrierWrapper>();
  auto event = std::make_shared<ui::BarrierEvent>(0, 0, 0, 100);

  launcher_->DndStarted("file://" + program_);

  EXPECT_EQ(launcher_->HandleBarrierEvent(barrier, event),
            ui::EdgeBarrierSubscriber::Result::NEEDS_RELEASE);
}

TEST_F(TestLauncher, IconStartingPulseValue)
{
  MockMockLauncherIcon::Ptr icon(new MockMockLauncherIcon::Nice);

  icon->SetQuirk(AbstractLauncherIcon::Quirk::STARTING, true);

  // Pulse value should start at 1.
  EXPECT_FLOAT_EQ(launcher_->IconStartingPulseValue(icon), 1.0);
}

TEST_F(TestLauncher, IconStartingBlinkValue)
{
  MockMockLauncherIcon::Ptr icon(new MockMockLauncherIcon::Nice);

  icon->SetQuirk(AbstractLauncherIcon::Quirk::STARTING, true);

  // Pulse value should start at 0.
  EXPECT_FLOAT_EQ(launcher_->IconStartingBlinkValue(icon), 1.0);
}

TEST_F(TestLauncher, HighlightingEmptyUrisOnDragMoveIsIgnored)
{
  MockMockLauncherIcon::Ptr first(new MockMockLauncherIcon::Nice);
  model_->AddIcon(first);

  EXPECT_CALL(*first, ShouldHighlightOnDrag(_)).Times(0);
  launcher_->ProcessDndMove(0,0,{});
}

TEST_F(TestLauncher, UrgentIconTimerStart)
{
  auto icon = AddMockIcons(1).front();
  launcher_->SetHidden(true);
  icon->SetQuirk(AbstractLauncherIcon::Quirk::URGENT, true);
  ASSERT_THAT(launcher_->sources_.GetSource("urgent-timeout"), IsNull());
  ASSERT_TRUE(launcher_->animating_urgent_icons_.empty());

  launcher_->HandleUrgentIcon(icon);
  EXPECT_THAT(launcher_->sources_.GetSource("urgent-timeout"), NotNull());
  ASSERT_EQ(std::set<AbstractLauncherIcon::Ptr>({icon}), launcher_->animating_urgent_icons_);
}

TEST_F(TestLauncher, UrgentIconSaved)
{
  auto icon = AddMockIcons(1).front();
  launcher_->SetHidden(true);
  icon->SetQuirk(AbstractLauncherIcon::Quirk::URGENT, true);
  ASSERT_TRUE(launcher_->animating_urgent_icons_.empty());

  launcher_->HandleUrgentIcon(icon);
  ASSERT_EQ(std::set<AbstractLauncherIcon::Ptr>({icon}), launcher_->animating_urgent_icons_);
}

TEST_F(TestLauncher, UrgentIconIsHandled)
{
  auto icon = AddMockIcons(1).front();
  launcher_->SetHidden(true);
  icon->SetQuirk(AbstractLauncherIcon::Quirk::URGENT, true);
  ASSERT_TRUE(launcher_->animating_urgent_icons_.empty());

  launcher_->HandleUrgentIcon(icon);
  ASSERT_EQ(std::set<AbstractLauncherIcon::Ptr>({icon}), launcher_->animating_urgent_icons_);
}

TEST_F(TestLauncher, UrgentIconsUnhandling)
{
  auto icons = AddMockIcons(2);
  launcher_->SetHidden(true);

  for (auto const& icon : icons)
  {
    icon->SetQuirk(AbstractLauncherIcon::Quirk::URGENT, true);
    launcher_->HandleUrgentIcon(icon);
  }

  ASSERT_FALSE(launcher_->animating_urgent_icons_.empty());
  ASSERT_THAT(launcher_->sources_.GetSource("urgent-timeout"), NotNull());

  icons[0]->SetQuirk(AbstractLauncherIcon::Quirk::URGENT, false);
  launcher_->HandleUrgentIcon(icons[0]);

  ASSERT_EQ(std::set<AbstractLauncherIcon::Ptr>({icons[1]}), launcher_->animating_urgent_icons_);
  EXPECT_THAT(launcher_->sources_.GetSource("urgent-timeout"), NotNull());

  icons[1]->SetQuirk(AbstractLauncherIcon::Quirk::URGENT, false);
  launcher_->HandleUrgentIcon(icons[1]);
  EXPECT_TRUE(launcher_->animating_urgent_icons_.empty());
  EXPECT_THAT(launcher_->sources_.GetSource("urgent-timeout"), IsNull());
}

TEST_F(TestLauncher, UrgentIconTimerTimeout)
{
  auto icons = AddMockIcons(5);
  launcher_->SetHidden(true);

  for (unsigned i = 0; i < icons.size(); ++i)
  {
    bool urgent = ((i % 2) == 0);
    icons[i]->SetQuirk(AbstractLauncherIcon::Quirk::URGENT, urgent);

    InSequence seq;
    EXPECT_CALL(*icons[i], SetQuirk(AbstractLauncherIcon::Quirk::URGENT, false, launcher_->monitor())).Times(urgent ? 1 : 0);
    EXPECT_CALL(*icons[i], SkipQuirkAnimation(AbstractLauncherIcon::Quirk::URGENT, launcher_->monitor())).Times(urgent ? 1 : 0);
    EXPECT_CALL(*icons[i], SetQuirk(AbstractLauncherIcon::Quirk::URGENT, true, launcher_->monitor())).Times(urgent ? 1 : 0);
  }

  ASSERT_EQ(launcher_->urgent_animation_period_, 0);

  // Simulate timer call
  ASSERT_FALSE(launcher_->OnUrgentTimeout());

  EXPECT_THAT(launcher_->urgent_animation_period_, Gt(0));
  EXPECT_THAT(launcher_->sources_.GetSource("urgent-timeout"), NotNull());
}

TEST_F(TestLauncher, UrgentIconTimerReset)
{
  auto icon = AddMockIcons(1).front();
  launcher_->SetHidden(true);
  icon->SetQuirk(AbstractLauncherIcon::Quirk::URGENT, true);
  ASSERT_EQ(launcher_->urgent_animation_period_, 0);

  launcher_->HandleUrgentIcon(icon);
  launcher_->OnUrgentTimeout();

  ASSERT_THAT(launcher_->urgent_animation_period_, Gt(0));

  icon->SetQuirk(AbstractLauncherIcon::Quirk::URGENT, false);
  launcher_->HandleUrgentIcon(icon);

  icon->SetQuirk(AbstractLauncherIcon::Quirk::URGENT, true);
  launcher_->HandleUrgentIcon(icon);

  EXPECT_EQ(launcher_->urgent_animation_period_, 0);
}

  
TEST_F(TestLauncher, UrgentIconsAnimateAfterLauncherIsRevealed)
{
  auto icons = AddMockIcons(5);
  launcher_->SetHidden(true);

  for (unsigned i = 0; i < icons.size(); ++i)
  {
    icons[i]->SetQuirk(AbstractLauncherIcon::Quirk::URGENT, (i % 2) == 0);
    EXPECT_CALL(*icons[i], SetQuirk(AbstractLauncherIcon::Quirk::URGENT, _, _)).Times(0);
    launcher_->HandleUrgentIcon(icons[i]);
  }

  launcher_->SetHidden(false);

  for (auto const& icon : icons)
  {
    Mock::VerifyAndClearExpectations(icon.GetPointer());
    bool urgent = icon->GetQuirk(AbstractLauncherIcon::Quirk::URGENT, launcher_->monitor());

    InSequence seq;
    EXPECT_CALL(*icon, SetQuirk(AbstractLauncherIcon::Quirk::URGENT, false, launcher_->monitor())).Times(urgent ? 1 : 0);
    EXPECT_CALL(*icon, SkipQuirkAnimation(AbstractLauncherIcon::Quirk::URGENT, launcher_->monitor())).Times(urgent ? 1 : 0);
    EXPECT_CALL(*icon, SetQuirk(AbstractLauncherIcon::Quirk::URGENT, true, launcher_->monitor())).Times(urgent ? 1 : 0);

    launcher_->HandleUrgentIcon(icon);
  }

  Utils::WaitPendingEvents();
}

TEST_F(TestLauncher, IsOverlayOpen)
{
  EXPECT_FALSE(launcher_->IsOverlayOpen());
}

TEST_F(TestLauncher, IsOverlayOpenDash)
{
  GVariant* info = g_variant_new(UBUS_OVERLAY_FORMAT_STRING, "dash", TRUE, launcher_->monitor(), 0, 0);
  UBusManager().SendMessage(UBUS_OVERLAY_SHOWN, info);
  Utils::WaitUntilMSec([this] { return launcher_->IsOverlayOpen(); });
  EXPECT_TRUE(launcher_->IsOverlayOpen());
}

TEST_F(TestLauncher, IsOverlayOpenHud)
{
  GVariant* info = g_variant_new(UBUS_OVERLAY_FORMAT_STRING, "hud", TRUE, launcher_->monitor(), 0, 0);
  UBusManager().SendMessage(UBUS_OVERLAY_SHOWN, info);
  Utils::WaitUntilMSec([this] { return launcher_->IsOverlayOpen(); });
  EXPECT_TRUE(launcher_->IsOverlayOpen());
}

TEST_F(TestLauncher, IsOverlayOpenSpread)
{
  WM->SetScaleActive(true);
  EXPECT_TRUE(launcher_->IsOverlayOpen());
}

TEST_F(TestLauncher, IsOverlayOpenExpo)
{
  WM->SetExpoActive(true);
  EXPECT_TRUE(launcher_->IsOverlayOpen());
}

TEST_F(TestLauncher, DesaturateAllIconsOnSpread)
{
  auto const& icons = AddMockIcons(5);
  icons[g_random_int()%icons.size()]->SetQuirk(AbstractLauncherIcon::Quirk::ACTIVE, true);

  WM->SetScaleActive(true);

  Utils::WaitUntilMSec([this, &icons] {
    for (auto const& icon : icons)
    {
      if (!icon->GetQuirk(AbstractLauncherIcon::Quirk::DESAT, launcher_->monitor()))
        return false;
    }
    return true;
  });

  for (auto const& icon : icons)
  {
    for (int i = 0; i < static_cast<int>(monitors::MAX); ++i)
      ASSERT_EQ(launcher_->monitor() == i, icon->GetQuirk(AbstractLauncherIcon::Quirk::DESAT, i));
  }
}

TEST_F(TestLauncher, SaturateAllIconsOnSpreadTerminated)
{
  auto const& icons = AddMockIcons(5);
  icons[g_random_int()%icons.size()]->SetQuirk(AbstractLauncherIcon::Quirk::ACTIVE, true);

  for (auto const& icon : icons)
    EXPECT_CALL(*icon, SetQuirk(AbstractLauncherIcon::Quirk::DESAT, false, launcher_->monitor()));

  WM->terminate_spread.emit();
}

TEST_F(TestLauncher, SaturatesAllIconsOnSpreadWithMouseOver)
{
  auto const& icons = AddMockIcons(5);
  icons[g_random_int()%icons.size()]->SetQuirk(AbstractLauncherIcon::Quirk::ACTIVE, true);

  for (auto const& icon : icons)
    EXPECT_CALL(*icon, SetQuirk(AbstractLauncherIcon::Quirk::DESAT, true, _)).Times(0);

  launcher_->SetHover(true);
  WM->SetScaleActive(true);

  Utils::WaitPendingEvents();
}

TEST_F(TestLauncher, DesaturateInactiveIconsOnAppSpread)
{
  auto const& icons = AddMockIcons(5);
  icons[g_random_int()%icons.size()]->SetQuirk(AbstractLauncherIcon::Quirk::ACTIVE, true);

  WM->SetScaleActiveForGroup(true);

  Utils::WaitUntilMSec([this, &icons] {
    for (auto const& icon : icons)
    {
      if (icon->GetQuirk(AbstractLauncherIcon::Quirk::ACTIVE, launcher_->monitor()) == icon->GetQuirk(AbstractLauncherIcon::Quirk::DESAT, launcher_->monitor()))
        return false;
    }
    return true;
  });

  for (auto const& icon : icons)
    ASSERT_NE(icon->GetQuirk(AbstractLauncherIcon::Quirk::ACTIVE, launcher_->monitor()), icon->GetQuirk(AbstractLauncherIcon::Quirk::DESAT, launcher_->monitor()));
}

TEST_F(TestLauncher, SaturatesAllIconsOnAppSpreadMouseMove)
{
  auto const& icons = AddMockIcons(5);
  unsigned active_idx = g_random_int()%icons.size();
  icons[active_idx]->SetQuirk(AbstractLauncherIcon::Quirk::ACTIVE, true);

  launcher_->SetHover(true);
  WM->SetScaleActiveForGroup(true);

  Utils::WaitUntilMSec([this, &icons] {
    for (auto const& icon : icons)
    {
      if (icon->GetQuirk(AbstractLauncherIcon::Quirk::ACTIVE, launcher_->monitor()) == icon->GetQuirk(AbstractLauncherIcon::Quirk::DESAT, launcher_->monitor()))
        return false;
    }
    return true;
  });

  for (auto const& icon : icons)
    ASSERT_NE(icon->GetQuirk(AbstractLauncherIcon::Quirk::ACTIVE, launcher_->monitor()), icon->GetQuirk(AbstractLauncherIcon::Quirk::DESAT, launcher_->monitor()));

  auto const& active_center = icons[active_idx]->GetCenter(launcher_->monitor());
  launcher_->mouse_move.emit(active_center.x, active_center.y, 0, 0, 0, 0);

  for (auto const& icon : icons)
    ASSERT_NE(icon->GetQuirk(AbstractLauncherIcon::Quirk::ACTIVE, launcher_->monitor()), icon->GetQuirk(AbstractLauncherIcon::Quirk::DESAT, launcher_->monitor()));

  auto const& other_center = icons[(active_idx+1)%icons.size()]->GetCenter(launcher_->monitor());
  launcher_->mouse_move.emit(other_center.x, other_center.y, 0, 0, 0, 0);

  for (auto const& icon : icons)
    ASSERT_FALSE(icon->GetQuirk(AbstractLauncherIcon::Quirk::DESAT, launcher_->monitor()));

  launcher_->SetHover(false);
  for (auto const& icon : icons)
    ASSERT_NE(icon->GetQuirk(AbstractLauncherIcon::Quirk::ACTIVE, launcher_->monitor()), icon->GetQuirk(AbstractLauncherIcon::Quirk::DESAT, launcher_->monitor()));

  launcher_->SetHover(true);
  for (auto const& icon : icons)
    ASSERT_FALSE(icon->GetQuirk(AbstractLauncherIcon::Quirk::DESAT, launcher_->monitor()));
}

TEST_F(TestLauncher, DesaturateActiveIconOnAppSpreadIconUpdate)
{
  auto const& icons = AddMockIcons(5);
  unsigned active_idx = g_random_int()%icons.size();
  icons[active_idx]->SetQuirk(AbstractLauncherIcon::Quirk::ACTIVE, true);

  launcher_->SetHover(true);
  WM->SetScaleActiveForGroup(true);

  Utils::WaitPendingEvents();
  for (auto const& icon : icons)
    ASSERT_NE(icon->GetQuirk(AbstractLauncherIcon::Quirk::ACTIVE, launcher_->monitor()), icon->GetQuirk(AbstractLauncherIcon::Quirk::DESAT, launcher_->monitor()));

  unsigned new_active_idx = (active_idx+1)%icons.size();
  icons[active_idx]->SetQuirk(AbstractLauncherIcon::Quirk::ACTIVE, false);
  icons[new_active_idx]->SetQuirk(AbstractLauncherIcon::Quirk::ACTIVE, true);

  WM->terminate_spread.emit();
  WM->initiate_spread.emit();

  Utils::WaitPendingEvents();
  for (auto const& icon : icons)
    ASSERT_NE(icon->GetQuirk(AbstractLauncherIcon::Quirk::ACTIVE, launcher_->monitor()), icon->GetQuirk(AbstractLauncherIcon::Quirk::DESAT, launcher_->monitor()));
}

TEST_F(TestLauncher, DesaturateAllIconsOnExpo)
{
  auto const& icons = AddMockIcons(5);
  icons[g_random_int()%icons.size()]->SetQuirk(AbstractLauncherIcon::Quirk::ACTIVE, true);

  WM->SetExpoActive(true);

  for (auto const& icon : icons)
  {
    for (int i = 0; i < static_cast<int>(monitors::MAX); ++i)
      ASSERT_EQ(launcher_->monitor() == i, icon->GetQuirk(AbstractLauncherIcon::Quirk::DESAT, i));
  }
}

TEST_F(TestLauncher, SaturateAllIconsOnExpoTerminated)
{
  auto const& icons = AddMockIcons(5);
  icons[g_random_int()%icons.size()]->SetQuirk(AbstractLauncherIcon::Quirk::ACTIVE, true);

  for (auto const& icon : icons)
    EXPECT_CALL(*icon, SetQuirk(AbstractLauncherIcon::Quirk::DESAT, false, launcher_->monitor()));

  WM->terminate_expo.emit();
}

TEST_F(TestLauncher, SaturatesAllIconsOnExpoWithMouseOver)
{
  auto const& icons = AddMockIcons(5);
  icons[g_random_int()%icons.size()]->SetQuirk(AbstractLauncherIcon::Quirk::ACTIVE, true);

  for (auto const& icon : icons)
    EXPECT_CALL(*icon, SetQuirk(AbstractLauncherIcon::Quirk::DESAT, true, _)).Times(0);

  launcher_->SetHover(true);
  WM->SetExpoActive(true);
}

TEST_F(TestLauncher, HideTooltipOnSpread)
{
  auto icon = AddMockIcons(1).front();
  EXPECT_CALL(*icon, HideTooltip());

  launcher_->SetIconUnderMouse(icon);
  WM->SetScaleActive(true);
}

TEST_F(TestLauncher, HideTooltipOnExpo)
{
  auto icon = AddMockIcons(1).front();
  EXPECT_CALL(*icon, HideTooltip());

  launcher_->SetIconUnderMouse(icon);
  WM->SetExpoActive(true);
}

TEST_F(TestLauncher, IconIsDesaturatedWhenAddedInOverlayMode)
{
  WM->SetScaleActive(true);
  launcher_->SetHover(false);
  ASSERT_TRUE(launcher_->IsOverlayOpen());

  auto icon = AddMockIcons(1).front();

  EXPECT_TRUE(icon->GetQuirk(AbstractLauncherIcon::Quirk::DESAT, launcher_->monitor()));
  EXPECT_FLOAT_EQ(1.0f, icon->GetQuirkProgress(AbstractLauncherIcon::Quirk::DESAT, launcher_->monitor()));
}

TEST_F(TestLauncher, IconIsNotDesaturatedWhenAddedInOverlayModeWithMouseOver)
{
  WM->SetScaleActive(true);
  launcher_->SetHover(true);
  ASSERT_TRUE(launcher_->IsOverlayOpen());

  auto icon = AddMockIcons(1).front();

  EXPECT_FALSE(icon->GetQuirk(AbstractLauncherIcon::Quirk::DESAT, launcher_->monitor()));
  EXPECT_FLOAT_EQ(0.0f, icon->GetQuirkProgress(AbstractLauncherIcon::Quirk::DESAT, launcher_->monitor()));
}

TEST_F(TestLauncher, IconIsNotDesaturatedWhenAddedInNormalMode)
{
  launcher_->SetHover(false);
  ASSERT_FALSE(launcher_->IsOverlayOpen());

  auto icon = AddMockIcons(1).front();

  EXPECT_FALSE(icon->GetQuirk(AbstractLauncherIcon::Quirk::DESAT, launcher_->monitor()));
  EXPECT_FLOAT_EQ(0.0f, icon->GetQuirkProgress(AbstractLauncherIcon::Quirk::DESAT, launcher_->monitor()));
}

} // namespace launcher
} // namespace unity
