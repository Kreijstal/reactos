/* SPDX-License-Identifier: GPL-2.0-or-later
 * Does OpenGL run on the ARUBA GFX ring? Creates a context through the
 * ReactOS opengl32 and the RosMesa ICD, prints GL_RENDERER, draws and reads
 * back a frame, times FRAMES more and prints radeonfb's KMS subset counters
 * before and after.
 *
 *   aruba-gl [FRAMES [ibeam|color]]
 *
 * Exit 0 only if the renderer is r600 on ARUBA, the frame read back is
 * right, every frame's command streams were accepted and fenced, and the
 * frames reached the screen through the GPU present: inside the window,
 * and not over a window covering part of it. With
 * ROSDRM_MODEL set (Wine, host model) the counters come from the model,
 * which draws nothing, so the pixels are printed but not judged.
 *
 * ibeam puts the I-beam pointer, which inverts the screen, over the
 * window; the frames must still be presented on the GPU. color puts a
 * colour pointer without alpha there, which GDI draws itself; the frames
 * must then reach the screen without the GPU present, which would paint
 * over that pointer.
 */
#include <windows.h>
#include <GL/gl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../drm/rdrm_proto.h"

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "aruba-gl: failed %s (line %d, error %lu)\n", #expr, __LINE__, GetLastError()); \
    return 1; } } while (0)

typedef unsigned int (*MODEL_REQUEST)(void *, unsigned int, unsigned int);

/* The counters, through the same escape rosdrm uses (or the model). */
static int
Stats(RDRM_STATS *S)
{
    unsigned char Buffer[sizeof(RDRM_HEADER) + sizeof(RDRM_STATS)];
    RDRM_HEADER H = {RDRM_PROTOCOL, RDRM_CMD_STATS, 0, 0};
    const char *Model = getenv("ROSDRM_MODEL");
    unsigned int Out = 0;
    memcpy(Buffer, &H, sizeof(H));
    if (Model && *Model)
    {
        HMODULE Dll = LoadLibraryA(Model);
        MODEL_REQUEST Request = Dll ? (MODEL_REQUEST)(void *)GetProcAddress(Dll, "RosdrmModelRequest") : NULL;
        if (Request)
            Out = Request(Buffer, sizeof(H), sizeof(Buffer));
    }
    else
    {
        HDC Display = CreateDCA("DISPLAY", NULL, NULL, NULL);
        int r = Display ? ExtEscape(Display, RDRM_ESCAPE, sizeof(H), (LPCSTR)Buffer,
                                    sizeof(Buffer), (LPSTR)Buffer) : 0;
        Out = r > 0 ? (unsigned int)r : 0;
        if (Display)
            DeleteDC(Display);
    }
    memcpy(&H, Buffer, sizeof(H));
    if (Out != sizeof(Buffer) || H.Result || H.Size != sizeof(*S))
        return 0;
    memcpy(S, Buffer + sizeof(H), sizeof(*S));
    return 1;
}

static void
Print(const char *When, const RDRM_STATS *S)
{
    printf("RDRM %s: ready %u lost %u submitted %u rejected %u fence %u/%u buffers %u "
           "owners %u vram %llu/%llu KiB gtt %llu/%llu KiB dwords %llu last error %u cmd 0x%x "
           "presents %u rects %u\n",
           When, S->Ready, S->Lost, S->Submitted, S->Rejected, S->Signaled, S->Emitted, S->Buffers,
           S->Owners, S->VramUsed >> 10, S->VramSize >> 10, S->GttUsed >> 10, S->GttSize >> 10,
           S->Dwords, S->LastError, S->LastCommand, S->Presents, S->PresentRects);
}

/* The screen as GDI reads it back, with GetPixel and with BitBlt into a
 * DIB section; both must agree. */
static COLORREF
Screen(int X, int Y)
{
    BITMAPINFO Info = {{sizeof(BITMAPINFOHEADER), 1, 1, 1, 32, BI_RGB, 0, 0, 0, 0, 0}, {{0, 0, 0, 0}}};
    HDC Dc = GetDC(NULL), Memory = CreateCompatibleDC(Dc);
    COLORREF Pixel = Dc ? GetPixel(Dc, X, Y) : CLR_INVALID, Blitted = CLR_INVALID;
    DWORD *Bits = NULL;
    HBITMAP Bitmap = CreateDIBSection(Memory, &Info, DIB_RGB_COLORS, (void **)&Bits, NULL, 0);
    if (Bitmap && Memory)
    {
        HGDIOBJ Old = SelectObject(Memory, Bitmap);
        if (BitBlt(Memory, 0, 0, 1, 1, Dc, X, Y, SRCCOPY))
        {
            GdiFlush();
            Blitted = RGB(*Bits >> 16 & 0xff, *Bits >> 8 & 0xff, *Bits & 0xff);
        }
        SelectObject(Memory, Old);
    }
    if (Bitmap)
        DeleteObject(Bitmap);
    if (Memory)
        DeleteDC(Memory);
    if (Dc)
        ReleaseDC(NULL, Dc);
    if (Pixel != Blitted)
    {
        printf("screen (%d, %d): GetPixel %06lx, BitBlt %06lx\n", X, Y, Pixel, Blitted);
        return CLR_INVALID;
    }
    return Pixel;
}

