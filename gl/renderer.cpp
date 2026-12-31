/*
 * tiramidroid renderer: lets the guest's OpenGL ES run on the phone's own driver.
 *
 * Android 13's emulator image does not draw by itself. Its GL libraries pack every
 * call into a stream and send it through the "goldfish pipe". The engine (a separate
 * program) passes each of these streams to this library over a Unix socket. Here the
 * decoders from Google's gfxstream (Apache 2.0, unchanged) unpack the calls and make
 * them again with the phone's driver. This file supplies the part around that:
 * contexts, window surfaces, the buffers that processes share, and the screen.
 *
 * Rows of a shared buffer run from top to bottom, as everywhere in Android.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "gles_v1_decoder.h"
#include "gles_v2_decoder.h"
#include "gfxstream/host/ChecksumCalculatorThreadInfo.h"
#include "gfxstream/host/iostream.h"
#include "renderControl_dec.h"
#include "renderer.h"

#ifdef __ANDROID__
#include <android/log.h>
#include <android/native_window.h>
#define LOG(...) __android_log_print(ANDROID_LOG_INFO, "tiragl", __VA_ARGS__)
#else
#define LOG(...) (fprintf(stderr, "tiragl: " __VA_ARGS__), fputc('\n', stderr))
#endif

#ifndef EGL_NO_CONFIG_KHR
#define EGL_NO_CONFIG_KHR ((EGLConfig)0)
#endif

namespace gfxstream { namespace host { namespace gl {
// what the decoders call when the driver lacks a function
void gles2_unimplemented() {}
void gles1_unimplemented() {}
}}}

namespace {

using gfxstream::host::gl::GLESv1Decoder;
using gfxstream::host::gl::GLESv2Decoder;

/* ------------------------------------------------------------ driver */
EGLDisplay dpy;
EGLConfig mainConfig;                   // RGBA8888 with depth and stencil
bool noConfig;                          // contexts work with every config
bool surfaceless;
EGLContext rootCtx = EGL_NO_CONTEXT;    // all our own contexts share with it
int esMinor;
std::string glVendor, glRenderer, glVersion, glExtensions;
void *libGL2, *libGL1;

PFNEGLCREATEIMAGEKHRPROC pCreateImage;
PFNEGLDESTROYIMAGEKHRPROC pDestroyImage;
PFNEGLCREATESYNCKHRPROC pCreateSync;
PFNEGLDESTROYSYNCKHRPROC pDestroySync;
PFNEGLWAITSYNCKHRPROC pWaitSync;
PFNEGLCLIENTWAITSYNCKHRPROC pClientWaitSync;
PFNGLEGLIMAGETARGETTEXTURE2DOESPROC pImageTexture;
PFNGLEGLIMAGETARGETRENDERBUFFERSTORAGEOESPROC pImageRenderbuffer;

struct Screen { int w, h, dpi, fps; } scr;

void* proc2(const char* n, void*) {
    // gfxstream's own additions: some drivers hand out an address for any name they are asked for
    if (strstr(n, "WithDataSize")) return (void*)gfxstream::host::gl::gles2_unimplemented;
    void* p = dlsym(libGL2, n);
    if (!p) p = (void*)eglGetProcAddress(n);
    return p ? p : (void*)gfxstream::host::gl::gles2_unimplemented;
}

void* proc1(const char* n, void*) {
    if (strstr(n, "WithDataSize")) return (void*)gfxstream::host::gl::gles1_unimplemented;
    void* p = libGL1 ? dlsym(libGL1, n) : nullptr;
    if (!p) p = (void*)eglGetProcAddress(n);
    return p ? p : (void*)gfxstream::host::gl::gles1_unimplemented;
}

bool has(const std::string& list, const char* name) {
    size_t l = strlen(name);
    for (size_t p = 0; (p = list.find(name, p)) != std::string::npos; p += l)
        if ((!p || list[p - 1] == ' ') && (p + l == list.size() || list[p + l] == ' ')) return true;
    return false;
}

/* ----------------------------------------------------------- objects */
struct Sync {
    EGLSyncKHR s;
    explicit Sync(EGLSyncKHR x) : s(x) {}
    ~Sync() { if (s != EGL_NO_SYNC_KHR) pDestroySync(dpy, s); }
};

struct Trash {                          // textures wait for a thread that has a context
    std::mutex m;
    std::vector<GLuint> tex;
} trash;

struct Buffer {                         // gralloc buffer
    uint32_t id;
    int w, h;
    GLenum internal, format, type;
    GLuint tex = 0;
    EGLImageKHR image = EGL_NO_IMAGE_KHR;
    std::mutex m;
    std::shared_ptr<Sync> fence;        // last drawing into it
    bool counted = false;
    int opens = 1;
    ~Buffer() {
        if (image != EGL_NO_IMAGE_KHR) pDestroyImage(dpy, image);
        if (tex) { std::lock_guard<std::mutex> l(trash.m); trash.tex.push_back(tex); }
    }
    void drawn() {
        std::shared_ptr<Sync> f;
        if (pCreateSync) f = std::make_shared<Sync>(pCreateSync(dpy, EGL_SYNC_FENCE_KHR, nullptr));
        glFlush();
        std::lock_guard<std::mutex> l(m);
        fence = f;
    }
    void wait() {
        std::shared_ptr<Sync> f;
        { std::lock_guard<std::mutex> l(m); f = fence; }
        if (!f || f->s == EGL_NO_SYNC_KHR) return;
        if (pWaitSync) pWaitSync(dpy, f->s, 0);
        else pClientWaitSync(dpy, f->s, 0, 1000000000);
    }
};

struct Context {
    EGLContext c;
    int version;
    GLDecoderContextData d1, d2;
    ~Context() { eglDestroyContext(dpy, c); }
};

struct Surface {
    EGLConfig cfg;
    int w, h;
    EGLSurface s = EGL_NO_SURFACE;
    std::shared_ptr<Buffer> buf;
    bool resize(int nw, int nh) {
        if (s != EGL_NO_SURFACE && nw == w && nh == h) return false;
        EGLint a[] = {EGL_WIDTH, nw, EGL_HEIGHT, nh, EGL_NONE};
        EGLSurface n = eglCreatePbufferSurface(dpy, cfg, a);
        if (n == EGL_NO_SURFACE) { LOG("pbuffer %dx%d: %x", nw, nh, eglGetError()); return false; }
        if (s != EGL_NO_SURFACE) eglDestroySurface(dpy, s);
        s = n; w = nw; h = nh;
        return true;
    }
    ~Surface() { if (s != EGL_NO_SURFACE) eglDestroySurface(dpy, s); }
};

std::mutex objLock;
uint32_t nextId = 1;
std::map<uint32_t, std::shared_ptr<Buffer>> buffers;
std::map<uint32_t, std::shared_ptr<Context>> contexts;
std::map<uint32_t, std::shared_ptr<Surface>> surfaces;
std::map<uint32_t, EGLImageKHR> images;
std::map<uint64_t, std::set<uint32_t>> owned;   // by guest process
std::atomic<uint64_t> nextPuid{1};

template <class T> std::shared_ptr<T> find(std::map<uint32_t, std::shared_ptr<T>>& m, uint32_t id) {
    std::lock_guard<std::mutex> l(objLock);
    auto i = m.find(id);
    return i == m.end() ? nullptr : i->second;
}

