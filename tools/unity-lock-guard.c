/*
 * unity-lock-guard: keeps the session covered while Unity's lockscreen is gone because compiz is restarting.
 *
 * Started by Unity (unity-lock-guard@<session id>.service) once its lockscreen is locked. While ARMED it holds
 * only a passive grab of the pointer buttons on the root window and waits for compiz to lose the _NET_WM_CM_S0
 * selection, or for Unity to go away while compiz stays. Then it grabs keyboard and pointer, maps a
 * black cover window on top (HOLDING) and keeps them until the restarted Unity asks for them (RequestHandOver)
 * and reports itself locked (then it is ARMED again), or until an authenticated unlock (logind's Unlock signal for
 * this session). After 20 s without a hand-over it asks LightDM to lock the session (FALLBACK) and keeps holding.
 */

#include <gio/gio.h>
#include <glib-unix.h>
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/extensions/Xfixes.h>
#include <X11/extensions/XRes.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define GUARD_NAME "com.canonical.Unity.LockGuard"
#define GUARD_PATH "/com/canonical/Unity/LockGuard"
#define GUARD_IFACE "com.canonical.Unity.LockGuard"

#define FALLBACK_SECONDS 20
#define HANDOVER_SECONDS 5
#define STARTUP_FALSE_MS 2000
#define UNITY_NOT_THERE -2
#define FAST_TICKS 1000
#define FAST_TICKS_UNITY_GONE 3000

typedef enum { STATE_ARMED, STATE_HOLDING, STATE_HANDOVER } GuardState;

typedef struct
{
  GMainLoop *loop;
  GDBusConnection *session_bus;
  GDBusConnection *system_bus;
  char *session_path;
  guint unlock_sub;
  guint unity_sub;
  guint props_sub;
  guint name_id;
  guint object_id;

  Display *dpy;
  Window root;
  Window cover;
  Atom cm_atom;
  Atom supported_atom;
  Atom unity_atom;
  int xfixes_event_base;

  GuardState state;
  gboolean grabbed;
  gboolean fallback_done;
  pid_t refused_pid;
  pid_t handed_to_pid;
  guint grab_timer;
  guint grab_fast_ticks;
  guint fallback_timer;
  guint poll_timer;
  guint handover_timer;
  guint startup_timer;
  guint kill_timer;
  gint64 startup_false_since;
  gboolean gone_at_start;
  guint locked_serial;
  guint locked_asked;

  gboolean root_grab;
  pid_t alive_pid;
  XID alive_owner_client;
  GArray *alive_clients;
  guint swallowed;
  gint64 swallow_logged;
} Guard;

static const char introspection_xml[] =
  "<node>"
  "  <interface name='" GUARD_IFACE "'>"
  "    <method name='Disarm'/>"
  "    <method name='RequestHandOver'/>"
  "    <property name='State' type='s' access='read'/>"
  "  </interface>"
  "</node>";

static void enter_holding (Guard *g);
static void enter_armed (Guard *g);
static void check_locked_hint (Guard *g);

static const char *
state_name (GuardState state)
{
  switch (state)
  {
    case STATE_ARMED: return "ARMED";
    case STATE_HOLDING: return "HOLDING";
    case STATE_HANDOVER: return "HAND-OVER";
  }
  return "UNKNOWN";
}

static void
emit_state (Guard *g)
{
  GVariantBuilder changed;

  if (!g->session_bus)
    return;

  g_variant_builder_init (&changed, G_VARIANT_TYPE ("a{sv}"));
  g_variant_builder_add (&changed, "{sv}", "State", g_variant_new_string (state_name (g->state)));
  g_dbus_connection_emit_signal (g->session_bus, NULL, GUARD_PATH, "org.freedesktop.DBus.Properties",
                                 "PropertiesChanged",
                                 g_variant_new ("(sa{sv}as)", GUARD_IFACE, &changed, NULL), NULL);
}

static void
set_state (Guard *g, GuardState state)
{
  if (g->state == state)
    return;

  g_message ("%s -> %s", state_name (g->state), state_name (state));
  g->state = state;
  emit_state (g);
}

static void
clear_source (guint *id)
{
  if (*id)
  {
    g_source_remove (*id);
    *id = 0;
  }
}

/* Frees what the X server kept of a dead compiz (Unity sets RetainTemporary while locked); live clients are not
 * touched. Until this runs a new compiz cannot composite. */
static void
kill_retained (Display *dpy)
{
  XKillClient (dpy, AllTemporary);
  XSync (dpy, False);
}

static void release_root_grab (Guard *g);

/* Unity's mark in _NET_SUPPORTED: there while the shell is loaded, taken out before anything of it is destroyed. */
static gboolean
unity_present (Guard *g)
{
  Atom type;
  int format;
  unsigned long n = 0, left;
  unsigned char *data = NULL;
  gboolean present = FALSE;

  if (XGetWindowProperty (g->dpy, g->root, g->supported_atom, 0, 1024, False, XA_ATOM, &type, &format, &n, &left,
                          &data) == Success && type == XA_ATOM && format == 32)
  {
    for (unsigned long i = 0; i < n && !present; i++)
      present = ((Atom *) data)[i] == g->unity_atom;
  }

  if (data)
    XFree (data);
  return present;
}

static void
quit (Guard *g, const char *why)
{
  if (g->dpy)
    release_root_grab (g);
  g_message ("exit: %s", why);
  if (g->dpy)
    kill_retained (g->dpy);
  g_main_loop_quit (g->loop);
}

/* X side */

static pid_t
selection_owner_pid (Guard *g)
{
  Window owner = XGetSelectionOwner (g->dpy, g->cm_atom);
  XResClientIdSpec spec;
  XResClientIdValue *values = NULL;
  long n = 0;
  pid_t pid = -1;

  if (owner == None)
    return 0;

  spec.client = owner;
  spec.mask = XRES_CLIENT_ID_PID_MASK;

  if (XResQueryClientIds (g->dpy, 1, &spec, &n, &values) == Success)
  {
    for (long i = 0; i < n; i++)
    {
      if (XResGetClientIdType (&values[i]) == XRES_CLIENT_ID_PID)
        pid = XResGetClientPid (&values[i]);
    }
    XResClientIdsDestroy (n, values);
  }

  return pid;
}

