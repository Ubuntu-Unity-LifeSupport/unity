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

#include "PinnablePath.h"

#include <algorithm>
#include <climits>
#include <cstdlib>
#include <memory>
#include <grp.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>

#include <glib.h>
#include <UnityCore/DesktopUtilities.h>
#include <UnityCore/GLibWrapper.h>

#include "FavoriteStorePrivate.h"

namespace unity
{
namespace launcher
{
namespace
{
const std::string FILE_SCHEME = "file://";
const std::string DESKTOP_EXT = ".desktop";

bool IsPrivateGroup(gid_t gid)
{
  passwd* user = getpwuid(getuid());

  if (!user || user->pw_gid != gid)
    return false;

  std::string const user_name = user->pw_name;
  group* user_group = getgrgid(gid);

  return user_group && user_name == user_group->gr_name;
}

std::string RealPath(std::string const& path)
{
  char resolved[PATH_MAX];
  return realpath(path.c_str(), resolved) ? resolved : "";
}

bool IsBelow(std::string const& path, std::string const& dir)
{
  return !dir.empty() && path.length() > dir.length() &&
         path.compare(0, dir.length(), dir) == 0 &&
         (dir.back() == '/' || path[dir.length()] == '/');
}

std::string ApplicationsDirectory(std::string const& data_dir)
{
  if (data_dir.empty() || data_dir.front() != '/')
    return "";

  return data_dir + (data_dir.back() == '/' ? "applications" : "/applications");
}

// The favorites are decoded again when they are loaded, and the path of a snap
// is cut to its name: such paths would not be found at the next login.
bool CanBeStored(std::string const& path)
{
  if (path.length() <= DESKTOP_EXT.length() ||
      path.compare(path.length() - DESKTOP_EXT.length(), std::string::npos, DESKTOP_EXT) != 0)
    return false;

  if (!g_utf8_validate(path.c_str(), path.length(), nullptr))
    return false;

  if (std::any_of(path.begin(), path.end(), [] (char c) { return c == '%' || g_ascii_iscntrl(c); }))
    return false;

  return internal::impl::NormalizeDesktopIdFromPath(path) == path;
}

// The last name is not resolved, as there can be links to the actual files
std::string PathInApplications(std::string const& path, PinnableRules const& rules)
{
  auto const name_pos = path.rfind('/');
  std::string const& real_dir = RealPath(path.substr(0, name_pos + 1));

  if (real_dir.empty())
    return "";

  for (auto const& data_dir : rules.data_dirs)
  {
    std::string const& applications = ApplicationsDirectory(data_dir);
    std::string const& real_applications = applications.empty() ? "" : RealPath(applications);

    if (real_applications.empty())
      continue;

    if (real_dir == real_applications || IsBelow(real_dir, real_applications))
      return applications + real_dir.substr(real_applications.length()) + path.substr(name_pos);
  }

  return "";
}

bool IsOwnExecutable(std::string const& real_path, PinnableRules const& rules)
{
  struct stat info;

  if (!IsBelow(real_path, RealPath(rules.home)) || stat(real_path.c_str(), &info) != 0)
    return false;

  if (!S_ISREG(info.st_mode) || info.st_uid != rules.uid || !(info.st_mode & S_IXUSR))
    return false;

  if (info.st_mode & S_IWOTH)
    return false;

  return !(info.st_mode & S_IWGRP) || rules.is_private_group(info.st_gid);
}

// GLib loads also hidden files, when asked by path, and files with no command
bool CanBeStarted(std::string const& path)
{
  std::shared_ptr<GKeyFile> key_file(g_key_file_new(), g_key_file_free);

  if (!g_key_file_load_from_file(key_file.get(), path.c_str(), G_KEY_FILE_NONE, nullptr))
    return false;

  auto get_bool = [&key_file] (const char* key) {
    return g_key_file_get_boolean(key_file.get(), G_KEY_FILE_DESKTOP_GROUP, key, nullptr) != FALSE;
  };

  if (get_bool(G_KEY_FILE_DESKTOP_KEY_HIDDEN))
    return false;

  glib::String exec(g_key_file_get_string(key_file.get(), G_KEY_FILE_DESKTOP_GROUP, G_KEY_FILE_DESKTOP_KEY_EXEC, nullptr));

  return exec.Str().find_first_not_of(" \t") != std::string::npos ||
         get_bool(G_KEY_FILE_DESKTOP_KEY_DBUS_ACTIVATABLE);
}
} // anonymous namespace

PinnableRules::PinnableRules()
  : home(DesktopUtilities::GetUserHomeDirectory())
  , data_dirs(DesktopUtilities::GetDataDirectories())
  , uid(getuid())
  , is_private_group(IsPrivateGroup)
  , path_by_id(DesktopUtilities::GetDesktopPathById)
{}

std::string PinnablePath(std::string const& uri, PinnableRules const& rules)
{
  if (uri.compare(0, FILE_SCHEME.length() + 1, FILE_SCHEME + "/") != 0)
    return "";

  std::string const path = glib::String(g_uri_unescape_string(uri.c_str() + FILE_SCHEME.length(), nullptr)).Str();

  if (!CanBeStored(path) || path.find("/../") != std::string::npos || path.find("/./") != std::string::npos)
    return "";

  // Other places may be slow to reach, so they must not be looked up
  bool known_place = IsBelow(path, rules.home) || IsBelow(path, RealPath(rules.home));

  for (auto const& data_dir : rules.data_dirs)
    known_place = known_place || IsBelow(path, ApplicationsDirectory(data_dir));

  if (!known_place)
    return "";

  std::string pinnable = PathInApplications(path, rules);

  if (pinnable.empty())
  {
    std::string const& real_path = RealPath(path);

    if (!CanBeStored(real_path))
      return "";

    pinnable = PathInApplications(real_path, rules);

    if (pinnable.empty() && IsOwnExecutable(real_path, rules))
      pinnable = real_path;
  }

  if (!CanBeStored(pinnable))
    return "";

  // This is how the favorite is looked up at the next login
  std::string const& found = rules.path_by_id(DesktopUtilities::GetDesktopID(rules.data_dirs, pinnable));

  return !found.empty() && CanBeStarted(found) ? pinnable : "";
}

} // namespace launcher
} // namespace unity
