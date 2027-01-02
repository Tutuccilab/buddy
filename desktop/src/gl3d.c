/* gl3d.c - see gl3d.h. One triangle over the whole picture; the program of its pixels walks along the ray of each pixel
   through the stack and keeps the brightest value of every channel, as a maximum projection does, but seen from any side. */
#include <stdio.h>
#include <stdlib.h>
#include "gl3d.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define GLAPI WINAPI
/* laptops with two graphics cards: ask for the fast one (read by the drivers of NVIDIA and AMD) */
__declspec(dllexport) DWORD NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
#else
#include <dlfcn.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#define GLAPI
#endif

typedef unsigned int GLenum, GLuint, GLbitfield;
typedef int GLint, GLsizei;
typedef unsigned char GLboolean;
typedef float GLfloat;
enum {
    GL_TRIANGLES = 4, GL_UNSIGNED_BYTE = 0x1401, GL_RED = 0x1903, GL_BGRA = 0x80E1, GL_UNSIGNED_INT_8_8_8_8_REV = 0x8367, GL_R8 = 0x8229,
    GL_RGBA8 = 0x8058, GL_TEXTURE_2D = 0x0DE1, GL_TEXTURE_3D = 0x806F, GL_TEXTURE0 = 0x84C0, GL_LINEAR = 0x2601, GL_LINEAR_MIPMAP_LINEAR = 0x2703,
    GL_MAG_FILTER = 0x2800, GL_MIN_FILTER = 0x2801, GL_WRAP_S = 0x2802, GL_WRAP_T = 0x2803, GL_WRAP_R = 0x8072, GL_CLAMP_TO_EDGE = 0x812F,
    GL_MAX_LEVEL = 0x813D, GL_ANISOTROPY = 0x84FE, GL_UNPACK_ALIGNMENT = 0x0CF5, GL_PACK_ALIGNMENT = 0x0D05, GL_VERTEX_SHADER = 0x8B31,
    GL_FRAGMENT_SHADER = 0x8B30, GL_COMPILE_STATUS = 0x8B81, GL_LINK_STATUS = 0x8B82, GL_FRAMEBUFFER = 0x8D40, GL_READ_FB = 0x8CA8, GL_DRAW_FB = 0x8CA9,
    GL_COLOR0 = 0x8CE0, GL_COMPLETE = 0x8CD5, GL_COLOR_BIT = 0x4000, GL_NAME = 0x1F01, GL_VERSION_TEXT = 0x1F02, GL_MAX_3D = 0x8073,
    GL_NVX_FREE = 0x9049, GL_ATI_FREE = 0x87FC, GL_MAJOR = 0x821B, GL_MINOR = 0x821C
};
#define GL_CALLS(X) \
    X(GLenum, GetError, (void)) X(const u8 *, GetString, (GLenum)) X(void, GetIntegerv, (GLenum, GLint *)) \
    X(void, Viewport, (GLint, GLint, GLsizei, GLsizei)) X(void, PixelStorei, (GLenum, GLint)) \
    X(void, ReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *)) X(void, DrawArrays, (GLenum, GLint, GLsizei)) \
    X(void, GenTextures, (GLsizei, GLuint *)) X(void, DeleteTextures, (GLsizei, const GLuint *)) X(void, BindTexture, (GLenum, GLuint)) \
    X(void, TexParameteri, (GLenum, GLenum, GLint)) \
    X(void, TexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *)) \
    X(void, TexImage3D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *)) \
    X(void, TexSubImage3D, (GLenum, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei, GLenum, GLenum, const void *)) \
    X(void, ActiveTexture, (GLenum)) X(void, GenerateMipmap, (GLenum)) \
    X(GLuint, CreateShader, (GLenum)) X(void, ShaderSource, (GLuint, GLsizei, const char *const *, const GLint *)) X(void, CompileShader, (GLuint)) \
    X(void, GetShaderiv, (GLuint, GLenum, GLint *)) X(void, GetShaderInfoLog, (GLuint, GLsizei, GLsizei *, char *)) X(void, DeleteShader, (GLuint)) \
    X(GLuint, CreateProgram, (void)) X(void, AttachShader, (GLuint, GLuint)) X(void, LinkProgram, (GLuint)) X(void, GetProgramiv, (GLuint, GLenum, GLint *)) \
    X(void, GetProgramInfoLog, (GLuint, GLsizei, GLsizei *, char *)) X(void, UseProgram, (GLuint)) X(GLint, GetUniformLocation, (GLuint, const char *)) \
    X(void, Uniform1i, (GLint, GLint)) X(void, Uniform1f, (GLint, GLfloat)) X(void, Uniform2f, (GLint, GLfloat, GLfloat)) \
    X(void, Uniform3fv, (GLint, GLsizei, const GLfloat *)) X(void, Uniform4fv, (GLint, GLsizei, const GLfloat *)) \
    X(void, GenVertexArrays, (GLsizei, GLuint *)) X(void, BindVertexArray, (GLuint)) \
    X(void, GenFramebuffers, (GLsizei, GLuint *)) X(void, BindFramebuffer, (GLenum, GLuint)) \
    X(void, FramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint)) X(GLenum, CheckFramebufferStatus, (GLenum)) \
    X(void, BlitFramebuffer, (GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum))
