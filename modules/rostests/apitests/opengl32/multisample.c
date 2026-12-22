/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Multisampled framebuffer objects
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Draw a triangle with a slanted edge into a 4x multisampled framebuffer,
 * resolve it with glBlitFramebuffer and check that the pixels on the edge
 * are blends of the triangle and the background. The software ICD had no
 * multisampling at all (GL_MAX_SAMPLES 1), and Direct3D on top of it no
 * multisample quality levels.
 */

#include <windows.h>
#include <wingdi.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <wine/test.h>

#define SIZE 32

static PFNGLGENFRAMEBUFFERSPROC pglGenFramebuffers;
static PFNGLBINDFRAMEBUFFERPROC pglBindFramebuffer;
static PFNGLDELETEFRAMEBUFFERSPROC pglDeleteFramebuffers;
static PFNGLGENRENDERBUFFERSPROC pglGenRenderbuffers;
static PFNGLBINDRENDERBUFFERPROC pglBindRenderbuffer;
static PFNGLDELETERENDERBUFFERSPROC pglDeleteRenderbuffers;
static PFNGLRENDERBUFFERSTORAGEMULTISAMPLEPROC pglRenderbufferStorageMultisample;
static PFNGLGETRENDERBUFFERPARAMETERIVPROC pglGetRenderbufferParameteriv;
static PFNGLFRAMEBUFFERRENDERBUFFERPROC pglFramebufferRenderbuffer;
static PFNGLCHECKFRAMEBUFFERSTATUSPROC pglCheckFramebufferStatus;
static PFNGLBLITFRAMEBUFFERPROC pglBlitFramebuffer;

static BOOL
LoadFunctions(void)
{
#define LOAD(f) (p##f = (void *)wglGetProcAddress(#f)) != NULL
    return LOAD(glGenFramebuffers) && LOAD(glBindFramebuffer) && LOAD(glDeleteFramebuffers) &&
           LOAD(glGenRenderbuffers) && LOAD(glBindRenderbuffer) && LOAD(glDeleteRenderbuffers) &&
           LOAD(glRenderbufferStorageMultisample) && LOAD(glGetRenderbufferParameteriv) &&
           LOAD(glFramebufferRenderbuffer) && LOAD(glCheckFramebufferStatus) &&
           LOAD(glBlitFramebuffer);
#undef LOAD
}

/* A framebuffer with a color and, if DepthFormat, a depth/stencil renderbuffer */
static GLuint
CreateFramebuffer(GLsizei Samples, GLenum DepthFormat, GLuint Renderbuffers[2])
{
    GLuint Framebuffer;

    pglGenFramebuffers(1, &Framebuffer);
    pglBindFramebuffer(GL_FRAMEBUFFER, Framebuffer);
    pglGenRenderbuffers(2, Renderbuffers);
    pglBindRenderbuffer(GL_RENDERBUFFER, Renderbuffers[0]);
    pglRenderbufferStorageMultisample(GL_RENDERBUFFER, Samples, GL_RGBA8, SIZE, SIZE);
    pglFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, Renderbuffers[0]);
    if (DepthFormat)
    {
        pglBindRenderbuffer(GL_RENDERBUFFER, Renderbuffers[1]);
        pglRenderbufferStorageMultisample(GL_RENDERBUFFER, Samples, DepthFormat, SIZE, SIZE);
        pglFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, Renderbuffers[1]);
    }
    return Framebuffer;
}

