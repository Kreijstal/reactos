/* SPDX-License-Identifier: GPL-2.0-or-later
 * Does a GPU driver draw what Softpipe draws? Renders a set of OpenGL
 * scenes once with each Gallium driver, in a child process per driver
 * (GALLIUM_DRIVER), reads every scene back from the back buffer and
 * compares the two pixel by pixel.
 *
 *   gl-compare [-driver r600|iris|nouveau] [-scene NAME] [-keep DIR]
 *
 * Scenes cover flat and smooth shading, textures (nearest, linear,
 * repeat), mipmaps, blending, depth, stencil, a GLSL program, vertex and
 * index buffers and a framebuffer object with a depth buffer. A pixel
 * matches if every channel is within the scene's tolerance; a scene passes
 * if at most 0.2% of its pixels do not (edges are sampled differently by
 * the two rasterizers). Exit 0 only if every scene passes and the children
 * ran on the drivers asked for. -keep writes both images of every scene as
 * PPM files to DIR.
 */
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SIDE 128
#define BYTES (SIDE * SIDE * 4)

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "gl-compare: failed %s (line %d, GL 0x%x, error %lu)\n", #expr, __LINE__, \
            (unsigned)glGetError(), GetLastError()); \
    return 0; } } while (0)

/* GL 1.5 to 3.0 entry points, from wglGetProcAddress. */
#define GL_FUNCTIONS(F) \
    F(PFNGLGENBUFFERSPROC, glGenBuffers) \
    F(PFNGLBINDBUFFERPROC, glBindBuffer) \
    F(PFNGLBUFFERDATAPROC, glBufferData) \
    F(PFNGLDELETEBUFFERSPROC, glDeleteBuffers) \
    F(PFNGLCREATESHADERPROC, glCreateShader) \
    F(PFNGLSHADERSOURCEPROC, glShaderSource) \
    F(PFNGLCOMPILESHADERPROC, glCompileShader) \
    F(PFNGLGETSHADERIVPROC, glGetShaderiv) \
    F(PFNGLGETSHADERINFOLOGPROC, glGetShaderInfoLog) \
    F(PFNGLCREATEPROGRAMPROC, glCreateProgram) \
    F(PFNGLATTACHSHADERPROC, glAttachShader) \
    F(PFNGLBINDATTRIBLOCATIONPROC, glBindAttribLocation) \
    F(PFNGLLINKPROGRAMPROC, glLinkProgram) \
    F(PFNGLGETPROGRAMIVPROC, glGetProgramiv) \
    F(PFNGLUSEPROGRAMPROC, glUseProgram) \
    F(PFNGLDELETEPROGRAMPROC, glDeleteProgram) \
    F(PFNGLDELETESHADERPROC, glDeleteShader) \
    F(PFNGLGETUNIFORMLOCATIONPROC, glGetUniformLocation) \
    F(PFNGLUNIFORM1FPROC, glUniform1f) \
    F(PFNGLUNIFORM4FPROC, glUniform4f) \
    F(PFNGLENABLEVERTEXATTRIBARRAYPROC, glEnableVertexAttribArray) \
    F(PFNGLDISABLEVERTEXATTRIBARRAYPROC, glDisableVertexAttribArray) \
    F(PFNGLVERTEXATTRIBPOINTERPROC, glVertexAttribPointer) \
    F(PFNGLGENFRAMEBUFFERSPROC, glGenFramebuffers) \
    F(PFNGLBINDFRAMEBUFFERPROC, glBindFramebuffer) \
    F(PFNGLFRAMEBUFFERTEXTURE2DPROC, glFramebufferTexture2D) \
    F(PFNGLGENRENDERBUFFERSPROC, glGenRenderbuffers) \
    F(PFNGLBINDRENDERBUFFERPROC, glBindRenderbuffer) \
    F(PFNGLRENDERBUFFERSTORAGEPROC, glRenderbufferStorage) \
    F(PFNGLFRAMEBUFFERRENDERBUFFERPROC, glFramebufferRenderbuffer) \
    F(PFNGLCHECKFRAMEBUFFERSTATUSPROC, glCheckFramebufferStatus) \
    F(PFNGLDELETEFRAMEBUFFERSPROC, glDeleteFramebuffers) \
    F(PFNGLDELETERENDERBUFFERSPROC, glDeleteRenderbuffers) \
    F(PFNGLGENERATEMIPMAPPROC, glGenerateMipmap) \
    F(PFNGLUNIFORM1IPROC, glUniform1i) \
    F(PFNGLACTIVETEXTUREPROC, glActiveTexture)
#define DECLARE(Type, Name) static Type p##Name;
GL_FUNCTIONS(DECLARE)

static int
LoadFunctions(void)
{
#define LOAD(Type, Name) if (!(p##Name = (Type)(void *)wglGetProcAddress(#Name))) { \
        fprintf(stderr, "gl-compare: no %s\n", #Name); return 0; }
    GL_FUNCTIONS(LOAD)
    return 1;
}

/* A checkerboard with a colour ramp, Size x Size, RGBA. */
static void
Checker(GLubyte *Texels, int Size, int Cell)
{
    int X, Y;
    for (Y = 0; Y < Size; ++Y)
        for (X = 0; X < Size; ++X)
        {
            GLubyte *T = Texels + 4 * (Y * Size + X);
            int On = ((X / Cell) ^ (Y / Cell)) & 1;
            T[0] = (GLubyte)(On ? 255 : X * 255 / (Size - 1));
            T[1] = (GLubyte)(On ? 255 : Y * 255 / (Size - 1));
            T[2] = (GLubyte)(On ? 0 : 128);
            T[3] = 255;
        }
}

static void
Quad(float X0, float Y0, float X1, float Y1, float Z)
{
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0); glVertex3f(X0, Y0, Z);
    glTexCoord2f(1, 0); glVertex3f(X1, Y0, Z);
    glTexCoord2f(1, 1); glVertex3f(X1, Y1, Z);
    glTexCoord2f(0, 1); glVertex3f(X0, Y1, Z);
    glEnd();
}

