/*
 * Copyright (C) 1999-2001  Brian Paul   All Rights Reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included
 * in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 * OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * BRIAN PAUL BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN
 * AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
 * CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/*
 * This is a port of the infamous "gears" demo to straight GLX (i.e. no GLUT)
 * Port by Brian Paul  23 March 2001
 *
 * Modified from X11/GLX to Win32/WGL by Ben Skeggs
 * 25th October 2004
 */

/* Geometry, display lists and projection from Mesa demos 9.0.0,
 * src/wgl/wglgears.c. The ReactOS window and test harness use only
 * OpenGL 1.1 and the standard GDI pixel format entry points.
 */
#include <windows.h>
#include <GL/gl.h>
#include "../../../../win32ss/drivers/miniport/radeon/aruba_test.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static GLfloat view_rotx = 20.0, view_roty = 30.0, view_rotz = 0.0;
static GLuint gear1, gear2, gear3;
static GLfloat angle = 0.0;

/*
 *
 *  Draw a gear wheel.  You'll probably want to call this function when
 *  building a display list since we do a lot of trig here.
 *
 *  Input:  inner_radius - radius of hole at center
 *          outer_radius - radius at center of teeth
 *          width - width of gear
 *          teeth - number of teeth
 *          tooth_depth - depth of tooth
 */
static void
gear(GLfloat inner_radius, GLfloat outer_radius, GLfloat width,
     GLint teeth, GLfloat tooth_depth)
{
   GLint i;
   GLfloat r0, r1, r2;
   GLfloat angle, da;
   GLfloat u, v, len;

   r0 = inner_radius;
   r1 = outer_radius - tooth_depth / 2.0;
   r2 = outer_radius + tooth_depth / 2.0;

   da = 2.0 * M_PI / teeth / 4.0;

   glShadeModel(GL_FLAT);

   glNormal3f(0.0, 0.0, 1.0);

   /* draw front face */
   glBegin(GL_QUAD_STRIP);
   for (i = 0; i <= teeth; i++) {
      angle = i * 2.0 * M_PI / teeth;
      glVertex3f(r0 * cos(angle), r0 * sin(angle), width * 0.5);
      glVertex3f(r1 * cos(angle), r1 * sin(angle), width * 0.5);
      if (i < teeth) {
         glVertex3f(r0 * cos(angle), r0 * sin(angle), width * 0.5);
         glVertex3f(r1 * cos(angle + 3 * da), r1 * sin(angle + 3 * da),
                    width * 0.5);
      }
   }
   glEnd();

   /* draw front sides of teeth */
   glBegin(GL_QUADS);
   da = 2.0 * M_PI / teeth / 4.0;
   for (i = 0; i < teeth; i++) {
      angle = i * 2.0 * M_PI / teeth;

      glVertex3f(r1 * cos(angle), r1 * sin(angle), width * 0.5);
      glVertex3f(r2 * cos(angle + da), r2 * sin(angle + da), width * 0.5);
      glVertex3f(r2 * cos(angle + 2 * da), r2 * sin(angle + 2 * da),
                 width * 0.5);
      glVertex3f(r1 * cos(angle + 3 * da), r1 * sin(angle + 3 * da),
                 width * 0.5);
   }
   glEnd();

   glNormal3f(0.0, 0.0, -1.0);

   /* draw back face */
   glBegin(GL_QUAD_STRIP);
   for (i = 0; i <= teeth; i++) {
      angle = i * 2.0 * M_PI / teeth;
      glVertex3f(r1 * cos(angle), r1 * sin(angle), -width * 0.5);
      glVertex3f(r0 * cos(angle), r0 * sin(angle), -width * 0.5);
      if (i < teeth) {
         glVertex3f(r1 * cos(angle + 3 * da), r1 * sin(angle + 3 * da),
                    -width * 0.5);
         glVertex3f(r0 * cos(angle), r0 * sin(angle), -width * 0.5);
      }
   }
   glEnd();

   /* draw back sides of teeth */
   glBegin(GL_QUADS);
   da = 2.0 * M_PI / teeth / 4.0;
   for (i = 0; i < teeth; i++) {
      angle = i * 2.0 * M_PI / teeth;

      glVertex3f(r1 * cos(angle + 3 * da), r1 * sin(angle + 3 * da),
                 -width * 0.5);
      glVertex3f(r2 * cos(angle + 2 * da), r2 * sin(angle + 2 * da),
                 -width * 0.5);
      glVertex3f(r2 * cos(angle + da), r2 * sin(angle + da), -width * 0.5);
      glVertex3f(r1 * cos(angle), r1 * sin(angle), -width * 0.5);
   }
   glEnd();

   /* draw outward faces of teeth */
   glBegin(GL_QUAD_STRIP);
   for (i = 0; i < teeth; i++) {
      angle = i * 2.0 * M_PI / teeth;

      glVertex3f(r1 * cos(angle), r1 * sin(angle), width * 0.5);
      glVertex3f(r1 * cos(angle), r1 * sin(angle), -width * 0.5);
      u = r2 * cos(angle + da) - r1 * cos(angle);
      v = r2 * sin(angle + da) - r1 * sin(angle);
      len = sqrt(u * u + v * v);
      u /= len;
      v /= len;
      glNormal3f(v, -u, 0.0);
      glVertex3f(r2 * cos(angle + da), r2 * sin(angle + da), width * 0.5);
      glVertex3f(r2 * cos(angle + da), r2 * sin(angle + da), -width * 0.5);
      glNormal3f(cos(angle), sin(angle), 0.0);
      glVertex3f(r2 * cos(angle + 2 * da), r2 * sin(angle + 2 * da),
                 width * 0.5);
      glVertex3f(r2 * cos(angle + 2 * da), r2 * sin(angle + 2 * da),
                 -width * 0.5);
      u = r1 * cos(angle + 3 * da) - r2 * cos(angle + 2 * da);
      v = r1 * sin(angle + 3 * da) - r2 * sin(angle + 2 * da);
      glNormal3f(v, -u, 0.0);
      glVertex3f(r1 * cos(angle + 3 * da), r1 * sin(angle + 3 * da),
                 width * 0.5);
      glVertex3f(r1 * cos(angle + 3 * da), r1 * sin(angle + 3 * da),
                 -width * 0.5);
      glNormal3f(cos(angle), sin(angle), 0.0);
   }

   glVertex3f(r1 * cos(0), r1 * sin(0), width * 0.5);
   glVertex3f(r1 * cos(0), r1 * sin(0), -width * 0.5);

   glEnd();

   glShadeModel(GL_SMOOTH);

   /* draw inside radius cylinder */
   glBegin(GL_QUAD_STRIP);
   for (i = 0; i <= teeth; i++) {
      angle = i * 2.0 * M_PI / teeth;
      glNormal3f(-cos(angle), -sin(angle), 0.0);
      glVertex3f(r0 * cos(angle), r0 * sin(angle), -width * 0.5);
      glVertex3f(r0 * cos(angle), r0 * sin(angle), width * 0.5);
   }
   glEnd();
}


