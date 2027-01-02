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

#include <gtest/gtest.h>
#include <fstream>
#include <map>
#include <sys/stat.h>
#include <unistd.h>

#include <glib.h>
#include <glib/gstdio.h>
#include <UnityCore/DesktopUtilities.h>
#include <UnityCore/GLibWrapper.h>

#include "launcher/DndData.h"
#include "launcher/PinnablePath.h"

using namespace unity;
using namespace unity::launcher;

namespace
{
const std::string PROGRAM = "[Desktop Entry]\nType=Application\nName=Foo\nExec=/bin/sh\n";

struct TestPinnablePath : testing::Test
{
  TestPinnablePath()
    : root_(glib::String(g_dir_make_tmp("unity-pinnable-XXXXXX", nullptr)).Str())
    , home_(root_ + "/home/user")
    , system_(root_ + "/usr/share")
  {
    for (auto const& dir : {home_ + "/Desktop", home_ + "/.local/share/applications", system_ + "/applications/kde4", root_ + "/opt"})
      g_mkdir_with_parents(dir.c_str(), 0755);

    rules_.home = home_;
    rules_.data_dirs = { system_, home_ + "/.local/share" };
    rules_.is_private_group = [] (gid_t) { return true; };
    rules_.path_by_id = [this] (std::string const& id) {
      // GLib reads the actual directories only once, so look up the ids here
      if (id.find('/') != std::string::npos)
        return DesktopUtilities::GetDesktopPathById(id);

      for (auto const& dir : {home_ + "/.local/share", system_})
      {
        auto const& path = DesktopUtilities::GetDesktopPathById(dir + "/applications/" + id);

        if (!path.empty())
          return path;
      }

      return std::string();
    };
  }

