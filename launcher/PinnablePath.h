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

#ifndef UNITYSHELL_PINNABLE_PATH_H
#define UNITYSHELL_PINNABLE_PATH_H

#include <functional>
#include <string>
#include <vector>
#include <sys/types.h>

namespace unity
{
namespace launcher
{

struct PinnableRules
{
  /** The rules for the current user */
  PinnableRules();

  std::string home;
  std::vector<std::string> data_dirs;
  uid_t uid;
  std::function<bool(gid_t)> is_private_group;
  std::function<std::string(std::string const& desktop_id)> path_by_id;
};

/**
 * Returns the path of the desktop file that dropping this uri on the launcher
 * may pin, or an empty string if it may not. A desktop file can be pinned if
 * it's in an applications directory, or if it's in the home of the user, who
 * owns it, has marked it as executable and is the only one who can change it.
 */
std::string PinnablePath(std::string const& uri, PinnableRules const& rules = PinnableRules());

} // namespace launcher
} // namespace unity

#endif