/* ------------------------------------------------------- per thread */
struct Thread {
    std::shared_ptr<Context> ctx;
    std::shared_ptr<Surface> draw, read;
    uint64_t puid = 0;
    GLESv1Decoder d1;
    GLESv2Decoder d2;
    gfxstream::renderControl_decoder_context_t rc;
    EGLContext own = EGL_NO_CONTEXT;    // our helper context
    EGLSurface tiny = EGL_NO_SURFACE;
    GLuint fbo = 0;
    bool ownCurrent = false;

    void restore() {
        if (!ctx) return;
        if (!eglMakeCurrent(dpy, draw ? draw->s : EGL_NO_SURFACE, read ? read->s : EGL_NO_SURFACE, ctx->c))
            LOG("restore: %x", eglGetError());
        ownCurrent = false;
    }
};
thread_local Thread* th;

EGLContext makeContext(EGLContext share, int major, int minor) {
    EGLint a[] = {EGL_CONTEXT_CLIENT_VERSION, major, minor ? EGL_CONTEXT_MINOR_VERSION_KHR : EGL_NONE, minor, EGL_NONE};
    return eglCreateContext(dpy, noConfig ? EGL_NO_CONFIG_KHR : mainConfig, share, a);
}

/** Makes this thread's helper context current while it lives, then the guest's again. */
struct Own {
    bool ok;
    explicit Own(EGLSurface s = EGL_NO_SURFACE) {
        if (th->own == EGL_NO_CONTEXT) {
            th->own = makeContext(rootCtx, 3, 0);
            EGLint a[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
            if (!surfaceless) th->tiny = eglCreatePbufferSurface(dpy, mainConfig, a);
        }
        ok = true;
        if (s != EGL_NO_SURFACE || !th->ownCurrent) {
            EGLSurface u = s != EGL_NO_SURFACE ? s : th->tiny;
            ok = eglMakeCurrent(dpy, u, u, th->own);
            if (!ok) LOG("helper context: %x", eglGetError());
            th->ownCurrent = ok && s == EGL_NO_SURFACE;
        }
        if (ok && !th->fbo) {
            glGenFramebuffers(1, &th->fbo);
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glDisable(GL_DITHER);
        }
        std::vector<GLuint> t;
        { std::lock_guard<std::mutex> l(trash.m); t.swap(trash.tex); }
        if (ok && !t.empty()) glDeleteTextures(t.size(), t.data());
    }
    ~Own() { th->restore(); }
};

/* ----------------------------------------------------------- configs */
const EGLint kAttribs[] = {
    EGL_DEPTH_SIZE, EGL_STENCIL_SIZE, EGL_RENDERABLE_TYPE, EGL_SURFACE_TYPE, EGL_CONFIG_ID, EGL_BUFFER_SIZE,
    EGL_ALPHA_SIZE, EGL_BLUE_SIZE, EGL_GREEN_SIZE, EGL_RED_SIZE, EGL_CONFIG_CAVEAT, EGL_LEVEL,
    EGL_MAX_PBUFFER_HEIGHT, EGL_MAX_PBUFFER_PIXELS, EGL_MAX_PBUFFER_WIDTH, EGL_NATIVE_RENDERABLE,
    EGL_NATIVE_VISUAL_ID, EGL_NATIVE_VISUAL_TYPE, 0x3030 /* preserved resources */, EGL_SAMPLES, EGL_SAMPLE_BUFFERS,
    EGL_TRANSPARENT_TYPE, EGL_TRANSPARENT_BLUE_VALUE, EGL_TRANSPARENT_GREEN_VALUE, EGL_TRANSPARENT_RED_VALUE,
    EGL_BIND_TO_TEXTURE_RGB, EGL_BIND_TO_TEXTURE_RGBA, EGL_MIN_SWAP_INTERVAL, EGL_MAX_SWAP_INTERVAL,
    EGL_LUMINANCE_SIZE, EGL_ALPHA_MASK_SIZE, EGL_COLOR_BUFFER_TYPE, EGL_RECORDABLE_ANDROID, EGL_CONFORMANT};
constexpr int kN = sizeof(kAttribs) / sizeof(kAttribs[0]);
struct Config { EGLConfig c; EGLint v[kN]; };
std::vector<Config> configs;

EGLint attr(EGLConfig c, EGLint a) { EGLint v = 0; eglGetConfigAttrib(dpy, c, a, &v); return v; }

void listConfigs() {
    EGLint n = 0;
    eglGetConfigs(dpy, nullptr, 0, &n);
    std::vector<EGLConfig> all(n);
    eglGetConfigs(dpy, all.data(), n, &n);
    std::set<uint64_t> seen;
    for (EGLConfig c : all) {
        EGLint r = attr(c, EGL_RED_SIZE), g = attr(c, EGL_GREEN_SIZE), b = attr(c, EGL_BLUE_SIZE), a = attr(c, EGL_ALPHA_SIZE);
        bool ok = (r == 8 && g == 8 && b == 8 && (a == 8 || !a)) || (r == 5 && g == 6 && b == 5 && !a);
        if (!ok || attr(c, EGL_SAMPLES) > 0 || !(attr(c, EGL_SURFACE_TYPE) & EGL_PBUFFER_BIT) ||
            !(attr(c, EGL_RENDERABLE_TYPE) & EGL_OPENGL_ES2_BIT) || attr(c, EGL_COLOR_BUFFER_TYPE) != EGL_RGB_BUFFER) continue;
        // one of each kind is enough
        uint64_t key = (uint64_t)r << 40 | (uint64_t)a << 32 | (uint64_t)attr(c, EGL_DEPTH_SIZE) << 16 | attr(c, EGL_STENCIL_SIZE);
        if (!seen.insert(key).second) continue;
        Config k{c, {}};
        for (int i = 0; i < kN; i++) {
            k.v[i] = attr(c, kAttribs[i]);
            if (kAttribs[i] == EGL_SURFACE_TYPE) k.v[i] = (k.v[i] & ~0x400) | EGL_WINDOW_BIT | EGL_PBUFFER_BIT;
            if (kAttribs[i] == EGL_CONFIG_CAVEAT) k.v[i] = EGL_NONE;
            if (kAttribs[i] == EGL_RECORDABLE_ANDROID) k.v[i] = 1;
        }
        configs.push_back(k);
    }
    eglGetError();
}

EGLint rcGetNumConfigs(uint32_t* n) { *n = kN; return configs.size(); }

EGLint rcGetConfigs(uint32_t size, GLuint* out) {
    uint32_t need = (configs.size() + 1) * kN * 4;
    if (!out || size < need) return -(EGLint)need;
    memcpy(out, kAttribs, kN * 4);
    for (size_t i = 0; i < configs.size(); i++) memcpy(out + (i + 1) * kN, configs[i].v, kN * 4);
    return configs.size();
}

EGLint rcChooseConfig(EGLint* a, uint32_t size, uint32_t* out, uint32_t max) {
    std::vector<EGLint> q;
    bool type = false;
    for (uint32_t i = 0; a && size && i + 1 < size / 4 && a[i] != EGL_NONE; i += 2) {
        EGLint k = a[i], v = a[i + 1];
        if (k == EGL_SURFACE_TYPE) { type = true; v = EGL_PBUFFER_BIT; }
        if (k == EGL_RECORDABLE_ANDROID || k == EGL_FRAMEBUFFER_TARGET_ANDROID || k == EGL_NATIVE_VISUAL_ID) continue;
        if (k == 0x3339 /* color component type */ && v == 0x333A /* fixed */) continue;
        if (k == EGL_CONFIG_CAVEAT) continue;
        q.push_back(k);
        q.push_back(v);
    }
    if (!type) { q.push_back(EGL_SURFACE_TYPE); q.push_back(EGL_PBUFFER_BIT); }
    q.push_back(EGL_NONE);
    EGLint n = 0;
    if (!eglChooseConfig(dpy, q.data(), nullptr, 0, &n)) return -eglGetError();
    std::vector<EGLConfig> r(n);
    eglChooseConfig(dpy, q.data(), r.data(), n, &n);
    uint32_t found = 0;
    for (int i = 0; i < n; i++)
        for (size_t k = 0; k < configs.size(); k++)
            if (configs[k].c == r[i]) {
                if (out && max) { if (found >= max) return found; out[found] = k; }
                found++;
            }
    return found;
}

/* ----------------------------------------------------------- strings */
EGLint reply(const std::string& s, void* out, EGLint size) {
    EGLint n = s.size() + 1;
    if (!out || size < n) return -n;
    memcpy(out, s.c_str(), n);
    return n;
}

GLint rcGetRendererVersion() { return 1; }
EGLint rcGetEGLVersion(EGLint* a, EGLint* b) { *a = 1; *b = 4; return EGL_TRUE; }

EGLint rcQueryEGLString(EGLenum name, void* out, EGLint size) {
    switch (name) {
        case EGL_VENDOR: return reply("tiramidroid", out, size);
        case EGL_VERSION: return reply("1.4", out, size);
        case EGL_CLIENT_APIS: return reply("OpenGL_ES", out, size);
        case EGL_EXTENSIONS: return reply("EGL_KHR_create_context ", out, size);
    }
    return 0;
}

EGLint rcGetGLString(EGLenum name, void* out, EGLint size) {
    switch (name) {
        case GL_VENDOR: return reply(glVendor, out, size);
        case GL_RENDERER: return reply(glRenderer, out, size);
        case GL_VERSION: return reply("OpenGL ES 3.0 (" + glVersion + ")", out, size);
        case GL_SHADING_LANGUAGE_VERSION: return reply("OpenGL ES GLSL ES 3.00", out, size);
        case GL_EXTENSIONS: return reply(glExtensions, out, size);
    }
    return 0;
}

int rcGetHostExtensionsString(uint32_t size, void* out) { return reply(glExtensions, out, size); }

void makeExtensions(const std::string& host) {
    static const char* const pass[] = {
        "GL_OES_EGL_image", "GL_OES_EGL_image_external", "GL_OES_depth24", "GL_OES_depth32", "GL_OES_depth_texture",
        "GL_OES_element_index_uint", "GL_OES_texture_float", "GL_OES_texture_float_linear", "GL_OES_texture_half_float",
        "GL_OES_texture_half_float_linear", "GL_OES_packed_depth_stencil", "GL_OES_rgb8_rgba8",
        "GL_OES_standard_derivatives", "GL_OES_texture_npot", "GL_OES_vertex_half_float",
        "GL_OES_compressed_ETC1_RGB8_texture", "GL_EXT_color_buffer_half_float", "GL_EXT_color_buffer_float",
        "GL_EXT_texture_format_BGRA8888", "GL_APPLE_texture_format_BGRA8888", "GL_KHR_texture_compression_astc_ldr",
        "GL_EXT_shader_texture_lod", "GL_OES_vertex_array_object"};
    std::string e;
    for (const char* p : pass) if (has(host, p)) e += std::string(p) + " ";
    // the guest rewrites external samplers to ordinary ones, so this needs nothing from the driver
    for (const char* p : {"GL_OES_EGL_image_external", "GL_OES_EGL_image_external_essl3", "GL_OES_vertex_array_object"})
        if (!has(e, p)) e += std::string(p) + " ";
    e += "ANDROID_EMU_sync_buffer_data ANDROID_EMU_host_composition_v1 ANDROID_EMU_host_composition_v2 ANDROID_EMU_has_shared_slots_host_memory_allocator ANDROID_EMU_gles_max_version_3_0 ";
    glExtensions = e;
}

EGLint rcGetFBParam(EGLint p) {
    switch (p) {
        case 1: return scr.w;
        case 2: return scr.h;
        case 3: case 4: return scr.dpi;
        case 5: return scr.fps;
        case 6: case 7: return 1;
    }
    return 0;
}
int rcGetFBDisplayConfigsCount() { return 1; }
int rcGetFBDisplayConfigsParam(int, EGLint p) { return rcGetFBParam(p); }
int rcGetFBDisplayActiveConfig() { return 0; }

/* ----------------------------------------------- contexts and windows */
uint32_t rcCreateContext(uint32_t config, uint32_t share, uint32_t version) {
    auto s = find(contexts, share);
    auto c = std::make_shared<Context>();
    c->version = version;
    c->c = makeContext(s ? s->c : EGL_NO_CONTEXT, version <= 1 ? 1 : version == 2 ? 2 : 3, 0);
    if (c->c == EGL_NO_CONTEXT) { LOG("context version %u: %x", version, eglGetError()); return 0; }
    std::lock_guard<std::mutex> l(objLock);
    contexts[nextId] = c;
    owned[th->puid].insert(nextId);
    return nextId++;
}

void rcDestroyContext(uint32_t id) {
    std::shared_ptr<Context> c;
    std::lock_guard<std::mutex> l(objLock);
    auto i = contexts.find(id);
    if (i != contexts.end()) { c = i->second; contexts.erase(i); }
}

uint32_t rcCreateWindowSurface(uint32_t config, uint32_t w, uint32_t h) {
    if (config >= configs.size() || !w || !h || w > 16384 || h > 16384) return 0;
    auto s = std::make_shared<Surface>();
    s->cfg = configs[config].c;
    s->w = s->h = 0;
    if (!s->resize(w, h)) return 0;
    std::lock_guard<std::mutex> l(objLock);
    surfaces[nextId] = s;
    owned[th->puid].insert(nextId);
    return nextId++;
}

void rcDestroyWindowSurface(uint32_t id) {
    std::shared_ptr<Surface> s;
    std::lock_guard<std::mutex> l(objLock);
    auto i = surfaces.find(id);
    if (i != surfaces.end()) { s = i->second; surfaces.erase(i); }
}

void rcSetWindowColorBuffer(uint32_t sid, uint32_t bid) {
    auto s = find(surfaces, sid);
    if (!s) return;
    auto b = find(buffers, bid);
    if (b && (b->w != s->w || b->h != s->h)) {
        bool cur = th->ctx && (th->draw == s || th->read == s);
        EGLSurface old = s->s;
        if (s->resize(b->w, b->h) && cur && old != s->s) th->restore();
    }
    s->buf = b;
}

int rcFlushWindowColorBuffer(uint32_t sid) {
    auto s = find(surfaces, sid);
    if (!s || !s->buf) return -1;
    auto b = s->buf;
    Own o(s->s);
    if (!o.ok) return -1;
    b->wait();
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, th->fbo);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, b->tex, 0);
    // GL's first row is the lowest one, Android's the highest
    glBlitFramebuffer(0, 0, b->w, b->h, 0, b->h, b->w, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    b->drawn();
    return 0;
}
void rcFlushWindowColorBufferAsync(uint32_t s) { rcFlushWindowColorBuffer(s); }
void rcFlushWindowColorBufferAsyncWithFrameNumber(uint32_t s, uint32_t) { rcFlushWindowColorBuffer(s); }

