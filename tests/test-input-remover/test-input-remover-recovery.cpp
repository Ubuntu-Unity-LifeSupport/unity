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

/* What a new WindowInputRemover does with a window that an earlier one left
 * behind: the input shape removed and _UNITY_SAVED_WINDOW_SHAPE on it.
 * Needs an X server with the shape extension (the dummy one is enough);
 * exits with the number of failed cases. */

#include <inputremover.h>
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/extensions/shape.h>
#include <cstdio>
#include <vector>

namespace
{
Display *dpy;
Atom    saved;
int     failed = 0;

Window MakeWindow ()
{
  Window w = XCreateSimpleWindow (dpy, DefaultRootWindow (dpy), 10, 10, 200, 100, 0, 0, 0);
  XSync (dpy, False);
  return w;
}

void RemoveInput (Window w)
{
  XShapeCombineRectangles (dpy, w, ShapeInput, 0, 0, NULL, 0, ShapeSet, 0);
}

void SetProperty (Window w, std::vector<unsigned long> const& data)
{
  XChangeProperty (dpy, w, saved, XA_CARDINAL, 32, PropModeReplace,
                   reinterpret_cast<const unsigned char *> (data.data ()), data.size ());
  XSync (dpy, False);
}

bool HasProperty (Window w)
{
  Atom type = None;
  int fmt;
  unsigned long n, left;
  unsigned char *data = NULL;

  XGetWindowProperty (dpy, w, saved, 0L, 0L, False, AnyPropertyType, &type, &fmt, &n, &left, &data);
  if (data)
    XFree (data);
  return type != None;
}

std::vector<XRectangle> InputRects (Window w)
{
  int n = 0, ordering;
  XRectangle *r = XShapeGetRectangles (dpy, w, ShapeInput, &n, &ordering);
  std::vector<XRectangle> v (r, r + n);
  if (r)
    XFree (r);
  return v;
}

bool Whole (Window w)
{
  auto v = InputRects (w);
  return v.size () == 1 && v[0].x == 0 && v[0].y == 0 && v[0].width == 200 && v[0].height == 100;
}

void Check (const char *name, bool ok)
{
  std::printf ("%s: %s\n", name, ok ? "ok" : "FAILED");
  if (!ok)
    ++failed;
}

void Recover (Window w)
{
  compiz::WindowInputRemover remover (dpy, w, w);
  XSync (dpy, False);
}
}

int main ()
{
  dpy = XOpenDisplay (NULL);
  if (!dpy)
  {
    std::printf ("no display\n");
    return 77;
  }

  int ev, err;
  if (!XShapeQueryExtension (dpy, &ev, &err))
  {
    std::printf ("no shape extension\n");
    return 77;
  }

  saved = XInternAtom (dpy, "_UNITY_SAVED_WINDOW_SHAPE", False);

  /* (a) saved "no shape", the input removed: the whole window again */
  Window a = MakeWindow ();
  RemoveInput (a);
  SetProperty (a, {2, 0, 0});
  Check ("a: input removed before the recovery", InputRects (a).empty ());
  Recover (a);
  Check ("a: whole window after the recovery", Whole (a));
  Check ("a: property gone", !HasProperty (a));

  /* (b) two saved rectangles: exactly those */
  Window b = MakeWindow ();
  RemoveInput (b);
  SetProperty (b, {2, 2, 0, 0, 0, 50, 40, 100, 50, 60, 30});
  Recover (b);
  auto rb = InputRects (b);
  Check ("b: two rectangles after the recovery",
         rb.size () == 2 &&
         rb[0].x == 0 && rb[0].y == 0 && rb[0].width == 50 && rb[0].height == 40 &&
         rb[1].x == 100 && rb[1].y == 50 && rb[1].width == 60 && rb[1].height == 30);
  Check ("b: property gone", !HasProperty (b));

  /* (c) a property of another version: the whole window */
  Window c = MakeWindow ();
  RemoveInput (c);
  SetProperty (c, {1, 0, 0});
  Recover (c);
  Check ("c: whole window after a property of the wrong version", Whole (c));
  Check ("c: property gone", !HasProperty (c));

  /* (d) a property cut short (it promises two rectangles, has one) */
  Window d = MakeWindow ();
  RemoveInput (d);
  SetProperty (d, {2, 2, 0, 0, 0, 50, 40});
  Recover (d);
  Check ("d: whole window after a property that is too short", Whole (d));
  Check ("d: property gone", !HasProperty (d));

  /* (e) a count far beyond the property's length */
  Window e = MakeWindow ();
  RemoveInput (e);
  SetProperty (e, {2, 4000000000UL, 0});
  Recover (e);
  Check ("e: whole window after an impossible count", Whole (e));
  Check ("e: property gone", !HasProperty (e));

  /* (f) no property: the window is left as it is */
  Window f = MakeWindow ();
  RemoveInput (f);
  Recover (f);
  Check ("f: a window without the property is not touched", InputRects (f).empty ());

  /* (g) the shape events another part of the program selected on the window stay selected */
  Window g = MakeWindow ();
  RemoveInput (g);
  SetProperty (g, {2, 0, 0});
  XShapeSelectInput (dpy, g, ShapeNotifyMask);
  Recover (g);
  Check ("g: shape events still selected after the recovery", XShapeInputSelected (dpy, g) == ShapeNotifyMask);

  XCloseDisplay (dpy);
  std::printf ("%d failed\n", failed);
  return failed;
}