static void
Reset(void)
{
    glViewport(0, 0, SIDE, SIDE);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glShadeModel(GL_SMOOTH);
    glColor4f(1, 1, 1, 1);
    glClearColor(0.1f, 0.2f, 0.3f, 1);
    glClearDepth(1);
    glClearStencil(0);
    glDepthFunc(GL_LESS);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
}

static int
SceneFlat(void)
{
    glShadeModel(GL_FLAT);
    glBegin(GL_TRIANGLES);
    glColor3f(1, 0, 0); glVertex2f(-0.8f, -0.7f);
    glColor3f(0, 1, 0); glVertex2f(0.9f, -0.5f);
    glColor3f(1, 1, 0); glVertex2f(0.1f, 0.85f);
    glEnd();
    return 1;
}

static int
SceneSmooth(void)
{
    glBegin(GL_TRIANGLES);
    glColor3f(1, 0, 0); glVertex2f(-0.9f, -0.9f);
    glColor3f(0, 1, 0); glVertex2f(0.9f, -0.8f);
    glColor3f(0, 0, 1); glVertex2f(-0.2f, 0.9f);
    glEnd();
    return 1;
}

/* Which pixels a line covers is up to the implementation (GL 3.3, 3.5.1:
 * "diamond-exit" is only a suggestion), so this scene matches a pixel
 * against its neighbours too. */
static int
SceneLines(void)
{
    int I;
    glBegin(GL_LINES);
    for (I = 0; I < 8; ++I)
    {
        float A = I * 0.392699f;
        glColor3f(1, (float)I / 7, 0);
        glVertex2f(-0.9f * cosf(A), -0.9f * sinf(A));
        glVertex2f(0.9f * cosf(A), 0.9f * sinf(A));
    }
    glEnd();
    glPointSize(3);
    glBegin(GL_POINTS);
    glColor3f(0, 1, 1);
    for (I = 0; I < 8; ++I)
        glVertex2f(-0.7f + 0.2f * I, 0.8f);
    glEnd();
    glPointSize(1);
    return 1;
}

static int
Texture(GLint Filter, GLint Wrap, float Repeat)
{
    static GLubyte Texels[64 * 64 * 4];
    GLuint Name;
    Checker(Texels, 64, 8);
    glGenTextures(1, &Name);
    glBindTexture(GL_TEXTURE_2D, Name);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, Texels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, Filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, Filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, Wrap);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, Wrap);
    glEnable(GL_TEXTURE_2D);
    glMatrixMode(GL_TEXTURE);
    glLoadIdentity();
    glScalef(Repeat, Repeat, 1);
    glMatrixMode(GL_MODELVIEW);
    glRotatef(17, 0, 0, 1);
    Quad(-0.8f, -0.8f, 0.8f, 0.8f, 0);
    glMatrixMode(GL_TEXTURE);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glDisable(GL_TEXTURE_2D);
    glDeleteTextures(1, &Name);
    CHECK(glGetError() == GL_NO_ERROR);
    return 1;
}

static int SceneTexNearest(void) { return Texture(GL_NEAREST, GL_CLAMP_TO_EDGE, 1); }
static int SceneTexLinear(void) { return Texture(GL_LINEAR, GL_CLAMP_TO_EDGE, 1); }
static int SceneTexRepeat(void) { return Texture(GL_NEAREST, GL_REPEAT, 3); }

/* Each level a different colour, so the level choice shows. The quads are
 * axis aligned with exact screen sizes, so the level of detail is the same
 * for every implementation: 64 texels on 64, 32, 16 and 8 pixels give
 * levels 0 to 3, on 40 pixels 0.68 (between 0 and 1). A perspective
 * plane is not used: GL lets implementations approximate its scale factor
 * (GL 3.3, 3.8.11), and R600 and Softpipe do it differently. */