EGLint rcMakeCurrent(uint32_t cid, uint32_t did, uint32_t rid) {
    auto c = find(contexts, cid);
    if (!c) {
        th->ctx = nullptr;
        th->draw = th->read = nullptr;
        th->ownCurrent = false;
        eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        return cid ? EGL_FALSE : EGL_TRUE;
    }
    auto d = find(surfaces, did), r = find(surfaces, rid);
    EGLSurface ds = d ? d->s : th->tiny, rs = r ? r->s : th->tiny;
    if (!eglMakeCurrent(dpy, ds, rs, c->c)) {
        LOG("make current: %x", eglGetError());
        th->restore();
        return EGL_FALSE;
    }
    th->ownCurrent = false;
    th->ctx = c;
    th->draw = d;
    th->read = r;
    if (c->version <= 1) th->d1.setContextData(&c->d1);
    else th->d2.setContextData(&c->d2);
    return EGL_TRUE;
}
void rcMakeCurrentAsync(uint32_t c, uint32_t d, uint32_t r) { rcMakeCurrent(c, d, r); }

/* ----------------------------------------------------------- buffers */
uint32_t addBuffer(uint32_t w, uint32_t h, GLenum f, uint32_t want) {
    if (!w || !h || w > 16384 || h > 16384) return 0;
    auto b = std::make_shared<Buffer>();
    b->w = w;
    b->h = h;
    b->internal = GL_RGBA8;
    b->format = GL_RGBA;
    b->type = GL_UNSIGNED_BYTE;
    if (f == GL_RGBA16F) { b->internal = GL_RGBA16F; b->type = GL_HALF_FLOAT; }
    else if (f == GL_RGB10_A2 || f == GL_UNSIGNED_INT_10_10_10_2_OES) { b->internal = GL_RGB10_A2; b->type = GL_UNSIGNED_INT_2_10_10_10_REV; }
    else if (f == GL_R8 || f == GL_RED) { b->internal = GL_R8; b->format = GL_RED; }
    {
        Own o;
        if (!o.ok) return 0;
        glGenTextures(1, &b->tex);
        glBindTexture(GL_TEXTURE_2D, b->tex);
        glTexImage2D(GL_TEXTURE_2D, 0, b->internal, w, h, 0, b->format, b->type, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        // new buffers start black and transparent, never with somebody else's old picture
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, th->fbo);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, b->tex, 0);
        if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) glClear(GL_COLOR_BUFFER_BIT);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
        EGLint a[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
        b->image = pCreateImage(dpy, th->own, EGL_GL_TEXTURE_2D_KHR, (EGLClientBuffer)(uintptr_t)b->tex, a);
        if (b->image == EGL_NO_IMAGE_KHR) LOG("image %ux%u: %x", w, h, eglGetError());
        b->drawn();
    }
    std::lock_guard<std::mutex> l(objLock);
    b->id = want ? want : nextId++;
    buffers[b->id] = b;
    return b->id;
}