#define DECLARE(type, name, args) static type (GLAPI *gl##name) args;
GL_CALLS(DECLARE)

static struct {
    int state;                     /* 0: not tried, 1: works, -1: not there */
    char name[200];
    GLuint program, shape, frame[2], target[2], volume[2 * SCENE_CHANNELS * 2], picture[2];
    bool soft;                                             /* no card: what it says about free memory means nothing */
    int tw, th, most, vd[2 * SCENE_CHANNELS * 2], vh[2 * SCENE_CHANNELS * 2], vw[2 * SCENE_CHANNELS * 2];
} C;

static const char VERTEX[] =
    "#version 330\n"
    "void main() { gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0); }\n";
static const char PIXEL[] =
    "#version 330\n"
    "uniform sampler3D v0, v1, v2, v3, v4, v5, v6, v7;\n"
    "uniform sampler2D ground, walls;\n"
    "uniform vec3 o, ou, ov, d, du, dv, box0, box1, size, part0, part, ground_color, back;\n"
    "uniform vec2 half_size; uniform float per_pixel, stride, near_t, far_t, cue, wall, wall_dense, rim, wall_lod;\n"
    "uniform int n; uniform vec4 look[8]; uniform vec4 rgb[8];\n"      /* look: a, b, bend, over */
    "out vec4 color;\n"
    "void main() {\n"
    "    vec2 uv = (gl_FragCoord.xy - half_size) * per_pixel;\n"
    "    vec3 p0 = o + uv.x * ou + uv.y * ov, dir = d + uv.x * du + uv.y * dv;\n"
    "    dir += vec3(lessThan(abs(dir), vec3(1e-6))) * 2e-6;\n"
    "    vec3 a = (box0 - p0) / dir, b = (box1 - p0) / dir, lo = min(a, b), hi = max(a, b);\n"
    "    float t0 = max(max(lo.x, lo.y), lo.z), t1 = min(min(hi.x, hi.y), hi.z);\n"
    "    if (t1 <= t0) { color = vec4(back, 0.0); return; }\n"
    "    float m[8] = float[8](0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0);\n"
    "    float len = (t1 - t0) * length(dir); int count = clamp(int(ceil(len / stride - 0.01)), 1, 2000);\n"
    "    float dt = (t1 - t0) / float(count), dl = len / float(count), left = 1.0; vec3 glass = vec3(0.0);\n"
    "    vec3 inv = 1.0 / size, q = (p0 + dir * (t1 - 0.5 * dt)) * inv, dq = -dir * dt * inv, e = (p0 + dir * (t1 - 0.5 * dt) - part0) / part, de = -dir * dt / part;\n"
    "    float f = 1.0 - cue * (near_t - (t1 - 0.5 * dt)) / (near_t - far_t), df = -cue * dt / (near_t - far_t), top = 1.0 - rim * inv.z;\n"
    "    for (int i = 0; i < count; i++) {\n"
    "        if (n > 0) m[0] = max(m[0], (texture(v0, e).r * look[0].x + look[0].y) * f);\n"
    "        if (n > 1) m[1] = max(m[1], (texture(v1, e).r * look[1].x + look[1].y) * f);\n"
    "        if (n > 2) m[2] = max(m[2], (texture(v2, e).r * look[2].x + look[2].y) * f);\n"
    "        if (n > 3) m[3] = max(m[3], (texture(v3, e).r * look[3].x + look[3].y) * f);\n"
    "        if (n > 4) m[4] = max(m[4], (texture(v4, e).r * look[4].x + look[4].y) * f);\n"
    "        if (n > 5) m[5] = max(m[5], (texture(v5, e).r * look[5].x + look[5].y) * f);\n"
    "        if (n > 6) m[6] = max(m[6], (texture(v6, e).r * look[6].x + look[6].y) * f);\n"
    "        if (n > 7) m[7] = max(m[7], (texture(v7, e).r * look[7].x + look[7].y) * f);\n"
    "        if (wall > 0.0) {\n"
    "            vec4 c = textureLod(walls, q.xy, wall_lod);\n"
    "            if (c.a > 0.004) { float s = 1.0 - exp(-wall_dense * (q.z > top ? 3.5 : 1.0 - 0.75 * q.z) * c.a * dl); glass += left * s * f * c.rgb / c.a; left *= 1.0 - s; }\n"
    "        }\n"
    "        q += dq; e += de; f += df;\n"
    "    }\n"
    "    float tg = -p0.z / dir.z; vec2 g = (p0 + dir * tg).xy;\n"
    "    vec3 sum = back;\n"
    "    if (all(greaterThanEqual(g, box0.xy)) && all(lessThanEqual(g, box1.xy))) sum = texture(ground, g * inv.xy).rgb + ground_color;\n"
    "    sum = mix(sum, sum * left + glass, wall);\n"
    "    for (int k = 0; k < n; k++) {\n"
    "        vec3 c = pow(clamp(m[k], 0.0, 1.0), look[k].z) * rgb[k].rgb;\n"
    "        sum = look[k].w > 0.0 ? min(sum, vec3(1.0)) * (1.0 - look[k].w) + c : sum + c;\n"
    "    }\n"
    "    color = vec4(min(sum, vec3(1.0)), 0.0);\n"
    "}\n";