/* The X client ids of a pid (pid > 0), or the client of one window (pid <= 0). FALSE on an XRes failure. */
static gboolean
client_ids (Guard *g, pid_t pid, Window window, GArray *out)
{
  XResClientIdSpec spec;
  XResClientIdValue *values = NULL;
  long n = 0;

  spec.client = pid > 0 ? None : window;
  spec.mask = XRES_CLIENT_ID_PID_MASK;

  if (XResQueryClientIds (g->dpy, 1, &spec, &n, &values) != Success)
    return FALSE;

  for (long i = 0; i < n; i++)
  {
    if (pid <= 0 || XResGetClientPid (&values[i]) == pid)
      g_array_append_val (out, values[i].spec.client);
  }
  XResClientIdsDestroy (n, values);
  return TRUE;
}

/* What "compiz is alive" means for a press on the root grab: recorded on entering ARMED and at a hand-over. */
static void
record_alive (Guard *g, pid_t pid)
{
  Window owner = XGetSelectionOwner (g->dpy, g->cm_atom);

  g_array_set_size (g->alive_clients, 0);
  g->alive_pid = pid;
  g->alive_owner_client = None;

  if (pid > 0)
  {
    if (!client_ids (g, pid, None, g->alive_clients))
      g_array_set_size (g->alive_clients, 0);
  }
  else if (owner != None)
  {
    GArray *ids = g_array_new (FALSE, FALSE, sizeof (XID));

    g_message ("no pid for the compositor's X client: owner-only check");
    if (client_ids (g, 0, owner, ids) && ids->len > 0)
      g->alive_owner_client = g_array_index (ids, XID, 0);
    g_array_free (ids, TRUE);
  }
}

/* A server round trip while the pointer is frozen: the owner is the recorded one and none of its connections went. */
static gboolean
still_alive (Guard *g)
{
  Window owner = XGetSelectionOwner (g->dpy, g->cm_atom);
  GArray *now;
  gboolean alive = TRUE;

  if (owner == None)
  {
    g_message ("press: no compositor");
    return FALSE;
  }

  now = g_array_new (FALSE, FALSE, sizeof (XID));

  if (g->alive_pid > 0)
  {
    if (selection_owner_pid (g) != g->alive_pid || !client_ids (g, g->alive_pid, None, now))
    {
      g_message ("press: compositor is not pid %d", (int) g->alive_pid);
      alive = FALSE;
    }

    for (guint i = 0; alive && i < g->alive_clients->len; i++)
    {
      XID id = g_array_index (g->alive_clients, XID, i);
      gboolean found = FALSE;

      for (guint j = 0; j < now->len && !found; j++)
        found = g_array_index (now, XID, j) == id;

      if (!found)
      {
        g_message ("press: X client 0x%lx of pid %d is gone", (unsigned long) id, (int) g->alive_pid);
        alive = FALSE;
      }
    }
  }
  else if (!client_ids (g, 0, owner, now) || now->len == 0 ||
           g_array_index (now, XID, 0) != g->alive_owner_client)
  {
    g_message ("press: the compositor's X client changed");
    alive = FALSE;
  }

  g_array_free (now, TRUE);
  return alive;
}

/* The root button grab: while armed, a press that no active grab takes comes to the guard first, wherever it lands. */

static GArray *grab_errors;

static int
collect_error (Display *dpy, XErrorEvent *e)
{
  (void) dpy;
  g_array_append_val (grab_errors, e->serial);
  return 0;
}

static gboolean
failed (unsigned long serial)
{
  for (guint i = 0; i < grab_errors->len; i++)
  {
    if (g_array_index (grab_errors, unsigned long, i) == serial)
      return TRUE;
  }
  return FALSE;
}

static void
grab_root_button (Guard *g, unsigned int button, unsigned int modifiers)
{
  XGrabButton (g->dpy, button, modifiers, g->root, False, ButtonPressMask, GrabModeSync, GrabModeAsync, None, None);
}

static void
install_root_grab (Guard *g)
{
  int (*previous) (Display *, XErrorEvent *);
  unsigned long any, serials[256];
  guint uncovered = 0;

  if (g->root_grab)
    return;

  XSync (g->dpy, False);
  grab_errors = g_array_new (FALSE, FALSE, sizeof (unsigned long));
  previous = XSetErrorHandler (collect_error);

  any = NextRequest (g->dpy);
  grab_root_button (g, AnyButton, AnyModifier);
  XSync (g->dpy, False);

  if (failed (any))
  {
    /* another client grabs some combination on the root: take every other one, AnyButton per mask first */
    g_array_set_size (grab_errors, 0);
    for (unsigned int mask = 0; mask < 256; mask++)
    {
      serials[mask] = NextRequest (g->dpy);
      grab_root_button (g, AnyButton, mask);
    }
    XSync (g->dpy, False);

    for (unsigned int mask = 0; mask < 256; mask++)
    {
      unsigned long buttons[9];

      if (!failed (serials[mask]))
        continue;

      for (unsigned int b = 1; b <= 9; b++)
      {
        buttons[b - 1] = NextRequest (g->dpy);
        grab_root_button (g, b, mask);
      }
      XSync (g->dpy, False);

      for (unsigned int b = 1; b <= 9; b++)
      {
        if (failed (buttons[b - 1]))
          uncovered++;
      }
    }
    g_message ("root button grab: another client holds some combinations, %u button/modifier pairs uncovered",
               uncovered);
  }

  XSetErrorHandler (previous);
  g_array_free (grab_errors, TRUE);
  grab_errors = NULL;
  g->root_grab = TRUE;
}

/* First on every way out: a press frozen on the root grab must not outlive the guard's watch. */
static void
release_root_grab (Guard *g)
{
  if (!g->root_grab)
    return;

  XUngrabButton (g->dpy, AnyButton, AnyModifier, g->root);
  XUngrabPointer (g->dpy, CurrentTime);
  XSync (g->dpy, False);
  g->root_grab = FALSE;
}

static void raise_cover (Guard *g);

/* The guard's own grab is held: thaw any press frozen on the root grab, then drop the root grab (DC5 order). */
static void
took_grab (Guard *g, const char *how)
{
  g->grabbed = TRUE;
  raise_cover (g);
  g_message ("keyboard and pointer held%s", how);
  XAllowEvents (g->dpy, AsyncPointer, CurrentTime);
  if (g->root_grab)
  {
    XUngrabButton (g->dpy, AnyButton, AnyModifier, g->root);
    g->root_grab = FALSE;
  }
  XSync (g->dpy, False);
  kill_retained (g->dpy);
}

static void
raise_cover (Guard *g)
{
  XMapRaised (g->dpy, g->cover);
  XSetInputFocus (g->dpy, g->cover, RevertToPointerRoot, CurrentTime);
  XFlush (g->dpy);
}