uint32_t rcCreateColorBuffer(uint32_t w, uint32_t h, GLenum f) { return addBuffer(w, h, f, 0); }
uint32_t rcCreateColorBufferDMA(uint32_t w, uint32_t h, GLenum f, int) { return addBuffer(w, h, f, 0); }
void rcCreateColorBufferWithHandle(uint32_t w, uint32_t h, GLenum f, uint32_t id) { addBuffer(w, h, f, id); }

int rcOpenColorBuffer2(uint32_t id) {
    std::lock_guard<std::mutex> l(objLock);
    auto i = buffers.find(id);
    if (i == buffers.end()) return -1;
    i->second->opens++;
    return 0;
}
void rcOpenColorBuffer(uint32_t id) { rcOpenColorBuffer2(id); }

void rcCloseColorBuffer(uint32_t id) {
    std::shared_ptr<Buffer> b;
    std::lock_guard<std::mutex> l(objLock);
    auto i = buffers.find(id);
    // buffers with a "refcount" pipe live exactly as long as that pipe
    if (i == buffers.end() || i->second->counted || --i->second->opens > 0) return;
    b = i->second;
    buffers.erase(i);
}

void rcBindTexture(uint32_t id) {
    auto b = find(buffers, id);
    if (!b || !th->ctx) return;
    b->wait();
    pImageTexture(GL_TEXTURE_2D, (GLeglImageOES)b->image);
}

void rcBindRenderbuffer(uint32_t id) {
    auto b = find(buffers, id);
    if (!b || !th->ctx) return;
    b->wait();
    pImageRenderbuffer(GL_RENDERBUFFER, (GLeglImageOES)b->image);
}

EGLint rcColorBufferCacheFlush(uint32_t, EGLint, int) { return 0; }

int bytesPer(GLenum f, GLenum t) {
    if (t == GL_UNSIGNED_SHORT_5_6_5 || t == GL_UNSIGNED_SHORT_4_4_4_4 || t == GL_UNSIGNED_SHORT_5_5_5_1) return 2;
    if (t == GL_UNSIGNED_INT_2_10_10_10_REV) return 4;
    int n = f == GL_RGBA || f == GL_BGRA_EXT ? 4 : f == GL_RGB ? 3 : f == GL_RG || f == GL_LUMINANCE_ALPHA ? 2 : 1;
    return t == GL_HALF_FLOAT || t == GL_HALF_FLOAT_OES ? 2 * n : t == GL_FLOAT ? 4 * n : n;
}

void readBuffer(uint32_t id, int x, int y, int w, int h, GLenum f, GLenum t, uint8_t* out, size_t size) {
    auto b = find(buffers, id);
    int bpp = bytesPer(f, t);
    if (!b || !out || x < 0 || y < 0 || w <= 0 || h <= 0 || x + (int64_t)w > b->w || y + (int64_t)h > b->h ||
        (uint64_t)w * h * bpp > size) return;
    Own o;
    if (!o.ok) return;
    b->wait();
    glBindFramebuffer(GL_READ_FRAMEBUFFER, th->fbo);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, b->tex, 0);
    if (b->type != GL_UNSIGNED_BYTE || (f == GL_RGBA && t == GL_UNSIGNED_BYTE)) {
        glReadPixels(x, y, w, h, GL_RGBA, b->type == GL_UNSIGNED_BYTE ? t : b->type, out);
    } else {
        std::vector<uint8_t> v((size_t)w * h * 4);
        glReadPixels(x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, v.data());
        const uint8_t* s = v.data();
        for (size_t i = 0, n = (size_t)w * h; i < n; i++, s += 4, out += bpp) {
            if (t == GL_UNSIGNED_SHORT_5_6_5) { uint16_t p = (s[0] >> 3) << 11 | (s[1] >> 2) << 5 | s[2] >> 3; memcpy(out, &p, 2); }
            else if (f == GL_BGRA_EXT) { out[0] = s[2]; out[1] = s[1]; out[2] = s[0]; out[3] = s[3]; }
            else memcpy(out, s, bpp);
        }
    }
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
}

void rcReadColorBuffer(uint32_t id, GLint x, GLint y, GLint w, GLint h, GLenum f, GLenum t, void* p, uint32_t size) {
    readBuffer(id, x, y, w, h, f, t, (uint8_t*)p, size);
}
int rcReadColorBufferDMA(uint32_t id, GLint x, GLint y, GLint w, GLint h, GLenum f, GLenum t, void* p, uint32_t size) {
    readBuffer(id, x, y, w, h, f, t, (uint8_t*)p, size);
    return 0;
}

