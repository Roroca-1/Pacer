/* pacer OpenGL hook (LD_PRELOAD, pure C11). Covers native GLX / EGL games.
 * Calls glFlush() before pre_present() wait so the GPU executes while the CPU sleeps,
 * and fixes the glXGetProcAddress pointer-overwrite bug. */
#define _GNU_SOURCE
#include "core.h"

#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>

#define EXPORT __attribute__((visibility("default")))

typedef void (*pfn_glXSwapBuffers)(void *, unsigned long);
typedef unsigned (*pfn_eglSwapBuffers)(void *, void *);
typedef unsigned (*pfn_eglSwapBuffersWithDamage)(void *, void *, const int *, int);
typedef void (*pfn_glFlush)(void);
typedef void *(*pfn_getproc)(const char *);
typedef void *(*pfn_dlsym)(void *, const char *);

static pfn_dlsym real_dlsym(void) {
    static pfn_dlsym f = NULL;
    if (!f) {
        f = (pfn_dlsym)dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.34");
        if (!f) f = (pfn_dlsym)dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.2.5");
        if (!f) f = (pfn_dlsym)dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.0");
    }
    return f;
}

static void *find_real_noload(const char *name) {
    pfn_dlsym rd = real_dlsym();
    if (!rd) return NULL;
    void *p = rd(RTLD_NEXT, name);
    if (p) return p;
    static const char *libs[] = {"libGLX.so.0", "libGL.so.1", "libEGL.so.1", "libGLESv2.so.2", "libOpenGL.so.0"};
    for (size_t i = 0; i < sizeof libs / sizeof libs[0]; i++) {
        void *h = dlopen(libs[i], RTLD_LAZY | RTLD_NOLOAD);
        if (h && (p = rd(h, name)) != NULL) return p;
    }
    return NULL;
}

static void *find_real(const char *name) {
    void *p = find_real_noload(name);
    if (p) return p;
    pfn_dlsym rd = real_dlsym();
    if (!rd) return NULL;
    static const char *libs[] = {"libGLX.so.0", "libGL.so.1", "libEGL.so.1", "libOpenGL.so.0"};
    for (size_t i = 0; i < sizeof libs / sizeof libs[0]; i++) {
        void *h = dlopen(libs[i], RTLD_LAZY);
        if (h && (p = rd(h, name)) != NULL) return p;
    }
    return NULL;
}

static pfn_glXSwapBuffers r_glXSwapBuffers;
static pfn_eglSwapBuffers r_eglSwapBuffers;
static pfn_eglSwapBuffersWithDamage r_eglSwapBuffersWithDamageKHR, r_eglSwapBuffersWithDamageEXT;
static pfn_glFlush r_glFlush;
static int r_glFlush_tried;
static pfn_getproc r_glXGetProcAddress, r_glXGetProcAddressARB, r_eglGetProcAddress;

static inline bool gl_disabled(void) {
    static int d = -1;
    if (d < 0) {
        const char *e = getenv("DISABLE_PACER");
        d = (e && *e && *e != '0') ? 1 : 0;
    }
    return d != 0;
}

static inline void flush_before_wait(void) {
    if (!pacer_active()) return;
    if (!__atomic_load_n(&r_glFlush_tried, __ATOMIC_ACQUIRE)) {
        pfn_glFlush fn = (pfn_glFlush)find_real_noload("glFlush");
        __atomic_store_n(&r_glFlush, fn, __ATOMIC_RELEASE);
        __atomic_store_n(&r_glFlush_tried, 1, __ATOMIC_RELEASE);
    }
    pfn_glFlush fn = __atomic_load_n(&r_glFlush, __ATOMIC_ACQUIRE);
    if (fn) fn();
}

EXPORT void glXSwapBuffers(void *dpy, unsigned long drawable) {
    if (!r_glXSwapBuffers) r_glXSwapBuffers = (pfn_glXSwapBuffers)find_real("glXSwapBuffers");
    if (!r_glXSwapBuffers) return;
    if (gl_disabled()) { r_glXSwapBuffers(dpy, drawable); return; }
    pacer_attach(2);
    pacer_set_window(drawable);
    flush_before_wait();
    pacer_pre_present();
    r_glXSwapBuffers(dpy, drawable);
    pacer_post_present();
}

EXPORT unsigned eglSwapBuffers(void *dpy, void *surf) {
    if (!r_eglSwapBuffers) r_eglSwapBuffers = (pfn_eglSwapBuffers)find_real("eglSwapBuffers");
    if (!r_eglSwapBuffers) return 0;
    if (gl_disabled()) return r_eglSwapBuffers(dpy, surf);
    pacer_attach(3);
    flush_before_wait();
    pacer_pre_present();
    unsigned r = r_eglSwapBuffers(dpy, surf);
    pacer_post_present();
    return r;
}

EXPORT unsigned eglSwapBuffersWithDamageKHR(void *dpy, void *surf, const int *rects, int n) {
    if (!r_eglSwapBuffersWithDamageKHR)
        r_eglSwapBuffersWithDamageKHR = (pfn_eglSwapBuffersWithDamage)find_real("eglSwapBuffersWithDamageKHR");
    if (!r_eglSwapBuffersWithDamageKHR) return 0;
    if (gl_disabled()) return r_eglSwapBuffersWithDamageKHR(dpy, surf, rects, n);
    pacer_attach(3);
    flush_before_wait();
    pacer_pre_present();
    unsigned r = r_eglSwapBuffersWithDamageKHR(dpy, surf, rects, n);
    pacer_post_present();
    return r;
}