static gboolean
try_grab (Guard *g)
{
  int k = XGrabKeyboard (g->dpy, g->cover, False, GrabModeAsync, GrabModeAsync, CurrentTime);

  if (k != GrabSuccess)
    return FALSE;

  if (XGrabPointer (g->dpy, g->cover, False, 0, GrabModeAsync, GrabModeAsync, None, None, CurrentTime) != GrabSuccess)
  {
    XUngrabKeyboard (g->dpy, CurrentTime);
    XFlush (g->dpy);
    return FALSE;
  }

  XFlush (g->dpy);
  return TRUE;
}

static void
release_grab (Guard *g)
{
  if (!g->grabbed)
    return;

  XUngrabPointer (g->dpy, CurrentTime);
  XUngrabKeyboard (g->dpy, CurrentTime);
  XFlush (g->dpy);
  g->grabbed = FALSE;
}

static void
release_all (Guard *g)
{
  release_grab (g);
  XUnmapWindow (g->dpy, g->cover);
  XSync (g->dpy, False);
}

static gboolean
on_grab_timer (gpointer data)
{
  Guard *g = data;

  if (g->state == STATE_ARMED || g->grabbed)
  {
    g->grab_timer = 0;
    return G_SOURCE_REMOVE;
  }

  if (try_grab (g))
  {
    g->grab_timer = 0;
    took_grab (g, "");
    return G_SOURCE_REMOVE;
  }

  /* 1 ms retries for the first seconds, then every 50 ms for as long as nobody took over */
  if (g->grab_fast_ticks > 0 && --g->grab_fast_ticks == 0)
  {
    g->grab_timer = g_timeout_add (50, on_grab_timer, g);
    return G_SOURCE_REMOVE;
  }

  return G_SOURCE_CONTINUE;
}

static void
start_grabbing (Guard *g)
{
  if (g->grabbed || g->grab_timer)
    return;

  if (try_grab (g))
  {
    took_grab (g, "");
    return;
  }

  g->grab_fast_ticks = FAST_TICKS;
  g->grab_timer = g_timeout_add (1, on_grab_timer, g);
}

/* D-Bus helpers */

static gboolean
logind_locked_hint (Guard *g, gboolean *hint)
{
  GError *error = NULL;
  GVariant *reply = g_dbus_connection_call_sync (g->system_bus, "org.freedesktop.login1", g->session_path,
                                                 "org.freedesktop.DBus.Properties", "Get",
                                                 g_variant_new ("(ss)", "org.freedesktop.login1.Session", "LockedHint"),
                                                 G_VARIANT_TYPE ("(v)"), G_DBUS_CALL_FLAGS_NONE, 2000, NULL, &error);
  GVariant *value;

  if (!reply)
  {
    g_warning ("LockedHint: %s", error->message);
    g_error_free (error);
    return FALSE;
  }

  g_variant_get (reply, "(v)", &value);
  *hint = g_variant_get_boolean (value);
  g_variant_unref (value);
  g_variant_unref (reply);
  return TRUE;
}

/* Unity's own answer: TRUE when it definitely says locked, FALSE when it definitely says unlocked;
 * UNITY_NOT_THERE when nobody owns its bus name, -1 otherwise. */
static int
unity_is_locked (Guard *g)
{
  GError *error = NULL;
  GVariant *reply = g_dbus_connection_call_sync (g->session_bus, "com.canonical.Unity", "/com/canonical/Unity/Session",
                                                 "com.canonical.Unity.Session", "IsLocked", NULL,
                                                 G_VARIANT_TYPE ("(b)"), G_DBUS_CALL_FLAGS_NO_AUTO_START, 500, NULL,
                                                 &error);
  gboolean locked;

  if (!reply)
  {
    gboolean not_there = g_error_matches (error, G_DBUS_ERROR, G_DBUS_ERROR_SERVICE_UNKNOWN) ||
                         g_error_matches (error, G_DBUS_ERROR, G_DBUS_ERROR_NAME_HAS_NO_OWNER);

    g_error_free (error);
    return not_there ? UNITY_NOT_THERE : -1;
  }

  g_variant_get (reply, "(b)", &locked);
  g_variant_unref (reply);
  return locked ? 1 : 0;
}

static pid_t
unity7_main_pid (Guard *g)
{
  GVariant *reply;
  const char *unit_path;
  GVariant *value;
  guint32 pid = 0;

  reply = g_dbus_connection_call_sync (g->session_bus, "org.freedesktop.systemd1", "/org/freedesktop/systemd1",
                                       "org.freedesktop.systemd1.Manager", "GetUnit", g_variant_new ("(s)", "unity7.service"),
                                       G_VARIANT_TYPE ("(o)"), G_DBUS_CALL_FLAGS_NONE, 1000, NULL, NULL);
  if (!reply)
    return 0;

  g_variant_get (reply, "(&o)", &unit_path);
  value = g_dbus_connection_call_sync (g->session_bus, "org.freedesktop.systemd1", unit_path,
                                       "org.freedesktop.DBus.Properties", "Get",
                                       g_variant_new ("(ss)", "org.freedesktop.systemd1.Service", "MainPID"),
                                       G_VARIANT_TYPE ("(v)"), G_DBUS_CALL_FLAGS_NONE, 1000, NULL, NULL);
  g_variant_unref (reply);

  if (value)
  {
    GVariant *inner;
    g_variant_get (value, "(v)", &inner);
    pid = g_variant_get_uint32 (inner);
    g_variant_unref (inner);
    g_variant_unref (value);
  }

  return (pid_t) pid;
}

static pid_t
caller_pid (Guard *g, const char *sender)
{
  GVariant *reply = g_dbus_connection_call_sync (g->session_bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                                                 "org.freedesktop.DBus", "GetConnectionUnixProcessID",
                                                 g_variant_new ("(s)", sender), G_VARIANT_TYPE ("(u)"),
                                                 G_DBUS_CALL_FLAGS_NONE, 1000, NULL, NULL);
  guint32 pid = 0;

  if (reply)
  {
    g_variant_get (reply, "(u)", &pid);
    g_variant_unref (reply);
  }

  return (pid_t) pid;
}

/* The session's compiz is healthy and Unity reports itself locked: nothing to cover. */
static gboolean
unity_healthy_and_locked (Guard *g)
{
  pid_t main_pid = unity7_main_pid (g);

  return main_pid > 0 && selection_owner_pid (g) == main_pid && unity_is_locked (g) == 1;
}

/* FALLBACK */