int rcUpdateColorBuffer(uint32_t id, GLint x, GLint y, GLint w, GLint h, GLenum f, GLenum t, void* p) {
    auto b = find(buffers, id);
    if (!b || !p || x < 0 || y < 0 || w <= 0 || h <= 0 || x + (int64_t)w > b->w || y + (int64_t)h > b->h) return -1;
    std::vector<uint8_t> v;
    if (b->internal == GL_RGBA8 && !(f == GL_RGBA && t == GL_UNSIGNED_BYTE)) {
        int bpp = bytesPer(f, t);
        const uint8_t* s = (const uint8_t*)p;
        v.resize((size_t)w * h * 4);
        uint8_t* d = v.data();
        for (size_t i = 0, n = (size_t)w * h; i < n; i++, s += bpp, d += 4) {
            if (t == GL_UNSIGNED_SHORT_5_6_5) {
                uint16_t q; memcpy(&q, s, 2);
                int r = q >> 11, g = q >> 5 & 63, u = q & 31;
                d[0] = r << 3 | r >> 2; d[1] = g << 2 | g >> 4; d[2] = u << 3 | u >> 2; d[3] = 255;
            } else if (f == GL_BGRA_EXT) { d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = s[3]; }
            else if (bpp == 3) { d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = 255; }
            else { d[0] = d[1] = d[2] = s[0]; d[3] = 255; }
        }
        p = v.data();
    }
    Own o;
    if (!o.ok) return -1;
    b->wait();
    glBindTexture(GL_TEXTURE_2D, b->tex);
    glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, b->format, b->type, p);
    b->drawn();
    return 0;
}
int rcUpdateColorBufferDMA(uint32_t id, GLint x, GLint y, GLint w, GLint h, GLenum f, GLenum t, void* p, uint32_t size) {
    if ((uint64_t)(w > 0 ? w : 0) * (h > 0 ? h : 0) * bytesPer(f, t) > size) return -1;
    return rcUpdateColorBuffer(id, x, y, w, h, f, t, p);
}

uint32_t rcCreateClientImage(uint32_t cid, EGLenum target, GLuint tex) {
    auto c = find(contexts, cid);
    EGLImageKHR i = pCreateImage(dpy, c ? c->c : EGL_NO_CONTEXT, target, (EGLClientBuffer)(uintptr_t)tex, nullptr);
    if (i == EGL_NO_IMAGE_KHR) return 0;
    std::lock_guard<std::mutex> l(objLock);
    images[nextId] = i;
    return nextId++;
}
int rcDestroyClientImage(uint32_t id) {
    std::lock_guard<std::mutex> l(objLock);
    auto i = images.find(id);
    if (i == images.end()) return EGL_FALSE;
    pDestroyImage(dpy, i->second);
    images.erase(i);
    return EGL_TRUE;
}

/* ------------------------------------------------------- composition */
/* The guest's hardware composer hands its layers over as they are; the layout is gfxstream's hwc2.h. */
struct Layer {
    uint32_t buffer, mode;              // 2 = picture, 3 = one color
    int32_t left, top, right, bottom;   // on the screen
    float cl, ct, cr, cb;               // part of the picture
    int32_t blend;                      // 1 none, 2 premultiplied, 3 coverage
    float alpha;
    uint8_t color[4];
    uint32_t transform;                 // 1 flip h, 2 flip v, then 4 a quarter turn clockwise
};
static_assert(sizeof(Layer) == 56);

GLuint shader(GLenum t, const char* s) {
    GLuint x = glCreateShader(t);
    glShaderSource(x, 1, &s, nullptr);
    glCompileShader(x);
    GLint ok = 0;
    glGetShaderiv(x, GL_COMPILE_STATUS, &ok);
    if (!ok) { char m[400] = ""; glGetShaderInfoLog(x, sizeof(m), nullptr, m); LOG("shader: %s", m); }
    return x;
}

GLuint layerProgram() {                 // shared by all helper contexts
    static GLuint p = [] {
        GLuint q = glCreateProgram();
        glAttachShader(q, shader(GL_VERTEX_SHADER,
            "#version 300 es\nuniform vec4 r,c;uniform int t;out vec2 u;void main(){"
            "vec2 p=vec2(gl_VertexID&1,gl_VertexID>>1);vec2 s=p;"
            "if((t&4)!=0)s=vec2(p.y,1.0-p.x);if((t&1)!=0)s.x=1.0-s.x;if((t&2)!=0)s.y=1.0-s.y;"
            "u=mix(c.xy,c.zw,s);gl_Position=vec4(mix(r.xy,r.zw,p),0,1);}"));
        glAttachShader(q, shader(GL_FRAGMENT_SHADER,
            "#version 300 es\nprecision highp float;in vec2 u;uniform sampler2D s;uniform vec4 k;uniform float a;"
            "uniform int m;out vec4 o;void main(){vec4 x=m==3?k:texture(s,u);if((m&1024)!=0)x=vec4(texture(s,u).rgb,1);"
            "o=x;o.a*=a;if((m&2048)!=0)o.rgb*=a;}"));
        glLinkProgram(q);
        glFlush();
        return q;
    }();
    return p;
}

void rcFBPost(uint32_t id);

int compose(uint32_t size, const void* data, bool post) {
    const uint32_t* h = (const uint32_t*)data;
    if (size < 16) return -1;
    uint32_t head = h[0] == 2 ? 4 : 3, target = h[head - 2], n = h[head - 1];
    if (n > 256 || size < head * 4 + n * sizeof(Layer)) return -1;
    auto t = find(buffers, target);
    if (!t) return -1;
    {
        Own o;
        if (!o.ok) return -1;
        t->wait();
        glBindFramebuffer(GL_FRAMEBUFFER, th->fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->tex, 0);
        glViewport(0, 0, t->w, t->h);
        glClear(GL_COLOR_BUFFER_BIT);
        GLuint p = layerProgram();
        glUseProgram(p);
        GLint ur = glGetUniformLocation(p, "r"), uc = glGetUniformLocation(p, "c"), ut = glGetUniformLocation(p, "t"),
              uk = glGetUniformLocation(p, "k"), ua = glGetUniformLocation(p, "a"), um = glGetUniformLocation(p, "m");
        for (uint32_t i = 0; i < n; i++) {
            Layer l;
            memcpy(&l, (const uint8_t*)data + head * 4 + i * sizeof(Layer), sizeof(l));
            std::shared_ptr<Buffer> b;
            int mode = 3;
            if (l.mode == 2) {
                b = find(buffers, l.buffer);
                if (!b) continue;
                b->wait();
                glBindTexture(GL_TEXTURE_2D, b->tex);
                glUniform4f(uc, l.cl / b->w, l.ct / b->h, l.cr / b->w, l.cb / b->h);
                mode = l.blend == 1 ? 1024 : l.blend == 2 ? 2048 : 0;
            } else if (l.mode == 3) {
                // colors come unmultiplied
                float a = l.color[3] / 255.f;
                glUniform4f(uk, l.color[0] / 255.f, l.color[1] / 255.f, l.color[2] / 255.f, a);
                l.blend = 3;
            } else continue;
            glUniform1i(um, mode);
            glUniform1f(ua, l.alpha);
            glUniform1i(ut, l.transform & 7);
            glUniform4f(ur, 2.f * l.left / t->w - 1, 2.f * l.top / t->h - 1, 2.f * l.right / t->w - 1, 2.f * l.bottom / t->h - 1);
            glEnable(GL_BLEND);
            if (l.blend == 3) glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            else glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        }
        glDisable(GL_BLEND);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
        t->drawn();
    }
    if (post) rcFBPost(target);
    return 0;
}
GLint rcCompose(uint32_t n, void* b) { return compose(n, b, true); }
void rcComposeAsync(uint32_t n, void* b) { compose(n, b, true); }
GLint rcComposeWithoutPost(uint32_t n, void* b) { return compose(n, b, false); }
void rcComposeAsyncWithoutPost(uint32_t n, void* b) { compose(n, b, false); }