EXPORT unsigned eglSwapBuffersWithDamageEXT(void *dpy, void *surf, const int *rects, int n) {
    if (!r_eglSwapBuffersWithDamageEXT)
        r_eglSwapBuffersWithDamageEXT = (pfn_eglSwapBuffersWithDamage)find_real("eglSwapBuffersWithDamageEXT");
    if (!r_eglSwapBuffersWithDamageEXT) return 0;
    if (gl_disabled()) return r_eglSwapBuffersWithDamageEXT(dpy, surf, rects, n);
    pacer_attach(3);
    flush_before_wait();
    pacer_pre_present();
    unsigned r = r_eglSwapBuffersWithDamageEXT(dpy, surf, rects, n);
    pacer_post_present();
    return r;
}

static void *hooked(const char *name) {
    if (!name) return NULL;
    if (!strcmp(name, "glXSwapBuffers")) return (void *)glXSwapBuffers;
    if (!strcmp(name, "eglSwapBuffers")) return (void *)eglSwapBuffers;
    if (!strcmp(name, "eglSwapBuffersWithDamageKHR")) return (void *)eglSwapBuffersWithDamageKHR;
    if (!strcmp(name, "eglSwapBuffersWithDamageEXT")) return (void *)eglSwapBuffersWithDamageEXT;
    return NULL;
}

static void save_real_hook(const char *name, void *real) {
    if (!name || !real) return;
    if (!strcmp(name, "glXSwapBuffers") && !r_glXSwapBuffers)
        r_glXSwapBuffers = (pfn_glXSwapBuffers)real;
    else if (!strcmp(name, "eglSwapBuffers") && !r_eglSwapBuffers)
        r_eglSwapBuffers = (pfn_eglSwapBuffers)real;
    else if (!strcmp(name, "eglSwapBuffersWithDamageKHR") && !r_eglSwapBuffersWithDamageKHR)
        r_eglSwapBuffersWithDamageKHR = (pfn_eglSwapBuffersWithDamage)real;
    else if (!strcmp(name, "eglSwapBuffersWithDamageEXT") && !r_eglSwapBuffersWithDamageEXT)
        r_eglSwapBuffersWithDamageEXT = (pfn_eglSwapBuffersWithDamage)real;
}

EXPORT void *glXGetProcAddress(const char *n) {
    if (!r_glXGetProcAddress) r_glXGetProcAddress = (pfn_getproc)find_real("glXGetProcAddress");
    void *h = hooked(n);
    if (h) {
        if (r_glXGetProcAddress) save_real_hook(n, r_glXGetProcAddress(n));
        return h;
    }
    return r_glXGetProcAddress ? r_glXGetProcAddress(n) : NULL;
}

EXPORT void *glXGetProcAddressARB(const char *n) {
    if (!r_glXGetProcAddressARB) r_glXGetProcAddressARB = (pfn_getproc)find_real("glXGetProcAddressARB");
    void *h = hooked(n);
    if (h) {
        if (r_glXGetProcAddressARB) save_real_hook(n, r_glXGetProcAddressARB(n));
        return h;
    }
    return r_glXGetProcAddressARB ? r_glXGetProcAddressARB(n) : NULL;
}

EXPORT void *eglGetProcAddress(const char *n) {
    if (!r_eglGetProcAddress) r_eglGetProcAddress = (pfn_getproc)find_real("eglGetProcAddress");
    void *h = hooked(n);
    if (h) {
        if (r_eglGetProcAddress) save_real_hook(n, r_eglGetProcAddress(n));
        return h;
    }
    return r_eglGetProcAddress ? r_eglGetProcAddress(n) : NULL;
}

EXPORT void *dlsym(void *handle, const char *name) {
    pfn_dlsym rd = real_dlsym();
    if (!rd) return NULL;
    void *h = hooked(name);
    if (h) {
        if (handle != RTLD_NEXT && handle != RTLD_DEFAULT) {
            void *real = rd(handle, name);
            if (!real) return NULL;
            save_real_hook(name, real);
        }
        return h;
    }
    if (!strcmp(name, "glXGetProcAddress") ||
        !strcmp(name, "glXGetProcAddressARB") ||
        !strcmp(name, "eglGetProcAddress")) {
        void *real = rd(handle, name);
        if (!real) return NULL;
        if (name[0] == 'e') {
            if (!r_eglGetProcAddress) r_eglGetProcAddress = (pfn_getproc)real;
            return (void *)eglGetProcAddress;
        }
        if (!strcmp(name, "glXGetProcAddressARB")) {
            if (!r_glXGetProcAddressARB) r_glXGetProcAddressARB = (pfn_getproc)real;
            return (void *)glXGetProcAddressARB;
        }
        if (!r_glXGetProcAddress) r_glXGetProcAddress = (pfn_getproc)real;
        return (void *)glXGetProcAddress;
    }
    return rd(handle, name);
}