static void
lightdm_lock (Guard *g)
{
  GVariant *reply;
  GVariant *sessions;
  GVariantIter iter;
  const char *path;
  const char *user = g_get_user_name ();

  reply = g_dbus_connection_call_sync (g->system_bus, "org.freedesktop.DisplayManager", "/org/freedesktop/DisplayManager",
                                       "org.freedesktop.DBus.Properties", "Get",
                                       g_variant_new ("(ss)", "org.freedesktop.DisplayManager", "Sessions"),
                                       G_VARIANT_TYPE ("(v)"), G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL);
  if (!reply)
  {
    g_warning ("fallback: LightDM not reachable");
    return;
  }

  g_variant_get (reply, "(v)", &sessions);
  g_variant_iter_init (&iter, sessions);

  while (g_variant_iter_next (&iter, "&o", &path))
  {
    GVariant *name = g_dbus_connection_call_sync (g->system_bus, "org.freedesktop.DisplayManager", path,
                                                  "org.freedesktop.DBus.Properties", "Get",
                                                  g_variant_new ("(ss)", "org.freedesktop.DisplayManager.Session", "UserName"),
                                                  G_VARIANT_TYPE ("(v)"), G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL);
    GVariant *inner;

    if (!name)
      continue;

    g_variant_get (name, "(v)", &inner);

    if (g_strcmp0 (g_variant_get_string (inner, NULL), user) == 0)
    {
      g_message ("fallback: LightDM Lock on %s", path);
      g_dbus_connection_call (g->system_bus, "org.freedesktop.DisplayManager", path,
                              "org.freedesktop.DisplayManager.Session", "Lock", NULL, NULL,
                              G_DBUS_CALL_FLAGS_NONE, 5000, NULL, NULL, NULL);
    }

    g_variant_unref (inner);
    g_variant_unref (name);
  }

  g_variant_unref (sessions);
  g_variant_unref (reply);
}

static gboolean
on_fallback_timer (gpointer data)
{
  Guard *g = data;

  g->fallback_timer = 0;

  if (g->state == STATE_ARMED)
    return G_SOURCE_REMOVE;

  g->fallback_done = TRUE;
  lightdm_lock (g);
  return G_SOURCE_REMOVE;
}

static void on_unity_gone (Guard *g, const char *how);

typedef struct
{
  Guard *g;
  guint serial;
} LockedQuestion;

static void
on_unity_locked_answer (GObject *source, GAsyncResult *res, gpointer data)
{
  LockedQuestion *question = data;
  Guard *g = question->g;
  guint serial = question->serial;
  GVariant *reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), res, NULL);
  gboolean locked = FALSE;

  g_free (question);

  if (reply)
  {
    g_variant_get (reply, "(b)", &locked);
    g_variant_unref (reply);
  }

  if (g->locked_asked == serial)
    g->locked_asked = 0;

  /* only the Unity of this hand-over counts, not one that went away since it was asked */
  if (!locked || g->state != STATE_HANDOVER || serial != g->locked_serial)
    return;

  if (!unity_present (g))
  {
    on_unity_gone (g, "after its answer");
    return;
  }

  g_message ("hand-over complete: Unity is locked");
  clear_source (&g->poll_timer);
  enter_armed (g);
  kill_retained (g->dpy);
  check_locked_hint (g);
}

/* One question at a time for each hand-over; a starting shell can take long to answer. */
static void
ask_unity_locked (Guard *g)
{
  LockedQuestion *question;

  if (g->locked_asked == g->locked_serial)
    return;

  question = g_new (LockedQuestion, 1);
  question->g = g;
  question->serial = g->locked_asked = g->locked_serial;
  g_dbus_connection_call (g->session_bus, "com.canonical.Unity", "/com/canonical/Unity/Session",
                          "com.canonical.Unity.Session", "IsLocked", NULL, G_VARIANT_TYPE ("(b)"),
                          G_DBUS_CALL_FLAGS_NO_AUTO_START, 500, NULL, on_unity_locked_answer, question);
}

/* Polling while the cover is up and the grab is not ours, and during the hand-over (100 ms, the only polling). */

static gboolean
on_poll_timer (gpointer data)
{
  Guard *g = data;

  if (g->state == STATE_HANDOVER)
  {
    ask_unity_locked (g);
    return G_SOURCE_CONTINUE;
  }

  if (g->state == STATE_HOLDING && !g->grabbed && g->grab_fast_ticks == 0 && unity_present (g) &&
      unity_healthy_and_locked (g))
  {
    g_message ("Unity is locked under the session's compiz and holds the grab: back to ARMED");
    enter_armed (g);
    g->poll_timer = 0;
    return G_SOURCE_REMOVE;
  }

  return G_SOURCE_CONTINUE;
}

static gboolean
on_handover_timeout (gpointer data)
{
  Guard *g = data;

  g->handover_timer = 0;

  if (g->state != STATE_HANDOVER)
    return G_SOURCE_REMOVE;

  g_message ("hand-over: Unity not locked within %d s", HANDOVER_SECONDS);
  g->locked_serial++;
  set_state (g, STATE_HOLDING);
  start_grabbing (g);
  check_locked_hint (g);
  if (!g->fallback_done)
    on_fallback_timer (g);
  return G_SOURCE_REMOVE;
}

static void
enter_armed (Guard *g)
{
  clear_source (&g->grab_timer);
  clear_source (&g->fallback_timer);
  clear_source (&g->handover_timer);
  clear_source (&g->startup_timer);
  clear_source (&g->kill_timer);
  release_all (g);
  g->fallback_done = FALSE;
  set_state (g, STATE_ARMED);
  record_alive (g, selection_owner_pid (g));
  install_root_grab (g);
}

static gboolean
on_kill_timer (gpointer data)
{
  Guard *g = data;

  g->kill_timer = 0;
  if (!g->grabbed)
    kill_retained (g->dpy);
  return G_SOURCE_REMOVE;
}

static void
on_locked_hint (GObject *source, GAsyncResult *res, gpointer data)
{
  Guard *g = data;
  GVariant *reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), res, NULL);
  GVariant *value;

  if (!reply)
    return;

  g_variant_get (reply, "(v)", &value);

  /* a session that is not locked has nothing to guard */
  if (!g_variant_get_boolean (value) && g->state != STATE_HANDOVER)
  {
    release_all (g);
    quit (g, "LockedHint is no");
  }

  g_variant_unref (value);
  g_variant_unref (reply);
}

/* Once on entering HOLDING and once after a hand-over. */
static void
check_locked_hint (Guard *g)
{
  g_dbus_connection_call (g->system_bus, "org.freedesktop.login1", g->session_path, "org.freedesktop.DBus.Properties",
                          "Get", g_variant_new ("(ss)", "org.freedesktop.login1.Session", "LockedHint"),
                          G_VARIANT_TYPE ("(v)"), G_DBUS_CALL_FLAGS_NONE, 2000, NULL, on_locked_hint, g);
}