/* ------------------------------------------------------------ screen */
std::mutex postLock;
std::condition_variable postCond;
std::shared_ptr<Buffer> shown;
uint32_t frame;
bool windowChanged, quitting;
ANativeWindow* window;

void rcFBPost(uint32_t id) {
    auto b = find(buffers, id);
    if (!b) return;
    glFlush();                          // what the compositor drew, before another thread reads it
    std::lock_guard<std::mutex> l(postLock);
    shown = b;
    frame++;
    postCond.notify_all();
}

void rcFBSetSwapInterval(EGLint) {}
int rcCreateDisplay(uint32_t* id) { *id = 0; return 0; }
int rcCreateDisplayById(uint32_t d) { return d ? -1 : 0; }
int rcDestroyDisplay(uint32_t) { return 0; }
int rcSetDisplayColorBuffer(uint32_t d, uint32_t b) { if (d) return -1; rcFBPost(b); return 0; }
int rcGetDisplayColorBuffer(uint32_t, uint32_t* b) { *b = 0; return -1; }
int rcGetColorBufferDisplay(uint32_t, uint32_t* d) { *d = 0; return -1; }
int rcGetDisplayPose(uint32_t, GLint* x, GLint* y, uint32_t* w, uint32_t* h) { *x = *y = 0; *w = scr.w; *h = scr.h; return 0; }
int rcSetDisplayPose(uint32_t, GLint, GLint, uint32_t, uint32_t) { return 0; }
int rcSetDisplayPoseDpi(uint32_t, GLint, GLint, uint32_t, uint32_t, uint32_t) { return 0; }
int rcGetDisplayColorTransform(uint32_t, mat4x4_ptr m, uint32_t size) {
    if (size < 64) return -1;
    float* f = (float*)m;
    for (int i = 0; i < 16; i++) f[i] = i % 5 ? 0 : 1;
    return 0;
}
int rcSetDisplayColorTransform(uint32_t, const mat4x4_ptr, uint32_t) { return 0; }
int rcSetDisplayPowerMode(uint32_t, uint32_t) { return 0; }
int rcGetDisplayPowerMode(uint32_t, uint32_t* m) { *m = 2; return 0; }

/* -------------------------------------------------- rarely or not used */
void rcSelectChecksumHelper(uint32_t v, uint32_t) { ChecksumCalculatorThreadInfo::setVersion(v); }
void rcCreateSyncKHR(EGLenum, EGLint*, uint32_t, uint32_t, int, uint64_t* a, uint32_t, uint64_t* b, uint32_t) {
    glFinish();
    *a = *b = 0;
}
EGLint rcClientWaitSyncKHR(uint64_t, EGLint, uint64_t) { glFinish(); return EGL_CONDITION_SATISFIED_KHR; }
void rcWaitSyncKHR(uint64_t, EGLint) {}
int rcDestroySyncKHR(uint64_t) { return 0; }
void rcDestroySyncKHRAsync(uint64_t) {}
int rcIsSyncSignaled(uint64_t) { return 1; }
void rcSetPuid(uint64_t p) { th->puid = p; }
GLint rcSetColorBufferVulkanMode(uint32_t, uint32_t) { return 0; }
GLint rcSetColorBufferVulkanMode2(uint32_t, uint32_t, uint32_t) { return 0; }
void rcReadColorBufferYUV(uint32_t, GLint, GLint, GLint, GLint, void*, uint32_t) {}
uint32_t rcCreateBuffer(uint32_t) { return 0; }
uint32_t rcCreateBuffer2(uint64_t, uint32_t) { return 0; }
void rcCloseBuffer(uint32_t) {}
int rcMapGpaToBufferHandle(uint32_t, uint64_t) { return -1; }
int rcMapGpaToBufferHandle2(uint32_t, uint64_t, uint64_t) { return -1; }
void rcSetTracingForPuid(uint64_t, uint32_t, uint64_t) {}
void rcSetProcessMetadata(char*, RenderControlByte*, uint32_t) {}

void* rcProc(const char* n, void*) {
#define F(x) if (!strcmp(n, #x)) return (void*)x;
    F(rcGetRendererVersion) F(rcGetEGLVersion) F(rcQueryEGLString) F(rcGetGLString) F(rcGetNumConfigs) F(rcGetConfigs)
    F(rcChooseConfig) F(rcGetFBParam) F(rcCreateContext) F(rcDestroyContext) F(rcCreateWindowSurface)
    F(rcDestroyWindowSurface) F(rcCreateColorBuffer) F(rcOpenColorBuffer) F(rcCloseColorBuffer) F(rcSetWindowColorBuffer)
    F(rcFlushWindowColorBuffer) F(rcMakeCurrent) F(rcFBPost) F(rcFBSetSwapInterval) F(rcBindTexture) F(rcBindRenderbuffer)
    F(rcColorBufferCacheFlush) F(rcReadColorBuffer) F(rcUpdateColorBuffer) F(rcOpenColorBuffer2) F(rcCreateClientImage)
    F(rcDestroyClientImage) F(rcSelectChecksumHelper) F(rcCreateSyncKHR) F(rcClientWaitSyncKHR)
    F(rcFlushWindowColorBufferAsync) F(rcDestroySyncKHR) F(rcSetPuid) F(rcUpdateColorBufferDMA) F(rcCreateColorBufferDMA)
    F(rcWaitSyncKHR) F(rcCompose) F(rcCreateDisplay) F(rcDestroyDisplay) F(rcSetDisplayColorBuffer)
    F(rcGetDisplayColorBuffer) F(rcGetColorBufferDisplay) F(rcGetDisplayPose) F(rcSetDisplayPose)
    F(rcSetColorBufferVulkanMode) F(rcReadColorBufferYUV) F(rcIsSyncSignaled) F(rcCreateColorBufferWithHandle)
    F(rcCreateBuffer) F(rcCloseBuffer) F(rcSetColorBufferVulkanMode2) F(rcMapGpaToBufferHandle) F(rcCreateBuffer2)
    F(rcMapGpaToBufferHandle2) F(rcFlushWindowColorBufferAsyncWithFrameNumber) F(rcSetTracingForPuid) F(rcMakeCurrentAsync)
    F(rcComposeAsync) F(rcDestroySyncKHRAsync) F(rcComposeWithoutPost) F(rcComposeAsyncWithoutPost) F(rcCreateDisplayById)
    F(rcSetDisplayPoseDpi) F(rcReadColorBufferDMA) F(rcGetFBDisplayConfigsCount) F(rcGetFBDisplayConfigsParam)
    F(rcGetFBDisplayActiveConfig) F(rcSetProcessMetadata) F(rcGetHostExtensionsString) F(rcGetDisplayColorTransform)
    F(rcSetDisplayColorTransform) F(rcSetDisplayPowerMode) F(rcGetDisplayPowerMode)
#undef F
    LOG("no %s", n);
    return nullptr;
}

/* ------------------------------------------------------- connections */
struct SocketStream : gfxstream::IOStream {
    int fd;
    std::vector<uint8_t> b;
    explicit SocketStream(int f) : IOStream(16384), fd(f) {}
    void* allocBuffer(size_t n) override { if (b.size() < n) b.resize(n); return b.data(); }
    int commitBuffer(size_t n) override { return writeFully(b.data(), n); }
    int writeFully(const void* p, size_t n) override {
        const char* c = (const char*)p;
        while (n) {
            ssize_t r = send(fd, c, n, MSG_NOSIGNAL);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) return -1;
            c += r;
            n -= r;
        }
        return 0;
    }
    const unsigned char* readFully(void*, size_t) override { return nullptr; }
    void* getDmaForReading(uint64_t) override { return nullptr; }
    void unlockDma(uint64_t) override {}
    const unsigned char* readRaw(void*, size_t*) override { return nullptr; }
    void onSave(gfxstream::Stream*) override {}
    unsigned char* onLoad(gfxstream::Stream*) override { return nullptr; }
};

