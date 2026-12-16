/* SPDX-License-Identifier: GPL-2.0-or-later
 * Does OpenGL run on the ARUBA GFX ring? Creates a context through the
 * ReactOS opengl32 and the RosMesa ICD, prints GL_RENDERER, draws and reads
 * back a frame, times FRAMES more and prints radeonfb's KMS subset counters
 * before and after.
 *
 *   aruba-gl [FRAMES]
 *
 * Exit 0 only if the renderer is r600 on ARUBA, the frame read back is
 * right and every frame's command streams were accepted and fenced. With
 * ROSDRM_MODEL set (Wine, host model) the counters come from the model,
 * which draws nothing, so the pixels are printed but not judged.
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
           "owners %u vram %llu/%llu KiB dwords %llu last error %u cmd 0x%x\n", When,
           S->Ready, S->Lost, S->Submitted, S->Rejected, S->Signaled, S->Emitted, S->Buffers,
           S->Owners, S->VramUsed >> 10, S->VramSize >> 10, S->Dwords, S->LastError,
           S->LastCommand);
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
    PIXELFORMATDESCRIPTOR Request = {0}, Actual;
    HWND Window = CreateWindowA("STATIC", "aruba-gl", WS_POPUP | WS_VISIBLE,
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
    CHECK(Stats(&After));
    Print("after", &After);
    CHECK(After.Ready && !After.Lost && After.Rejected == Before.Rejected);
    CHECK(After.Submitted >= Before.Submitted + (unsigned)Frames);
    CHECK(After.Signaled == After.Emitted);
    CHECK(wglMakeCurrent(NULL, NULL) && wglDeleteContext(Context));
    ReleaseDC(Window, Dc);
    DestroyWindow(Window);
    printf("PASS r600 on ARUBA: %u command streams accepted and fenced\n",
           After.Submitted - Before.Submitted);
    return 0;
}