/* ---- a context without a window of its own to show ---- */
#ifdef _WIN32
static bool context(void) {
    HMODULE lib = LoadLibraryExW(L"opengl32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!lib) { snprintf(C.name, sizeof C.name, "opengl32.dll is not there"); return false; }
    HGLRC (WINAPI *create)(HDC) = (HGLRC (WINAPI *)(HDC))(void *)GetProcAddress(lib, "wglCreateContext");
    BOOL (WINAPI *current)(HDC, HGLRC) = (BOOL (WINAPI *)(HDC, HGLRC))(void *)GetProcAddress(lib, "wglMakeCurrent");
    PROC (WINAPI *find)(LPCSTR) = (PROC (WINAPI *)(LPCSTR))(void *)GetProcAddress(lib, "wglGetProcAddress");
    WNDCLASSW c = { .style = CS_OWNDC, .lpfnWndProc = DefWindowProcW, .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"buddy_3d" };
    RegisterClassW(&c);
    HWND w = CreateWindowExW(0, L"buddy_3d", L"", WS_OVERLAPPED, 0, 0, 16, 16, NULL, NULL, c.hInstance, NULL);      /* never shown */
    HDC dc = w ? GetDC(w) : NULL;
    PIXELFORMATDESCRIPTOR f = { .nSize = sizeof f, .nVersion = 1, .dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL, .iPixelType = PFD_TYPE_RGBA, .cColorBits = 24 };
    int kind = dc ? ChoosePixelFormat(dc, &f) : 0;
    HGLRC rc = create && current && find && kind && SetPixelFormat(dc, kind, &f) ? create(dc) : NULL;
    if (!rc || !current(dc, rc)) { snprintf(C.name, sizeof C.name, "the graphics driver gives no OpenGL"); return false; }
#define LOOK_UP(type, name, args) \
    gl##name = (type (GLAPI *) args)(void *)find("gl" #name); \
    if (!gl##name || (uintptr_t)gl##name <= 3) gl##name = (type (GLAPI *) args)(void *)GetProcAddress(lib, "gl" #name);
    GL_CALLS(LOOK_UP)
    return true;
}
#else
static bool x_refused;
static int x_error(Display *d, XErrorEvent *e) { (void)d; (void)e; x_refused = true; return 0; }
static bool context(void) {
    void *lib = dlopen("libGL.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!lib) { snprintf(C.name, sizeof C.name, "libGL.so.1 is not there"); return false; }
    typedef void *Config;
    void (*(*find)(const u8 *))(void) = (void (*(*)(const u8 *))(void))dlsym(lib, "glXGetProcAddressARB");
    Config *(*choose)(Display *, int, const int *, int *) = (Config *(*)(Display *, int, const int *, int *))dlsym(lib, "glXChooseFBConfig");
    unsigned long (*pbuffer)(Display *, Config, const int *) = (unsigned long (*)(Display *, Config, const int *))dlsym(lib, "glXCreatePbuffer");
    int (*current)(Display *, unsigned long, unsigned long, void *) = (int (*)(Display *, unsigned long, unsigned long, void *))dlsym(lib, "glXMakeContextCurrent");
    int (*exists)(Display *, int *, int *) = (int (*)(Display *, int *, int *))dlsym(lib, "glXQueryExtension");
    Display *x = XOpenDisplay(NULL);
    void *rc = NULL;
    if (x && find && choose && pbuffer && current && exists && exists(x, NULL, NULL)) {
        void *(*create)(Display *, Config, void *, int, const int *) = (void *(*)(Display *, Config, void *, int, const int *))find((const u8 *)"glXCreateContextAttribsARB");
        static const int want[] = { 0x8010 /* drawable type */, 4 /* pbuffer */, 0x8011 /* render type */, 1 /* rgba */, 8, 8, 9, 8, 10, 8, 0 };
        static const int small[] = { 0x8041, 16, 0x8040, 16, 0 }, version[] = { 0x2091, 3, 0x2092, 3, 0x9126, 1 /* core */, 0 };
        XErrorHandler was = XSetErrorHandler(x_error);
        x_refused = false;
        int n = 0;
        Config *found = choose(x, DefaultScreen(x), want, &n);
        if (create && found && n > 0) {
            unsigned long buffer = pbuffer(x, found[0], small);
            rc = create(x, found[0], NULL, 1, version);
            XSync(x, False);
            if (x_refused || !rc || !current(x, buffer, buffer, rc)) rc = NULL;
        }
        if (found) XFree(found);
        XSync(x, False);
        XSetErrorHandler(was);
    }
    if (!rc) { if (x) XCloseDisplay(x); snprintf(C.name, sizeof C.name, "the graphics driver gives no OpenGL 3.3"); return false; }
#define LOOK_UP(type, name, args) gl##name = (type (*) args)find((const u8 *)"gl" #name);
    GL_CALLS(LOOK_UP)
    return true;
}
#endif

static GLuint shader(GLenum kind, const char *text) {
    GLuint s = glCreateShader(kind);
    GLint ok = 0;
    glShaderSource(s, 1, &text, NULL);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char why[1500] = ""; glGetShaderInfoLog(s, sizeof why, NULL, why); log_line("3D view: %s", why); return 0; }
    return s;
}
static bool start(void) {
    if (!context()) return false;
#define PRESENT(type, fn, args) if (!gl##fn) { snprintf(C.name, sizeof C.name, "the OpenGL of the graphics driver is too old"); return false; }
    GL_CALLS(PRESENT)
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR, &major); glGetIntegerv(GL_MINOR, &minor);
    if (major * 10 + minor < 33) { snprintf(C.name, sizeof C.name, "the OpenGL of the graphics driver is too old"); return false; }
    const char *name = (const char *)glGetString(GL_NAME);
    snprintf(C.name, sizeof C.name, "%s", name ? name : "graphics card");
    /* OpenGL that runs on the processor itself: ours is faster at that (view3d.c) */
    static const char *const slow[] = { "llvmpipe", "softpipe", "Software", "SwiftShader", "GDI Generic", "Microsoft Basic" };
    const char *force = getenv("BUDDY_3D");
    for (int i = 0; i < COUNT(slow); i++) if (strstr(C.name, slow[i])) { if (!(force && str_eq(force, "gl"))) return false; C.soft = true; }
    GLuint a = shader(GL_VERTEX_SHADER, VERTEX), b = shader(GL_FRAGMENT_SHADER, PIXEL);
    GLint ok = 0;
    if (!a || !b) return false;
    C.program = glCreateProgram();
    glAttachShader(C.program, a); glAttachShader(C.program, b);
    glLinkProgram(C.program);
    glDeleteShader(a); glDeleteShader(b);
    glGetProgramiv(C.program, GL_LINK_STATUS, &ok);
    if (!ok) { char why[1500] = ""; glGetProgramInfoLog(C.program, sizeof why, NULL, why); log_line("3D view: %s", why); return false; }
    glGenVertexArrays(1, &C.shape);
    glGenFramebuffers(2, C.frame);
    glGetIntegerv(GL_MAX_3D, &C.most);
    while (glGetError()) { }
    return true;
}
bool gl3d_start(void) {
    if (!C.state) {
        const char *force = getenv("BUDDY_3D");
        if (force && str_eq(force, "cpu")) { snprintf(C.name, sizeof C.name, "BUDDY_3D=cpu"); C.state = -1; }
        else C.state = start() ? 1 : -1;
    }
    return C.state > 0;
}
const char *gl3d_name(void) { return C.name; }
int gl3d_most(void) { return C.most; }
double gl3d_free_bytes(void) {
    if (C.soft) return -1;
    GLint kb[4] = { -1, 0, 0, 0 };
    glGetIntegerv(GL_NVX_FREE, kb);
    if (glGetError() || kb[0] <= 0) { kb[0] = -1; glGetIntegerv(GL_ATI_FREE, kb); }
    while (glGetError()) { }
    return kb[0] > 0 ? kb[0] * 1024.0 : -1;
}

static void clamp_to_edge(GLenum kind, GLenum smaller) {
    glTexParameteri(kind, GL_MAG_FILTER, GL_LINEAR); glTexParameteri(kind, GL_MIN_FILTER, (GLint)smaller);
    glTexParameteri(kind, GL_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(kind, GL_WRAP_T, GL_CLAMP_TO_EDGE);
    if (kind == GL_TEXTURE_3D) { glTexParameteri(kind, GL_WRAP_R, GL_CLAMP_TO_EDGE); glTexParameteri(kind, GL_MAX_LEVEL, 0); }
}
bool gl3d_volume(int slot, int d, int h, int w) {
    if (MAX(MAX(d, h), w) > C.most) return false;
    gl3d_volume_free(slot);
    glGenTextures(1, &C.volume[slot]);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_3D, C.volume[slot]);
    clamp_to_edge(GL_TEXTURE_3D, GL_LINEAR);
    glTexImage3D(GL_TEXTURE_3D, 0, GL_R8, w, h, d, 0, GL_RED, GL_UNSIGNED_BYTE, NULL);
    if (glGetError()) { while (glGetError()) { } gl3d_volume_free(slot); return false; }
    C.vd[slot] = d; C.vh[slot] = h; C.vw[slot] = w;
    return true;
}
void gl3d_plane(int slot, int z, const u8 *values) {
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_3D, C.volume[slot]);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexSubImage3D(GL_TEXTURE_3D, 0, 0, 0, z, C.vw[slot], C.vh[slot], 1, GL_RED, GL_UNSIGNED_BYTE, values);
}
void gl3d_volume_free(int slot) { if (C.volume[slot]) glDeleteTextures(1, &C.volume[slot]); C.volume[slot] = 0; }
void gl3d_picture(int which, int w, int h, const u32 *argb) {
    if (!C.picture[which]) glGenTextures(1, &C.picture[which]);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, C.picture[which]);
    clamp_to_edge(GL_TEXTURE_2D, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_ANISOTROPY, 8);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, argb);
    glGenerateMipmap(GL_TEXTURE_2D);
    while (glGetError()) { }
}
void gl3d_forget(void) {
    if (C.state <= 0) return;
    for (int i = 0; i < COUNT(C.volume); i++) gl3d_volume_free(i);
    for (int i = 0; i < 2; i++) if (C.picture[i]) { glDeleteTextures(1, &C.picture[i]); C.picture[i] = 0; }
}