static void
enter_holding (Guard *g)
{
  clear_source (&g->handover_timer);
  clear_source (&g->startup_timer);

  if (g->state != STATE_HOLDING)
    set_state (g, STATE_HOLDING);

  raise_cover (g);
  XSync (g->dpy, False);
  start_grabbing (g);

  if (!g->grabbed && !g->kill_timer)
    g->kill_timer = g_timeout_add (250, on_kill_timer, g);

  if (!g->fallback_timer && !g->fallback_done)
    g->fallback_timer = g_timeout_add_seconds (FALLBACK_SECONDS, on_fallback_timer, g);

  if (!g->poll_timer)
    g->poll_timer = g_timeout_add (100, on_poll_timer, g);

  check_locked_hint (g);
}

/* Unity went away while compiz stays: its lockscreen goes with it. */
static void
on_unity_gone (Guard *g, const char *how)
{
  /* not decided yet whether there is anything to guard: startup_check decides, but must know */
  if (g->startup_timer)
  {
    g->gone_at_start = TRUE;
    return;
  }

  g_message ("Unity went away (%s) in state %s", how, state_name (g->state));
  g->handed_to_pid = 0;
  g->locked_serial++;

  if (g->state == STATE_HOLDING)
  {
    if (g->grabbed)
      return;

    clear_source (&g->grab_timer);
    start_grabbing (g);
  }
  else
  {
    g->fallback_done = FALSE;
    enter_holding (g);
  }

  if (!g->grabbed)
    g->grab_fast_ticks = FAST_TICKS_UNITY_GONE;
}

static void
on_unity_owner_changed (GDBusConnection *conn, const char *sender, const char *path, const char *iface,
                        const char *signal, GVariant *params, gpointer data)
{
  const char *new_owner;

  g_variant_get (params, "(&s&s&s)", NULL, NULL, &new_owner);

  if (!*new_owner)
    on_unity_gone (data, "bus name");
}

/* X events */

static void handle_x_event (Guard *g, XEvent *ev);

/* A press taken by the root grab, with the pointer frozen until this answers. */
static void
handle_press (Guard *g, XButtonEvent *press)
{
  XEvent sel;
  gboolean alive;

  if (g->state != STATE_ARMED)
  {
    if (g->state == STATE_HOLDING && !g->grabbed && try_grab (g))
    {
      clear_source (&g->grab_timer);
      took_grab (g, " (press)");
    }
    XAllowEvents (g->dpy, AsyncPointer, press->time);
    XFlush (g->dpy);
    return;
  }

  alive = still_alive (g);

  /* a selection change that arrived with the round trip comes first */
  while (XCheckTypedEvent (g->dpy, g->xfixes_event_base + XFixesSelectionNotify, &sel))
    handle_x_event (g, &sel);

  /* alive: the lockscreen does not hold this press; drop it */
  if (alive && g->state == STATE_ARMED)
  {
    gint64 now = g_get_monotonic_time ();

    g->swallowed++;
    if (now - g->swallow_logged >= G_USEC_PER_SEC)
    {
      g_message ("press swallowed (%u so far)", g->swallowed);
      g->swallow_logged = now;
    }
    XAllowEvents (g->dpy, AsyncPointer, press->time);
    XFlush (g->dpy);
    return;
  }

  g_message ("press with the compositor gone: holding");
  g->handed_to_pid = 0;
  enter_holding (g);
  XAllowEvents (g->dpy, AsyncPointer, press->time);
  XFlush (g->dpy);
}

static void
handle_x_event (Guard *g, XEvent *ev)
{
  if (ev->type == ButtonPress)
  {
    handle_press (g, &ev->xbutton);
    return;
  }

  if (ev->type == g->xfixes_event_base + XFixesSelectionNotify)
  {
    XFixesSelectionNotifyEvent *sn = (XFixesSelectionNotifyEvent *) ev;

    if (sn->selection != g->cm_atom)
      return;

    if (sn->subtype == XFixesSelectionWindowDestroyNotify || sn->subtype == XFixesSelectionClientCloseNotify ||
        (sn->subtype == XFixesSetSelectionOwnerNotify && sn->owner == None))
    {
      g_message ("compiz lost %s", "_NET_WM_CM_S0");
      g->handed_to_pid = 0;
      enter_holding (g);
    }
    return;
  }

  if (ev->type == PropertyNotify)
  {
    if (ev->xproperty.atom == g->supported_atom && !unity_present (g))
      on_unity_gone (g, "window property");
    return;
  }

  /* the window that held the keyboard may just have gone */
  if ((ev->type == UnmapNotify || ev->type == DestroyNotify) && g->state == STATE_HOLDING && !g->grabbed)
  {
    if (try_grab (g))
    {
      clear_source (&g->grab_timer);
      took_grab (g, " (window gone)");
    }
    return;
  }

  if (g->state != STATE_ARMED &&
      (ev->type == MapNotify || ev->type == ConfigureNotify || ev->type == CirculateNotify))
  {
    Window w = ev->type == MapNotify ? ev->xmap.window
             : ev->type == ConfigureNotify ? ev->xconfigure.window : ev->xcirculate.window;

    if (w != g->cover)
    {
      XRaiseWindow (g->dpy, g->cover);
      XFlush (g->dpy);
    }
  }
}

/* Watches the X fd and also events that Xlib already queued during a round trip made elsewhere. */
typedef struct
{
  GSource source;
  GPollFD pfd;
  Guard *g;
} XSource;

static gboolean
x_source_prepare (GSource *source, gint *timeout)
{
  XSource *xs = (XSource *) source;

  *timeout = -1;
  return XEventsQueued (xs->g->dpy, QueuedAlready) > 0;
}

static gboolean
x_source_check (GSource *source)
{
  XSource *xs = (XSource *) source;

  return (xs->pfd.revents != 0) || XEventsQueued (xs->g->dpy, QueuedAlready) > 0;
}

static gboolean
x_source_dispatch (GSource *source, GSourceFunc callback, gpointer data)
{
  XSource *xs = (XSource *) source;
  Guard *g = xs->g;

  if (xs->pfd.revents & (G_IO_HUP | G_IO_ERR))
  {
    quit (g, "X connection closed");
    return G_SOURCE_REMOVE;
  }

  while (XPending (g->dpy))
  {
    XEvent ev;
    XNextEvent (g->dpy, &ev);
    handle_x_event (g, &ev);
  }

  return G_SOURCE_CONTINUE;
}

