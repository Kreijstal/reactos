/* SPDX-License-Identifier: GPL-2.0-or-later
 * Exercise the ReactOS OpenGL client and ICD dispatch, including depth testing.
 */
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "Failed %s (line %d, error %lu)\n", #expr, __LINE__, GetLastError()); \
    return 1; } } while (0)

static void triangle(float z)
{
    glBegin(GL_TRIANGLES);
    glVertex3f(-0.9f, -0.9f, z);
    glVertex3f(0.9f, -0.9f, z);
    glVertex3f(0, 0.9f, z);
    glEnd();
}

int main(void)
{
    PIXELFORMATDESCRIPTOR request = {0}, actual;
    HWND window = CreateWindowA("STATIC", "Mesa test", WS_POPUP | WS_VISIBLE,
                                0, 0, 128, 128, NULL, NULL, NULL, NULL);
    HDC dc;
    HGLRC context;
    int format;
    GLubyte center[4], corner[4];
    const char *renderer;
    HMODULE client = GetModuleHandleA("opengl32.dll");
    /* Use the ReactOS client directly even under Wine's host GDI. */
    int (WINAPI *choose)(HDC, const PIXELFORMATDESCRIPTOR *) =
        (void *)GetProcAddress(client, "wglChoosePixelFormat");
    int (WINAPI *describe)(HDC, int, UINT, PIXELFORMATDESCRIPTOR *) =
        (void *)GetProcAddress(client, "wglDescribePixelFormat");
    BOOL (WINAPI *set)(HDC, int, const PIXELFORMATDESCRIPTOR *) =
        (void *)GetProcAddress(client, "wglSetPixelFormat");
    BOOL (WINAPI *swap)(HDC) = (void *)GetProcAddress(client, "wglSwapBuffers");

    CHECK(window && choose && describe && set && swap);
    dc = GetDC(window);
    CHECK(dc);
    request.nSize = sizeof(request);
    request.nVersion = 1;
    request.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    request.iPixelType = PFD_TYPE_RGBA;
    request.cColorBits = 24;
    request.cDepthBits = 16;
    format = choose(dc, &request);
    CHECK(format > 0);
    CHECK(GetModuleHandleA("rosmesa.dll"));
    CHECK(describe(dc, format, sizeof(actual), &actual));
    CHECK(actual.cDepthBits && (actual.dwFlags & PFD_DOUBLEBUFFER));
    CHECK(set(dc, format, &actual));
    context = wglCreateContext(dc);
    CHECK(context && wglMakeCurrent(dc, context));
    renderer = (const char *)glGetString(GL_RENDERER);
    CHECK(renderer);
    printf("Renderer %s, GL %s\n", renderer, glGetString(GL_VERSION));
    CHECK(strstr(renderer, "softpipe"));
    glViewport(0, 0, 128, 128);
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glColor3f(1, 0, 0);
    triangle(-0.5f);
    glColor3f(0, 1, 0);
    triangle(0.5f);
    glReadPixels(64, 64, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, center);
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, corner);
    CHECK(glGetError() == GL_NO_ERROR);
    CHECK(center[0] == 255 && !center[1] && !center[2]);
    CHECK(!corner[0] && !corner[1] && corner[2] == 255);
    /* Test the extension dispatch path too. The fragment shader changes the
     * expected result, so fixed-function fallback cannot pass this check. */
#define LOAD(type, name) type name = (void *)wglGetProcAddress(#name); CHECK(name)
    LOAD(PFNGLCREATESHADERPROC, glCreateShader);
    LOAD(PFNGLSHADERSOURCEPROC, glShaderSource);
    LOAD(PFNGLCOMPILESHADERPROC, glCompileShader);
    LOAD(PFNGLGETSHADERIVPROC, glGetShaderiv);
    LOAD(PFNGLCREATEPROGRAMPROC, glCreateProgram);
    LOAD(PFNGLATTACHSHADERPROC, glAttachShader);
    LOAD(PFNGLLINKPROGRAMPROC, glLinkProgram);
    LOAD(PFNGLGETPROGRAMIVPROC, glGetProgramiv);
    LOAD(PFNGLUSEPROGRAMPROC, glUseProgram);
    LOAD(PFNGLDELETEPROGRAMPROC, glDeleteProgram);
    LOAD(PFNGLDELETESHADERPROC, glDeleteShader);
    const GLchar *source = "#version 120\nvoid main(){gl_FragColor=vec4(1,0,1,1);}";
    GLint status;
    GLuint shader = glCreateShader(GL_FRAGMENT_SHADER);
    GLuint program = glCreateProgram();
    glShaderSource(shader, 1, &source, NULL);
    glCompileShader(shader);
    glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
    CHECK(status == GL_TRUE);
    glAttachShader(program, shader);
    glLinkProgram(program);
    glGetProgramiv(program, GL_LINK_STATUS, &status);
    CHECK(status == GL_TRUE);
    glUseProgram(program);
    triangle(-0.75f);
    glReadPixels(64, 64, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, center);
    CHECK(center[0] == 255 && !center[1] && center[2] == 255);
#ifdef NV_MESA_TEST
    {
        extern void TestMesaUpload(const void *Pixels);
        extern void TestRadeonUpload(const void *Pixels);
        static GLubyte pixels[128][128][4];
        glReadPixels(0, 0, 128, 128, GL_BGRA, GL_UNSIGNED_BYTE, pixels);
        CHECK(glGetError() == GL_NO_ERROR);
        TestMesaUpload(pixels);
        TestRadeonUpload(pixels);
    }
#endif
    glUseProgram(0);
    glDeleteShader(shader);
    glDeleteProgram(program);
    CHECK(glGetError() == GL_NO_ERROR);
    CHECK(swap(dc));
    CHECK(wglMakeCurrent(NULL, NULL));
    CHECK(wglDeleteContext(context));
    ReleaseDC(window, dc);
    DestroyWindow(window);
    puts("PASS depth, GLSL, readback, swap and context teardown");
    return 0;
}
