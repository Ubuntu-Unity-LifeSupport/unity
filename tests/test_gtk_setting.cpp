// -*- Mode: C++; indent-tabs-mode: nil; tab-width: 2 -*-
/*
 * Copyright (C) 2026 Ubuntu Unity Life Support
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

#include <gtest/gtest.h>

#include <memory>
#include <vector>

#include "unity-shared/GtkUtils.h"
#include "test_utils.h"

using namespace unity;
using namespace testing;

namespace
{

const std::string SETTING = "gtk-font-name";

class TestGtkSetting : public Test
{
public:
  void SetUp() override
  {
    original_ = gtk::GetSettingValue<std::string>(SETTING);
    setting_.reset(new gtk::Setting<std::string>(SETTING));
    setting_->changed.connect([this] (std::string const& value) { emitted_.push_back(value); });
  }

  void TearDown() override
  {
    setting_.reset();
    Set(original_);
    Utils::WaitPendingEvents();
  }

  static void Set(std::string const& value)
  {
    g_object_set(gtk_settings_get_default(), SETTING.c_str(), value.c_str(), nullptr);
  }

  std::string original_;
  std::unique_ptr<gtk::Setting<std::string>> setting_;
  std::vector<std::string> emitted_;
};

TEST_F(TestGtkSetting, ChangeIsNotDeliveredInsideTheNotification)
{
  Set("Sans 13");
  EXPECT_TRUE(emitted_.empty());

  Utils::WaitUntilMSec([this] { return !emitted_.empty(); });
  ASSERT_EQ(emitted_.size(), 1u);
  EXPECT_EQ(emitted_[0], "Sans 13");
}

TEST_F(TestGtkSetting, ChangesInOneTurnAreDeliveredOnceWithTheLastValue)
{
  Set("Sans 13");
  Set("Serif 14");

  Utils::WaitPendingEvents();
  ASSERT_EQ(emitted_.size(), 1u);
  EXPECT_EQ(emitted_[0], "Serif 14");
}

TEST_F(TestGtkSetting, ChangesInTwoTurnsAreBothDelivered)
{
  Set("Sans 13");
  Utils::WaitPendingEvents();
  Set("Serif 14");
  Utils::WaitPendingEvents();

  ASSERT_EQ(emitted_.size(), 2u);
  EXPECT_EQ(emitted_[0], "Sans 13");
  EXPECT_EQ(emitted_[1], "Serif 14");
}

TEST_F(TestGtkSetting, ChangeMadeByAListenerIsDelivered)
{
  bool changed_again = false;
  setting_->changed.connect([&changed_again] (std::string const&) {
    if (!changed_again)
    {
      changed_again = true;
      Set("Serif 14");
    }
  });

  Set("Sans 13");
  Utils::WaitPendingEvents();

  ASSERT_EQ(emitted_.size(), 2u);
  EXPECT_EQ(emitted_[0], "Sans 13");
  EXPECT_EQ(emitted_[1], "Serif 14");
}

TEST_F(TestGtkSetting, DestroyedSettingWithAPendingChangeEmitsNothing)
{
  Set("Sans 13");
  setting_.reset();

  Utils::WaitForTimeoutMSec(100);
  EXPECT_TRUE(emitted_.empty());
}

}