static int
Mipmaps(GLint MinFilter, int Generate)
{
    static const GLubyte Colors[7][4] = {
        {255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 0, 255},
        {255, 0, 255, 255}, {0, 255, 255, 255}, {255, 255, 255, 255},
    };
    static const int Sizes[][3] = { /* x, y, side in pixels */
        {0, 0, 64}, {64, 0, 32}, {96, 0, 16}, {112, 0, 8}, {64, 64, 40}, {8, 72, 48},
    };
    static GLubyte Texels[64 * 64 * 4];
    GLuint Name;
    int Level, Size, I;
    glGenTextures(1, &Name);
    glBindTexture(GL_TEXTURE_2D, Name);
    if (Generate)
    {
        /* Smooth: a box filter and a linear one agree on a ramp. */
        for (I = 0; I < 64 * 64; ++I)
        {
            Texels[4 * I] = (GLubyte)(I % 64 * 4);
            Texels[4 * I + 1] = (GLubyte)(I / 64 * 4);
            Texels[4 * I + 2] = (GLubyte)(255 - I % 64 * 2 - I / 64 * 2);
            Texels[4 * I + 3] = 255;
        }
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, Texels);
        pglGenerateMipmap(GL_TEXTURE_2D);
    }
    else
        for (Level = 0, Size = 64; Size >= 1; ++Level, Size /= 2)
        {
            for (I = 0; I < Size * Size; ++I)
                memcpy(Texels + 4 * I, Colors[Level], 4);
            glTexImage2D(GL_TEXTURE_2D, Level, GL_RGBA8, Size, Size, 0, GL_RGBA, GL_UNSIGNED_BYTE, Texels);
        }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, MinFilter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glEnable(GL_TEXTURE_2D);
    /* One unit is one pixel. */
    glMatrixMode(GL_PROJECTION);
    glOrtho(0, SIDE, 0, SIDE, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    for (I = 0; I < (int)(sizeof(Sizes) / sizeof(Sizes[0])); ++I)
        Quad((float)Sizes[I][0], (float)Sizes[I][1], (float)(Sizes[I][0] + Sizes[I][2]),
             (float)(Sizes[I][1] + Sizes[I][2]), 0);
    glDisable(GL_TEXTURE_2D);
    glDeleteTextures(1, &Name);
    CHECK(glGetError() == GL_NO_ERROR);
    return 1;
}

static int SceneMipNearest(void) { return Mipmaps(GL_NEAREST_MIPMAP_NEAREST, 0); }
static int SceneMipTrilinear(void) { return Mipmaps(GL_LINEAR_MIPMAP_LINEAR, 0); }
static int SceneMipGenerated(void) { return Mipmaps(GL_LINEAR_MIPMAP_LINEAR, 1); }

static int
SceneBlend(void)
{
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(1, 0, 0, 0.5f);
    Quad(-0.8f, -0.8f, 0.3f, 0.3f, 0);
    glColor4f(0, 1, 0, 0.25f);
    Quad(-0.3f, -0.3f, 0.8f, 0.8f, 0);
    glBlendFunc(GL_ONE, GL_ONE);
    glColor4f(0, 0, 0.6f, 1);
    Quad(-0.5f, -0.9f, 0.5f, 0.0f, 0);
    glBlendFunc(GL_DST_COLOR, GL_ZERO);
    glColor4f(0.5f, 1, 1, 1);
    Quad(0.0f, -0.9f, 0.9f, 0.9f, 0);
    return 1;
}

static int
SceneDepth(void)
{
    glEnable(GL_DEPTH_TEST);
    /* Two planes that intersect along a diagonal, then one behind both. */
    glBegin(GL_QUADS);
    glColor3f(1, 0, 0);
    glVertex3f(-0.9f, -0.9f, -0.5f); glVertex3f(0.9f, -0.9f, 0.5f);
    glVertex3f(0.9f, 0.9f, 0.5f); glVertex3f(-0.9f, 0.9f, -0.5f);
    glColor3f(0, 0, 1);
    glVertex3f(-0.9f, -0.9f, 0.5f); glVertex3f(0.9f, -0.9f, -0.5f);
    glVertex3f(0.9f, 0.9f, -0.5f); glVertex3f(-0.9f, 0.9f, 0.5f);
    glEnd();
    glColor3f(0, 1, 0);
    Quad(-0.5f, -0.5f, 0.5f, 0.5f, 0.9f);
    glDepthFunc(GL_GREATER);
    glColor3f(1, 1, 0);
    Quad(-0.2f, -0.95f, 0.2f, 0.95f, 0.95f);
    glDepthFunc(GL_LESS);
    return 1;
}

static int
SceneStencil(void)
{
    GLint Bits = 0;
    glGetIntegerv(GL_STENCIL_BITS, &Bits);
    CHECK(Bits >= 8);
    glEnable(GL_STENCIL_TEST);
    /* A ring of stencil 1 (disc 1, hole 2 then back to... incremented). */
    glStencilFunc(GL_ALWAYS, 1, 0xff);
    glStencilOp(GL_KEEP, GL_KEEP, GL_INCR);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    glBegin(GL_TRIANGLE_FAN);
    {
        int I;
        glVertex2f(0, 0);
        for (I = 0; I <= 48; ++I)
            glVertex2f(0.85f * cosf(I * 6.2831853f / 48), 0.85f * sinf(I * 6.2831853f / 48));
    }
    glEnd();
    Quad(-0.4f, -0.4f, 0.4f, 0.4f, 0);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    glStencilFunc(GL_EQUAL, 1, 0xff);
    glColor3f(1, 0.5f, 0);
    Quad(-1, -1, 1, 1, 0);
    glStencilFunc(GL_EQUAL, 2, 0xff);
    glColor3f(0, 0.5f, 1);
    Quad(-1, -1, 1, 1, 0);
    glStencilFunc(GL_NOTEQUAL, 0, 0xff);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glColor3f(0, 0.2f, 0);
    Quad(-1, -1, 0, 1, 0);
    return 1;
}

static GLuint
Compile(GLenum Type, const char *Source)
{
    GLuint Shader = pglCreateShader(Type);
    GLint Ok = 0;
    pglShaderSource(Shader, 1, &Source, NULL);
    pglCompileShader(Shader);
    pglGetShaderiv(Shader, GL_COMPILE_STATUS, &Ok);
    if (!Ok)
    {
        char Log[1024] = "";
        pglGetShaderInfoLog(Shader, sizeof(Log), NULL, Log);
        fprintf(stderr, "gl-compare: shader: %s\n", Log);
        return 0;
    }
    return Shader;
}