static void set3(const char *name, const float v[3]) { glUniform3fv(glGetUniformLocation(C.program, name), 1, v); }
static void set1(const char *name, float v) { glUniform1f(glGetUniformLocation(C.program, name), v); }
bool gl3d_draw(const Scene *s, double scale, u32 *out) {
    if (C.tw != s->w || C.th != s->h) {
        if (C.target[0]) glDeleteTextures(2, C.target);
        glGenTextures(2, C.target);
        for (int i = 0; i < 2; i++) {
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, C.target[i]);
            clamp_to_edge(GL_TEXTURE_2D, GL_LINEAR);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, s->w, s->h, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, NULL);
            glBindFramebuffer(GL_FRAMEBUFFER, C.frame[i]);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR0, GL_TEXTURE_2D, C.target[i], 0);
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_COMPLETE) { C.tw = 0; return false; }
        }
        C.tw = s->w; C.th = s->h;
    }
    int w = CLAMP((int)(s->w * scale + 0.5), 1, s->w), h = CLAMP((int)(s->h * scale + 0.5), 1, s->h);
    bool small = w < s->w || h < s->h;
    glBindFramebuffer(GL_FRAMEBUFFER, C.frame[small]);
    glViewport(0, 0, w, h);
    glUseProgram(C.program);
    glUniform2f(glGetUniformLocation(C.program, "half_size"), (float)w / 2, (float)h / 2);
    set1("per_pixel", (float)(s->w / (w * s->zoom)));
    set3("o", s->o); set3("ou", s->ou); set3("ov", s->ov); set3("d", s->d); set3("du", s->du); set3("dv", s->dv);
    set3("box0", s->box0); set3("box1", s->box1); set3("size", s->size); set3("part0", s->part0); set3("part", s->part); set3("ground_color", s->ground); set3("back", s->back);
    set1("stride", s->step); set1("near_t", s->near_t); set1("far_t", s->far_t); set1("cue", s->cue);
    set1("wall", s->wall); set1("wall_dense", s->wall_dense); set1("rim", s->rim); set1("wall_lod", s->wall_lod);
    glUniform1i(glGetUniformLocation(C.program, "n"), s->n);
    float look[4 * SCENE_CHANNELS] = {0}, rgb[4 * SCENE_CHANNELS] = {0};
    for (int k = 0; k < SCENE_CHANNELS; k++) {
        char name[3] = { 'v', (char)('0' + k), 0 };
        glUniform1i(glGetUniformLocation(C.program, name), k);
        glActiveTexture(GL_TEXTURE0 + (GLenum)k);
        glBindTexture(GL_TEXTURE_3D, k < s->n ? C.volume[s->ch[k].slot] : 0);
        if (k >= s->n) continue;
        look[4 * k] = s->ch[k].a; look[4 * k + 1] = s->ch[k].b; look[4 * k + 2] = s->ch[k].bend; look[4 * k + 3] = s->ch[k].over;
        for (int i = 0; i < 3; i++) rgb[4 * k + i] = s->ch[k].rgb[i];
    }
    glUniform4fv(glGetUniformLocation(C.program, "look"), SCENE_CHANNELS, look);
    glUniform4fv(glGetUniformLocation(C.program, "rgb"), SCENE_CHANNELS, rgb);
    for (int i = 0; i < 2; i++) {
        glActiveTexture(GL_TEXTURE0 + SCENE_CHANNELS + (GLenum)i);
        glBindTexture(GL_TEXTURE_2D, C.picture[i]);
        glUniform1i(glGetUniformLocation(C.program, i ? "walls" : "ground"), SCENE_CHANNELS + i);
    }
    glBindVertexArray(C.shape);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    if (small) {
        glBindFramebuffer(GL_READ_FB, C.frame[1]); glBindFramebuffer(GL_DRAW_FB, C.frame[0]);
        glBlitFramebuffer(0, 0, w, h, 0, 0, s->w, s->h, GL_COLOR_BIT, GL_LINEAR);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, C.frame[0]);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, s->w, s->h, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, out);
    bool ok = !glGetError();
    while (glGetError()) { }
    return ok;
}