static void
draw(void)
{
   glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

   glPushMatrix();
   glRotatef(view_rotx, 1.0, 0.0, 0.0);
   glRotatef(view_roty, 0.0, 1.0, 0.0);
   glRotatef(view_rotz, 0.0, 0.0, 1.0);

   glPushMatrix();
   glTranslatef(-3.0f, -2.0f, 0.0f);
   glRotatef(angle, 0.0, 0.0, 1.0);
   glCallList(gear1);
   glPopMatrix();

   glPushMatrix();
   glTranslatef(3.1f, -2.0f, 0.0f);
   glRotatef(-2.0 * angle - 9.0, 0.0, 0.0, 1.0);
   glCallList(gear2);
   glPopMatrix();

   glPushMatrix();
   glTranslatef(-3.1f, 4.2f, 0.0f);
   glRotatef(-2.0 * angle - 25.0, 0.0, 0.0, 1.0);
   glCallList(gear3);
   glPopMatrix();

   glPopMatrix();
}


/* new window size or exposure */
static void
reshape(int width, int height)
{
   /* Fit the original square view in the shorter dimension. */
   GLfloat w = width > height ? (GLfloat)width / height : 1.0f;
   GLfloat h = height > width ? (GLfloat)height / width : 1.0f;

   glViewport(0, 0, (GLint) width, (GLint) height);
   glMatrixMode(GL_PROJECTION);
   glLoadIdentity();
   glFrustum(-w, w, -h, h, 5.0, 60.0);
   glMatrixMode(GL_MODELVIEW);
   glLoadIdentity();
   glTranslatef(0.0f, 0.0f, -40.0f);
}