static GSourceFuncs x_source_funcs = { x_source_prepare, x_source_check, x_source_dispatch, NULL, NULL, NULL };

static void
add_x_source (Guard *g)
{
  GSource *source = g_source_new (&x_source_funcs, sizeof (XSource));
  XSource *xs = (XSource *) source;

  xs->g = g;
  xs->pfd.fd = ConnectionNumber (g->dpy);
  xs->pfd.events = G_IO_IN | G_IO_HUP | G_IO_ERR;
  g_source_add_poll (source, &xs->pfd);
  g_source_attach (source, NULL);
  g_source_unref (source);
}

static int
x_io_error (Display *dpy)
{
  (void) dpy;
  g_message ("exit: X I/O error");
  exit (0);
}

/* D-Bus object */

static void
method_call (GDBusConnection *conn, const char *sender, const char *path, const char *iface, const char *method,
             GVariant *params, GDBusMethodInvocation *invocation, gpointer data)
{
  Guard *g = data;

  if (g_strcmp0 (method, "Disarm") == 0)
  {
    g_dbus_method_invocation_return_value (invocation, NULL);

    /* only an armed guard can be disarmed; a new Unity cannot have authenticated anyone */
    if (g->state == STATE_ARMED)
      quit (g, "disarmed");
    return;
  }

  if (g_strcmp0 (method, "RequestHandOver") == 0)
  {
    pid_t pid, main_pid;

    if (g->state != STATE_HOLDING || g->root_grab)
    {
      g_dbus_method_invocation_return_dbus_error (invocation, GUARD_IFACE ".Refused", "hand-over refused");
      return;
    }

    pid = caller_pid (g, sender);
    main_pid = unity7_main_pid (g);

    if (pid <= 0 || pid == g->refused_pid || pid != main_pid ||
        selection_owner_pid (g) != pid || pid == g->handed_to_pid)
    {
      if (pid > 0 && main_pid > 0 && pid != main_pid)
        g->refused_pid = pid;
      g_dbus_method_invocation_return_dbus_error (invocation, GUARD_IFACE ".Refused", "hand-over refused");
      return;
    }

    g_message ("hand-over to pid %d", (int) pid);
    g->handed_to_pid = pid;
    g->locked_serial++;
    clear_source (&g->grab_timer);
    clear_source (&g->fallback_timer);
    raise_cover (g);
    release_grab (g);
    set_state (g, STATE_HANDOVER);
    g->handover_timer = g_timeout_add_seconds (HANDOVER_SECONDS, on_handover_timeout, g);
    if (!g->poll_timer)
      g->poll_timer = g_timeout_add (100, on_poll_timer, g);
    g_dbus_method_invocation_return_value (invocation, NULL);
    return;
  }

  g_dbus_method_invocation_return_dbus_error (invocation, "org.freedesktop.DBus.Error.UnknownMethod", method);
}

static GVariant *
get_property (GDBusConnection *conn, const char *sender, const char *path, const char *iface, const char *property,
              GError **error, gpointer data)
{
  Guard *g = data;

  if (g_strcmp0 (property, "State") == 0)
    return g_variant_new_string (state_name (g->state));

  return NULL;
}

static const GDBusInterfaceVTable vtable = { method_call, get_property, NULL, { 0 } };

static void
on_logind_unlock (GDBusConnection *conn, const char *sender, const char *path, const char *iface, const char *signal,
                  GVariant *params, gpointer data)
{
  Guard *g = data;

  /* authenticated: logind sends it on UnlockSession from root (LightDM) or this session's own user */
  release_root_grab (g);
  release_all (g);
  quit (g, "logind Unlock");
}

static void
on_logind_props (GDBusConnection *conn, const char *sender, const char *path, const char *iface, const char *signal,
                 GVariant *params, gpointer data)
{
  Guard *g = data;
  GVariant *changed;
  gboolean hint;

  if (g->state != STATE_ARMED)
    return;

  g_variant_get (params, "(&s@a{sv}@as)", NULL, &changed, NULL);

  if (g_variant_lookup (changed, "LockedHint", "b", &hint) && !hint)
    quit (g, "LockedHint is no while ARMED");

  g_variant_unref (changed);
}

static void
on_name_lost (GDBusConnection *conn, const char *name, gpointer data)
{
  Guard *g = data;
  quit (g, "lost " GUARD_NAME);
}

/* startup */

static gboolean
startup_check (gpointer data)
{
  Guard *g = data;
  gboolean hint = FALSE;
  int locked;

  if (g->state != STATE_ARMED)
    return G_SOURCE_REMOVE;

  if (!logind_locked_hint (g, &hint))
    return G_SOURCE_CONTINUE;

  if (!hint)
  {
    quit (g, "session not locked at start");
    return G_SOURCE_REMOVE;
  }

  if (selection_owner_pid (g) == 0 || g->gone_at_start || !unity_present (g))
  {
    enter_holding (g);
    return G_SOURCE_REMOVE;
  }

  /* only a definite "not locked" counts; a timeout or error is no evidence */
  locked = unity_is_locked (g);

  /* the shell is just being loaded again and has not locked yet */
  if (locked == UNITY_NOT_THERE)
  {
    enter_holding (g);
    return G_SOURCE_REMOVE;
  }

  if (locked == 1)
  {
    set_state (g, STATE_ARMED);
    record_alive (g, selection_owner_pid (g));
    install_root_grab (g);
    emit_state (g);
    return G_SOURCE_REMOVE;
  }

  if (locked == 0)
  {
    if (!g->startup_false_since)
      g->startup_false_since = g_get_monotonic_time ();
    else if (g_get_monotonic_time () - g->startup_false_since >= STARTUP_FALSE_MS * 1000)
    {
      enter_holding (g);
      return G_SOURCE_REMOVE;
    }
  }
  else
  {
    g->startup_false_since = 0;
  }

  return G_SOURCE_CONTINUE;
}

static gboolean
on_startup_timer (gpointer data)
{
  Guard *g = data;
  guint id = g->startup_timer;

  if (startup_check (g) == G_SOURCE_CONTINUE)
    return G_SOURCE_CONTINUE;

  if (g->startup_timer == id)
    g->startup_timer = 0;
  return G_SOURCE_REMOVE;
}

/* --kill-retained (unity7.service ExecStartPre, before compiz starts): if the session may be locked by Unity, start the
 * guard first so that it covers the session, then free what a dead compiz left retained. Bounded to about 1.2 s. */

static int
remaining_ms (gint64 deadline)
{
  gint64 left = (deadline - g_get_monotonic_time ()) / 1000;
  return left > 0 ? (int) left : 0;
}

