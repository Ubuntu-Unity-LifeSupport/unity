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

#ifndef UNITY_SHARED_APP_LAUNCH_CONTEXT_H
#define UNITY_SHARED_APP_LAUNCH_CONTEXT_H

#include <gdk/gdk.h>
#include <gio/gdesktopappinfo.h>
#include <zeitgeist.h>
#include <X11/X.h>
#include <UnityCore/GLibWrapper.h>

namespace unity
{

// A launch context for every application Unity starts. Each launched process
// is moved into its own app-gnome-<id>-<pid>.scope, as GNOME Shell does, so it
// does not live and die in unity7.service with compiz.
glib::Object<GdkAppLaunchContext> CreateAppLaunchContext(Time timestamp);

// The event zeitgeist-datahub logs when Unity starts this application as a
// process; null for an entry that is not shown in menus.
glib::Object<ZeitgeistEvent> CreateLaunchEvent(GAppInfo*);

}

#endif