static LRESULT CALLBACK
CoverProc(HWND Window, UINT Message, WPARAM W, LPARAM L)
{
    if (Message == WM_ERASEBKGND)
    {
        RECT Rect;
        HBRUSH Green = CreateSolidBrush(RGB(0, 255, 0));
        GetClientRect(Window, &Rect);
        FillRect((HDC)W, &Rect, Green);
        DeleteObject(Green);
        return 1;
    }
    return DefWindowProcA(Window, Message, W, L);
}

/* A 32x32 colour pointer without alpha: framebuf declines it. */
static HCURSOR
ColorPointer(void)
{
    BITMAPINFO Info = {{sizeof(BITMAPINFOHEADER), 32, -32, 1, 24, BI_RGB, 0, 0, 0, 0, 0}, {{0, 0, 0, 0}}};
    ICONINFO Icon = {FALSE, 0, 0, NULL, NULL};
    BYTE *Bits = NULL, Mask[32 * 4];
    HCURSOR Pointer = NULL;
    HDC Dc = GetDC(NULL);
    int i;
    Icon.hbmColor = CreateDIBSection(Dc, &Info, DIB_RGB_COLORS, (void **)&Bits, NULL, 0);
    memset(Mask, 0, sizeof(Mask));
    Icon.hbmMask = CreateBitmap(32, 32, 1, 1, Mask);
    if (Icon.hbmColor && Icon.hbmMask)
    {
        for (i = 0; i < 32 * 32 * 3; ++i)
            Bits[i] = (BYTE)(i % 3 == 1 ? 0xc0 : 0x40);
        Pointer = CreateIconIndirect(&Icon);
    }
    if (Icon.hbmColor)
        DeleteObject(Icon.hbmColor);
    if (Icon.hbmMask)
        DeleteObject(Icon.hbmMask);
    ReleaseDC(NULL, Dc);
    return Pointer;
}

static void
Frame(float Angle)
{
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glLoadIdentity();
    glRotatef(Angle, 0, 0, 1);
    glColor3f(1, 0, 0);
    glBegin(GL_TRIANGLES);
    glVertex2f(-0.5f, -0.5f);
    glVertex2f(0.5f, -0.5f);
    glVertex2f(0, 0.5f);
    glEnd();
}

