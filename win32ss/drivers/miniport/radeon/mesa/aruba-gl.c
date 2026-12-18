/* SPDX-License-Identifier: GPL-2.0-or-later
 * Does OpenGL run on the ARUBA GFX ring? Creates a context through the
 * ReactOS opengl32 and the RosMesa ICD, prints GL_RENDERER, draws and reads
 * back a frame, times FRAMES more and prints radeonfb's KMS subset counters
 * before and after.
 *
 *   aruba-gl [FRAMES [ibeam|color|beside|modes [CYCLES]]]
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
 *
 * beside puts that colour pointer over a window next to the OpenGL one:
 * GDI's pointer is not over the OpenGL window, so its frames must still be
 * presented on the GPU. Then the pointer moves over the OpenGL window,
 * where frames must not be presented, and back, where they must again.
 *
 * modes switches the display to another mode with the same depth and back,
 * CYCLES times (3), drawing between the switches: the frames must reach
 * the screen through the GPU present in every mode, without restarting,
 * and win32k must hold one WNDOBJ for the window throughout (pool tag
 * Gwnd) and none once it is destroyed.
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

/* win32k's WNDOBJs in use: allocations less frees of pool tag Gwnd, from
 * NtQuerySystemInformation(SystemPoolTagInformation). -1 if unknown. */
typedef struct
{
    ULONG Tag;
    ULONG PagedAllocs, PagedFrees;
    SIZE_T PagedUsed;
    ULONG NonPagedAllocs, NonPagedFrees;
    SIZE_T NonPagedUsed;
} POOL_TAG;
typedef LONG (WINAPI *QUERY_SYSTEM)(ULONG, PVOID, ULONG, PULONG);

static long
WndObjs(void)
{
    QUERY_SYSTEM Query = (QUERY_SYSTEM)(void *)GetProcAddress(GetModuleHandleA("ntdll.dll"),
                                                              "NtQuerySystemInformation");
    ULONG Size = 1 << 16, Returned = 0, i;
    ULONG *Info = NULL;
    long Count = -1;
    while (Query)
    {
        Info = realloc(Info, Size);
        if (!Info)
            return -1;
        LONG Status = Query(22 /* SystemPoolTagInformation */, Info, Size, &Returned);
        if (Status == (LONG)0xC0000004 /* STATUS_INFO_LENGTH_MISMATCH */ && Size < (1u << 24))
        {
            Size *= 2;
            continue;
        }
        if (Status >= 0)
        {
            POOL_TAG *Tags = (POOL_TAG *)(Info + (sizeof(SIZE_T) / sizeof(ULONG)));
            Count = 0;
            for (i = 0; i < Info[0]; ++i)
                if (!memcmp(&Tags[i].Tag, "Gwnd", 4))
                    Count += (long)(Tags[i].PagedAllocs - Tags[i].PagedFrees) +
                             (long)(Tags[i].NonPagedAllocs - Tags[i].NonPagedFrees);
        }
        break;
    }
    free(Info);
    return Count;
}

/* Another mode at the depth of the current one, at least 640 x 480. */
static int
OtherMode(const DEVMODEA *Current, DEVMODEA *Other)
{
    DWORD i;
    memset(Other, 0, sizeof(*Other));
    Other->dmSize = sizeof(*Other);
    for (i = 0; EnumDisplaySettingsA(NULL, i, Other); ++i)
        if (Other->dmBitsPerPel == Current->dmBitsPerPel && Other->dmPelsWidth >= 640 &&
            Other->dmPelsHeight >= 480 &&
            (Other->dmPelsWidth != Current->dmPelsWidth ||
             Other->dmPelsHeight != Current->dmPelsHeight))
            return 1;
    return 0;
}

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

