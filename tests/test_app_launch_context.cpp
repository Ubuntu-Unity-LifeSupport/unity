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

#include <config.h>
#include <gtest/gtest.h>
#include <glib/gstdio.h>
#include "unity-shared/AppLaunchContext.h"

using namespace unity;

namespace
{

glib::Object<GAppInfo> AppInfo(std::string const& extra)
{
  std::string data = "[Desktop Entry]\nType=Application\nName=Launch Test\nExec=/bin/true\n" + extra;
  std::shared_ptr<GKeyFile> key_file(g_key_file_new(), g_key_file_free);
  g_key_file_load_from_data(key_file.get(), data.c_str(), data.size(), G_KEY_FILE_NONE, nullptr);

  return glib::Object<GAppInfo>(G_APP_INFO(g_desktop_app_info_new_from_keyfile(key_file.get())));
}

TEST(TestAppLaunchContext, LaunchEventFromFile)
{
  std::string path = BUILDDIR"/tests/data/applications/org.gnome.Software.desktop";
  glib::Object<GAppInfo> info(G_APP_INFO(g_desktop_app_info_new_from_filename(path.c_str())));
  ASSERT_TRUE(info);

  auto const& event = CreateLaunchEvent(info);
  ASSERT_TRUE(event);
  EXPECT_STREQ(ZEITGEIST_ZG_ACCESS_EVENT, zeitgeist_event_get_interpretation(event));
  EXPECT_STREQ(ZEITGEIST_ZG_USER_ACTIVITY, zeitgeist_event_get_manifestation(event));
  EXPECT_STREQ("application://compiz.desktop", zeitgeist_event_get_actor(event));
  EXPECT_NEAR(g_get_real_time() / 1000, zeitgeist_event_get_timestamp(event), 10000);
  ASSERT_EQ(1, zeitgeist_event_num_subjects(event));

  glib::Object<ZeitgeistSubject> subject(zeitgeist_event_get_subject(event, 0), glib::AddRef());
  std::string uri = glib::gchar_to_string(zeitgeist_subject_get_uri(subject));
  EXPECT_EQ("application://org.gnome.Software.desktop", uri);
  EXPECT_STREQ(ZEITGEIST_NFO_SOFTWARE, zeitgeist_subject_get_interpretation(subject));
  EXPECT_STREQ(ZEITGEIST_NFO_SOFTWARE_ITEM, zeitgeist_subject_get_manifestation(subject));
  EXPECT_STREQ("application/x-desktop", zeitgeist_subject_get_mimetype(subject));
  EXPECT_STREQ("Software", zeitgeist_subject_get_text(subject));
}

TEST(TestAppLaunchContext, NoLaunchEventForHiddenEntry)
{
  std::string path = glib::gchar_to_string(g_build_filename(g_get_tmp_dir(), "unity-test-hidden.desktop", nullptr));
  std::string data = "[Desktop Entry]\nType=Application\nName=Launch Test\nExec=/bin/true\nNoDisplay=true\n";
  ASSERT_TRUE(g_file_set_contents(path.c_str(), data.c_str(), data.size(), nullptr));

  glib::Object<GAppInfo> info(G_APP_INFO(g_desktop_app_info_new_from_filename(path.c_str())));
  g_unlink(path.c_str());
  ASSERT_TRUE(info);
  EXPECT_FALSE(CreateLaunchEvent(info));
}

TEST(TestAppLaunchContext, NoLaunchEventWithoutId)
{
  auto const& info = AppInfo("");
  ASSERT_TRUE(info);
  ASSERT_TRUE(g_app_info_should_show(info));
  EXPECT_FALSE(CreateLaunchEvent(info));
}

TEST(TestAppLaunchContext, NoLaunchEventWithoutInfo)
{
  EXPECT_FALSE(CreateLaunchEvent(nullptr));
}

}