/* Attributes from a vertex buffer, indices from an index buffer, colours
 * from a fragment program with arithmetic, a loop and a branch. */
static int
SceneGlsl(void)
{
    static const char *Vertex =
        "#version 120\n"
        "attribute vec2 position;\n"
        "attribute vec3 tint;\n"
        "varying vec2 place;\n"
        "varying vec3 colour;\n"
        "uniform float scale;\n"
        "void main() {\n"
        "  place = position;\n"
        "  colour = tint;\n"
        "  gl_Position = vec4(position * scale, 0.0, 1.0);\n"
        "}\n";
    static const char *Fragment =
        "#version 120\n"
        "varying vec2 place;\n"
        "varying vec3 colour;\n"
        "uniform vec4 base;\n"
        "void main() {\n"
        "  float r = length(place);\n"
        "  float rings = 0.0;\n"
        "  for (int i = 1; i <= 4; ++i)\n"
        "    rings += step(0.2 * float(i), r);\n"
        "  vec3 c = mix(base.rgb, colour, rings / 4.0);\n"
        "  if (mod(floor(place.x * 8.0) + floor(place.y * 8.0), 2.0) < 1.0)\n"
        "    c *= 0.5;\n"
        "  gl_FragColor = vec4(c, 1.0);\n"
        "}\n";
    static const GLfloat Vertices[] = {
        -1, -1, 1, 0, 0,   1, -1, 0, 1, 0,   1, 1, 0, 0, 1,   -1, 1, 1, 1, 0,
    };
    static const GLushort Indices[] = {0, 1, 2, 0, 2, 3};
    GLuint V = Compile(GL_VERTEX_SHADER, Vertex), F = Compile(GL_FRAGMENT_SHADER, Fragment);
    GLuint Program, Buffers[2];
    GLint Linked = 0;
    CHECK(V && F);
    Program = pglCreateProgram();
    pglAttachShader(Program, V);
    pglAttachShader(Program, F);
    pglBindAttribLocation(Program, 0, "position");
    pglBindAttribLocation(Program, 1, "tint");
    pglLinkProgram(Program);
    pglGetProgramiv(Program, GL_LINK_STATUS, &Linked);
    CHECK(Linked);
    pglUseProgram(Program);
    pglUniform1f(pglGetUniformLocation(Program, "scale"), 0.9f);
    pglUniform4f(pglGetUniformLocation(Program, "base"), 0.2f, 0.4f, 0.6f, 1);
    pglGenBuffers(2, Buffers);
    pglBindBuffer(GL_ARRAY_BUFFER, Buffers[0]);
    pglBufferData(GL_ARRAY_BUFFER, sizeof(Vertices), Vertices, GL_STATIC_DRAW);
    pglBindBuffer(GL_ELEMENT_ARRAY_BUFFER, Buffers[1]);
    pglBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(Indices), Indices, GL_STATIC_DRAW);
    pglEnableVertexAttribArray(0);
    pglEnableVertexAttribArray(1);
    pglVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 5 * sizeof(GLfloat), (void *)0);
    pglVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 5 * sizeof(GLfloat), (void *)(2 * sizeof(GLfloat)));
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, (void *)0);
    pglDisableVertexAttribArray(0);
    pglDisableVertexAttribArray(1);
    pglBindBuffer(GL_ARRAY_BUFFER, 0);
    pglBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    pglDeleteBuffers(2, Buffers);
    pglUseProgram(0);
    pglDeleteProgram(Program);
    pglDeleteShader(V);
    pglDeleteShader(F);
    CHECK(glGetError() == GL_NO_ERROR);
    return 1;
}

/* Fixed function from a vertex buffer: interleaved arrays, DrawArrays. */
static int
SceneVbo(void)
{
    GLfloat Strip[2 * 16 * 6];
    GLuint Buffer;
    int I;
    for (I = 0; I < 16; ++I)
    {
        float A = I * 6.2831853f / 15;
        GLfloat *V = Strip + I * 12;
        V[0] = 0.9f * cosf(A); V[1] = 0.9f * sinf(A); V[2] = 0;
        V[3] = (float)I / 15; V[4] = 1 - (float)I / 15; V[5] = 0.5f;
        V[6] = 0.4f * cosf(A); V[7] = 0.4f * sinf(A); V[8] = 0;
        V[9] = 1; V[10] = (float)I / 15; V[11] = 0;
    }
    pglGenBuffers(1, &Buffer);
    pglBindBuffer(GL_ARRAY_BUFFER, Buffer);
    pglBufferData(GL_ARRAY_BUFFER, sizeof(Strip), Strip, GL_STATIC_DRAW);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glVertexPointer(3, GL_FLOAT, 6 * sizeof(GLfloat), (void *)0);
    glColorPointer(3, GL_FLOAT, 6 * sizeof(GLfloat), (void *)(3 * sizeof(GLfloat)));
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 32);
    glDisableClientState(GL_VERTEX_ARRAY);
    glDisableClientState(GL_COLOR_ARRAY);
    pglBindBuffer(GL_ARRAY_BUFFER, 0);
    pglDeleteBuffers(1, &Buffer);
    CHECK(glGetError() == GL_NO_ERROR);
    return 1;
}

