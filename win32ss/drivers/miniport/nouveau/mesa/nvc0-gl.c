/* SPDX-License-Identifier: GPL-2.0-or-later
 * Does OpenGL run on the GF114 through nouveau.sys? Creates a context
 * through opengl32 and the RosMesa ICD, prints GL_RENDERER, clears and
 * reads back, draws a triangle, presents FRAMES frames and compares
 * nouveau.sys's kernel ABI counters before and after.
 *
 *   nvc0-gl [FRAMES]
 *
 * Exit 0 and a PASS line only if the renderer is Mesa nvc0 on the GF114
 * (NVCE), the cleared pixels read back right, the work was submitted and
 * fenced without a rejection and the device is not lost. On hardware the
 * triangle's pixels are judged too; under NVDRM_MODEL (Wine, host model),
 * which draws nothing, they are only printed.
 */
#include <windows.h>
#include <GL/gl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../drm/ndrm_proto.h"

#ifndef GL_BGRA_EXT
#define GL_BGRA_EXT 0x80E1
#endif

#define CHECK(expr) do { if (!(expr)) { \
    printf("nvc0-gl: FAIL %s (line %d, error %lu)\n", #expr, __LINE__, GetLastError()); \
    return 1; } } while (0)

typedef unsigned int (*MODEL_REQUEST)(void *, unsigned int, unsigned int);