static void
TestEdge(GLsizei Samples, BOOL Depth)
{
    static BYTE Pixels[SIZE * SIZE * 4];
    GLuint Multi, Single, MultiRb[2], SingleRb[2];
    GLint Got = 0, Full = 0, Empty = 0, Blended = 0, NotGreen = 0, i;
    GLenum Status;

    Multi = CreateFramebuffer(Samples, Depth ? GL_DEPTH24_STENCIL8 : 0, MultiRb);
    pglBindRenderbuffer(GL_RENDERBUFFER, MultiRb[0]);
    pglGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_SAMPLES, &Got);
    ok(Got == Samples, "%dx: renderbuffer has %d samples\n", Samples, Got);
    Status = pglCheckFramebufferStatus(GL_FRAMEBUFFER);
    ok(Status == GL_FRAMEBUFFER_COMPLETE, "%dx depth %d: framebuffer status 0x%x\n", Samples, Depth, Status);

    glViewport(0, 0, SIZE, SIZE);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClearDepth(1.0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    if (Depth)
    {
        /* Green everywhere, then white behind it: the depth test keeps green */
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LESS);
        glColor3f(0.0f, 1.0f, 0.0f);
        glRectf(-1.0f, -1.0f, 1.0f, 1.0f);
        glColor3f(1.0f, 1.0f, 1.0f);
        glBegin(GL_QUADS);
        glVertex3f(-1.0f, -1.0f, 0.9f);
        glVertex3f(1.0f, -1.0f, 0.9f);
        glVertex3f(1.0f, 1.0f, 0.9f);
        glVertex3f(-1.0f, 1.0f, 0.9f);
        glEnd();
    }
    glColor3f(1.0f, 1.0f, 1.0f);
    glBegin(GL_TRIANGLES);
    glVertex3f(-1.0f, -1.0f, -0.5f);
    glVertex3f(1.0f, -0.3f, -0.5f);
    glVertex3f(-1.0f, 1.0f, -0.5f);
    glEnd();
    glDisable(GL_DEPTH_TEST);

    Single = CreateFramebuffer(0, 0, SingleRb);
    pglBindFramebuffer(GL_READ_FRAMEBUFFER, Multi);
    pglBindFramebuffer(GL_DRAW_FRAMEBUFFER, Single);
    pglBlitFramebuffer(0, 0, SIZE, SIZE, 0, 0, SIZE, SIZE, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    ok(glGetError() == GL_NO_ERROR, "%dx: glBlitFramebuffer failed\n", Samples);
    pglBindFramebuffer(GL_READ_FRAMEBUFFER, Single);
    glReadPixels(0, 0, SIZE, SIZE, GL_RGBA, GL_UNSIGNED_BYTE, Pixels);

    for (i = 0; i < SIZE * SIZE; i++)
    {
        BYTE Red = Pixels[i * 4], Green = Pixels[i * 4 + 1];

        if (Red == 255)
            Full++;
        else if (Red == 0)
            Empty++;
        else
            Blended++;
        if (Depth && Green != 255)
            NotGreen++;
    }
    trace("%dx depth %d: %d inside, %d outside, %d blended\n", Samples, Depth, Full, Empty, Blended);
    ok(Full > 100 && Empty > 100, "%dx: %d inside, %d outside\n", Samples, Full, Empty);
    ok(Blended >= SIZE, "%dx: only %d edge pixels blended\n", Samples, Blended);
    ok(!NotGreen, "%dx: %d pixels not green under the depth test\n", Samples, NotGreen);

    pglBindFramebuffer(GL_FRAMEBUFFER, 0);
    pglDeleteFramebuffers(1, &Single);
    pglDeleteFramebuffers(1, &Multi);
    pglDeleteRenderbuffers(2, SingleRb);
    pglDeleteRenderbuffers(2, MultiRb);
}

START_TEST(multisample)
{
    PIXELFORMATDESCRIPTOR Pfd = { sizeof(Pfd), 1 };
    HWND hWnd;
    HDC hDC;
    HGLRC hRC;
    GLint MaxSamples = 0;

    hWnd = CreateWindowExA(0, "static", "multisample", WS_POPUP, 0, 0, SIZE, SIZE,
                           NULL, NULL, NULL, NULL);
    ok(hWnd != NULL, "CreateWindow failed\n");
    hDC = GetDC(hWnd);
    Pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    Pfd.iPixelType = PFD_TYPE_RGBA;
    Pfd.cColorBits = 32;
    ok(SetPixelFormat(hDC, ChoosePixelFormat(hDC, &Pfd), &Pfd), "SetPixelFormat failed\n");
    hRC = wglCreateContext(hDC);
    ok(hRC != NULL, "wglCreateContext failed, error %lu\n", GetLastError());
    if (!hRC || !wglMakeCurrent(hDC, hRC))
        goto Quit;

    trace("%s | %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
    if (!LoadFunctions())
    {
        skip("No framebuffer objects\n");
        goto Done;
    }
    glGetIntegerv(GL_MAX_SAMPLES, &MaxSamples);
    ok(MaxSamples >= 4, "GL_MAX_SAMPLES %d\n", MaxSamples);
    if (MaxSamples < 4)
        goto Done;

    TestEdge(4, FALSE);
    TestEdge(4, TRUE);

Done:
    wglMakeCurrent(NULL, NULL);
Quit:
    if (hRC)
        wglDeleteContext(hRC);
    ReleaseDC(hWnd, hDC);
    DestroyWindow(hWnd);
}