/* Render to a texture with its own depth buffer, then draw it rotated. */
static int
SceneFbo(void)
{
    GLuint Texture, Depth, Fbo;
    glGenTextures(1, &Texture);
    glBindTexture(GL_TEXTURE_2D, Texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    pglGenRenderbuffers(1, &Depth);
    pglBindRenderbuffer(GL_RENDERBUFFER, Depth);
    pglRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, 64, 64);
    pglGenFramebuffers(1, &Fbo);
    pglBindFramebuffer(GL_FRAMEBUFFER, Fbo);
    pglFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, Texture, 0);
    pglFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, Depth);
    CHECK(pglCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glViewport(0, 0, 64, 64);
    glClearColor(1, 1, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glBegin(GL_TRIANGLES);
    glColor3f(1, 0, 0); glVertex3f(-1, -1, 0.5f); glVertex3f(1, -1, -0.5f); glVertex3f(0, 1, 0);
    glColor3f(0, 0, 1); glVertex3f(-1, 1, -0.5f); glVertex3f(1, 1, 0.5f); glVertex3f(0, -1, 0);
    glEnd();
    glDisable(GL_DEPTH_TEST);
    pglBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, SIDE, SIDE);
    glEnable(GL_TEXTURE_2D);
    glColor3f(1, 1, 1);
    glRotatef(30, 0, 0, 1);
    Quad(-0.7f, -0.7f, 0.7f, 0.7f, 0);
    glDisable(GL_TEXTURE_2D);
    pglDeleteFramebuffers(1, &Fbo);
    pglDeleteRenderbuffers(1, &Depth);
    glDeleteTextures(1, &Texture);
    CHECK(glGetError() == GL_NO_ERROR);
    return 1;
}

/* Formats other than RGBA8, each on a quarter of the screen. */
static int
SceneTexFormats(void)
{
    static GLubyte Texels[16 * 16 * 4];
    static GLushort Packed[16 * 16];
    static const struct { GLint Internal; GLenum Format, Type; const void *Data; } Formats[4] = {
        {GL_RGB5, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, Packed},
        {GL_LUMINANCE8, GL_LUMINANCE, GL_UNSIGNED_BYTE, Texels},
        {GL_LUMINANCE8_ALPHA8, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, Texels},
        {GL_RGBA4, GL_RGBA, GL_UNSIGNED_BYTE, Texels},
    };
    GLuint Names[4];
    int I;
    for (I = 0; I < 16 * 16 * 4; ++I)
        Texels[I] = (GLubyte)(I * 37 + I / 64 * 11);
    for (I = 0; I < 16 * 16; ++I)
        Packed[I] = (GLushort)(I * 2654435761u >> 16);
    glGenTextures(4, Names);
    glEnable(GL_TEXTURE_2D);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    for (I = 0; I < 4; ++I)
    {
        float X = I % 2 ? 0.05f : -0.95f, Y = I / 2 ? 0.05f : -0.95f;
        glBindTexture(GL_TEXTURE_2D, Names[I]);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, Formats[I].Internal, 16, 16, 0, Formats[I].Format,
                     Formats[I].Type, Formats[I].Data);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        Quad(X, Y, X + 0.9f, Y + 0.9f, 0);
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glDisable(GL_TEXTURE_2D);
    glDeleteTextures(4, Names);
    CHECK(glGetError() == GL_NO_ERROR);
    return 1;
}

/* A texture changed after use: a sub-image upload and a copy from the
 * back buffer. */
static int
SceneTexUpdate(void)
{
    static GLubyte Texels[64 * 64 * 4], Patch[16 * 16 * 4];
    GLuint Name;
    int I;
    Checker(Texels, 64, 16);
    for (I = 0; I < 16 * 16; ++I)
    {
        Patch[4 * I] = 0;
        Patch[4 * I + 1] = (GLubyte)(I * 3);
        Patch[4 * I + 2] = 255;
        Patch[4 * I + 3] = 255;
    }
    glGenTextures(1, &Name);
    glBindTexture(GL_TEXTURE_2D, Name);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, Texels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glEnable(GL_TEXTURE_2D);
    Quad(-1, 0, 0, 1, 0);
    glFinish();
    glTexSubImage2D(GL_TEXTURE_2D, 0, 8, 24, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, Patch);
    Quad(0, 0, 1, 1, 0);
    /* The two quads drawn so far, into the texture's lower left part. */
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 32, 64, 32, 32);
    Quad(-1, -1, 1, 0, 0);
    glDisable(GL_TEXTURE_2D);
    glDeleteTextures(1, &Name);
    CHECK(glGetError() == GL_NO_ERROR);
    return 1;
}