/* The counters, through the same escape nvdrm uses (or the model). */
static int
Stats(NDRM_STATS *S)
{
    unsigned char Buffer[sizeof(NDRM_HEADER) + sizeof(NDRM_STATS)];
    NDRM_HEADER H = {NDRM_PROTOCOL, NDRM_CMD_STATS, 0, 0};
    const char *Model = getenv("NVDRM_MODEL");
    unsigned int Out = 0;

    memcpy(Buffer, &H, sizeof(H));
    if (Model && *Model)
    {
        HMODULE Dll = LoadLibraryA(Model);
        MODEL_REQUEST Request = Dll ? (MODEL_REQUEST)(void *)GetProcAddress(Dll, "NvdrmModelRequest") : NULL;
        if (Request)
            Out = Request(Buffer, sizeof(H), sizeof(Buffer));
    }
    else
    {
        HDC Display = CreateDCA("DISPLAY", NULL, NULL, NULL);
        int r = Display ? ExtEscape(Display, NDRM_ESCAPE, sizeof(H), (LPCSTR)Buffer,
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
PrintStats(const char *When, const NDRM_STATS *S)
{
    printf("nvc0-gl: %s: ready %u lost %u chipset %02x clients %u channels %u buffers %u "
           "mapped %u vram %llu/%llu KiB submitted %u rejected %u faults %u sw %u "
           "last error %u (cmd %x)\n", When, S->Ready, S->Lost, S->Chipset, S->Clients,
           S->Channels, S->Buffers, S->Mapped, S->VramUsed >> 10, S->VramSize >> 10,
           S->Submitted, S->Rejected, S->Faults, S->SwMethods, S->LastError, S->LastCommand);
}

static unsigned int
Pixel(int X, int Y)
{
    unsigned int P = 0;
    glReadPixels(X, Y, 1, 1, GL_BGRA_EXT, GL_UNSIGNED_BYTE, &P);
    return P;
}

static int
Clear(float R, float G, float B, unsigned int Want, const char *Name)
{
    static const int At[][2] = {{0, 0}, {127, 0}, {0, 127}, {127, 127}, {64, 64}, {13, 101}};
    unsigned int i, Got, Bad = 0;

    glClearColor(R, G, B, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glFinish();
    for (i = 0; i < sizeof(At) / sizeof(At[0]); ++i)
    {
        Got = Pixel(At[i][0], At[i][1]);
        if (Got != Want)
        {
            printf("nvc0-gl: clear %s: pixel %d,%d is %08x, want %08x\n", Name, At[i][0],
                   At[i][1], Got, Want);
            ++Bad;
        }
    }
    printf("nvc0-gl: clear %s: %s\n", Name, Bad ? "wrong" : "ok");
    return !Bad;
}

int
main(int argc, char **argv)
{
    PIXELFORMATDESCRIPTOR Pfd;
    WNDCLASSA Class;
    NDRM_STATS Before, After;
    char Renderer[128] = "";
    const char *Name;
    int Frames = argc > 1 ? atoi(argv[1]) : 10, Model = getenv("NVDRM_MODEL") != NULL;
    int Format, i, Ok = 1;
    unsigned int Tri, Corner;
    HWND Window;
    HGLRC Gl;
    HDC Dc;
    DWORD Start;

    setvbuf(stdout, NULL, _IONBF, 0);
    CHECK(Stats(&Before));
    PrintStats("before", &Before);
    CHECK(Before.Ready && !Before.Lost);

    memset(&Class, 0, sizeof(Class));
    memset(&Pfd, 0, sizeof(Pfd));
    Pfd.nSize = sizeof(Pfd);
    Pfd.nVersion = 1;
    Class.lpfnWndProc = DefWindowProcA;
    Class.hInstance = GetModuleHandleA(NULL);
    Class.lpszClassName = "nvc0-gl";
    CHECK(RegisterClassA(&Class));
    Window = CreateWindowA("nvc0-gl", "nvc0-gl", WS_POPUP | WS_VISIBLE, 0, 0, 128, 128, NULL,
                           NULL, Class.hInstance, NULL);
    CHECK(Window);
    Dc = GetDC(Window);
    Pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    Pfd.iPixelType = PFD_TYPE_RGBA;
    Pfd.cColorBits = 32;
    Pfd.cDepthBits = 24;
    Format = ChoosePixelFormat(Dc, &Pfd);
    CHECK(Format && SetPixelFormat(Dc, Format, &Pfd));
    Gl = wglCreateContext(Dc);
    CHECK(Gl && wglMakeCurrent(Dc, Gl));

    Name = (const char *)glGetString(GL_RENDERER);
    if (Name)
        snprintf(Renderer, sizeof(Renderer), "%s", Name);
    printf("nvc0-gl: GL_VENDOR %s\nnvc0-gl: GL_RENDERER %s\nnvc0-gl: GL_VERSION %s\n",
           (const char *)glGetString(GL_VENDOR), Renderer,
           (const char *)glGetString(GL_VERSION));
    CHECK(strstr(Renderer, "NVCE"));

    glViewport(0, 0, 128, 128);
    glDisable(GL_DEPTH_TEST);
    Ok &= Clear(1.0f, 0.0f, 1.0f, 0xffff00ffu, "magenta");
    Ok &= Clear(0.0f, 1.0f, 0.0f, 0xff00ff00u, "green");

    /* A red triangle over the lower half of blue. */
    glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glColor3f(1.0f, 0.0f, 0.0f);
    glBegin(GL_TRIANGLES);
    glVertex2f(-1.0f, -1.0f);
    glVertex2f(1.0f, -1.0f);
    glVertex2f(0.0f, 0.5f);
    glEnd();
    glFinish();
    Tri = Pixel(64, 20);
    Corner = Pixel(2, 125);
    printf("nvc0-gl: triangle: inside %08x (want ffff0000), outside %08x (want ff0000ff)%s\n",
           Tri, Corner, Model ? ", not judged: the model draws nothing" : "");
    if (!Model && (Tri != 0xffff0000u || Corner != 0xff0000ffu))
        Ok = 0;
    if (Model && Corner != 0xff0000ffu)
        Ok = 0;

    Start = GetTickCount();
    for (i = 0; i < Frames; ++i)
    {
        glClearColor((i & 1) ? 1.0f : 0.0f, 0.5f, (i & 1) ? 0.0f : 1.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glBegin(GL_TRIANGLES);
        glVertex2f(-1.0f, -1.0f);
        glVertex2f(1.0f, -1.0f);
        glVertex2f(0.0f, 0.5f);
        glEnd();
        SwapBuffers(Dc);
    }
    glFinish();
    printf("nvc0-gl: %d frames presented in %lu ms\n", Frames, GetTickCount() - Start);

    wglMakeCurrent(NULL, NULL);
    wglDeleteContext(Gl);
    ReleaseDC(Window, Dc);
    DestroyWindow(Window);

    CHECK(Stats(&After));
    PrintStats("after", &After);
    if (After.Lost || After.Rejected != Before.Rejected || After.Submitted <= Before.Submitted)
        Ok = 0;
    printf("nvc0-gl: %s: %s, %u submissions, %u software methods\n", Ok ? "PASS" : "FAIL",
           Renderer, After.Submitted - Before.Submitted, After.SwMethods - Before.SwMethods);
    return Ok ? 0 : 1;
}