static GVariant *
call_bounded (GDBusConnection *bus, const char *dest, const char *path, const char *iface, const char *method,
              GVariant *params, const GVariantType *type, gint64 deadline)
{
  int ms = remaining_ms (deadline);

  if (!ms)
  {
    if (params)
      g_variant_unref (g_variant_ref_sink (params));
    return NULL;
  }

  return g_dbus_connection_call_sync (bus, dest, path, iface, method, params, type, G_DBUS_CALL_FLAGS_NO_AUTO_START,
                                      ms, NULL, NULL);
}

static GVariant *
get_property_bounded (GDBusConnection *bus, const char *dest, const char *path, const char *iface,
                      const char *property, gint64 deadline)
{
  GVariant *reply = call_bounded (bus, dest, path, "org.freedesktop.DBus.Properties", "Get",
                                  g_variant_new ("(ss)", iface, property), G_VARIANT_TYPE ("(v)"), deadline);
  GVariant *value = NULL;

  if (reply)
  {
    g_variant_get (reply, "(v)", &value);
    g_variant_unref (reply);
  }

  return value;
}

static gboolean
legacy_locker_configured (void)
{
  GSettingsSchemaSource *source = g_settings_schema_source_get_default ();
  GSettingsSchema *schema = source ? g_settings_schema_source_lookup (source, "org.gnome.desktop.a11y.applications", TRUE)
                                   : NULL;
  gboolean legacy = FALSE;

  if (schema)
  {
    GSettings *settings = g_settings_new_full (schema, NULL, NULL);

    legacy = g_settings_get_boolean (settings, "screen-reader-enabled") ||
             g_settings_get_boolean (settings, "screen-keyboard-enabled");
    g_object_unref (settings);
    g_settings_schema_unref (schema);
  }

  return legacy;
}

static gboolean
guard_holding (GDBusConnection *session_bus, const char *unit, gint64 deadline)
{
  GVariant *reply = call_bounded (session_bus, "org.freedesktop.systemd1", "/org/freedesktop/systemd1",
                                  "org.freedesktop.systemd1.Manager", "GetUnit", g_variant_new ("(s)", unit),
                                  G_VARIANT_TYPE ("(o)"), deadline);
  GVariant *value;
  guint32 main_pid = 0, owner_pid = 0;
  const char *unit_path;
  gboolean holding = FALSE;

  if (!reply)
    return FALSE;

  g_variant_get (reply, "(&o)", &unit_path);
  value = get_property_bounded (session_bus, "org.freedesktop.systemd1", unit_path, "org.freedesktop.systemd1.Service",
                                "MainPID", deadline);
  g_variant_unref (reply);
  if (!value)
    return FALSE;
  main_pid = g_variant_get_uint32 (value);
  g_variant_unref (value);

  reply = call_bounded (session_bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                        "GetConnectionUnixProcessID", g_variant_new ("(s)", GUARD_NAME), G_VARIANT_TYPE ("(u)"),
                        deadline);
  if (!reply)
    return FALSE;
  g_variant_get (reply, "(u)", &owner_pid);
  g_variant_unref (reply);

  if (!main_pid || owner_pid != main_pid)
    return FALSE;

  value = get_property_bounded (session_bus, GUARD_NAME, GUARD_PATH, GUARD_IFACE, "State", deadline);
  if (value)
  {
    holding = g_strcmp0 (g_variant_get_string (value, NULL), "HOLDING") == 0;
    g_variant_unref (value);
  }

  return holding;
}

static void
cover_before_kill (gint64 deadline)
{
  GDBusConnection *system_bus = g_bus_get_sync (G_BUS_TYPE_SYSTEM, NULL, NULL);
  GDBusConnection *session_bus = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, NULL);
  GVariant *user = NULL, *display = NULL, *hint = NULL, *owned = NULL, *started = NULL;
  const char *user_path, *session_path = NULL;
  gboolean has_owner = TRUE;
  char *unit = NULL;

  if (!system_bus || !session_bus)
    goto out;

  /* unity7.service has no XDG_SESSION_ID: the user's display session, as Unity uses */
  user = call_bounded (system_bus, "org.freedesktop.login1", "/org/freedesktop/login1", "org.freedesktop.login1.Manager",
                       "GetUser", g_variant_new ("(u)", (guint32) getuid ()), G_VARIANT_TYPE ("(o)"), deadline);
  if (!user)
    goto out;
  g_variant_get (user, "(&o)", &user_path);
  display = get_property_bounded (system_bus, "org.freedesktop.login1", user_path, "org.freedesktop.login1.User",
                                  "Display", deadline);
  if (!display)
    goto out;
  g_variant_get (display, "(&s&o)", NULL, &session_path);
  if (!session_path || session_path[0] != '/' || g_strcmp0 (session_path, "/") == 0)
    goto out;

  /* a confirmed "not locked" needs no cover */
  hint = get_property_bounded (system_bus, "org.freedesktop.login1", session_path, "org.freedesktop.login1.Session",
                               "LockedHint", deadline);
  if (hint && !g_variant_get_boolean (hint))
    goto out;

  /* another locker owns the session (light-locker, or Unity's legacy locker): not the guard's lock */
  owned = call_bounded (session_bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                        "NameHasOwner", g_variant_new ("(s)", "org.gnome.ScreenSaver"), G_VARIANT_TYPE ("(b)"),
                        deadline);
  if (!owned)
    goto out;
  g_variant_get (owned, "(b)", &has_owner);
  if (has_owner || legacy_locker_configured ())
    goto out;

  {
    GVariant *id = get_property_bounded (system_bus, "org.freedesktop.login1", session_path,
                                         "org.freedesktop.login1.Session", "Id", deadline);
    if (!id)
      goto out;
    unit = g_strdup_printf ("unity-lock-guard@%s.service", g_variant_get_string (id, NULL));
    g_variant_unref (id);
  }

  started = call_bounded (session_bus, "org.freedesktop.systemd1", "/org/freedesktop/systemd1",
                          "org.freedesktop.systemd1.Manager", "StartUnit", g_variant_new ("(ss)", unit, "replace"),
                          G_VARIANT_TYPE ("(o)"), deadline);
  if (!started)
    goto out;

  while (remaining_ms (deadline) && !guard_holding (session_bus, unit, deadline))
    g_usleep (50 * 1000);