/* Scissor, face culling, polygon offset, alpha test and fog. */
static int
SceneRaster(void)
{
    glEnable(GL_SCISSOR_TEST);
    glScissor(10, 20, 90, 70);
    glClearColor(0.5f, 0.5f, 0.5f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glBegin(GL_TRIANGLES);
    glColor3f(1, 0, 0); /* counterclockwise: drawn */
    glVertex2f(-0.9f, -0.9f); glVertex2f(0.0f, -0.9f); glVertex2f(-0.45f, 0.0f);
    glColor3f(0, 1, 0); /* clockwise: culled */
    glVertex2f(0.1f, -0.9f); glVertex2f(0.5f, 0.0f); glVertex2f(0.9f, -0.9f);
    glEnd();
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glColor3f(0, 0, 1);
    Quad(-0.2f, 0.1f, 0.8f, 0.9f, 0.2f);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(-1, -2);
    glColor3f(1, 1, 0);
    Quad(0.0f, 0.3f, 0.6f, 0.7f, 0.2f);
    glDisable(GL_POLYGON_OFFSET_FILL);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.5f);
    glBegin(GL_QUADS);
    glColor4f(1, 0, 1, 0); glVertex2f(-0.9f, 0.1f);
    glColor4f(1, 0, 1, 1); glVertex2f(-0.3f, 0.1f);
    glColor4f(1, 0, 1, 1); glVertex2f(-0.3f, 0.9f);
    glColor4f(1, 0, 1, 0); glVertex2f(-0.9f, 0.9f);
    glEnd();
    glDisable(GL_ALPHA_TEST);
    {
        static const GLfloat FogColor[4] = {0.8f, 0.8f, 0.8f, 1};
        glEnable(GL_FOG);
        glFogi(GL_FOG_MODE, GL_LINEAR);
        glFogfv(GL_FOG_COLOR, FogColor);
        glFogf(GL_FOG_START, 0.0f);
        glFogf(GL_FOG_END, 2.0f);
        glBegin(GL_QUADS);
        glColor3f(0, 0.6f, 0);
        glVertex3f(0.1f, -0.9f, 0.0f); glVertex3f(0.9f, -0.9f, -1.9f);
        glVertex3f(0.9f, -0.1f, -1.9f); glVertex3f(0.1f, -0.1f, 0.0f);
        glEnd();
        glDisable(GL_FOG);
    }
    return 1;
}

/* A fragment program that samples two textures and discards. */
static int
SceneGlslTexture(void)
{
    static const char *Vertex =
        "#version 120\n"
        "varying vec2 uv;\n"
        "void main() {\n"
        "  uv = gl_MultiTexCoord0.xy;\n"
        "  gl_Position = ftransform();\n"
        "}\n";
    static const char *Fragment =
        "#version 120\n"
        "uniform sampler2D pattern;\n"
        "uniform sampler2D ramp;\n"
        "varying vec2 uv;\n"
        "void main() {\n"
        "  vec4 p = texture2D(pattern, uv * 2.0);\n"
        "  if (distance(uv, vec2(0.5)) > 0.48) discard;\n"
        "  vec4 r = texture2D(ramp, vec2(uv.y, 0.5));\n"
        "  gl_FragColor = vec4(p.rgb * r.rgb + vec3(0.1, 0.0, 0.2) * uv.x, 1.0);\n"
        "}\n";
    static GLubyte Pattern[32 * 32 * 4], Ramp[16 * 4];
    GLuint V = Compile(GL_VERTEX_SHADER, Vertex), F = Compile(GL_FRAGMENT_SHADER, Fragment);
    GLuint Program, Names[2];
    GLint Linked = 0;
    int I;
    CHECK(V && F);
    Checker(Pattern, 32, 4);
    for (I = 0; I < 16; ++I)
    {
        Ramp[4 * I] = (GLubyte)(255 - I * 16);
        Ramp[4 * I + 1] = (GLubyte)(I * 16);
        Ramp[4 * I + 2] = 200;
        Ramp[4 * I + 3] = 255;
    }
    glGenTextures(2, Names);
    pglActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, Names[0]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 32, 32, 0, GL_RGBA, GL_UNSIGNED_BYTE, Pattern);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    pglActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, Names[1]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 16, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, Ramp);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    pglActiveTexture(GL_TEXTURE0);
    Program = pglCreateProgram();
    pglAttachShader(Program, V);
    pglAttachShader(Program, F);
    pglLinkProgram(Program);
    pglGetProgramiv(Program, GL_LINK_STATUS, &Linked);
    CHECK(Linked);
    pglUseProgram(Program);
    pglUniform1i(pglGetUniformLocation(Program, "pattern"), 0);
    pglUniform1i(pglGetUniformLocation(Program, "ramp"), 1);
    Quad(-0.9f, -0.9f, 0.9f, 0.9f, 0);
    pglUseProgram(0);
    pglDeleteProgram(Program);
    pglDeleteShader(V);
    pglDeleteShader(F);
    glDeleteTextures(2, Names);
    CHECK(glGetError() == GL_NO_ERROR);
    return 1;
}

typedef struct
{
    const char *Name;
    int (*Draw)(void);
    int Tolerance; /* per channel, out of 255; negative: a neighbour may match */
} SCENE;

static const SCENE Scenes[] = {
    {"flat", SceneFlat, 2},
    {"smooth", SceneSmooth, 3},
    {"lines", SceneLines, -3},
    {"tex-nearest", SceneTexNearest, 2},
    {"tex-linear", SceneTexLinear, 6},
    {"tex-repeat", SceneTexRepeat, 2},
    {"mip-nearest", SceneMipNearest, 2},
    {"mip-trilinear", SceneMipTrilinear, 12},
    {"mip-generated", SceneMipGenerated, 12},
    {"blend", SceneBlend, 3},
    {"depth", SceneDepth, 2},
    {"stencil", SceneStencil, 2},
    {"glsl-vbo-ibo", SceneGlsl, 3},
    {"vbo", SceneVbo, 3},
    {"fbo", SceneFbo, 2},
    {"tex-formats", SceneTexFormats, 3},
    {"tex-update", SceneTexUpdate, 2},
    {"raster-state", SceneRaster, 3},
    {"glsl-texture", SceneGlslTexture, 3},
};
#define SCENES (sizeof(Scenes) / sizeof(Scenes[0]))

/* Child: render every scene with the current driver, write the images to
 * Out (SCENES * BYTES, bottom-up RGBA) and the renderer to Out.txt. */