static void
init(void)
{
   static GLfloat pos[4] = { 5.0f, 5.0f, 10.0f, 0.0f };
   static GLfloat red[4] = { 0.8f, 0.1f, 0.0f, 1.0f };
   static GLfloat green[4] = { 0.0f, 0.8f, 0.2f, 1.0f };
   static GLfloat blue[4] = { 0.2f, 0.2f, 1.0f, 1.0f };

   glLightfv(GL_LIGHT0, GL_POSITION, pos);
   glEnable(GL_CULL_FACE);
   glEnable(GL_LIGHTING);
   glEnable(GL_LIGHT0);
   glEnable(GL_DEPTH_TEST);

   /* make the gears */
   gear1 = glGenLists(1);
   glNewList(gear1, GL_COMPILE);
   glMaterialfv(GL_FRONT, GL_AMBIENT_AND_DIFFUSE, red);
   gear(1.0f, 4.0f, 1.0f, 20, 0.7f);
   glEndList();

   gear2 = glGenLists(1);
   glNewList(gear2, GL_COMPILE);
   glMaterialfv(GL_FRONT, GL_AMBIENT_AND_DIFFUSE, green);
   gear(0.5f, 2.0f, 2.0f, 10, 0.7f);
   glEndList();

   gear3 = glGenLists(1);
   glNewList(gear3, GL_COMPILE);
   glMaterialfv(GL_FRONT, GL_AMBIENT_AND_DIFFUSE, blue);
   gear(1.3f, 2.0f, 0.5f, 10, 0.7f);
   glEndList();

   glEnable(GL_NORMALIZE);
}


static BOOL animate = TRUE, resized = TRUE, repaint = TRUE;
static HANDLE log_file = INVALID_HANDLE_VALUE;
static BOOL timing;
static LARGE_INTEGER timer_frequency;

static void report(const char *format, ...);

/* -monitor N puts the window in the middle of monitor N (in the order
 * EnumDisplayMonitors gives them); -move takes it to the next monitor
 * halfway through the frames. */
typedef struct
{
   int wanted, count;
   RECT rect;
   RECT first;
} MONITOR_SEARCH;

static BOOL CALLBACK
find_monitor(HMONITOR monitor, HDC dc, LPRECT rect, LPARAM param)
{
   MONITOR_SEARCH *search = (MONITOR_SEARCH *)param;
   (void)monitor;
   (void)dc;
   if (!search->count)
      search->first = *rect;
   if (search->count++ == search->wanted)
      search->rect = *rect;
   return TRUE;
}

/* The monitor, or the first one if there are not that many */
static RECT
monitor_rect(int index)
{
   MONITOR_SEARCH search = {0};
   search.wanted = index;
   search.rect.right = -1;
   EnumDisplayMonitors(NULL, NULL, find_monitor, (LPARAM)&search);
   if (search.rect.right == -1)
      return search.first;
   return search.rect;
}

static int
monitor_count(void)
{
   MONITOR_SEARCH search = {0};
   search.wanted = -1;
   EnumDisplayMonitors(NULL, NULL, find_monitor, (LPARAM)&search);
   return search.count;
}