out:
  g_clear_pointer (&user, g_variant_unref);
  g_clear_pointer (&display, g_variant_unref);
  g_clear_pointer (&hint, g_variant_unref);
  g_clear_pointer (&owned, g_variant_unref);
  g_clear_pointer (&started, g_variant_unref);
  g_free (unit);
  g_clear_object (&system_bus);
  g_clear_object (&session_bus);
}

static int
run_kill_retained (void)
{
  Display *dpy;

  cover_before_kill (g_get_monotonic_time () + 1200 * 1000);

  dpy = XOpenDisplay (NULL);
  if (!dpy)
    return 0;
  kill_retained (dpy);
  XCloseDisplay (dpy);
  return 0;
}

int
main (int argc, char **argv)
{
  Guard guard = { 0 };
  Guard *g = &guard;
  GError *error = NULL;
  GDBusNodeInfo *info;
  GVariant *reply;
  const char *session_id = NULL;
  XSetWindowAttributes attrs;
  int scr;
  int err_base;

  gboolean lock_only = FALSE;

  for (int i = 1; i < argc; i++)
  {
    if (g_str_has_prefix (argv[i], "--session="))
      session_id = argv[i] + strlen ("--session=");
    else if (g_strcmp0 (argv[i], "--lightdm-lock") == 0)
      lock_only = TRUE;
    else if (g_strcmp0 (argv[i], "--kill-retained") == 0)
      return run_kill_retained ();
  }

  /* OnFailure of a guard that died: ask LightDM to lock, nothing else */
  if (lock_only)
  {
    g->system_bus = g_bus_get_sync (G_BUS_TYPE_SYSTEM, NULL, &error);
    if (!g->system_bus)
      return 1;
    lightdm_lock (g);
    g_usleep (G_USEC_PER_SEC);
    return 0;
  }

  if (!session_id || !*session_id)
  {
    g_printerr ("usage: %s --session=<logind session id>\n", argv[0]);
    return 2;
  }

  g->loop = g_main_loop_new (NULL, FALSE);
  g->state = STATE_ARMED;
  g->alive_clients = g_array_new (FALSE, FALSE, sizeof (XID));

  g->system_bus = g_bus_get_sync (G_BUS_TYPE_SYSTEM, NULL, &error);
  g->session_bus = g->system_bus ? g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, &error) : NULL;
  if (!g->session_bus)
  {
    g_printerr ("D-Bus: %s\n", error->message);
    return 1;
  }

  reply = g_dbus_connection_call_sync (g->system_bus, "org.freedesktop.login1", "/org/freedesktop/login1",
                                       "org.freedesktop.login1.Manager", "GetSession", g_variant_new ("(s)", session_id),
                                       G_VARIANT_TYPE ("(o)"), G_DBUS_CALL_FLAGS_NONE, 5000, NULL, &error);
  if (!reply)
  {
    g_printerr ("logind session %s: %s\n", session_id, error->message);
    return 1;
  }
  g_variant_get (reply, "(o)", &g->session_path);
  g_variant_unref (reply);

  g->dpy = XOpenDisplay (NULL);
  if (!g->dpy)
  {
    g_printerr ("cannot open the X display\n");
    return 1;
  }
  XSetIOErrorHandler (x_io_error);

  {
    int event_base, error_base, major = 1, minor = 2;
    if (!XFixesQueryExtension (g->dpy, &g->xfixes_event_base, &err_base) ||
        !XResQueryExtension (g->dpy, &event_base, &error_base) ||
        !XResQueryVersion (g->dpy, &major, &minor) || major < 1 || (major == 1 && minor < 2))
    {
      g_printerr ("XFixes or X-Resource 1.2 missing\n");
      return 1;
    }
  }

  scr = DefaultScreen (g->dpy);
  g->root = RootWindow (g->dpy, scr);
  g->cm_atom = XInternAtom (g->dpy, "_NET_WM_CM_S0", False);
  g->supported_atom = XInternAtom (g->dpy, "_NET_SUPPORTED", False);
  g->unity_atom = XInternAtom (g->dpy, "_UNITY_SHELL", False);

  attrs.override_redirect = True;
  attrs.background_pixel = BlackPixel (g->dpy, scr);
  attrs.event_mask = 0;
  g->cover = XCreateWindow (g->dpy, g->root, 0, 0, DisplayWidth (g->dpy, scr), DisplayHeight (g->dpy, scr), 0,
                            CopyFromParent, InputOutput, CopyFromParent, CWOverrideRedirect | CWBackPixel | CWEventMask,
                            &attrs);

  XFixesSelectSelectionInput (g->dpy, g->root, g->cm_atom,
                              XFixesSetSelectionOwnerNotifyMask | XFixesSelectionWindowDestroyNotifyMask |
                              XFixesSelectionClientCloseNotifyMask);
  XSelectInput (g->dpy, g->root, SubstructureNotifyMask | PropertyChangeMask);
  XFlush (g->dpy);
  add_x_source (g);

  /* the authenticated exit: only logind (a name only root can own) on this session's own object */
  g->unlock_sub = g_dbus_connection_signal_subscribe (g->system_bus, "org.freedesktop.login1",
                                                      "org.freedesktop.login1.Session", "Unlock", g->session_path,
                                                      NULL, G_DBUS_SIGNAL_FLAGS_NONE, on_logind_unlock, g, NULL);
  g->props_sub = g_dbus_connection_signal_subscribe (g->system_bus, "org.freedesktop.login1",
                                                     "org.freedesktop.DBus.Properties", "PropertiesChanged",
                                                     g->session_path, "org.freedesktop.login1.Session",
                                                     G_DBUS_SIGNAL_FLAGS_NONE, on_logind_props, g, NULL);

  g->unity_sub = g_dbus_connection_signal_subscribe (g->session_bus, "org.freedesktop.DBus", "org.freedesktop.DBus",
                                                     "NameOwnerChanged", "/org/freedesktop/DBus", "com.canonical.Unity",
                                                     G_DBUS_SIGNAL_FLAGS_NONE, on_unity_owner_changed, g, NULL);

  info = g_dbus_node_info_new_for_xml (introspection_xml, NULL);
  g->object_id = g_dbus_connection_register_object (g->session_bus, GUARD_PATH, info->interfaces[0], &vtable, g,
                                                    NULL, NULL);
  g->name_id = g_bus_own_name_on_connection (g->session_bus, GUARD_NAME, G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE,
                                             NULL, on_name_lost, g, NULL);

  if (startup_check (g) == G_SOURCE_CONTINUE)
    g->startup_timer = g_timeout_add (100, on_startup_timer, g);

  g_message ("started for %s", g->session_path);
  g_main_loop_run (g->loop);

  release_all (g);
  XCloseDisplay (g->dpy);
  return 0;
}