static int
Render(const char *Out, const char *Only)
{
    PIXELFORMATDESCRIPTOR Request = {0}, Actual;
    HWND Window = CreateWindowExA(WS_EX_TOPMOST, "STATIC", "gl-compare", WS_POPUP | WS_VISIBLE,
                                  0, 0, SIDE, SIDE, NULL, NULL, NULL, NULL);
    static GLubyte Pixels[BYTES];
    char Name[MAX_PATH];
    HGLRC Context;
    FILE *File;
    HDC Dc;
    unsigned I;
    int Format;

    CHECK(Window && (Dc = GetDC(Window)));
    Request.nSize = sizeof(Request);
    Request.nVersion = 1;
    Request.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    Request.iPixelType = PFD_TYPE_RGBA;
    Request.cColorBits = 24;
    Request.cAlphaBits = 8;
    Request.cDepthBits = 24;
    Request.cStencilBits = 8;
    Format = ChoosePixelFormat(Dc, &Request);
    CHECK(Format > 0 && DescribePixelFormat(Dc, Format, sizeof(Actual), &Actual));
    CHECK(SetPixelFormat(Dc, Format, &Actual));
    CHECK((Context = wglCreateContext(Dc)) && wglMakeCurrent(Dc, Context));
    CHECK(LoadFunctions());
    snprintf(Name, sizeof(Name), "%s.txt", Out);
    CHECK((File = fopen(Name, "w")));
    fprintf(File, "%s\n", (const char *)glGetString(GL_RENDERER));
    fclose(File);
    CHECK((File = fopen(Out, "wb")));
    for (I = 0; I < SCENES; ++I)
    {
        memset(Pixels, 0, sizeof(Pixels));
        if (!Only || !strcmp(Only, Scenes[I].Name))
        {
            Reset();
            if (!Scenes[I].Draw())
                fprintf(stderr, "gl-compare: scene %s failed to draw\n", Scenes[I].Name);
            glFinish();
            glReadBuffer(GL_BACK);
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            glReadPixels(0, 0, SIDE, SIDE, GL_RGBA, GL_UNSIGNED_BYTE, Pixels);
            if (glGetError() != GL_NO_ERROR)
                fprintf(stderr, "gl-compare: scene %s: GL error\n", Scenes[I].Name);
            SwapBuffers(Dc);
        }
        fwrite(Pixels, 1, sizeof(Pixels), File);
    }
    fclose(File);
    wglMakeCurrent(NULL, NULL);
    wglDeleteContext(Context);
    ReleaseDC(Window, Dc);
    DestroyWindow(Window);
    return 1;
}

static int
RunChild(const char *Self, const char *Driver, const char *Out, const char *Only)
{
    char Command[3 * MAX_PATH];
    STARTUPINFOA Startup;
    PROCESS_INFORMATION Process;
    DWORD Code = 1, Waited;
    memset(&Startup, 0, sizeof(Startup));
    Startup.cb = sizeof(Startup);
    snprintf(Command, sizeof(Command), "\"%s\" -render \"%s\"%s%s", Self, Out,
             Only ? " -scene " : "", Only ? Only : "");
    SetEnvironmentVariableA("GALLIUM_DRIVER", Driver);
    if (!CreateProcessA(Self, Command, NULL, NULL, FALSE, 0, NULL, NULL, &Startup, &Process))
        return 0;
    printf("rendering with %s", Driver);
    for (Waited = 0; WaitForSingleObject(Process.hProcess, 2000) != WAIT_OBJECT_0; Waited += 2)
    {
        /* Something every few seconds: luagent ends silent programs. */
        putchar('.');
        if (Waited >= 300)
        {
            printf(" timed out");
            TerminateProcess(Process.hProcess, 1);
            WaitForSingleObject(Process.hProcess, INFINITE);
            break;
        }
    }
    putchar('\n');
    GetExitCodeProcess(Process.hProcess, &Code);
    CloseHandle(Process.hThread);
    CloseHandle(Process.hProcess);
    return Code == 0;
}

static GLubyte *
Load(const char *Path)
{
    GLubyte *Data = malloc(SCENES * BYTES);
    FILE *File = fopen(Path, "rb");
    size_t Read = File && Data ? fread(Data, 1, SCENES * BYTES, File) : 0;
    if (File)
        fclose(File);
    if (Read != SCENES * BYTES)
    {
        free(Data);
        return NULL;
    }
    return Data;
}

static int
Renderer(const char *Out, char *Text, size_t Size)
{
    char Name[MAX_PATH];
    FILE *File;
    snprintf(Name, sizeof(Name), "%s.txt", Out);
    File = fopen(Name, "r");
    Text[0] = 0;
    if (!File)
        return 0;
    if (!fgets(Text, (int)Size, File))
        Text[0] = 0;
    fclose(File);
    Text[strcspn(Text, "\r\n")] = 0;
    return Text[0] != 0;
}

static void
WritePpm(const char *Dir, const char *Driver, const char *Scene, const GLubyte *Pixels)
{
    char Name[MAX_PATH];
    FILE *File;
    int Y, X;
    snprintf(Name, sizeof(Name), "%s\\%s-%s.ppm", Dir, Scene, Driver);
    if (!(File = fopen(Name, "wb")))
        return;
    fprintf(File, "P6\n%d %d\n255\n", SIDE, SIDE);
    for (Y = SIDE - 1; Y >= 0; --Y)
        for (X = 0; X < SIDE; ++X)
            fwrite(Pixels + 4 * (Y * SIDE + X), 1, 3, File);
    fclose(File);
}

/* The largest channel difference between pixel Pixel of A and the same
 * pixel of B, or with Reach, the closest of B's 3 x 3 pixels around it. */
