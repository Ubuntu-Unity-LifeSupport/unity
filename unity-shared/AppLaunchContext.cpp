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

#include "AppLaunchContext.h"

#include <gio/gio.h>
#include <NuxCore/Logger.h>

#define GNOME_DESKTOP_USE_UNSTABLE_API
extern "C" {
#include <libgnome-desktop/gnome-systemd.h>
}

namespace unity
{
namespace
{
DECLARE_LOGGER(logger, "unity.applaunchcontext");

// The session bus, fetched asynchronously once; until it arrives
// gnome_start_systemd_scope gets nullptr and fetches it asynchronously itself.
// Nothing here may block compiz's main loop on D-Bus (UNITY-20261212-020).
GDBusConnection* session_bus = nullptr;

void OnSessionBus(GObject*, GAsyncResult* res, gpointer)
{
  GError* error = nullptr;
  GDBusConnection* bus = g_bus_get_finish(res, &error);

  if (bus)
    session_bus = bus;
  else
    LOG_WARN(logger) << "No session bus: " << (error ? error->message : "");

  g_clear_error(&error);
}

void OnScopeStarted(GObject*, GAsyncResult* res, gpointer)
{
  GError* error = nullptr;

  if (!gnome_start_systemd_scope_finish(res, &error))
    LOG_WARN(logger) << "Could not move the application into its own scope: " << (error ? error->message : "");

  g_clear_error(&error);
}

void OnLaunched(GAppLaunchContext*, GAppInfo* info, GVariant* platform_data, gpointer)
{
  gint32 pid = 0;

  // pid 0: activated over D-Bus, the application already runs in its own unit.
  if (!g_variant_lookup(platform_data, "pid", "i", &pid) || pid <= 0)
    return;

  const char* name = g_app_info_get_id(info);

  if (!name)
    name = g_app_info_get_executable(info);

  gnome_start_systemd_scope(name, pid, nullptr, session_bus, nullptr, OnScopeStarted, nullptr);
}

}

glib::Object<GdkAppLaunchContext> CreateAppLaunchContext(Time timestamp)
{
  static bool bus_requested = false;

  if (!bus_requested)
  {
    bus_requested = true;
    g_bus_get(G_BUS_TYPE_SESSION, nullptr, OnSessionBus, nullptr);
  }

  glib::Object<GdkAppLaunchContext> context(gdk_display_get_app_launch_context(gdk_display_get_default()));

  if (timestamp > 0)
    gdk_app_launch_context_set_timestamp(context, timestamp);

  g_signal_connect(context, "launched", G_CALLBACK(OnLaunched), nullptr);

  return context;
}

}