/* Put the pointer at (X, Y) and give it the shape of the window there. */
static int
MovePointer(int X, int Y, HCURSOR Pointer)
{
    MSG Message;
    POINT At;
    if (!SetCursorPos(X, Y))
        return 0;
    Sleep(100);
    while (PeekMessageA(&Message, NULL, 0, 0, PM_REMOVE))
        DispatchMessageA(&Message);
    SetCursor(Pointer);
    return GetCursorPos(&At) && At.x == X && At.y == Y;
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
    int Beside = !strcmp(PointerName, "beside");
    int Software = Beside || !strcmp(PointerName, "color");
    int Modes = !strcmp(PointerName, "modes"), Cycles = argc > 3 ? atoi(argv[3]) : 3;
    long WndObjsBefore = Modes ? WndObjs() : 0;
    HCURSOR Pointer = NULL;
    HWND Next = NULL;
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
    if (*PointerName && !Modes)
    {
        CHECK(Software || !strcmp(PointerName, "ibeam"));
        Pointer = Software ? ColorPointer() : LoadCursorA(NULL, (LPCSTR)IDC_IBEAM);
        CHECK(Pointer);
        /* Away from the pixels read back below, or over a window of the
         * same class beside this one. */
        SetClassLongPtrA(Window, GCLP_HCURSOR, (LONG_PTR)Pointer);
        if (Beside)
        {
            Next = CreateWindowExA(WS_EX_TOPMOST, "STATIC", "aruba-gl beside", WS_POPUP | WS_VISIBLE,
                                   400, 300, 64, 64, NULL, NULL, NULL, NULL);
            CHECK(Next);
        }
        CHECK(MovePointer(Beside ? 432 : 200, Beside ? 332 : 40, Pointer));
        printf("pointer %s %s the window\n", Software ? "colour" : "I-beam", Beside ? "beside" : "over");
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
    if (Modes && !Model)
    {
        DEVMODEA Current = {0}, Other;
        int Cycle, Step;
        printf("WNDOBJs before the window %ld, with it %ld\n", WndObjsBefore, WndObjs());
        CHECK(WndObjsBefore >= 0 && WndObjs() == WndObjsBefore + 1);
        Current.dmSize = sizeof(Current);
        CHECK(EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &Current));
        CHECK(OtherMode(&Current, &Other));
        for (Cycle = 0; Cycle < Cycles; ++Cycle)
            for (Step = 0; Step < 2; ++Step)
            {
                DEVMODEA *Mode = Step ? &Current : &Other;
                RDRM_STATS Was;
                CHECK(ChangeDisplaySettingsA(Mode, 0) == DISP_CHANGE_SUCCESSFUL);
                while (PeekMessageA(&Message, NULL, 0, 0, PM_REMOVE))
                    DispatchMessageA(&Message);
                Sleep(300);
                CHECK(Stats(&Was));
                for (i = 0; i < 60; ++i)
                {
                    Frame(i * 3.0f);
                    CHECK(Swap(Dc));
                }
                Frame(0);
                CHECK(Swap(Dc));
                glFinish();
                CHECK(Stats(&After));
                printf("mode %lux%lu: presents +%u, screen centre %06lx corner %06lx, WNDOBJs %ld\n",
                       Mode->dmPelsWidth, Mode->dmPelsHeight, After.Presents - Was.Presents,
                       Screen(128, 255 - 112), Screen(2, 253), WndObjs());
                CHECK(After.Presents >= Was.Presents + 61);
                CHECK(Screen(128, 255 - 112) == RGB(255, 0, 0) && Screen(2, 253) == RGB(0, 0, 255));
                CHECK(WndObjs() == WndObjsBefore + 1);
            }
        Frames += Cycles * 2 * 61;
    }
    CHECK(Stats(&After));
    Print("after", &After);
    /* Every swap went to the screen on the GPU, not through a readback,
     * unless GDI draws the pointer over the window. */
    if (Software && !Beside)
        CHECK(Model || After.Presents == Before.Presents);
    else
        CHECK(Model || After.Presents >= Before.Presents + (unsigned)Frames + 2);
    CHECK(After.Ready && !After.Lost && After.Rejected == Before.Rejected);
    CHECK(After.Submitted >= Before.Submitted + (unsigned)Frames);
    CHECK(After.Signaled == After.Emitted);
    if (Beside && !Model)
    {
        /* GDI tells the driver when its pointer comes over the window
         * (WOC_SPRITE_OVERLAP) and when it leaves (WOC_SPRITE_NO_OVERLAP). */
        int Step;
        for (Step = 0; Step < 2; ++Step)
        {
            RDRM_STATS Was;
            CHECK(MovePointer(Step ? 432 : 200, Step ? 332 : 40, Pointer));
            CHECK(Stats(&Was));
            for (i = 0; i < 30; ++i)
            {
                Frame(i * 3.0f);
                CHECK(Swap(Dc));
            }
            glFinish();
            CHECK(Stats(&After));
            printf("pointer %s the window: presents +%u\n", Step ? "beside" : "over",
                   After.Presents - Was.Presents);
            CHECK(Step ? After.Presents >= Was.Presents + 30 : After.Presents == Was.Presents);
        }
    }
    CHECK(wglMakeCurrent(NULL, NULL) && wglDeleteContext(Context));
    ReleaseDC(Window, Dc);
    DestroyWindow(Window);
    if (Next)
        DestroyWindow(Next);
    if (Modes && !Model)
    {
        printf("WNDOBJs after the window %ld\n", WndObjs());
        CHECK(WndObjs() == WndObjsBefore);
    }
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
