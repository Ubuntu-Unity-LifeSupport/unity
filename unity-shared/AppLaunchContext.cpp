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
#include <UnityCore/DesktopUtilities.h>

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

void OnLaunchLogged(GObject* bus, GAsyncResult* res, gpointer)
{
  GError* error = nullptr;
  GVariant* ids = g_dbus_connection_call_finish(G_DBUS_CONNECTION(bus), res, &error);

  if (!ids)
    LOG_WARN(logger) << "Could not log the launch of an application: " << (error ? error->message : "");
  else
    g_variant_unref(ids);

  g_clear_error(&error);
}

void OnBusForLaunch(GObject*, GAsyncResult* res, gpointer data)
{
  auto* events = static_cast<GVariant*>(data);
  GDBusConnection* bus = g_bus_get_finish(res, nullptr);

  if (bus)
  {
    g_dbus_connection_call(bus, "org.gnome.zeitgeist.Engine", "/org/gnome/zeitgeist/log/activity",
                           "org.gnome.zeitgeist.Log", "InsertEvents", events, G_VARIANT_TYPE("(au)"),
                           G_DBUS_CALL_FLAGS_NONE, -1, nullptr, OnLaunchLogged, nullptr);
    g_object_unref(bus);
  }

  g_variant_unref(events);
}

// GLib announces only the processes it starts on the bus, and that signal is
// what zeitgeist-datahub logs. A D-Bus activated application is logged here:
// sending the signal with pid 0 instead would make bamf match windows without
// a pid to that application. Not with ZeitgeistLog, whose constructor runs a
// main loop of its own until zeitgeist has answered.
void LogLaunch(GAppInfo* info)
{
  auto const& event = CreateLaunchEvent(info);

  if (!event)
    return;

  GVariant* variant = zeitgeist_event_to_variant(event);
  GVariant* events = g_variant_new_array(G_VARIANT_TYPE("(asaasay)"), &variant, 1);
  g_bus_get(G_BUS_TYPE_SESSION, nullptr, OnBusForLaunch, g_variant_ref_sink(g_variant_new_tuple(&events, 1)));
  g_variant_unref(variant);
}

void OnLaunched(GAppLaunchContext*, GAppInfo* info, GVariant* platform_data, gpointer)
{
  gint32 pid = 0;

  // pid 0: activated over D-Bus, the application already runs in its own unit.
  if (!g_variant_lookup(platform_data, "pid", "i", &pid) || pid <= 0)
  {
    LogLaunch(info);
    return;
  }

  const char* name = g_app_info_get_id(info);

  if (!name)
    name = g_app_info_get_executable(info);

  gnome_start_systemd_scope(name, pid, nullptr, session_bus, nullptr, OnScopeStarted, nullptr);
}

}

glib::Object<ZeitgeistEvent> CreateLaunchEvent(GAppInfo* info)
{
  glib::Object<ZeitgeistEvent> event;

  if (!G_IS_DESKTOP_APP_INFO(info) || !g_app_info_should_show(info))
    return event;

  std::string id = glib::gchar_to_string(g_app_info_get_id(info));

  if (id.empty())
    id = DesktopUtilities::GetDesktopID(glib::gchar_to_string(g_desktop_app_info_get_filename(G_DESKTOP_APP_INFO(info))));

  if (id.empty())
    return event;

  glib::Object<ZeitgeistSubject> subject(zeitgeist_subject_new());
  zeitgeist_subject_set_uri(subject, ("application://" + id).c_str());
  zeitgeist_subject_set_interpretation(subject, ZEITGEIST_NFO_SOFTWARE);
  zeitgeist_subject_set_manifestation(subject, ZEITGEIST_NFO_SOFTWARE_ITEM);
  zeitgeist_subject_set_mimetype(subject, "application/x-desktop");
  zeitgeist_subject_set_text(subject, g_app_info_get_display_name(info));

  event = zeitgeist_event_new();
  zeitgeist_event_set_timestamp(event, g_get_real_time() / 1000);
  zeitgeist_event_set_interpretation(event, ZEITGEIST_ZG_ACCESS_EVENT);
  zeitgeist_event_set_manifestation(event, ZEITGEIST_ZG_USER_ACTIVITY);
  zeitgeist_event_set_actor(event, "application://compiz.desktop");
  zeitgeist_event_add_subject(event, subject);

  return event;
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