static unsigned
Distance(const GLubyte *A, const GLubyte *B, unsigned Pixel, int Reach)
{
    int X = (int)(Pixel % SIDE), Y = (int)(Pixel / SIDE), Dx, Dy, Channel;
    unsigned Best = 256;
    for (Dy = -Reach; Dy <= Reach; ++Dy)
        for (Dx = -Reach; Dx <= Reach; ++Dx)
        {
            unsigned Diff = 0, Other;
            if (X + Dx < 0 || X + Dx >= SIDE || Y + Dy < 0 || Y + Dy >= SIDE)
                continue;
            Other = (unsigned)((Y + Dy) * SIDE + X + Dx);
            for (Channel = 0; Channel < 3; ++Channel)
                Diff = max(Diff, (unsigned)abs(A[4 * Pixel + Channel] - B[4 * Other + Channel]));
            Best = min(Best, Diff);
        }
    return Best;
}

int
main(int argc, char **argv)
{
    const char *Only = NULL, *Keep = NULL, *Out = NULL, *Driver = "r600", *Name;
    char Self[MAX_PATH], Temp[MAX_PATH], Hw[MAX_PATH], Sw[MAX_PATH], Text[2][256];
    GLubyte *Images[2];
    unsigned I, Failed = 0, Compared = 0;
    int A;

    setvbuf(stdout, NULL, _IONBF, 0);
    for (A = 1; A < argc; ++A)
        if (!strcmp(argv[A], "-render") && A + 1 < argc)
            Out = argv[++A];
        else if (!strcmp(argv[A], "-scene") && A + 1 < argc)
            Only = argv[++A];
        else if (!strcmp(argv[A], "-keep") && A + 1 < argc)
            Keep = argv[++A];
        else if (!strcmp(argv[A], "-driver") && A + 1 < argc)
            Driver = argv[++A];
        else
        {
            puts("gl-compare [-driver r600|iris|nouveau] [-scene NAME] [-keep DIR]");
            return 2;
        }
    /* What GL_RENDERER contains */
    Name = !strcmp(Driver, "iris") ? "Intel" : !strcmp(Driver, "nouveau") ? "NV" : "ARUBA";
    if (Out)
        return Render(Out, Only) ? 0 : 1;

    if (!GetModuleFileNameA(NULL, Self, sizeof(Self)) || !GetTempPathA(sizeof(Temp), Temp))
        return 1;
    snprintf(Hw, sizeof(Hw), "%sgl-compare-%s.bin", Temp, Driver);
    snprintf(Sw, sizeof(Sw), "%sgl-compare-softpipe.bin", Temp);
    if (!RunChild(Self, Driver, Hw, Only) || !RunChild(Self, "softpipe", Sw, Only))
    {
        fprintf(stderr, "gl-compare: a renderer process failed\n");
        return 1;
    }
    Renderer(Hw, Text[0], sizeof(Text[0]));
    Renderer(Sw, Text[1], sizeof(Text[1]));
    printf("%s child: %s\nsoftpipe child: %s\n", Driver, Text[0], Text[1]);
    if (!strstr(Text[0], Name) || !strstr(Text[1], "softpipe"))
    {
        fprintf(stderr, "gl-compare: the children did not run on %s and softpipe\n", Driver);
        return 1;
    }
    Images[0] = Load(Hw);
    Images[1] = Load(Sw);
    if (!Images[0] || !Images[1])
        return 1;
    for (I = 0; I < SCENES; ++I)
    {
        const GLubyte *P = Images[0] + I * BYTES, *Q = Images[1] + I * BYTES;
        unsigned Pixel, Bad = 0, Worst = 0, FirstX = 0, FirstY = 0;
        unsigned Tolerance = (unsigned)abs(Scenes[I].Tolerance);
        int Pass, Reach = Scenes[I].Tolerance < 0;
        if (Only && strcmp(Only, Scenes[I].Name))
            continue;
        for (Pixel = 0; Pixel < SIDE * SIDE; ++Pixel)
        {
            unsigned Diff = Distance(P, Q, Pixel, Reach);
            if (Reach)
                Diff = max(Diff, Distance(Q, P, Pixel, Reach));
            Worst = max(Worst, Diff);
            if (Diff > Tolerance && !Bad++)
            {
                FirstX = Pixel % SIDE;
                FirstY = Pixel / SIDE;
            }
        }
        Pass = Bad * 500 <= SIDE * SIDE;
        ++Compared;
        Failed += !Pass;
        printf("%-14s %s  max diff %3u, %5u/%u pixels over %d", Scenes[I].Name,
               Pass ? "PASS" : "FAIL", Worst, Bad, SIDE * SIDE, Tolerance);
        if (Bad)
        {
            unsigned At = 4 * (FirstY * SIDE + FirstX);
            printf(", first at (%u, %u): %s %02x%02x%02x softpipe %02x%02x%02x", FirstX, FirstY,
                   Driver, P[At], P[At + 1], P[At + 2], Q[At], Q[At + 1], Q[At + 2]);
        }
        putchar('\n');
        if (Keep)
        {
            WritePpm(Keep, Driver, Scenes[I].Name, P);
            WritePpm(Keep, "softpipe", Scenes[I].Name, Q);
        }
    }
    DeleteFileA(Hw);
    DeleteFileA(Sw);
    printf("%s: %u of %u scenes match\n", Failed ? "FAIL" : "PASS", Compared - Failed, Compared);
    return Failed || !Compared ? 1 : 0;
}