int
main(int argc, char **argv)
{
    int Frames = argc > 1 ? atoi(argv[1]) : 300, i, Model = getenv("ROSDRM_MODEL") != NULL;
    const char *PointerName = argc > 2 ? argv[2] : "";
    int Software = !strcmp(PointerName, "color");
    HCURSOR Pointer = NULL;
    MSG Message;
    PIXELFORMATDESCRIPTOR Request = {0}, Actual;
    /* Topmost: the console window of this program must not cover it. */
    HWND Window = CreateWindowExA(WS_EX_TOPMOST, "STATIC", "aruba-gl", WS_POPUP | WS_VISIBLE,
                                  0, 0, 256, 256, NULL, NULL, NULL, NULL);
    HMODULE Client = GetModuleHandleA("opengl32.dll");
    /* The ReactOS client's own entry points, also under Wine's gdi32. */
    int (WINAPI *Choose)(HDC, const PIXELFORMATDESCRIPTOR *) =
        (void *)GetProcAddress(Client, "wglChoosePixelFormat");
    int (WINAPI *Describe)(HDC, int, UINT, PIXELFORMATDESCRIPTOR *) =
        (void *)GetProcAddress(Client, "wglDescribePixelFormat");
    BOOL (WINAPI *Set)(HDC, int, const PIXELFORMATDESCRIPTOR *) =
        (void *)GetProcAddress(Client, "wglSetPixelFormat");
    BOOL (WINAPI *Swap)(HDC) = (void *)GetProcAddress(Client, "wglSwapBuffers");
    RDRM_STATS Before = {0}, After = {0};
    LARGE_INTEGER Start, End, Frequency;
    GLubyte Center[4], Corner[4];
    const char *Renderer;
    int Format, Right;
    HGLRC Context;
    HDC Dc;

    setvbuf(stdout, NULL, _IONBF, 0);
    CHECK(Window && Choose && Describe && Set && Swap && Frames > 0);
    Dc = GetDC(Window);
    CHECK(Dc);
    Request.nSize = sizeof(Request);
    Request.nVersion = 1;
    Request.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    Request.iPixelType = PFD_TYPE_RGBA;
    Request.cColorBits = 24;
    Format = Choose(Dc, &Request);
    CHECK(Format > 0 && Describe(Dc, Format, sizeof(Actual), &Actual) && Set(Dc, Format, &Actual));
    Context = wglCreateContext(Dc);
    CHECK(Context && wglMakeCurrent(Dc, Context));
    Renderer = (const char *)glGetString(GL_RENDERER);
    CHECK(Renderer);
    printf("GL_RENDERER %s\nGL_VERSION %s\n", Renderer, (const char *)glGetString(GL_VERSION));
    if (!strstr(Renderer, "ARUBA"))
    {
        fprintf(stderr, "aruba-gl: not r600 on ARUBA; radeonfb's KMS subset is off or refused "
                        "(see the kernel log and RDRM counters)\n");
        if (Stats(&Before))
            Print("now", &Before);
        return 2;
    }
    if (*PointerName)
    {
        CHECK(Software || !strcmp(PointerName, "ibeam"));
        Pointer = Software ? ColorPointer() : LoadCursorA(NULL, (LPCSTR)IDC_IBEAM);
        CHECK(Pointer);
        /* Away from the pixels read back below. */
        SetClassLongPtrA(Window, GCLP_HCURSOR, (LONG_PTR)Pointer);
        CHECK(SetCursorPos(200, 40));
        while (PeekMessageA(&Message, NULL, 0, 0, PM_REMOVE))
            DispatchMessageA(&Message);
        SetCursor(Pointer);
        printf("pointer %s over the window\n", PointerName);
    }
    CHECK(Stats(&Before));
    Print("before", &Before);

    glViewport(0, 0, 256, 256);
    Frame(0);
    glReadPixels(128, 112, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, Center);
    glReadPixels(2, 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, Corner);
    CHECK(glGetError() == GL_NO_ERROR);
    Right = Center[0] == 255 && !Center[1] && !Center[2] && !Corner[0] && !Corner[1] && Corner[2] == 255;
    printf("readback center %02x%02x%02x corner %02x%02x%02x: %s\n", Center[0], Center[1], Center[2],
           Corner[0], Corner[1], Corner[2], Right ? "right" : Model ? "not judged (model)" : "WRONG");
    CHECK(Right || Model);

    QueryPerformanceFrequency(&Frequency);
    QueryPerformanceCounter(&Start);
    for (i = 0; i < Frames; ++i)
    {
        Frame(i * 3.0f);
        CHECK(Swap(Dc));
    }
    glFinish();
    QueryPerformanceCounter(&End);
    printf("%d frames in %.3f s: %.1f fps\n", Frames,
           (double)(End.QuadPart - Start.QuadPart) / Frequency.QuadPart,
           Frames * (double)Frequency.QuadPart / (End.QuadPart - Start.QuadPart));
    /* The last frame (angle 3 * (Frames - 1)) is on the screen; frame 0's
     * centre and corner are red and blue whatever the angle. */
    Frame(0);
    CHECK(Swap(Dc));
    glFinish();
    if (!Model)
    {
        WNDCLASSA Class = {0};
        HWND Cover;
        COLORREF Centre, Corner2;
        Class.lpfnWndProc = CoverProc;
        Class.lpszClassName = "aruba-gl-cover";
        CHECK(RegisterClassA(&Class));
        Centre = Screen(128, 255 - 112);
        Corner2 = Screen(2, 253);
        printf("screen centre %06lx corner %06lx\n", Centre, Corner2);
        CHECK(Centre == RGB(255, 0, 0) && Corner2 == RGB(0, 0, 255));
        /* A window over the centre: the next frame must leave it alone. */
        Cover = CreateWindowExA(WS_EX_TOPMOST, "aruba-gl-cover", NULL, WS_POPUP | WS_VISIBLE,
                                108, 123, 40, 40, NULL, NULL, NULL, NULL);
        CHECK(Cover);
        UpdateWindow(Cover);
        GdiFlush();
        CHECK(Screen(128, 143) == RGB(0, 255, 0));
        Frame(0);
        CHECK(Swap(Dc));
        glFinish();
        Centre = Screen(128, 143);
        printf("covered centre %06lx, beside the cover %06lx\n", Centre, Screen(128, 170));
        CHECK(Centre == RGB(0, 255, 0) && Screen(128, 170) == RGB(255, 0, 0));
        CHECK(Screen(2, 253) == RGB(0, 0, 255));
        DestroyWindow(Cover);
    }
    CHECK(Stats(&After));
    Print("after", &After);
    /* Every swap went to the screen on the GPU, not through a readback,
     * unless GDI draws the pointer. */
    if (Software)
        CHECK(Model || After.Presents == Before.Presents);
    else
        CHECK(Model || After.Presents >= Before.Presents + (unsigned)Frames + 2);
    CHECK(After.Ready && !After.Lost && After.Rejected == Before.Rejected);
    CHECK(After.Submitted >= Before.Submitted + (unsigned)Frames);
    CHECK(After.Signaled == After.Emitted);
    CHECK(wglMakeCurrent(NULL, NULL) && wglDeleteContext(Context));
    ReleaseDC(Window, Dc);
    DestroyWindow(Window);
    if (Pointer)
    {
        SetCursor(LoadCursorA(NULL, (LPCSTR)IDC_ARROW));
        if (Software)
            DestroyCursor(Pointer);
    }
    printf("PASS r600 on ARUBA: %u command streams accepted and fenced\n",
           After.Submitted - Before.Submitted);
    return 0;
}