static void
center_on_monitor(HWND wnd, int index)
{
   RECT monitor = monitor_rect(index), window;
   int w, h;
   GetWindowRect(wnd, &window);
   w = window.right - window.left;
   h = window.bottom - window.top;
   SetWindowPos(wnd, NULL, (monitor.left + monitor.right - w) / 2,
                (monitor.top + monitor.bottom - h) / 2, 0, 0,
                SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
   report("window on monitor %d (%ld,%ld)-(%ld,%ld)\n", index,
          monitor.left, monitor.top, monitor.right, monitor.bottom);
}

static int start_monitor = -1;
static BOOL move_window;

static void
report(const char *format, ...)
{
   char line[1024];
   DWORD written;
   va_list args;

   va_start(args, format);
   _vsnprintf(line, sizeof(line) - 1, format, args);
   va_end(args);
   line[sizeof(line) - 1] = 0;
   fputs(line, stdout);
   fflush(stdout);
   if (log_file != INVALID_HANDLE_VALUE)
      WriteFile(log_file, line, (DWORD)strlen(line), &written, NULL);
}

/* One render target of the Aruba CP0 probe: summary, then a picture.
 * '#' ink where the triangle is, 'o' ink outside it, '-' background where
 * ink belongs, '?' any other value, '.' background outside. Rows that are
 * all '.' are left out. */
static void
report_aruba_surface(const char *name, const ARUBA_SURFACE_REPORT *s, BOOL picture)
{
   char row[80];
   unsigned x, y, i;

   report("%s: ink %lu, errors %lu, tile errors %lu, other %lu, phase x4/y4 %lu/%lu/%lu/%lu\n",
          name, s->Pixels, s->Errors, s->TileErrors, s->Other,
          s->Phase[0], s->Phase[1], s->Phase[2], s->Phase[3]);
   if (s->Box == ~0ul)
      report("  ink box: none\n");
   else
      report("  ink box: x %lu-%lu, y %lu-%lu\n", s->Box & 0xff, (s->Box >> 16) & 0xff,
             (s->Box >> 8) & 0xff, s->Box >> 24);
   for (i = 0; i < 3 && s->Count[i]; ++i)
      report("  other value %08lx x %lu\n", s->Value[i], s->Count[i]);
   for (i = 0; i < 4 && i < s->Errors; ++i)
      report("  mismatch %u at (%lu,%lu) = %08lx\n", i, s->Where[i] & 0xff,
             (s->Where[i] >> 8) & 0xff, s->What[i]);
   if (!picture)
      return;
   report("     0         1         2         3         4         5         6\n");
   report("     0123456789012345678901234567890123456789012345678901234567890123\n");
   for (y = 0; y < 64; ++y)
   {
      BOOL interesting = FALSE;
      for (x = 0; x < 64; ++x)
      {
         BOOL ink = (s->Ink[y][x / 32] >> (x % 32)) & 1;
         BOOL odd = (s->Odd[y][x / 32] >> (x % 32)) & 1;
         BOOL inside = x >= 8 && y >= 8 && x + y < 63;
         BOOL outside = x < 8 || y < 8 || x + y > 63;
         row[x] = odd ? '?' : ink ? (outside ? 'o' : '#') : inside ? '-' : '.';
         interesting |= row[x] != '.';
      }
      row[64] = 0;
      if (interesting)
         report("  %2u %s\n", y, row);
   }
}

/* Everything after the ring tests. A picture of each target that is not
 * the expected triangle. Both must be right for PASS. */
static void
report_aruba_draw(const ARUBA_TEST_RESULT *test)
{
   static const char *const names[] = ARUBA_CONFIG_NAMES;
   static const ULONG regs[] = ARUBA_CONFIG_REGISTERS;
   unsigned i;

   report("readback: tiled ink before HDP flush %lu, after %lu, 1 ms later %lu; guard %lu, texture %lu\n",
          test->Early, test->Pixels, test->Late, test->Guard, test->Texture);
   report("raw linear (0,0) %08lx (8,8) %08lx (12,8) %08lx (8,12) %08lx (16,16) %08lx (20,20) %08lx\n"
          "raw tiled [0] %08lx [576] %08lx\n", test->Raw[0], test->Raw[1], test->Raw[2],
          test->Raw[3], test->Raw[4], test->Raw[5], test->Raw[6], test->Raw[7]);
   for (i = 0; i < ARUBA_CONFIG_COUNT; ++i)
      report("  %04lx %-26s %08lx\n", regs[i], names[i], test->Config[i]);
   report_aruba_surface("1D tiled target", &test->Tiled,
                        test->Tiled.Errors || test->Tiled.TileErrors);
   report_aruba_surface("linear aligned + NON_DISP target", &test->Linear,
                        test->Linear.Errors != 0);
}

static LRESULT CALLBACK
window_proc(HWND wnd, UINT message, WPARAM key, LPARAM param)
{
   switch (message) {
   case WM_CLOSE:
      PostQuitMessage(0);
      return 0;
   case WM_SIZE:
      resized = repaint = TRUE;
      return 0;
   case WM_PAINT:
      /* SwapBuffers repaints the whole client in the render loop. Don't
       * install a temporary paint clip on our long-lived OpenGL DC. */
      ValidateRect(wnd, NULL);
      repaint = TRUE;
      return 0;
   case WM_KEYDOWN:
      switch (key) {
      case VK_ESCAPE: PostQuitMessage(0); break;
      case VK_LEFT:  view_roty += 5.0f; break;
      case VK_RIGHT: view_roty -= 5.0f; break;
      case VK_UP:    view_rotx += 5.0f; break;
      case VK_DOWN:  view_rotx -= 5.0f; break;
      case 'A':
      case VK_SPACE:
         if (!(param & (1L << 30)))
            animate = !animate;
         break;
      }
      repaint = TRUE;
      return 0;
   }
   return DefWindowProcA(wnd, message, key, param);
}

/* A good back buffer alone doesn't imply a successful presentation. Compare
 * a grid of visible window pixels after the swap, allowing for quantization,
 * the pointer and small areas obscured during a repaint. */
static BOOL
verify_window(HDC dc, int width, int height, const GLubyte *rgba)
{
   int i, j, samples = 0, mismatches = 0, colored = 0;

   GdiFlush();
   for (j = 1; j < 20; j += 2) {
      for (i = 1; i < 20; i += 2) {
         int x = i * width / 20, y = j * height / 20;
         const GLubyte *p = rgba + 4 * ((SIZE_T)(height - 1 - y) * width + x);
         COLORREF rgb = GetPixel(dc, x, y);
         if (rgb == CLR_INVALID)
            continue;
         ++samples;
         if (abs(GetRValue(rgb) - p[0]) > 8 ||
             abs(GetGValue(rgb) - p[1]) > 8 ||
             abs(GetBValue(rgb) - p[2]) > 8)
            ++mismatches;
         else if (p[0] > 60 || p[1] > 60 || p[2] > 60)
            ++colored;
      }
   }
   report("window samples=%d mismatches=%d colored=%d\n", samples, mismatches, colored);
   return colored > 0 && mismatches * 20 <= samples;
}

/* Only the diagnostic run forces completion before presentation. With the
 * normal pipeline SwapBuffers may include outstanding renderer work. */
static double
milliseconds(void)
{
   LARGE_INTEGER counter;
   QueryPerformanceCounter(&counter);
   return 1000.0 * counter.QuadPart / timer_frequency.QuadPart;
}

typedef struct
{
   double elapsed;
   ULONG uploads;
   BOOL counted;
} PRESENT_TIME;

static BOOL
present(HDC dc, PRESENT_TIME *sample)
{
   double start;
   ULONG before, after;
   BOOL ok;

   if (!timing)
      return SwapBuffers(dc);
   sample->counted = ExtEscape(dc, ARUBA_QUERY_UPLOADS, 0, NULL,
                               sizeof(before), (LPSTR)&before) == sizeof(before);
   start = milliseconds();
   ok = SwapBuffers(dc);
   sample->elapsed = milliseconds() - start;
   if (sample->counted) {
      sample->counted = ExtEscape(dc, ARUBA_QUERY_UPLOADS, 0, NULL,
                                  sizeof(after), (LPSTR)&after) == sizeof(after);
      if (sample->counted)
         sample->uploads = after - before;
   }
   return ok;
}

static BOOL
verify_and_swap(HDC dc, int width, int height, DWORD frame, PRESENT_TIME *sample)
{
   SIZE_T pixels = (SIZE_T)width * height, i;
   SIZE_T side = min(width, height), threshold = side * side / 100;
   SIZE_T red = 0, green = 0, blue = 0;
   GLubyte *rgba;
   DWORD hash = 2166136261u;
   static DWORD initial_hash;
   BOOL ok;

   if (pixels > (SIZE_T)-1 / 4 || !(rgba = malloc(pixels * 4)))
      return FALSE;

   glReadBuffer(GL_BACK);
   glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
   if (glGetError() != GL_NO_ERROR) {
      free(rgba);
      return FALSE;
   }
   for (i = 0; i < pixels; ++i) {
      unsigned r = rgba[4*i], g = rgba[4*i+1], b = rgba[4*i+2];
      if (r > 60 && r > 2*g && r > 2*b) ++red;
      if (g > 60 && g > 2*r && g > 2*b) ++green;
      if (b > 60 && b > 2*r && b > 2*g) ++blue;
      hash = (hash ^ (r | (g << 8) | (b << 16))) * 16777619u;
   }
   report("frame %lu %dx%d red=%lu green=%lu blue=%lu hash=%08lx\n",
          frame, width, height, (DWORD)red, (DWORD)green, (DWORD)blue, hash);
   if (frame == 1) initial_hash = hash;
   ok = red > threshold && green > threshold && blue > threshold &&
        (frame != 2 || hash != initial_hash) && present(dc, sample) &&
        verify_window(dc, width, height, rgba);
   free(rgba);
   return ok;
}

static BOOL
run(HWND wnd, HDC dc, DWORD limit, BOOL verify, BOOL uncapped)
{
   DWORD frames = 0, interval_frames = 0, start, previous, interval;
   DWORD next_frame, rotation = 0;
   int width = 0, height = 0;
   MSG msg;

   next_frame = start = previous = interval = GetTickCount();
   while (!limit || frames < limit) {
      DWORD now, elapsed;
      double begin = 0, rendered = 0;
      PRESENT_TIME sample = {0};
      BOOL check;
      GLenum error;
      while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
         if (msg.message == WM_QUIT)
            return !limit && (!verify || frames >= 2);
         TranslateMessage(&msg);
         DispatchMessageA(&msg);
      }
      check = verify && resized;
      if (resized) {
         RECT client;
         if (!GetClientRect(wnd, &client))
            return FALSE;
         width = client.right;
         height = client.bottom;
         if (width && height)
            reshape(width, height);
         resized = FALSE;
      }
      if (IsIconic(wnd) || !width || !height || (!animate && !repaint)) {
         WaitMessage();
         next_frame = interval = previous = GetTickCount();
         interval_frames = 0;
         continue;
      }

      now = GetTickCount();
      elapsed = now - previous;
      /* The motion check needs two distinct times even in uncapped mode. */
      if (verify && frames == 1 && elapsed < 50) {
         MsgWaitForMultipleObjects(0, NULL, FALSE, 50 - elapsed, QS_ALLINPUT);
         continue;
      }
      if (!uncapped && !repaint && (LONG)(next_frame - now) > 0) {
         MsgWaitForMultipleObjects(0, NULL, FALSE, next_frame - now, QS_ALLINPUT);
         continue;
      }
      /* Allow the 15.625 ms system clock to alternate short and long waits
       * instead of rounding every 60 Hz frame up to two clock ticks. */
      if (repaint || (LONG)(now - next_frame) > 32)
         next_frame = now;
      next_frame += (frames % 3 == 0) ? 16 : 17;

      /* 70 degrees/s in hundredths of a degree. Bound the increment across
       * long stalls and avoid depending on fmod in older AMD64 runtimes. */
      if (animate)
         rotation = (rotation + (elapsed % 36000) * 7) % 36000;
      angle = rotation / 100.0f;
      previous = now;
      repaint = FALSE;
      if (timing)
         begin = milliseconds();
      draw();
      if (timing) {
         glFinish();
         rendered = milliseconds();
      }
      ++frames;
      error = glGetError();
      if (error != GL_NO_ERROR) {
         report("FAIL frame %lu GL error 0x%x\n", frames, error);
         return FALSE;
      }
      check |= verify && (frames <= 2 || frames == limit || !(frames % 600));
      /* Show it on the next monitor and check it there */
      if (move_window && limit && frames == limit / 2) {
         center_on_monitor(wnd, ((start_monitor < 0 ? 0 : start_monitor) + 1) % monitor_count());
         repaint = TRUE;
         check |= verify;
      }
      check |= verify && move_window && limit && frames == limit / 2 + 1;
      if (!(check ? verify_and_swap(dc, width, height, frames, &sample)
                  : present(dc, &sample))) {
         report("FAIL frame %lu %s\n", frames, check ? "verification or swap" : "swap");
         return FALSE;
      }
      if (timing) {
         double end = milliseconds();
         if (frames <= 2 || frames == limit || end - begin >= 250.0) {
            report("frame %lu (ms)  draw %.1f  swap %.1f  other %.1f\n",
                   frames, rendered - begin, sample.elapsed, end - rendered - sample.elapsed);
            if (sample.counted)
               report("display uploads during swap: %lu\n", sample.uploads);
         }
      }
      ++interval_frames;
      now = GetTickCount();
      if (now - interval >= 5000) {
         char title[128];
         double fps = interval_frames * 1000.0 / (now - interval);
         sprintf(title, "wglgears - %.1f FPS", fps);
         SetWindowTextA(wnd, title);
         report("%lu frames in %lu ms, %.1f FPS\n",
                interval_frames, now - interval, fps);
         interval = now;
         interval_frames = 0;
      }
   }
   report("Completed %lu frames in %lu ms\n", frames, GetTickCount() - start);
   return TRUE;
}