  ~TestPinnablePath()
  {
    const char* args[] = { "rm", "-r", "--", root_.c_str(), nullptr };
    g_spawn_sync(nullptr, const_cast<char**>(args), nullptr, G_SPAWN_SEARCH_PATH, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
  }

  std::string AddFile(std::string const& path, mode_t mode, std::string const& content = PROGRAM)
  {
    std::ofstream(path) << content;
    EXPECT_EQ(chmod(path.c_str(), mode), 0);
    return path;
  }

  std::string Pinnable(std::string const& path) { return PinnablePath("file://" + path, rules_); }

  std::string root_;
  std::string home_;
  std::string system_;
  PinnableRules rules_;
};

TEST_F(TestPinnablePath, ApplicationsDirectories)
{
  auto const& system = AddFile(system_ + "/applications/foo.desktop", 0644);
  auto const& local = AddFile(home_ + "/.local/share/applications/bar.desktop", 0644);

  EXPECT_EQ(Pinnable(system), system);
  EXPECT_EQ(Pinnable(local), local);
  EXPECT_EQ(Pinnable(system_ + "/applications/missing.desktop"), "");
}

TEST_F(TestPinnablePath, LinkInApplicationsDirectory)
{
  auto const& target = AddFile(root_ + "/opt/foo.desktop", 0644);
  auto const& link = system_ + "/applications/foo.desktop";
  ASSERT_EQ(symlink(target.c_str(), link.c_str()), 0);

  EXPECT_EQ(Pinnable(link), link);
  EXPECT_EQ(Pinnable(target), "");
}

TEST_F(TestPinnablePath, OwnFile)
{
  auto const& file = AddFile(home_ + "/Desktop/foo.desktop", 0644);
  EXPECT_EQ(Pinnable(file), "");

  chmod(file.c_str(), 0744);
  EXPECT_EQ(Pinnable(file), file);

  // Executable only for others
  chmod(file.c_str(), 0655);
  EXPECT_EQ(Pinnable(file), "");
}

TEST_F(TestPinnablePath, OwnFileWritableByOthers)
{
  auto const& file = AddFile(home_ + "/Desktop/foo.desktop", 0775);
  EXPECT_EQ(Pinnable(file), file);

  rules_.is_private_group = [] (gid_t) { return false; };
  EXPECT_EQ(Pinnable(file), "");

  chmod(file.c_str(), 0755);
  EXPECT_EQ(Pinnable(file), file);

  chmod(file.c_str(), 0757);
  EXPECT_EQ(Pinnable(file), "");
}

TEST_F(TestPinnablePath, FileOfAnotherUser)
{
  auto const& file = AddFile(home_ + "/Desktop/foo.desktop", 0755);
  rules_.uid = getuid() + 1;
  EXPECT_EQ(Pinnable(file), "");
}

TEST_F(TestPinnablePath, FileElsewhere)
{
  EXPECT_EQ(Pinnable(AddFile(root_ + "/opt/foo.desktop", 0755)), "");
  // The name only begins like the home
  g_mkdir_with_parents((home_ + "2").c_str(), 0755);
  EXPECT_EQ(Pinnable(AddFile(home_ + "2/foo.desktop", 0755)), "");
}

TEST_F(TestPinnablePath, LinksInHome)
{
  auto const& outside = AddFile(root_ + "/opt/foo.desktop", 0755);
  auto const& program = AddFile(system_ + "/applications/bar.desktop", 0644);
  auto const& own = AddFile(home_ + "/Desktop/own.desktop", 0755);
  auto const& text = AddFile(home_ + "/Desktop/own.txt", 0755);

  auto link = [this] (std::string const& target) {
    auto const& path = home_ + "/link.desktop";
    unlink(path.c_str());
    EXPECT_EQ(symlink(target.c_str(), path.c_str()), 0);
    return path;
  };

  EXPECT_EQ(Pinnable(link(outside)), "");
  EXPECT_EQ(Pinnable(link(program)), program);
  EXPECT_EQ(Pinnable(link(own)), own);
  EXPECT_EQ(Pinnable(link(text)), "");
  EXPECT_EQ(Pinnable(link(root_ + "/missing.desktop")), "");
}

TEST_F(TestPinnablePath, LinkedHome)
{
  auto const& file = AddFile(home_ + "/Desktop/foo.desktop", 0755);
  auto const& linked_home = root_ + "/linked";
  ASSERT_EQ(symlink(home_.c_str(), linked_home.c_str()), 0);
  rules_.home = linked_home;

  EXPECT_EQ(Pinnable(file), file);
  EXPECT_EQ(Pinnable(linked_home + "/Desktop/foo.desktop"), file);
}

TEST_F(TestPinnablePath, EncodedNames)
{
  auto const& dir = home_ + "/Рабочий стол";
  g_mkdir_with_parents(dir.c_str(), 0755);
  auto const& file = AddFile(dir + "/Мой файл.desktop", 0755);

  EXPECT_EQ(Pinnable(file), file);
  EXPECT_EQ(PinnablePath(glib::String(g_filename_to_uri(file.c_str(), nullptr, nullptr)).Str(), rules_), file);
}

TEST_F(TestPinnablePath, NamesThatCannotBeStored)
{
  auto pinnable_name = [this] (std::string const& name) {
    auto const& file = AddFile(home_ + "/Desktop/" + name, 0755);
    return PinnablePath(glib::String(g_filename_to_uri(file.c_str(), nullptr, nullptr)).Str(), rules_);
  };

  EXPECT_NE(pinnable_name("50 off.desktop"), "");
  EXPECT_EQ(pinnable_name("50% off.desktop"), "");
  EXPECT_EQ(pinnable_name("new\nline.desktop"), "");
  EXPECT_EQ(pinnable_name("latin-\xe9.desktop"), "");
  EXPECT_EQ(pinnable_name("foo.txt"), "");
  EXPECT_EQ(pinnable_name(".desktop.txt"), "");

  g_mkdir_with_parents((home_ + "/snap/foo").c_str(), 0755);
  EXPECT_EQ(Pinnable(AddFile(home_ + "/snap/foo/foo.desktop", 0755)), "");
}

TEST_F(TestPinnablePath, OtherAddresses)
{
  auto const& file = AddFile(home_ + "/Desktop/foo.desktop", 0755);

  EXPECT_EQ(PinnablePath("", rules_), "");
  EXPECT_EQ(PinnablePath(file, rules_), "");
  EXPECT_EQ(PinnablePath("file://", rules_), "");
  EXPECT_EQ(PinnablePath("file://localhost" + file, rules_), "");
  EXPECT_EQ(PinnablePath("application://foo.desktop", rules_), "");
  EXPECT_EQ(PinnablePath("device://uuid", rules_), "");
  EXPECT_EQ(Pinnable(home_ + "/../user/Desktop/foo.desktop"), "");
  EXPECT_EQ(Pinnable(home_ + "/./Desktop/foo.desktop"), "");
  EXPECT_EQ(Pinnable(home_ + "/Desktop/foo.desktop%00"), "");
}

TEST_F(TestPinnablePath, FilesThatCannotBeStarted)
{
  std::string const HEADER = "[Desktop Entry]\nName=Foo\n";
  std::map<std::string, bool> const contents = {
    { PROGRAM, true },
    { PROGRAM + "NoDisplay=true\n", true },
    { PROGRAM + "Hidden=true\n", false },
    { HEADER + "Type=Application\n", false },
    { HEADER + "Type=Application\nExec=\n", false },
    { HEADER + "Type=Application\nDBusActivatable=true\n", true },
    { HEADER + "Type=Application\nExec=/missing/program\n", false },
    { HEADER + "Type=Link\nURL=https://example.org\n", false },
    { HEADER + "Exec=/bin/sh\n", false },
    { "", false },
  };

  for (auto const& content : contents)
  {
    EXPECT_EQ(!Pinnable(AddFile(system_ + "/applications/foo.desktop", 0644, content.first)).empty(), content.second) << "by id: " << content.first;
    EXPECT_EQ(!Pinnable(AddFile(home_ + "/Desktop/foo.desktop", 0755, content.first)).empty(), content.second) << "by path: " << content.first;
  }
}

TEST(TestDndData, FillKeepsItsSource)
{
  std::string const source = "file:///foo.desktop\r\nfile:///bar.txt\r\n";
  std::string data = source;
  DndData dnd_data;

  dnd_data.Fill(data.c_str());
  EXPECT_EQ(data, source);
  EXPECT_EQ(dnd_data.Uris().size(), 2u);
}

TEST(TestDndData, FillWithNothing)
{
  DndData dnd_data;
  dnd_data.Fill("file:///foo.desktop");
  ASSERT_EQ(dnd_data.Uris().size(), 1u);

  dnd_data.Fill(nullptr);
  EXPECT_TRUE(dnd_data.Uris().empty());

  dnd_data.Fill("");
  EXPECT_TRUE(dnd_data.Uris().empty());
}

} // anonymous namespace