void reportBad(void*, const char* op) { LOG("bad or unknown call %s", op); }

void serveGL(int fd) {
    auto t = std::make_unique<Thread>();
    th = t.get();
    t->d1.initGL(proc1, nullptr);
    t->d2.initGL(proc2, nullptr);
    t->rc.initDispatchByName(rcProc, nullptr);
    t->rc.onUnsupportedOpcode = t->rc.onInvalidParam = t->rc.onOutOfMemory = reportBad;
    SocketStream s(fd);
    ChecksumCalculator& sum = ChecksumCalculatorThreadInfo::get();
    std::vector<uint8_t> in(1 << 18);
    size_t have = 0, pos = 0;
    static bool trace = getenv("TIRAGL_TRACE");
    bool flags = false;
    for (;;) {
        if (have == in.size()) in.resize(in.size() * 2);
        ssize_t n = recv(fd, in.data() + have, in.size() - have, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        have += n;
        if (!flags) {                   // an unused word comes first
            if (have < 4) continue;
            pos = 4;
            flags = true;
        }
        while (have - pos >= 8) {
            uint32_t op, len;
            memcpy(&op, in.data() + pos, 4);
            memcpy(&len, in.data() + pos + 4, 4);
            if (len < 8 || len > 1u << 29) { LOG("broken stream: op %u length %u", op, len); goto out; }
            if (have - pos < len) {
                if (in.size() < len + 8) { in.erase(in.begin(), in.begin() + pos); have -= pos; pos = 0; in.resize(len + 65536); }
                break;
            }
            uint8_t* p = in.data() + pos;
            size_t avail = have - pos, used = 0;
            if (op >= 10000) used = t->rc.decode(p, avail, &s, &sum);
            else if (op >= 2048) used = t->ctx ? t->d2.decode(p, avail, &s, &sum) : 0;
            else used = t->ctx ? t->d1.decode(p, avail, &s, &sum) : 0;
            if (trace && op >= 10000) LOG("puid %llu op %u", (unsigned long long)t->puid, op);
            if (!used) {
                LOG("skipped call %u (%s context)", op, t->ctx ? "in a" : "without");
                used = len;
            }
            pos += used;
        }
        if (pos == have) pos = have = 0;
        else if (pos) { memmove(in.data(), in.data() + pos, have - pos); have -= pos; pos = 0; }
    }
out:
    t->ctx = nullptr;
    t->draw = t->read = nullptr;
    if (t->own != EGL_NO_CONTEXT) {
        Own o;
        if (t->fbo) glDeleteFramebuffers(1, &t->fbo);
    }
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (t->own != EGL_NO_CONTEXT) eglDestroyContext(dpy, t->own);
    if (t->tiny != EGL_NO_SURFACE) eglDestroySurface(dpy, t->tiny);
    th = nullptr;
    eglReleaseThread();
}

/** One per guest process; when it closes, everything the process left behind goes. */
void serveProcess(int fd) {
    uint32_t hello;
    uint64_t id = nextPuid++;
    if (recv(fd, &hello, 4, MSG_WAITALL) != 4) return;
    send(fd, &id, 8, MSG_NOSIGNAL);
    char c;
    while (recv(fd, &c, 1, 0) > 0) {}
    std::vector<std::shared_ptr<void>> gone;
    std::lock_guard<std::mutex> l(objLock);
    for (uint32_t o : owned[id]) {
        auto a = contexts.find(o);
        if (a != contexts.end()) { gone.push_back(a->second); contexts.erase(a); }
        auto b = surfaces.find(o);
        if (b != surfaces.end()) { gone.push_back(b->second); surfaces.erase(b); }
    }
    owned.erase(id);
}

/** Lives as long as the last process that holds the buffer. */
void serveCount(int fd) {
    uint32_t id = 0;
    if (recv(fd, &id, 4, MSG_WAITALL) != 4) return;
    if (auto b = find(buffers, id)) b->counted = true;
    char c;
    while (recv(fd, &c, 1, 0) > 0) {}
    std::shared_ptr<Buffer> b;
    std::lock_guard<std::mutex> l(objLock);
    auto i = buffers.find(id);
    if (i != buffers.end()) { b = i->second; buffers.erase(i); }
}

std::mutex connLock;
std::set<int> conns;
int listenFd = -1;

void serve(int fd) {
    std::string name;
    char c;
    while (name.size() < 32 && recv(fd, &c, 1, 0) == 1 && c) name += c;
    if (name == "opengles") serveGL(fd);
    else if (name == "process") serveProcess(fd);
    else if (name == "refcount") serveCount(fd);
    std::lock_guard<std::mutex> l(connLock);
    conns.erase(fd);
    close(fd);
}

void* entry(void* p) { serve((int)(intptr_t)p); return nullptr; }

void acceptLoop(int l) {
    for (;;) {
        int fd = accept(l, nullptr, nullptr);
        if (fd < 0) { if (errno == EINTR) continue; break; }
        int big = 1 << 20;
        setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &big, sizeof(big));
        { std::lock_guard<std::mutex> k(connLock); conns.insert(fd); }
        pthread_attr_t a;
        pthread_attr_init(&a);
        pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
        pthread_attr_setstacksize(&a, 1 << 20);
        pthread_t t;
        if (pthread_create(&t, &a, entry, (void*)(intptr_t)fd)) { std::lock_guard<std::mutex> k(connLock); conns.erase(fd); close(fd); }
        pthread_attr_destroy(&a);
    }
}

/* ------------------------------------------------------ showing frames */