int
main(int argc, char **argv)
{
   WNDCLASSA wc = {0};
   PIXELFORMATDESCRIPTOR request = {0}, actual;
   RECT bounds = {0, 0, 300, 300};
   DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPSIBLINGS | WS_CLIPCHILDREN;
   DWORD limit = 0;
   BOOL requireAruba = FALSE, requireIcd = FALSE;
   BOOL verify = FALSE, uncapped = FALSE, info = FALSE, success = FALSE;
   HWND wnd = NULL;
   HDC dc = NULL;
   HGLRC rc = NULL;
   int format, i, w, h;
   const char *step = "window class";
   const char *log_name = NULL;

   for (i = 1; i < argc; ++i) {
      if (!strcmp(argv[i], "-info"))
         info = TRUE;
      else if (!strcmp(argv[i], "-aruba"))
         requireAruba = TRUE;
      else if (!strcmp(argv[i], "-verify"))
         verify = TRUE;
      else if (!strcmp(argv[i], "-timing"))
         timing = TRUE;
      else if (!strcmp(argv[i], "-uncapped"))
         uncapped = TRUE;
      else if (!strcmp(argv[i], "-icd"))
         requireIcd = TRUE;
      else if (!strcmp(argv[i], "-move"))
         move_window = TRUE;
      else if (!strcmp(argv[i], "-monitor") && i + 1 < argc) {
         char *end;
         start_monitor = strtol(argv[++i], &end, 10);
         if (*end || start_monitor < 0 || start_monitor > 15)
            goto usage;
      }
      else if (!strcmp(argv[i], "-log") && i + 1 < argc)
         log_name = argv[++i];
      else if (!strcmp(argv[i], "-frames") && i + 1 < argc) {
         char *end;
         limit = strtoul(argv[++i], &end, 10);
         if (*end || limit < 2 || limit > 10000000)
            goto usage;
      } else if (!strcmp(argv[i], "-size") && i + 1 < argc) {
         char *end;
         long size = strtol(argv[++i], &end, 10);
         if (*end || size < 128 || size > 4096)
            goto usage;
         bounds.right = bounds.bottom = size;
      } else {
usage:
         puts("wglgears [-info] [-size 128..4096] [-uncapped] [-frames N] "
              "[-verify] [-timing] [-aruba] [-log FILE] [-monitor N] [-move] [-icd]\n"
              "Arrows rotate, A pauses, Esc exits.");
         return EXIT_FAILURE;
      }
   }
   if (timing && (!QueryPerformanceFrequency(&timer_frequency) || timer_frequency.QuadPart <= 0)) {
      fputs("No performance counter available for -timing\n", stderr);
      return EXIT_FAILURE;
   }
   if (log_name) {
      log_file = CreateFileA(log_name, GENERIC_WRITE, FILE_SHARE_READ,
                             NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
      if (log_file == INVALID_HANDLE_VALUE) {
         fprintf(stderr, "Cannot open %s (error %lu)\n", log_name, GetLastError());
         return EXIT_FAILURE;
      }
   }

   report("wglgears starting\n");
   if (info) {
      DISPLAY_DEVICEA adapter;
      DWORD index;

      report("Desktop %dx%d\n", GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
      for (index = 0; ; ++index) {
         memset(&adapter, 0, sizeof(adapter));
         adapter.cb = sizeof(adapter);
         if (!EnumDisplayDevicesA(NULL, index, &adapter, 0))
            break;
         if (adapter.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) {
            report("Primary display: %s (%s)\n", adapter.DeviceString, adapter.DeviceName);
            break;
         }
      }
   }
   wc.style = CS_OWNDC | CS_HREDRAW | CS_VREDRAW;
   wc.lpfnWndProc = window_proc;
   wc.hInstance = GetModuleHandleA(NULL);
   wc.hCursor = LoadCursor(NULL, IDC_ARROW);
   wc.lpszClassName = "WGLGears";
   if (!RegisterClassA(&wc) || !AdjustWindowRect(&bounds, style, FALSE))
      goto done;
   w = bounds.right - bounds.left;
   h = bounds.bottom - bounds.top;
   step = "CreateWindow";
   wnd = CreateWindowA(wc.lpszClassName, "wglgears", style,
                       max(0, (GetSystemMetrics(SM_CXSCREEN) - w) / 2),
                       max(0, (GetSystemMetrics(SM_CYSCREEN) - h) / 2),
                       w, h, NULL, NULL, wc.hInstance, NULL);
   if (!wnd)
      goto done;
   if (start_monitor >= 0)
      center_on_monitor(wnd, start_monitor);
   step = "GetDC";
   dc = GetDC(wnd);
   if (!dc)
      goto done;
   if (requireAruba)
   {
      static const char *const stages[] = {
         "no DMA0 proof", "disabled by GfxProbe", "no CP firmware", "no private VRAM", "preflight", "halt", "firmware",
         "ring setup", "ME init", "IB", "draw", "readback", "cleanup", "PASS"
      };
      ARUBA_TEST_RESULT test = {0};
      step = "Aruba CP0 probe";
      if (ExtEscape(dc, ARUBA_QUERY_TEST, 0, NULL, sizeof(test), (LPSTR)&test) != sizeof(test) ||
          test.Stage >= sizeof(stages) / sizeof(stages[0]))
      {
         report("Aruba CP0 result unavailable (requires radeonfb on the X550DP)\n");
         goto done;
      }
      report("Aruba CP0 triangle: %s, tiled pixels %lu, mismatches %lu\n"
             "GRBM %08lx initial ME %08lx RLC %08lx occupied %lx RP %lu WP %lu EOP %08lx\n",
             stages[test.Stage], test.Pixels, test.Errors, test.Grbm, test.Me, test.Rlc,
             test.Occupied, test.Rptr, test.Wptr, test.Fence);
      report("GFX IB: ring scratch %08lx, IB scratch %08lx, IB fence %08lx\n",
             test.RingScratch, test.IbScratch, test.IbFence);
      if (test.Stage == ArubaNoDma)
         report("DMA0 unavailable: %.63s\n", test.DmaFailure);
      if (test.ConflictRegister)
         report("CP0 conflict at register %04lx, value %08lx\n",
                test.ConflictRegister, test.ConflictValue);
      if (test.Stage >= ArubaInitialize)
         report_aruba_draw(&test);
      if (test.Stage != ArubaPassed)
         goto done;
   }
   request.nSize = sizeof(request);
   request.nVersion = 1;
   request.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
   request.iPixelType = PFD_TYPE_RGBA;
   request.cColorBits = 24;
   request.cDepthBits = 16;
   request.iLayerType = PFD_MAIN_PLANE;
   step = "choose double-buffered RGBA format";
   format = ChoosePixelFormat(dc, &request);
   if (!format || !DescribePixelFormat(dc, format, sizeof(actual), &actual) ||
       (actual.dwFlags & request.dwFlags) != request.dwFlags ||
       actual.iPixelType != PFD_TYPE_RGBA || !actual.cDepthBits)
      goto done;
   if (info || verify)
      report("pixel format %d, color %u, depth %u, flags 0x%lx\n",
             format, actual.cColorBits, actual.cDepthBits, actual.dwFlags);
   /* An ICD of the display draws, not the generic OpenGL of opengl32 */
   step = "ICD pixel format";
   if (requireIcd && (actual.dwFlags & PFD_GENERIC_FORMAT))
      goto done;
   step = "SetPixelFormat";
   if (!SetPixelFormat(dc, format, &actual))
      goto done;
   step = "wglCreateContext";
   rc = wglCreateContext(dc);
   if (!rc)
      goto done;
   step = "wglMakeCurrent";
   if (!wglMakeCurrent(dc, rc))
      goto done;
   step = "GL renderer";
   if (!glGetString(GL_RENDERER))
      goto done;
   /* Uncapped means no swap interval either: WGL ICDs default to one. */
   if (uncapped) {
      BOOL (WINAPI *swap_interval)(int) =
         (BOOL (WINAPI *)(int))(void *)wglGetProcAddress("wglSwapIntervalEXT");
      if (swap_interval && !swap_interval(0))
         report("wglSwapIntervalEXT(0) failed\n");
   }
   if (info || verify)
      report("GL_RENDERER = %s\nGL_VERSION = %s\nGL_VENDOR = %s\n",
             glGetString(GL_RENDERER), glGetString(GL_VERSION), glGetString(GL_VENDOR));
   step = "gear display lists";
   init();
   if (!gear1 || !gear2 || !gear3 || glGetError() != GL_NO_ERROR)
      goto done;
   ShowWindow(wnd, SW_SHOWNORMAL);
   UpdateWindow(wnd);
   step = "animation";
   success = run(wnd, dc, limit, verify, uncapped);

done:
   if (!success)
      report("FAIL at %s (last Win32 error %lu)\n", step, GetLastError());
   if (rc) {
      if (wglGetCurrentContext() == rc) {
         if (gear1) glDeleteLists(gear1, 1);
         if (gear2) glDeleteLists(gear2, 1);
         if (gear3) glDeleteLists(gear3, 1);
         if (!wglMakeCurrent(NULL, NULL)) success = FALSE;
      }
      if (!wglDeleteContext(rc)) success = FALSE;
   }
   if (dc) ReleaseDC(wnd, dc);
   if (wnd) DestroyWindow(wnd);
   UnregisterClassA(wc.lpszClassName, wc.hInstance);
   if (verify)
      report("wglgears %s\n", success ? "PASS" : "FAIL");
   if (log_file != INVALID_HANDLE_VALUE) CloseHandle(log_file);
   return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