void showLoop() {
    EGLContext c = makeContext(rootCtx, 3, 0);
    EGLSurface tiny = EGL_NO_SURFACE, win = EGL_NO_SURFACE;
    EGLint one[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    if (!surfaceless) tiny = eglCreatePbufferSurface(dpy, mainConfig, one);
    eglMakeCurrent(dpy, tiny, tiny, c);
    GLuint prog = glCreateProgram();
    glAttachShader(prog, shader(GL_VERTEX_SHADER,
        "#version 300 es\nout vec2 t;void main(){vec2 p=vec2(gl_VertexID&1,gl_VertexID>>1);"
        "t=vec2(p.x,1.0-p.y);gl_Position=vec4(p*2.0-1.0,0,1);}"));
    glAttachShader(prog, shader(GL_FRAGMENT_SHADER,
        "#version 300 es\nprecision mediump float;in vec2 t;uniform sampler2D s;out vec4 o;void main(){o=vec4(texture(s,t).rgb,1);}"));
    glLinkProgram(prog);
    GLuint vao;
    glGenVertexArrays(1, &vao);
    uint32_t last = 0;
    std::unique_lock<std::mutex> l(postLock);
    while (!quitting) {
        if (windowChanged) {
            eglMakeCurrent(dpy, tiny, tiny, c);
            if (win != EGL_NO_SURFACE) eglDestroySurface(dpy, win);
            win = EGL_NO_SURFACE;
            if (window) {
                win = eglCreateWindowSurface(dpy, mainConfig, (EGLNativeWindowType)window, nullptr);
                if (win == EGL_NO_SURFACE) LOG("window: %x", eglGetError());
                else eglMakeCurrent(dpy, win, win, c);
            }
            windowChanged = false;
            last = frame - 1;           // show the current picture again
            postCond.notify_all();      // the app may let go of the old window now
        }
        if (win != EGL_NO_SURFACE && shown && last != frame) {
            auto b = shown;
            last = frame;
            l.unlock();
            b->wait();
            EGLint w = 0, h = 0;
            eglQuerySurface(dpy, win, EGL_WIDTH, &w);
            eglQuerySurface(dpy, win, EGL_HEIGHT, &h);
            glViewport(0, 0, w, h);
            glUseProgram(prog);
            glBindVertexArray(vao);
            glBindTexture(GL_TEXTURE_2D, b->tex);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            eglSwapBuffers(dpy, win);
            b = nullptr;
            l.lock();
            continue;
        }
        postCond.wait(l);
    }
    l.unlock();
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (win != EGL_NO_SURFACE) eglDestroySurface(dpy, win);
    if (tiny != EGL_NO_SURFACE) eglDestroySurface(dpy, tiny);
    eglDestroyContext(dpy, c);
    eglReleaseThread();
}

bool initDriver() {
#ifdef __ANDROID__
    libGL2 = dlopen("libGLESv3.so", RTLD_NOW);
    if (!libGL2) libGL2 = dlopen("libGLESv2.so", RTLD_NOW);
    libGL1 = dlopen("libGLESv1_CM.so", RTLD_NOW);
    dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
#else
    libGL2 = dlopen("libGLESv2.so.2", RTLD_NOW);
    libGL1 = dlopen("libGLESv1_CM.so.1", RTLD_NOW);
    dpy = eglGetPlatformDisplay(0x31DD /* surfaceless */, EGL_DEFAULT_DISPLAY, nullptr);
#endif
    EGLint a, b, n = 0;
    if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, &a, &b)) { LOG("no EGL"); return false; }
    std::string e = eglQueryString(dpy, EGL_EXTENSIONS);
    noConfig = has(e, "EGL_KHR_no_config_context");
    surfaceless = has(e, "EGL_KHR_surfaceless_context");
    EGLint q[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR, EGL_SURFACE_TYPE,
#ifdef __ANDROID__
                  EGL_WINDOW_BIT |
#endif
                  EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
                  EGL_DEPTH_SIZE, 24, EGL_STENCIL_SIZE, 8, EGL_NONE};
    if (!eglChooseConfig(dpy, q, &mainConfig, 1, &n) || !n) { LOG("no usable config"); return false; }
    eglBindAPI(EGL_OPENGL_ES_API);
    pCreateImage = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
    pDestroyImage = (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
    pImageTexture = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    pImageRenderbuffer = (PFNGLEGLIMAGETARGETRENDERBUFFERSTORAGEOESPROC)eglGetProcAddress("glEGLImageTargetRenderbufferStorageOES");
    if (has(e, "EGL_KHR_fence_sync")) {
        pCreateSync = (PFNEGLCREATESYNCKHRPROC)eglGetProcAddress("eglCreateSyncKHR");
        pDestroySync = (PFNEGLDESTROYSYNCKHRPROC)eglGetProcAddress("eglDestroySyncKHR");
        pClientWaitSync = (PFNEGLCLIENTWAITSYNCKHRPROC)eglGetProcAddress("eglClientWaitSyncKHR");
        if (has(e, "EGL_KHR_wait_sync")) pWaitSync = (PFNEGLWAITSYNCKHRPROC)eglGetProcAddress("eglWaitSyncKHR");
    }
    if (!pCreateImage || !pDestroyImage || !pImageTexture) { LOG("driver cannot share textures"); return false; }
    rootCtx = makeContext(EGL_NO_CONTEXT, 3, 0);
    EGLint one[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    EGLSurface s = eglCreatePbufferSurface(dpy, mainConfig, one);
    if (rootCtx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, s, s, rootCtx)) { LOG("no OpenGL ES 3: %x", eglGetError()); return false; }
    glVendor = (const char*)glGetString(GL_VENDOR);
    glRenderer = (const char*)glGetString(GL_RENDERER);
    glVersion = (const char*)glGetString(GL_VERSION);
    makeExtensions((const char*)glGetString(GL_EXTENSIONS));
    // extension lists are not always right about this one, so try it
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    EGLImageKHR im = pCreateImage(dpy, rootCtx, EGL_GL_TEXTURE_2D_KHR, (EGLClientBuffer)(uintptr_t)t, nullptr);
    if (im == EGL_NO_IMAGE_KHR) { LOG("driver cannot share textures: %x", eglGetError()); return false; }
    pDestroyImage(dpy, im);
    glDeleteTextures(1, &t);
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(dpy, s);
    listConfigs();
    LOG("%s / %s / %s, %zu configs, no-config %d, surfaceless %d, wait %d", glVendor.c_str(), glRenderer.c_str(),
        glVersion.c_str(), configs.size(), noConfig, surfaceless, pWaitSync != nullptr);
    return !configs.empty();
}

std::thread showThread;

}  // namespace

bool tira_start(const char* path, int w, int h, int dpi, int fps) {
    static bool ready = initDriver();
    if (!ready) return false;
    scr = {w, h, dpi, fps};
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof(a.sun_path)) return false;
    strcpy(a.sun_path, path);
    unlink(path);
    int l = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (l < 0 || bind(l, (sockaddr*)&a, sizeof(a)) < 0 || listen(l, 64) < 0) { if (l >= 0) close(l); return false; }
    listenFd = l;
    quitting = false;
    frame = 0;
    shown = nullptr;
    showThread = std::thread(showLoop);
    std::thread(acceptLoop, l).detach();
    return true;
}

void tira_window(ANativeWindow* w) {
    std::unique_lock<std::mutex> l(postLock);
    if (quitting || !showThread.joinable()) return;
    window = w;
    windowChanged = true;
    postCond.notify_all();
    postCond.wait(l, [] { return !windowChanged || quitting; });
}

uint32_t tira_frames() {
    std::lock_guard<std::mutex> l(postLock);
    return frame;
}

void tira_stop() {
    if (listenFd < 0) return;
    shutdown(listenFd, SHUT_RDWR);
    close(listenFd);
    listenFd = -1;
    {
        std::lock_guard<std::mutex> l(connLock);
        for (int f : conns) shutdown(f, SHUT_RDWR);
    }
    for (int i = 0; i < 200; i++) {     // the threads let go of their contexts themselves
        { std::lock_guard<std::mutex> l(connLock); if (conns.empty()) break; }
        usleep(10000);
    }
    {
        std::lock_guard<std::mutex> l(postLock);
        quitting = true;
        shown = nullptr;
        window = nullptr;
        postCond.notify_all();
    }
    if (showThread.joinable()) showThread.join();
    std::lock_guard<std::mutex> l(objLock);
    buffers.clear();
    contexts.clear();
    surfaces.clear();
    owned.clear();
}

bool tira_snapshot(std::vector<uint8_t>& rgba, int& w, int& h) {
    std::shared_ptr<Buffer> b;
    { std::lock_guard<std::mutex> l(postLock); b = shown; }
    if (!b) return false;
    w = b->w;
    h = b->h;
    rgba.resize((size_t)w * h * 4);
    auto t = std::make_unique<Thread>();
    th = t.get();
    readBuffer(b->id, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data(), rgba.size());
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (t->own != EGL_NO_CONTEXT) eglDestroyContext(dpy, t->own);
    if (t->tiny != EGL_NO_SURFACE) eglDestroySurface(dpy, t->tiny);
    th = nullptr;
    return true;
}
