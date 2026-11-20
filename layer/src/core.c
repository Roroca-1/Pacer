/* pacer core: pure C11 low-latency, low-judder frame pacing engine + 0-wakeup event-driven aux loop.
 * Zero C++ runtime, zero libm, zero libX11, zero -latomic (32-bit safe with -march=i686). */
#define _GNU_SOURCE
#include "core.h"
#include "shm.h"

#include <ctype.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <xcb/xcb.h>

/* Fixed XInput2 wire structs so we don't need libxcb-xinput-dev headers to compile */
#define XI_RAW_KEY_PRESS   13
#define XI_RAW_KEY_RELEASE 14
#define XI_MASK_RAW_KEYS   ((1u << XI_RAW_KEY_PRESS) | (1u << XI_RAW_KEY_RELEASE))
struct xi_event_mask_hdr { uint16_t deviceid; uint16_t mask_len; uint32_t mask; };
struct xi_query_ver_reply { uint8_t resp, pad0; uint16_t seq; uint32_t len; uint16_t major, minor; uint8_t pad1[20]; };
struct xi_raw_key_ev { uint8_t resp, ext; uint16_t seq; uint32_t len; uint16_t evtype, deviceid; uint32_t time, detail; };

#define FPS_MAX 20000.0f
#define MAX_KV 64
#define MAX_VALUES 128
#define SLEEP_RING 32
#define WORK_RING 64
#define PC_RING 16

/* ---------------------------------------------------------------- logging & time */
static void pacer_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void pacer_log(const char *fmt, ...) {
    static int verbose = -1;
    if (verbose < 0) {
        const char *v = getenv("PACER_DEBUG");
        verbose = (v && *v && *v != '0') ? 1 : 0;
    }
    if (!verbose) return;
    va_list ap;
    va_start(ap, fmt);
    fputs("[pacer] ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

int64_t pacer_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

const char *pacer_mode_name(uint32_t m) {
    switch (m) {
    case PACER_MODE_SMOOTH:   return "smooth";
    case PACER_MODE_LATENCY:  return "latency";
    case PACER_MODE_BALANCED: return "balanced";
    default:                  return "smooth";
    }
}

uint32_t pacer_mode_from_str(const char *s, uint32_t fb) {
    if (!s) return fb;
    if (!strcmp(s, "smooth") || !strcmp(s, "0")) return PACER_MODE_SMOOTH;
    if (!strcmp(s, "latency") || !strcmp(s, "lowlatency") || !strcmp(s, "1")) return PACER_MODE_LATENCY;
    if (!strcmp(s, "balanced") || !strcmp(s, "predictive") || !strcmp(s, "2")) return PACER_MODE_BALANCED;
    return fb;
}

/* Float <-> uint32 bit-cast helpers for 32-bit lock-free atomics (no -latomic needed). */
static inline uint32_t f2u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static inline float    u2f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

static inline uint32_t a_load32(const uint32_t *p) { return __atomic_load_n(p, __ATOMIC_RELAXED); }
static inline void     a_store32(uint32_t *p, uint32_t v) { __atomic_store_n(p, v, __ATOMIC_RELAXED); }
static inline float    a_loadf(const uint32_t *p) { return u2f(a_load32(p)); }
static inline void     a_storef(uint32_t *p, float f) { a_store32(p, f2u(f)); }

static inline double d_abs(double x) { return x < 0.0 ? -x : x; }
static inline float  f_abs(float x)  { return x < 0.0f ? -x : x; }
static inline double d_round(double x) { return x >= 0.0 ? (double)(int64_t)(x + 0.5) : (double)(int64_t)(x - 0.5); }
static inline int64_t d_llround(double x) { return x >= 0.0 ? (int64_t)(x + 0.5) : (int64_t)(x - 0.5); }
static inline float  f_floor(float x) {
    int64_t i = (int64_t)x;
    return (float)((x < (float)i) ? (i - 1) : i);
}
static inline float  f_ceil(float x) {
    int64_t i = (int64_t)x;
    return (float)((x > (float)i) ? (i + 1) : i);
}

/* ---------------------------------------------------------------- paths & KV config */
static const char *home_dir(void) {
    const char *h = getenv("HOME");
    return (h && *h) ? h : "/tmp";
}

static void config_dir(char *out, size_t n) {
    const char *o = getenv("PACER_CONFIG_DIR");
    if (o && *o) { snprintf(out, n, "%s", o); return; }
    const char *x = getenv("XDG_CONFIG_HOME");
    if (x && *x) snprintf(out, n, "%s/pacer", x);
    else snprintf(out, n, "%s/.config/pacer", home_dir());
}

static void state_dir(char *out, size_t n) {
    const char *o = getenv("PACER_STATE_DIR");
    if (o && *o) { snprintf(out, n, "%s", o); return; }
    const char *x = getenv("XDG_STATE_HOME");
    if (x && *x) snprintf(out, n, "%s/pacer", x);
    else snprintf(out, n, "%s/.local/state/pacer", home_dir());
}

static void mkdirs(const char *path) {
    char buf[512];
    size_t len = strlen(path);
    if (len >= sizeof buf) return;
    memcpy(buf, path, len + 1);
    for (size_t i = 1; i <= len; i++) {
        if (buf[i] == '/' || buf[i] == '\0') {
            char c = buf[i];
            buf[i] = '\0';
            mkdir(buf, 0755);
            buf[i] = c;
        }
    }
}

struct kv_pair {
    char k[48];
    char v[256];
};

struct kv_list {
    struct kv_pair items[MAX_KV];
    int count;
};

static char *trim_inplace(char *s) {
    while (*s && (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')) s++;
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r' || s[len - 1] == '\n'))
        s[--len] = '\0';
    return s;
}

static bool read_kv(const char *path, struct kv_list *out) {
    out->count = 0;
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *l = trim_inplace(line);
        if (!*l || *l == '#' || *l == ';' || *l == '[') continue;
        char *eq = strchr(l, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = trim_inplace(l);
        char *v = trim_inplace(eq + 1);
        if (!*k) continue;
        int idx = -1;
        for (int i = 0; i < out->count; i++) {
            if (!strcmp(out->items[i].k, k)) { idx = i; break; }
        }
        if (idx < 0) {
            if (out->count >= MAX_KV) continue;
            idx = out->count++;
            snprintf(out->items[idx].k, sizeof out->items[idx].k, "%s", k);
        }
        snprintf(out->items[idx].v, sizeof out->items[idx].v, "%s", v);
    }
    fclose(f);
    return true;
}

static const char *kv_get(const struct kv_list *kv, const char *k) {
    for (int i = 0; i < kv->count; i++)
        if (!strcmp(kv->items[i].k, k)) return kv->items[i].v;
    return NULL;
}

static void kv_set(struct kv_list *kv, const char *k, const char *v) {
    for (int i = 0; i < kv->count; i++) {
        if (!strcmp(kv->items[i].k, k)) {
            snprintf(kv->items[i].v, sizeof kv->items[i].v, "%s", v);
            return;
        }
    }
    if (kv->count < MAX_KV) {
        snprintf(kv->items[kv->count].k, sizeof kv->items[kv->count].k, "%s", k);
        snprintf(kv->items[kv->count].v, sizeof kv->items[kv->count].v, "%s", v);
        kv->count++;
    }
}

static bool parse_bool(const char *s) {
    return s && (!strcmp(s, "1") || !strcmp(s, "true") || !strcmp(s, "yes") || !strcmp(s, "on"));
}

static bool file_sig(const char *p, int64_t *mtime, int64_t *size) {
    struct stat st;
    if (stat(p, &st) != 0) { *mtime = *size = -1; return false; }
    *mtime = (int64_t)st.st_mtim.tv_sec * 1000000000LL + (int64_t)st.st_mtim.tv_nsec;
    *size = (int64_t)st.st_size;
    return true;
}

/* ---------------------------------------------------------------- process identity */
static const char *basename_any(const char *p) {
    const char *last = p;
    for (const char *s = p; *s; s++)
        if (*s == '/' || *s == '\\') last = s + 1;
    return last;
}

static void sanitize_key(const char *src, char *dst, size_t n) {
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 1 < n && j < 60; i++) {
        unsigned char c = (unsigned char)tolower((unsigned char)src[i]);
        if (!(isalnum(c) || c == '.' || c == '-' || c == '_' || c == '+')) c = '_';
        dst[j++] = (char)c;
    }
    dst[j] = '\0';
    if (j == 0) snprintf(dst, n, "unknown");
}

static void process_identity(char key[64], char exe[128]) {
    char self[512] = {0};
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (n > 0) self[n] = '\0';
    char argv0[512] = {0};
    FILE *f = fopen("/proc/self/cmdline", "rb");
    if (f) {
        size_t r = fread(argv0, 1, sizeof argv0 - 1, f);
        argv0[r] = '\0';
        fclose(f);
    }
    const char *base = basename_any(self);
    bool wine = strstr(base, "wine") != NULL || strstr(base, "preloader") != NULL;
    const char *use_exe = self[0] ? self : argv0;
    const char *use_base = base;
    if (wine && argv0[0]) {
        use_exe = argv0;
        use_base = basename_any(argv0);
    }
    snprintf(exe, 128, "%s", use_exe);
    const char *ov = getenv("PACER_KEY");
    if (ov && *ov) use_base = ov;
    sanitize_key(use_base, key, 64);
}

/* ---------------------------------------------------------------- XCB keysym + focus + XInput2 */
struct xcb_api {
    void *lib;
    void *xi_lib;
    xcb_connection_t *c;
    xcb_window_t root;
    xcb_atom_t a_active, a_pid;
    bool seen_self;
    bool xi_ok;
    uint8_t xi_opcode;
    int fd;

    /* keyboard mapping cache */
    xcb_keysym_t *syms;
    uint8_t min_kc, max_kc, syms_per_kc;
    uint8_t keystate[32]; /* live key state updated via XI2 RawKeyPress/Release */

    xcb_connection_t *(*connect)(const char *, int *);
    int (*has_error)(xcb_connection_t *);
    int (*get_file_descriptor)(xcb_connection_t *);
    int (*flush)(xcb_connection_t *);
    const xcb_setup_t *(*get_setup)(xcb_connection_t *);
    xcb_screen_iterator_t (*roots)(const xcb_setup_t *);
    xcb_intern_atom_cookie_t (*intern)(xcb_connection_t *, uint8_t, uint16_t, const char *);
    xcb_intern_atom_reply_t *(*intern_reply)(xcb_connection_t *, xcb_intern_atom_cookie_t, xcb_generic_error_t **);
    xcb_get_property_cookie_t (*get_prop)(xcb_connection_t *, uint8_t, xcb_window_t, xcb_atom_t, xcb_atom_t, uint32_t, uint32_t);
    xcb_get_property_reply_t *(*get_prop_reply)(xcb_connection_t *, xcb_get_property_cookie_t, xcb_generic_error_t **);
    void *(*prop_value)(const xcb_get_property_reply_t *);
    int (*prop_len)(const xcb_get_property_reply_t *);
    xcb_query_tree_cookie_t (*query_tree)(xcb_connection_t *, xcb_window_t);
    xcb_query_tree_reply_t *(*query_tree_reply)(xcb_connection_t *, xcb_query_tree_cookie_t, xcb_generic_error_t **);
    xcb_void_cookie_t (*change_win_attr)(xcb_connection_t *, xcb_window_t, uint32_t, const void *);
    xcb_generic_event_t *(*poll_event)(xcb_connection_t *);
    xcb_get_keyboard_mapping_cookie_t (*get_kmap)(xcb_connection_t *, xcb_keycode_t, uint8_t);
    xcb_get_keyboard_mapping_reply_t *(*get_kmap_reply)(xcb_connection_t *, xcb_get_keyboard_mapping_cookie_t, xcb_generic_error_t **);
    xcb_keysym_t *(*get_kmap_syms)(const xcb_get_keyboard_mapping_reply_t *);
    int (*get_kmap_syms_len)(const xcb_get_keyboard_mapping_reply_t *);
    xcb_query_keymap_cookie_t (*query_keymap)(xcb_connection_t *);
    xcb_query_keymap_reply_t *(*query_keymap_reply)(xcb_connection_t *, xcb_query_keymap_cookie_t, xcb_generic_error_t **);
    xcb_query_extension_cookie_t (*query_ext)(xcb_connection_t *, uint16_t, const char *);
    xcb_query_extension_reply_t *(*query_ext_reply)(xcb_connection_t *, xcb_query_extension_cookie_t, xcb_generic_error_t **);

    /* XInput2 optional (no libxcb-xinput-dev header needed) */
    xcb_void_cookie_t (*xi_query_ver)(xcb_connection_t *, uint16_t, uint16_t);
    struct xi_query_ver_reply *(*xi_query_ver_reply)(xcb_connection_t *, xcb_void_cookie_t, xcb_generic_error_t **);
    xcb_void_cookie_t (*xi_select)(xcb_connection_t *, xcb_window_t, uint16_t, const void *);
};

static xcb_atom_t xcb_atom(struct xcb_api *x, const char *n) {
    xcb_intern_atom_reply_t *r = x->intern_reply(x->c, x->intern(x->c, 1, (uint16_t)strlen(n), n), NULL);
    xcb_atom_t a = r ? r->atom : 0;
    free(r);
    return a;
}

static bool xcb_card32(struct xcb_api *x, xcb_window_t w, xcb_atom_t prop, uint32_t *out) {
    xcb_get_property_reply_t *r = x->get_prop_reply(
        x->c, x->get_prop(x->c, 0, w, prop, XCB_GET_PROPERTY_TYPE_ANY, 0, 1), NULL);
    bool ok = r && r->type != 0 && x->prop_len(r) >= 4;
    if (ok) memcpy(out, x->prop_value(r), 4);
    free(r);
    return ok;
}

static void xcb_load_keymap(struct xcb_api *x) {
    free(x->syms);
    x->syms = NULL;
    const xcb_setup_t *setup = x->get_setup(x->c);
    x->min_kc = setup->min_keycode;
    x->max_kc = setup->max_keycode;
    uint8_t count = (uint8_t)(x->max_kc - x->min_kc + 1);
    xcb_get_keyboard_mapping_reply_t *r = x->get_kmap_reply(x->c, x->get_kmap(x->c, x->min_kc, count), NULL);
    if (!r) return;
    int len = x->get_kmap_syms_len(r);
    x->syms_per_kc = r->keysyms_per_keycode;
    if (len > 0 && x->syms_per_kc > 0) {
        x->syms = (xcb_keysym_t *)malloc((size_t)len * sizeof(xcb_keysym_t));
        if (x->syms) memcpy(x->syms, x->get_kmap_syms(r), (size_t)len * sizeof(xcb_keysym_t));
    }
    free(r);
}

static uint8_t xcb_keysym_to_keycode(const struct xcb_api *x, xcb_keysym_t sym) {
    if (!x->syms || !sym || !x->syms_per_kc) return 0;
    int n = (int)(x->max_kc - x->min_kc) + 1;
    /* prefer primary/unshifted column 0 first, then column 1 */
    for (int col = 0; col < (int)x->syms_per_kc && col < 4; col++) {
        for (int i = 0; i < n; i++) {
            if (x->syms[i * x->syms_per_kc + col] == sym)
                return (uint8_t)(x->min_kc + i);
        }
    }
    return 0;
}

static bool xcb_open_conn(struct xcb_api *x, bool want_focus, bool want_hotkeys) {
    memset(x, 0, sizeof *x);
    x->fd = -1;
    const char *d = getenv("DISPLAY");
    if (!d || !*d) return false;
    x->lib = dlopen("libxcb.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!x->lib) return false;
#define L(v, n) do { *(void **)(&x->v) = dlsym(x->lib, #n); if (!x->v) return false; } while (0)
    L(connect, xcb_connect);
    L(has_error, xcb_connection_has_error);
    L(get_file_descriptor, xcb_get_file_descriptor);
    L(flush, xcb_flush);
    L(get_setup, xcb_get_setup);
    L(roots, xcb_setup_roots_iterator);
    L(intern, xcb_intern_atom);
    L(intern_reply, xcb_intern_atom_reply);
    L(get_prop, xcb_get_property);
    L(get_prop_reply, xcb_get_property_reply);
    L(prop_value, xcb_get_property_value);
    L(prop_len, xcb_get_property_value_length);
    L(query_tree, xcb_query_tree);
    L(query_tree_reply, xcb_query_tree_reply);
    L(change_win_attr, xcb_change_window_attributes);
    L(poll_event, xcb_poll_for_event);
    L(get_kmap, xcb_get_keyboard_mapping);
    L(get_kmap_reply, xcb_get_keyboard_mapping_reply);
    L(get_kmap_syms, xcb_get_keyboard_mapping_keysyms);
    L(get_kmap_syms_len, xcb_get_keyboard_mapping_keysyms_length);
    L(query_keymap, xcb_query_keymap);
    L(query_keymap_reply, xcb_query_keymap_reply);
    L(query_ext, xcb_query_extension);
    L(query_ext_reply, xcb_query_extension_reply);
#undef L
    int scr = 0;
    x->c = x->connect(NULL, &scr);
    if (!x->c || x->has_error(x->c)) { x->c = NULL; return false; }
    x->fd = x->get_file_descriptor(x->c);
    xcb_screen_iterator_t it = x->roots(x->get_setup(x->c));
    for (int i = 0; i < scr && it.rem > 1; i++) { it.data++; it.rem--; }
    x->root = it.data->root;
    x->a_active = xcb_atom(x, "_NET_ACTIVE_WINDOW");
    x->a_pid = xcb_atom(x, "_NET_WM_PID");
    if (want_focus && x->a_active) {
        uint32_t mask = XCB_EVENT_MASK_PROPERTY_CHANGE;
        x->change_win_attr(x->c, x->root, XCB_CW_EVENT_MASK, &mask);
    }
    if (want_hotkeys) {
        xcb_load_keymap(x);
        /* Try XInput2 XI_RawKeyPress/Release for 0-wakeup event-driven hotkeys */
        xcb_query_extension_reply_t *er = x->query_ext_reply(
            x->c, x->query_ext(x->c, 15, "XInputExtension"), NULL);
        if (er && er->present) {
            x->xi_opcode = er->major_opcode;
            x->xi_lib = dlopen("libxcb-xinput.so.0", RTLD_NOW | RTLD_LOCAL);
            if (x->xi_lib) {
                *(void **)(&x->xi_query_ver) = dlsym(x->xi_lib, "xcb_input_xi_query_version");
                *(void **)(&x->xi_query_ver_reply) = dlsym(x->xi_lib, "xcb_input_xi_query_version_reply");
                *(void **)(&x->xi_select) = dlsym(x->xi_lib, "xcb_input_xi_select_events");
                if (x->xi_query_ver && x->xi_query_ver_reply && x->xi_select) {
                    struct xi_query_ver_reply *vr = x->xi_query_ver_reply(
                        x->c, x->xi_query_ver(x->c, 2, 0), NULL);
                    if (vr && vr->major >= 2) {
                        struct xi_event_mask_hdr em;
                        em.deviceid = 1; /* XIAllMasterDevices */
                        em.mask_len = 1;
                        em.mask = XI_MASK_RAW_KEYS;
                        x->xi_select(x->c, x->root, 1, &em);
                        x->xi_ok = true;
                        /* Seed initial keymap once */
                        xcb_query_keymap_reply_t *kr = x->query_keymap_reply(x->c, x->query_keymap(x->c), NULL);
                        if (kr) { memcpy(x->keystate, kr->keys, 32); free(kr); }
                    }
                    free(vr);
                }
            }
        }
        free(er);
    }
    x->flush(x->c);
    return true;
}

static int xcb_check_focus(struct xcb_api *x, uint32_t game_win) {
    if (!x->c || x->has_error(x->c) || !x->a_active) return -1;
    uint32_t active = 0;
    if (!xcb_card32(x, x->root, x->a_active, &active)) return -1;
    bool mine = false;
    uint32_t pid = 0;
    if (active && x->a_pid && xcb_card32(x, active, x->a_pid, &pid) && pid == (uint32_t)getpid())
        mine = true;
    if (!mine && active && game_win) {
        xcb_window_t w = (xcb_window_t)game_win;
        for (int i = 0; i < 24 && w; i++) {
            if (w == active) { mine = true; break; }
            xcb_query_tree_reply_t *q = x->query_tree_reply(x->c, x->query_tree(x->c, w), NULL);
            if (!q) break;
            xcb_window_t parent = q->parent, r = q->root;
            free(q);
            if (!parent || parent == r) break;
            w = parent;
        }
    }
    if (mine) { x->seen_self = true; return 1; }
    return x->seen_self ? 0 : -1;
}

static xcb_keysym_t name_to_keysym(const char *s) {
    char l[32];
    size_t i = 0;
    for (; s[i] && i + 1 < sizeof l; i++) l[i] = (char)tolower((unsigned char)s[i]);
    l[i] = '\0';
    if (i == 1) {
        unsigned char c = (unsigned char)l[0];
        if (c >= 0x20 && c < 0x7f) return (xcb_keysym_t)c;
    }
    if (l[0] == 'f' && isdigit((unsigned char)l[1])) {
        int n = atoi(l + 1);
        if (n >= 1 && n <= 35) return (xcb_keysym_t)(0xffbeu + (uint32_t)(n - 1));
    }
    static const struct { const char *n; xcb_keysym_t sym; } tbl[] = {
        {"pgup", 0xff55}, {"pageup", 0xff55}, {"prior", 0xff55},
        {"pgdn", 0xff56}, {"pagedown", 0xff56}, {"pgdown", 0xff56}, {"next", 0xff56},
        {"home", 0xff50}, {"end", 0xff57},
        {"left", 0xff51}, {"up", 0xff52}, {"right", 0xff53}, {"down", 0xff54},
        {"insert", 0xff63}, {"ins", 0xff63}, {"delete", 0xffff}, {"del", 0xffff},
        {"backspace", 0xff08}, {"tab", 0xff09}, {"return", 0xff0d}, {"enter", 0xff0d},
        {"pause", 0xff13}, {"scrolllock", 0xff14}, {"scroll_lock", 0xff14},
        {"escape", 0xff1b}, {"esc", 0xff1b}, {"space", 0x0020},
        {"plus", 0x002b}, {"minus", 0x002d}, {"equal", 0x003d},
        {"comma", 0x002c}, {"period", 0x002e}, {"slash", 0x002f},
        {"semicolon", 0x003b}, {"apostrophe", 0x0027}, {"grave", 0x0060},
        {"backslash", 0x005c}, {"bracketleft", 0x005b}, {"bracketright", 0x005d},
        {"[", 0x005b}, {"]", 0x005d},
        {"kp_add", 0xffab}, {"kp+", 0xffab}, {"kp_subtract", 0xffad}, {"kp-", 0xffad},
        {"kp_multiply", 0xffaa}, {"kp_divide", 0xffaf},
        {"control_l", 0xffe3}, {"control_r", 0xffe4},
        {"shift_l", 0xffe1}, {"shift_r", 0xffe2},
        {"alt_l", 0xffe9}, {"alt_r", 0xffea}, {"iso_level3_shift", 0xfe03},
        {"super_l", 0xffeb}, {"super_r", 0xffec},
    };
    for (size_t k = 0; k < sizeof tbl / sizeof tbl[0]; k++)
        if (!strcmp(l, tbl[k].n)) return tbl[k].sym;
    return 0;
}

struct hotkey {
    uint8_t mods[4][3];
    uint8_t mod_cnt[4];
    uint8_t nmods;
    uint8_t key;
    bool    down;
    int64_t next_repeat;
};

static bool parse_hotkey(const struct xcb_api *x, const char *spec, struct hotkey *hk) {
    memset(hk, 0, sizeof *hk);
    if (!spec || !*spec || !strcmp(spec, "none")) return false;
    char buf[128];
    snprintf(buf, sizeof buf, "%s", spec);
    char *parts[8];
    int np = 0;
    char *p = buf;
    while (*p && np < 8) {
        char *plus = strchr(p, '+');
        if (plus && plus == p) {
            /* literal '+' key */
            parts[np++] = trim_inplace(p);
            break;
        }
        if (plus) *plus = '\0';
        parts[np++] = trim_inplace(p);
        if (!plus) break;
        p = plus + 1;
    }
    if (np == 0) return false;
    for (int i = 0; i < np - 1; i++) {
        if (hk->nmods >= 4) return false;
        char m[32];
        size_t j = 0;
        for (; parts[i][j] && j + 1 < sizeof m; j++) m[j] = (char)tolower((unsigned char)parts[i][j]);
        m[j] = '\0';
        uint8_t *dst = hk->mods[hk->nmods];
        uint8_t cnt = 0;
        const char *alts[3] = {NULL, NULL, NULL};
        if (!strcmp(m, "ctrl") || !strcmp(m, "control")) { alts[0] = "control_l"; alts[1] = "control_r"; }
        else if (!strcmp(m, "shift")) { alts[0] = "shift_l"; alts[1] = "shift_r"; }
        else if (!strcmp(m, "alt")) { alts[0] = "alt_l"; alts[1] = "alt_r"; alts[2] = "iso_level3_shift"; }
        else if (!strcmp(m, "super") || !strcmp(m, "meta") || !strcmp(m, "win")) { alts[0] = "super_l"; alts[1] = "super_r"; }
        else return false;
        for (int a = 0; a < 3 && alts[a]; a++) {
            uint8_t kc = xcb_keysym_to_keycode(x, name_to_keysym(alts[a]));
            if (kc) dst[cnt++] = kc;
        }
        if (cnt == 0) return false;
        hk->mod_cnt[hk->nmods++] = cnt;
    }
    hk->key = xcb_keysym_to_keycode(x, name_to_keysym(parts[np - 1]));
    return hk->key != 0;
}

static inline bool km_bit(const uint8_t km[32], uint8_t c) { return (km[c >> 3] & (1u << (c & 7))) != 0; }
static inline void km_set(uint8_t km[32], uint8_t c, bool on) {
    if (on) km[c >> 3] |= (uint8_t)(1u << (c & 7));
    else    km[c >> 3] &= (uint8_t)~(1u << (c & 7));
}

/* ---------------------------------------------------------------- Core singleton */
struct pacer_core {
    char key[64];
    char exe[128];
    char cfg_dir[384];
    char presets_dir[448];
    char preset_path[512];
    char settings_path[448];
    char shm_path[576];

    /* 32-bit lock-free atomics (safe on x86_64 and i686 without -latomic) */
    uint32_t enabled;
    uint32_t mode;
    uint32_t fps_bits;
    uint32_t present_mode;      /* int32_t cast */
    uint32_t has_preset;
    uint32_t osd_enabled;
    uint32_t osd_until_ms;      /* ms since boot_ns */
    uint32_t attached;
    uint32_t save_at_ms;        /* ms since boot_ns */
    uint32_t window;            /* X11 Window ID */
    uint32_t background;
    uint32_t bg_fps_bits;
    uint32_t measured_fps_bits;
    uint32_t display_hz_bits;
    uint32_t reload_req;

    int64_t boot_ns;

    /* settings (written on init & aux thread) */
    float bg_fps_global;
    float bg_fps_preset;
    float values[MAX_VALUES];
    int   nvalues;
    float step;
    float default_fps;
    float osd_seconds;
    bool  hotkeys_enabled;
    bool  osd_always;
    bool  default_enabled;
    uint32_t default_mode;
    bool  ignored;
    bool  osd_all;
    char  hk_spec[4][64];

    /* pacing state (present thread only) */
    int64_t target;
    int64_t last_present;
    int64_t pending_wait;
    int64_t wake_ns;
    int64_t pre_release_ns;
    int64_t last_start;
    uint32_t last_mode;

    /* proactive hybrid waiter ring buffer */
    int64_t sleep_errs[SLEEP_RING];
    int     sleep_err_idx;
    int     sleep_err_n;
    int64_t spin_ns;
    int64_t med_err_ns;
    int64_t p90_err_ns;
    int64_t coarse_err_ns;
    int64_t coarse_jitter_ns;
    int64_t phase_debt;

    /* balanced robust work-time estimator */
    int64_t work_ring[WORK_RING];
    int     work_idx;
    int     work_n;
    int64_t work_est;

    /* smooth present-call duration tracker */
    int64_t pc_ring[PC_RING];
    int     pc_idx;
    int     pc_n;

    /* long-run stats state (present thread only) */
    bool     st_en;
    uint32_t st_mode;
    float    st_fps;

    struct pacer_shm *shm;
    int shm_fd;

    int64_t preset_mtime;
    int64_t preset_size;
};

static struct pacer_core g_core;
static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t g_cfg_lock = PTHREAD_MUTEX_INITIALIZER;

static inline uint32_t rel_ms(int64_t now) {
    int64_t d = (now - g_core.boot_ns) / 1000000LL;
    return d > 0 ? (uint32_t)d + 1u : 1u;
}

static int cmp_float(const void *a, const void *b) {
    float fa = *(const float *)a, fb = *(const float *)b;
    return (fa > fb) - (fa < fb);
}

static void sort_i64(int64_t *a, int n) {
    /* Insertion sort: very fast for n <= 64 */
    for (int i = 1; i < n; i++) {
        int64_t v = a[i];
        int j = i - 1;
        while (j >= 0 && a[j] > v) { a[j + 1] = a[j]; j--; }
        a[j + 1] = v;
    }
}

static void show_osd(void) {
    int64_t until = pacer_now_ns() + (int64_t)((double)g_core.osd_seconds * 1e9);
    a_store32(&g_core.osd_until_ms, rel_ms(until));
}

static void load_settings(void) {
    struct kv_list kv;
    read_kv(g_core.settings_path, &kv);
    static const char *names[4] = {"hotkey_up", "hotkey_down", "hotkey_toggle", "hotkey_mode"};
    for (int i = 0; i < 4; i++) {
        const char *v = kv_get(&kv, names[i]);
        if (v) snprintf(g_core.hk_spec[i], sizeof g_core.hk_spec[i], "%s", v);
    }
    const char *v;
    if ((v = kv_get(&kv, "hotkeys"))) g_core.hotkeys_enabled = parse_bool(v);
    if ((v = kv_get(&kv, "step"))) { float s = (float)atof(v); g_core.step = s > 0.1f ? s : 0.1f; }
    g_core.nvalues = 0;
    if ((v = kv_get(&kv, "hotkey_values"))) {
        const char *p = v;
        while (*p && g_core.nvalues < MAX_VALUES) {
            char *end = NULL;
            float f = strtof(p, &end);
            if (end == p) { p++; continue; }
            if (f >= 1.0f && f <= FPS_MAX) g_core.values[g_core.nvalues++] = f;
            p = end;
        }
        if (g_core.nvalues > 1) {
            qsort(g_core.values, (size_t)g_core.nvalues, sizeof(float), cmp_float);
            int w = 1;
            for (int i = 1; i < g_core.nvalues; i++)
                if (f_abs(g_core.values[i] - g_core.values[w - 1]) >= 1e-3f)
                    g_core.values[w++] = g_core.values[i];
            g_core.nvalues = w;
        }
    }
    if ((v = kv_get(&kv, "default_fps"))) { float f = (float)atof(v); g_core.default_fps = f >= 1.0f ? f : 1.0f; }
    if ((v = kv_get(&kv, "osd"))) a_store32(&g_core.osd_enabled, parse_bool(v) ? 1u : 0u);
    if ((v = kv_get(&kv, "osd_seconds"))) g_core.osd_seconds = (float)atof(v);
    if ((v = kv_get(&kv, "osd_always"))) g_core.osd_always = parse_bool(v);
    if ((v = kv_get(&kv, "default_enabled"))) g_core.default_enabled = parse_bool(v);
    if ((v = kv_get(&kv, "default_mode"))) g_core.default_mode = pacer_mode_from_str(v, PACER_MODE_SMOOTH);
    if ((v = kv_get(&kv, "osd_all_apps"))) g_core.osd_all = parse_bool(v);
    g_core.bg_fps_global = 0.0f;
    if ((v = kv_get(&kv, "background_fps"))) {
        float b = (float)atof(v);
        if (b < 0.0f) b = 0.0f;
        if (b > FPS_MAX) b = FPS_MAX;
        g_core.bg_fps_global = b;
    }
    a_storef(&g_core.bg_fps_bits, g_core.bg_fps_preset >= 0.0f ? g_core.bg_fps_preset : g_core.bg_fps_global);
    float hz = 0.0f;
    if ((v = kv_get(&kv, "display_hz"))) {
        float h = (float)atof(v);
        if (h >= 20.0f && h <= 2000.0f) hz = h;
    }
    a_storef(&g_core.display_hz_bits, hz);

    const char *ign = "plasmashell,kwin_wayland,kwin_x11,gnome-shell,xwayland,steamwebhelper,"
                      "chrome,chromium,firefox,electron,code,discord,obs,gamescope,pacer";
    if ((v = kv_get(&kv, "ignore"))) ign = v;
    const char *dis = getenv("DISABLE_PACER");
    const char *force = getenv("PACER_FORCE_HOOK");
    if (dis && *dis && *dis != '0') ign = "*";
    g_core.ignored = false;
    if (!(force && *force && *force != '0')) {
        char ibuf[512];
        snprintf(ibuf, sizeof ibuf, "%s", ign);
        char *p = ibuf;
        while (*p) {
            char *comma = strchr(p, ',');
            if (comma) *comma = '\0';
            char *t = trim_inplace(p);
            if (!strcmp(t, "*") || (*t && !strcmp(t, g_core.key))) { g_core.ignored = true; break; }
            if (!comma) break;
            p = comma + 1;
        }
    }
}

static bool load_preset(bool initial) {
    struct kv_list kv;
    bool ok = read_kv(g_core.preset_path, &kv);
    file_sig(g_core.preset_path, &g_core.preset_mtime, &g_core.preset_size);
    bool en;
    uint32_t mode;
    float fps;
    int32_t pm = PACER_PM_KEEP;
    if (ok) {
        const char *e = kv_get(&kv, "enabled");
        en = e ? parse_bool(e) : true;
        const char *f = kv_get(&kv, "fps");
        fps = f ? (float)atof(f) : g_core.default_fps;
        const char *m = kv_get(&kv, "mode");
        mode = m ? pacer_mode_from_str(m, PACER_MODE_SMOOTH) : PACER_MODE_SMOOTH;
        const char *p = kv_get(&kv, "present_mode");
        if (p) {
            if (!strcmp(p, "immediate")) pm = 0;
            else if (!strcmp(p, "mailbox")) pm = 1;
            else if (!strcmp(p, "fifo")) pm = 2;
            else if (!strcmp(p, "fifo_relaxed")) pm = 3;
        }
    } else {
        en = g_core.default_enabled;
        fps = g_core.default_fps;
        mode = g_core.default_mode;
    }
    if (!(fps > 0.0f)) fps = g_core.default_fps;
    if (fps > FPS_MAX) fps = FPS_MAX;

    g_core.bg_fps_preset = -1.0f;
    if (ok) {
        const char *b = kv_get(&kv, "background_fps");
        if (b) {
            if (!strcmp(b, "off") || !strcmp(b, "0")) g_core.bg_fps_preset = 0.0f;
            else if (*b && strcmp(b, "global") != 0) {
                float bf = (float)atof(b);
                if (bf < 1.0f) bf = 1.0f;
                if (bf > FPS_MAX) bf = FPS_MAX;
                g_core.bg_fps_preset = bf;
            }
        }
    }
    a_storef(&g_core.bg_fps_bits, g_core.bg_fps_preset >= 0.0f ? g_core.bg_fps_preset : g_core.bg_fps_global);

    bool prev_en = a_load32(&g_core.enabled) != 0;
    uint32_t prev_mode = a_load32(&g_core.mode);
    float prev_fps = a_loadf(&g_core.fps_bits);
    bool changed = (en != prev_en) || (mode != prev_mode) || (f_abs(fps - prev_fps) > 1e-3f);

    a_store32(&g_core.has_preset, ok ? 1u : 0u);
    a_store32(&g_core.enabled, en ? 1u : 0u);
    a_store32(&g_core.mode, mode);
    a_storef(&g_core.fps_bits, fps);
    a_store32(&g_core.present_mode, (uint32_t)pm);

    if (changed && !initial) {
        pacer_log("preset reloaded: enabled=%d fps=%.2f mode=%s", (int)en, fps, pacer_mode_name(mode));
        show_osd();
    }
    return ok;
}

static void save_preset(void) {
    mkdirs(g_core.presets_dir);
    struct kv_list kv;
    read_kv(g_core.preset_path, &kv);
    if (!kv_get(&kv, "name")) kv_set(&kv, "name", basename_any(g_core.exe));
    kv_set(&kv, "enabled", a_load32(&g_core.enabled) ? "1" : "0");
    char b[32];
    snprintf(b, sizeof b, "%g", a_loadf(&g_core.fps_bits));
    kv_set(&kv, "fps", b);
    kv_set(&kv, "mode", pacer_mode_name(a_load32(&g_core.mode)));
    char tmp[544];
    snprintf(tmp, sizeof tmp, "%s.tmp.%d", g_core.preset_path, (int)getpid());
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fputs("# pacer preset (edited in-game)\n", f);
    for (int i = 0; i < kv.count; i++)
        fprintf(f, "%s = %s\n", kv.items[i].k, kv.items[i].v);
    fclose(f);
    rename(tmp, g_core.preset_path);
    file_sig(g_core.preset_path, &g_core.preset_mtime, &g_core.preset_size);
    a_store32(&g_core.has_preset, 1u);
    pacer_log("preset saved: %s", g_core.preset_path);
}

static void apply_hotkey(int which) {
    float cur = a_loadf(&g_core.fps_bits);
    float f = cur;
    bool list = g_core.nvalues > 0 && which < 2;
    switch (which) {
    case 0:
        if (list) {
            f = g_core.values[g_core.nvalues - 1];
            for (int i = 0; i < g_core.nvalues; i++)
                if (g_core.values[i] > cur + 1e-3f) { f = g_core.values[i]; break; }
        } else {
            f = f_floor(f / g_core.step + 1e-3f) * g_core.step + g_core.step;
        }
        a_store32(&g_core.enabled, 1u);
        break;
    case 1:
        if (list) {
            f = g_core.values[0];
            for (int i = g_core.nvalues - 1; i >= 0; i--)
                if (g_core.values[i] < cur - 1e-3f) { f = g_core.values[i]; break; }
        } else {
            f = f_ceil(f / g_core.step - 1e-3f) * g_core.step - g_core.step;
        }
        a_store32(&g_core.enabled, 1u);
        break;
    case 2:
        a_store32(&g_core.enabled, a_load32(&g_core.enabled) ? 0u : 1u);
        break;
    case 3:
        a_store32(&g_core.mode, (a_load32(&g_core.mode) + 1u) % PACER_MODE_COUNT);
        break;
    }
    if (!list) {
        float mn = g_core.step < 5.0f ? 5.0f : g_core.step;
        if (f < mn) f = mn;
        if (f > FPS_MAX) f = FPS_MAX;
    }
    a_storef(&g_core.fps_bits, f);
    pacer_log("hotkey %d -> enabled=%u fps=%.2f mode=%s", which, a_load32(&g_core.enabled),
         f, pacer_mode_name(a_load32(&g_core.mode)));
    show_osd();
    a_store32(&g_core.save_at_ms, rel_ms(pacer_now_ns() + 700000000LL));
}

static bool bg_wanted(void) {
    return a_loadf(&g_core.bg_fps_bits) > 0.0f &&
           (a_load32(&g_core.has_preset) != 0 || g_core.default_enabled);
}

static void core_init_once(void) {
    memset(&g_core, 0, sizeof g_core);
    g_core.boot_ns = pacer_now_ns();
    g_core.shm_fd = -1;
    g_core.preset_mtime = g_core.preset_size = -1;
    g_core.step = 5.0f;
    g_core.default_fps = 60.0f;
    g_core.osd_seconds = 2.5f;
    g_core.hotkeys_enabled = true;
    g_core.bg_fps_preset = -1.0f;
    g_core.last_mode = 99u;
    g_core.st_mode = 99u;
    g_core.st_fps = -1.0f;
    g_core.spin_ns = 120000;
    g_core.med_err_ns = 30000;
    g_core.p90_err_ns = 80000;
    g_core.coarse_err_ns = 60000;
    g_core.coarse_jitter_ns = 40000;
    g_core.phase_debt = 0;

    a_store32(&g_core.mode, PACER_MODE_SMOOTH);
    a_storef(&g_core.fps_bits, 60.0f);
    a_store32(&g_core.present_mode, (uint32_t)PACER_PM_KEEP);
    a_store32(&g_core.osd_enabled, 1u);

    snprintf(g_core.hk_spec[0], sizeof g_core.hk_spec[0], "ctrl+shift+pgup");
    snprintf(g_core.hk_spec[1], sizeof g_core.hk_spec[1], "ctrl+shift+pgdn");
    snprintf(g_core.hk_spec[2], sizeof g_core.hk_spec[2], "ctrl+shift+end");
    snprintf(g_core.hk_spec[3], sizeof g_core.hk_spec[3], "ctrl+shift+home");

    process_identity(g_core.key, g_core.exe);
    config_dir(g_core.cfg_dir, sizeof g_core.cfg_dir);
    snprintf(g_core.presets_dir, sizeof g_core.presets_dir, "%s/presets", g_core.cfg_dir);
    snprintf(g_core.settings_path, sizeof g_core.settings_path, "%s/settings.conf", g_core.cfg_dir);
    snprintf(g_core.preset_path, sizeof g_core.preset_path, "%s/%s.conf", g_core.presets_dir, g_core.key);

    load_settings();
    load_preset(true);
    pacer_log("key=%s exe=%s preset=%s enabled=%u fps=%.2f mode=%s", g_core.key, g_core.exe,
         a_load32(&g_core.has_preset) ? "yes" : "no", a_load32(&g_core.enabled),
         a_loadf(&g_core.fps_bits), pacer_mode_name(a_load32(&g_core.mode)));
}

static inline void ensure_init(void) { pthread_once(&g_once, core_init_once); }

static void pin_library(void) {
    Dl_info info;
    if (dladdr((void *)&pin_library, &info) && info.dli_fname)
        dlopen(info.dli_fname, RTLD_NOW | RTLD_NOLOAD | RTLD_NODELETE);
}

static void shm_unlink_atexit(void) {
    if (g_core.shm_path[0]) unlink(g_core.shm_path);
}

/* ---------------------------------------------------------------- event-driven 0-wakeup aux_loop */
static void eval_hotkeys(struct hotkey hk[4], const uint8_t km[32], int64_t now, bool *any_repeat_held) {
    *any_repeat_held = false;
    for (int i = 0; i < 4; i++) {
        struct hotkey *h = &hk[i];
        if (!h->key) continue;
        bool mods = true;
        for (int m = 0; m < h->nmods; m++) {
            bool any = false;
            for (int a = 0; a < h->mod_cnt[m]; a++)
                any |= km_bit(km, h->mods[m][a]);
            mods &= any;
        }
        bool pressed = mods && km_bit(km, h->key);
        if (pressed && !h->down) {
            apply_hotkey(i);
            h->next_repeat = now + 400000000LL;
        } else if (pressed && i < 2) {
            if (now >= h->next_repeat) {
                apply_hotkey(i);
                h->next_repeat = now + 90000000LL;
            }
        }
        h->down = pressed;
        if (pressed && i < 2) *any_repeat_held = true;
    }
}

static void *aux_loop(void *arg) {
    (void)arg;
    prctl(PR_SET_NAME, "pacer-aux", 0, 0, 0);

    int ino_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    int wd_cfg = -1, wd_pre = -1;
    if (ino_fd >= 0) {
        mkdirs(g_core.presets_dir);
        wd_cfg = inotify_add_watch(ino_fd, g_core.cfg_dir,
                                   IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE | IN_DELETE | IN_ATTRIB);
        wd_pre = inotify_add_watch(ino_fd, g_core.presets_dir,
                                   IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE | IN_DELETE | IN_ATTRIB);
    }

    struct xcb_api x;
    bool have_x = xcb_open_conn(&x, true, true);
    struct hotkey hk[4];
    memset(hk, 0, sizeof hk);

    if (have_x && g_core.hotkeys_enabled) {
        for (int i = 0; i < 4; i++)
            if (!parse_hotkey(&x, g_core.hk_spec[i], &hk[i]))
                pacer_log("hotkey '%s' not usable", g_core.hk_spec[i]);
    }
    pacer_log("aux: inotify=%s xcb=%s xi2=%s",
         (wd_cfg >= 0 && wd_pre >= 0) ? "on" : "poll",
         have_x ? "on" : "off",
         (have_x && x.xi_ok) ? "on (0-wakeup)" : "fallback");

    int64_t settings_m = -1, settings_s = -1;
    file_sig(g_core.settings_path, &settings_m, &settings_s);

    bool need_focus_check = bg_wanted();
    bool repeat_held = false;

    for (;;) {
        int64_t now = pacer_now_ns();
        uint32_t now_ms = rel_ms(now);

        /* Handle debounced preset save */
        uint32_t sa = a_load32(&g_core.save_at_ms);
        if (sa && (int32_t)(now_ms - sa) >= 0) {
            a_store32(&g_core.save_at_ms, 0u);
            pthread_mutex_lock(&g_cfg_lock);
            save_preset();
            pthread_mutex_unlock(&g_cfg_lock);
        }

        /* Process any pending XCB events (focus PropertyNotify + XI2 RawKey events) */
        if (have_x && !x.has_error(x.c)) {
            bool kmap_changed = false;
            bool key_event = false;
            bool trigger_pressed = false;
            xcb_generic_event_t *ev;
            while ((ev = x.poll_event(x.c)) != NULL) {
                uint8_t rt = ev->response_type & ~0x80u;
                if (rt == XCB_PROPERTY_NOTIFY) {
                    xcb_property_notify_event_t *pe = (xcb_property_notify_event_t *)ev;
                    if (pe->atom == x.a_active) need_focus_check = true;
                } else if (rt == XCB_MAPPING_NOTIFY) {
                    kmap_changed = true;
                } else if (rt == XCB_GE_GENERIC && x.xi_ok) {
                    struct xi_raw_key_ev *ke = (struct xi_raw_key_ev *)ev;
                    if (ke->ext == x.xi_opcode) {
                        if (ke->evtype == XI_RAW_KEY_PRESS || ke->evtype == XI_RAW_KEY_RELEASE) {
                            if (ke->detail < 256) {
                                bool press = (ke->evtype == XI_RAW_KEY_PRESS);
                                km_set(x.keystate, (uint8_t)ke->detail, press);
                                key_event = true;
                                if (press) {
                                    for (int i = 0; i < 4; i++)
                                        if (hk[i].key == (uint8_t)ke->detail) trigger_pressed = true;
                                }
                            }
                        }
                    }
                }
                free(ev);
            }
            if (kmap_changed) {
                xcb_load_keymap(&x);
                pthread_mutex_lock(&g_cfg_lock);
                for (int i = 0; i < 4; i++) parse_hotkey(&x, g_core.hk_spec[i], &hk[i]);
                pthread_mutex_unlock(&g_cfg_lock);
            }
            if (g_core.hotkeys_enabled) {
                if (x.xi_ok) {
                    if (trigger_pressed || repeat_held) {
                        /* Authoritative modifier/key resync prevents stuck keys across XWayland grabs */
                        xcb_query_keymap_reply_t *kr = x.query_keymap_reply(x.c, x.query_keymap(x.c), NULL);
                        if (kr) { memcpy(x.keystate, kr->keys, 32); free(kr); }
                    }
                    if (key_event || repeat_held) eval_hotkeys(hk, x.keystate, now, &repeat_held);
                } else {
                    /* Fallback XCB keymap query when XInput2 unavailable */
                    xcb_query_keymap_reply_t *kr = x.query_keymap_reply(x.c, x.query_keymap(x.c), NULL);
                    if (kr) {
                        eval_hotkeys(hk, kr->keys, now, &repeat_held);
                        free(kr);
                    }
                }
            } else {
                repeat_held = false;
            }
            if (need_focus_check) {
                need_focus_check = false;
                if (bg_wanted()) {
                    int fc = xcb_check_focus(&x, a_load32(&g_core.window));
                    bool bg = (fc == 0);
                    if (bg != (a_load32(&g_core.background) != 0)) {
                        a_store32(&g_core.background, bg ? 1u : 0u);
                        pacer_log("%s -> limit %s", bg ? "background" : "foreground",
                             bg ? "background fps" : "normal");
                    }
                } else if (a_load32(&g_core.background)) {
                    a_store32(&g_core.background, 0u);
                }
            }
        } else if (!bg_wanted() && a_load32(&g_core.background)) {
            a_store32(&g_core.background, 0u);
        }

        /* Compute minimal poll timeout: -1 (0 wakeups/sec!) whenever fully event-driven */
        int timeout_ms = -1;
        if (wd_cfg < 0 || wd_pre < 0) timeout_ms = 250;
        if (have_x && g_core.hotkeys_enabled && !x.xi_ok) {
            if (timeout_ms < 0 || timeout_ms > 20) timeout_ms = 20;
        }
        if (repeat_held) {
            if (timeout_ms < 0 || timeout_ms > 30) timeout_ms = 30;
        }
        sa = a_load32(&g_core.save_at_ms);
        if (sa) {
            int32_t rem = (int32_t)(sa - rel_ms(pacer_now_ns()));
            int r = rem > 1 ? rem : 1;
            if (timeout_ms < 0 || timeout_ms > r) timeout_ms = r;
        }

        struct pollfd pfds[2];
        int nfds = 0;
        int idx_ino = -1, idx_xcb = -1;
        if (ino_fd >= 0) { idx_ino = nfds; pfds[nfds].fd = ino_fd; pfds[nfds].events = POLLIN; pfds[nfds].revents = 0; nfds++; }
        if (have_x && x.fd >= 0 && !x.has_error(x.c)) {
            idx_xcb = nfds; pfds[nfds].fd = x.fd; pfds[nfds].events = POLLIN; pfds[nfds].revents = 0; nfds++;
        }

        if (nfds > 0) {
            poll(pfds, (nfds_t)nfds, timeout_ms);
        } else {
            struct timespec ts = {0, (timeout_ms > 0 ? timeout_ms : 250) * 1000000L};
            nanosleep(&ts, NULL);
        }

        bool check_files = (wd_cfg < 0 || wd_pre < 0);
        if (idx_ino >= 0 && (pfds[idx_ino].revents & POLLIN)) {
            char ibuf[2048] __attribute__((aligned(__alignof__(struct inotify_event))));
            while (read(ino_fd, ibuf, sizeof ibuf) > 0) {}
            check_files = true;
            if (wd_pre < 0) {
                wd_pre = inotify_add_watch(ino_fd, g_core.presets_dir,
                                           IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE | IN_DELETE | IN_ATTRIB);
            }
        }
        if (check_files) {
            int64_t m, s;
            file_sig(g_core.settings_path, &m, &s);
            if (m != settings_m || s != settings_s) {
                settings_m = m; settings_s = s;
                pthread_mutex_lock(&g_cfg_lock);
                load_settings();
                if (have_x) {
                    for (int i = 0; i < 4; i++) parse_hotkey(&x, g_core.hk_spec[i], &hk[i]);
                }
                load_preset(false);
                pthread_mutex_unlock(&g_cfg_lock);
                need_focus_check = true;
            }
            file_sig(g_core.preset_path, &m, &s);
            if ((m != g_core.preset_mtime || s != g_core.preset_size) && !a_load32(&g_core.save_at_ms)) {
                pthread_mutex_lock(&g_cfg_lock);
                load_preset(false);
                pthread_mutex_unlock(&g_cfg_lock);
                need_focus_check = true;
            }
        }
        (void)idx_xcb;
    }
    return NULL;
}

void pacer_attach(uint32_t api) {
    ensure_init();
    if (g_core.ignored) return;
    if (__atomic_exchange_n(&g_core.attached, 1u, __ATOMIC_ACQ_REL) != 0) return;

    pin_library();
    char st_dir[384], run_dir[448];
    state_dir(st_dir, sizeof st_dir);
    snprintf(run_dir, sizeof run_dir, "%s/run", st_dir);
    mkdirs(run_dir);
    snprintf(g_core.shm_path, sizeof g_core.shm_path, "%s/%s.%d.shm", run_dir, g_core.key, (int)getpid());
    g_core.shm_fd = open(g_core.shm_path, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (g_core.shm_fd >= 0 && ftruncate(g_core.shm_fd, (off_t)sizeof(struct pacer_shm)) == 0) {
        void *p = mmap(NULL, sizeof(struct pacer_shm), PROT_READ | PROT_WRITE, MAP_SHARED, g_core.shm_fd, 0);
        if (p != MAP_FAILED) {
            g_core.shm = (struct pacer_shm *)p;
            memset(g_core.shm, 0, sizeof *g_core.shm);
            g_core.shm->version = PACER_SHM_VERSION;
            g_core.shm->pid = (uint32_t)getpid();
            g_core.shm->api = api;
            snprintf(g_core.shm->key, sizeof g_core.shm->key, "%s", g_core.key);
            snprintf(g_core.shm->exe, sizeof g_core.shm->exe, "%s", g_core.exe);
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            g_core.shm->start_ns = (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
            g_core.shm->present_mode = 0xffffffffu;
            __atomic_store_n(&g_core.shm->magic, PACER_SHM_MAGIC, __ATOMIC_RELEASE);
            flock(g_core.shm_fd, LOCK_EX | LOCK_NB);
        }
    }
    atexit(shm_unlink_atexit);

    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&attr, 256u * 1024u); /* lean 256 KB stack vs 8 MB default */
    if (pthread_create(&th, &attr, aux_loop, NULL) != 0)
        pacer_log("failed to start aux thread");
    pthread_attr_destroy(&attr);
    pacer_log("attached api=%u shm=%s", api, g_core.shm_path);
}

void pacer_reload_now(void) {
    ensure_init();
    pthread_mutex_lock(&g_cfg_lock);
    load_settings();
    load_preset(false);
    pthread_mutex_unlock(&g_cfg_lock);
}

void pacer_set_effective_present_mode(uint32_t pm, uint32_t w, uint32_t h) {
    if (!g_core.shm) return;
    g_core.shm->present_mode = pm;
    g_core.shm->width = w;
    g_core.shm->height = h;
}

bool    pacer_active(void) { ensure_init(); return a_load32(&g_core.enabled) != 0; }
int32_t pacer_present_mode_override(void) { ensure_init(); return (int32_t)a_load32(&g_core.present_mode); }
bool    pacer_osd_enabled(void) { ensure_init(); return a_load32(&g_core.osd_enabled) != 0; }
bool    pacer_ignored(void) { ensure_init(); return g_core.ignored; }
bool    pacer_wants_osd(void) {
    ensure_init();
    return a_load32(&g_core.osd_enabled) != 0 && !g_core.ignored &&
           (a_load32(&g_core.has_preset) != 0 || g_core.default_enabled || g_core.osd_all);
}
void    pacer_set_window(uint64_t win) {
    if (win) a_store32(&g_core.window, (uint32_t)win);
}

void pacer_get_osd_state(struct pacer_osd_state *out) {
    ensure_init();
    uint32_t until = a_load32(&g_core.osd_until_ms);
    bool vis = false;
    if (a_load32(&g_core.osd_enabled) != 0) {
        if (g_core.osd_always) {
            vis = true;
        } else if (until != 0) {
            if ((int32_t)(rel_ms(pacer_now_ns()) - until) < 0) {
                vis = true;
            } else {
                /* Clear expired timestamp so steady frames skip clock_gettime and avoid 24.8d wrap */
                __atomic_compare_exchange_n(&g_core.osd_until_ms, &until, 0u, false,
                                            __ATOMIC_RELAXED, __ATOMIC_RELAXED);
            }
        }
    }
    out->visible      = vis;
    out->enabled      = a_load32(&g_core.enabled) != 0;
    out->mode         = a_load32(&g_core.mode);
    out->fps          = a_loadf(&g_core.fps_bits);
    out->measured_fps = a_loadf(&g_core.measured_fps_bits);
}

/* ---------------------------------------------------------------- high-precision hybrid waiter */
static inline void ensure_timer_slack(void) {
    static __thread bool slack_set = false;
    if (!slack_set) {
        prctl(PR_SET_TIMERSLACK, 1UL, 0, 0, 0);
        slack_set = true;
    }
}

static inline void abs_sleep(int64_t wake) {
    struct timespec ts;
    ts.tv_sec = (time_t)(wake / 1000000000LL);
    ts.tv_nsec = (long)(wake % 1000000000LL);
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) {}
}

static void record_sleep_err(int64_t err) {
    if (err < 0) err = 0;
    if (err > 3000000) err = 3000000;
    g_core.sleep_errs[g_core.sleep_err_idx] = err;
    g_core.sleep_err_idx = (g_core.sleep_err_idx + 1) % SLEEP_RING;
    if (g_core.sleep_err_n < SLEEP_RING) g_core.sleep_err_n++;

    int n = g_core.sleep_err_n;
    int64_t tmp[SLEEP_RING];
    memcpy(tmp, g_core.sleep_errs, (size_t)n * sizeof(int64_t));
    sort_i64(tmp, n);

    g_core.med_err_ns = tmp[n / 2];
    int idx90 = (n * 9) / 10;
    if (idx90 >= n) idx90 = n - 1;
    g_core.p90_err_ns = tmp[idx90];

    /* Proactive spin window: 2nd-largest overshoot + 35us guard, ignoring 1-off OS preemptions */
    int idx2 = (n >= 4) ? (n - 2) : (n - 1);
    int64_t s = tmp[idx2] + 35000;
    if (s < 45000) s = 45000;
    if (s > 750000) s = 750000;
    g_core.spin_ns = s;
}

static inline void cpu_pause_n(int n) {
#if defined(__x86_64__) || defined(__i386__)
    for (int i = 0; i < n; i++) __builtin_ia32_pause();
#else
    (void)n;
#endif
}

/* Exact deadline wait with 2-stage C-state wakeup, proactive overshoot tracking, and tiered spin. */
static void wait_until(int64_t deadline) {
    ensure_timer_slack();
    int64_t now = pacer_now_ns();
    int64_t rem = deadline - now;
    if (rem <= 0) return;

    /* Stage 1: for long sleeps (>2.2 ms), wake 1 ms early to bring core out of deep C-states */
    if (rem > 2200000) {
        int64_t wake1 = deadline - 1000000;
        abs_sleep(wake1);
        now = pacer_now_ns();
        rem = deadline - now;
        if (rem <= g_core.spin_ns) {
            /* Stage 1 overshot into spin zone: feed error so spin_ns adapts under heavy load */
            record_sleep_err(now - wake1);
        }
    }

    /* Stage 2: short high-accuracy sleep to (deadline - spin_ns) */
    if (rem > g_core.spin_ns) {
        int64_t wake = deadline - g_core.spin_ns;
        abs_sleep(wake);
        int64_t after = pacer_now_ns();
        record_sleep_err(after - wake);
        now = after;
        rem = deadline - now;
    }

    /* Stage 3: tiered low-contention spin loop */
    while (rem > 0) {
        if (rem > 30000)      cpu_pause_n(24);
        else if (rem > 6000)  cpu_pause_n(6);
        else                  cpu_pause_n(1);
        rem = deadline - pacer_now_ns();
    }
}

/* Spinless sleep for MODE_BALANCED post_present(): zero busy-spin CPU burn! */
static void wait_coarse(int64_t deadline) {
    ensure_timer_slack();
    int64_t now = pacer_now_ns();
    int64_t wake = deadline - g_core.coarse_err_ns;
    if (wake - now <= 150000) return; /* too short to sleep usefully */
    abs_sleep(wake);
    int64_t after = pacer_now_ns();
    int64_t err = after - wake;
    if (err < 0) err = 0;
    if (err > 1500000) err = 1500000;
    int64_t jitter = after - deadline;
    if (jitter < 0) jitter = -jitter;
    if (jitter > 1000000) jitter = 1000000;
    /* Separate EWMA for deep-sleep coarse wake offset & residual jitter */
    g_core.coarse_err_ns += (err - g_core.coarse_err_ns) / 8;
    g_core.coarse_jitter_ns += (jitter - g_core.coarse_jitter_ns) / 8;
}

/* ---------------------------------------------------------------- pacing math & stats */
static int64_t interval_for(float fps) {
    double iv = 1e9 / (double)fps;
    float hz = a_loadf(&g_core.display_hz_bits);
    if (hz > 0.0f) {
        double r = (double)hz / (double)fps;
        if (r >= 1.0) {
            double n = d_round(r);
            if (n >= 1.0 && d_abs(r - n) / n < 0.003) iv = n * 1e9 / (double)hz;
        } else {
            double n = d_round(1.0 / r);
            if (n >= 1.0 && d_abs(1.0 / r - n) / n < 0.003) iv = 1e9 / ((double)hz * n);
        }
    }
    int64_t res = d_llround(iv);
    return res < 1000 ? 1000 : res;
}

static void effective_cfg(bool *en, uint32_t *m, float *fps) {
    *en  = a_load32(&g_core.enabled) != 0;
    *m   = a_load32(&g_core.mode);
    *fps = a_loadf(&g_core.fps_bits);
    if (a_load32(&g_core.background) != 0) {
        float b = a_loadf(&g_core.bg_fps_bits);
        if (b > 0.0f) {
            *fps = (*en && *fps < b) ? *fps : b;
            *en  = true;
            *m   = PACER_MODE_SMOOTH;
        }
    }
}

static void stats_frame(int64_t ft, bool en, uint32_t mode, float fps, int64_t interval) {
    if (!en) { mode = 99u; fps = 0.0f; }
    if (en != g_core.st_en || mode != g_core.st_mode || f_abs(fps - g_core.st_fps) > 1e-3f) {
        g_core.st_en = en;
        g_core.st_mode = mode;
        g_core.st_fps = fps;
        g_core.shm->stat_n = 0;
        g_core.shm->stat_sum = g_core.shm->stat_sumsq = g_core.shm->stat_abs_dev = 0.0;
        g_core.shm->stat_s_sum = g_core.shm->stat_s_sumsq = 0.0;
        g_core.shm->stat_s_n = 0;
        g_core.last_start = 0;
        g_core.shm->stat_hitches = 0;
        g_core.shm->stat_target_ms = (float)((double)interval * 1e-6);
        g_core.shm->stat_reset_ns = pacer_now_ns();
        __atomic_thread_fence(__ATOMIC_RELEASE);
        return;
    }
    if (ft <= 0) return;
    double ms = (double)ft * 1e-6;
    double tgt = (double)interval * 1e-6;
    double lim = 4.0 * (tgt > 0.0 ? tgt : ms);
    if (lim < 250.0) lim = 250.0;
    if (ms > lim) { g_core.shm->stat_hitches++; return; }
    g_core.shm->stat_sum += ms;
    g_core.shm->stat_sumsq += ms * ms;
    g_core.shm->stat_abs_dev += tgt > 0.0 ? d_abs(ms - tgt) : 0.0;
    g_core.shm->stat_n++;
}

static void stats_start(int64_t start) {
    int64_t prev = g_core.last_start;
    g_core.last_start = start;
    if (!g_core.shm || !prev || start <= prev) return;
    double ms = (double)(start - prev) * 1e-6;
    double tgt = (double)g_core.shm->stat_target_ms;
    double lim = 4.0 * (tgt > 0.0 ? tgt : ms);
    if (lim < 250.0) lim = 250.0;
    if (ms > lim) return;
    g_core.shm->stat_s_sum += ms;
    g_core.shm->stat_s_sumsq += ms * ms;
    g_core.shm->stat_s_n++;
}

static void record_frame(int64_t t, int64_t waited, bool en, uint32_t mode, float fps, int64_t interval) {
    int64_t ft = g_core.last_present ? (t - g_core.last_present) : 0;
    g_core.last_present = t;
    if (ft > 0) {
        float inst = 1e9f / (float)ft;
        float m = a_loadf(&g_core.measured_fps_bits);
        a_storef(&g_core.measured_fps_bits, m <= 0.0f ? inst : m + (inst - m) * 0.08f);
    }
    if (!g_core.shm) return;
    stats_frame(ft, en, mode, fps, en && fps > 0.0f ? interval : 0);
    uint32_t h = g_core.shm->ring_head;
    g_core.shm->frametime_ms[h % PACER_RING] = (float)((double)ft * 1e-6);
    g_core.shm->wait_ms[h % PACER_RING]      = (float)((double)waited * 1e-6);
    g_core.shm->enabled         = a_load32(&g_core.enabled);
    g_core.shm->mode            = a_load32(&g_core.mode);
    g_core.shm->fps_target      = a_loadf(&g_core.fps_bits);
    g_core.shm->has_preset      = a_load32(&g_core.has_preset);
    g_core.shm->flags           = a_load32(&g_core.background) ? 1u : 0u;
    g_core.shm->last_present_ns = t;
    g_core.shm->frames++;
    g_core.shm->heartbeat++;
    __atomic_store_n(&g_core.shm->ring_head, (h + 1u) % PACER_RING, __ATOMIC_RELEASE);
}

/* Bounded phase-debt slewing: eliminates long-short zigzag judder after late frames
 * while recovering exact long-term average FPS over subsequent frames! */
static inline int64_t advance_deadline(int64_t dl, int64_t now, int64_t interval) {
    if (dl == 0 || dl - now > interval + interval / 2 || now - dl > interval / 2) {
        g_core.phase_debt = 0;
        return now;
    }
    if (now > dl) {
        int64_t late = now - dl;
        g_core.phase_debt += late;
        int64_t cap = interval / 2;
        if (g_core.phase_debt > cap) g_core.phase_debt = cap;
        return now;
    }
    return dl;
}

static inline int64_t next_grid_target(int64_t dl, int64_t interval) {
    int64_t pay = 0;
    if (g_core.phase_debt > 0) {
        int64_t max_pay = interval / 64;
        if (max_pay > 130000) max_pay = 130000;
        pay = g_core.phase_debt < max_pay ? g_core.phase_debt : max_pay;
        g_core.phase_debt -= pay;
    }
    return dl + interval - pay;
}

static void record_work_sample(int64_t work, int64_t interval) {
    /* Reject obvious hitches/outliers (> 1.5x interval) so one spike never poisons Balanced latency */
    if (work <= 0 || work > interval + interval / 2) return;
    if (work > interval) work = interval;
    g_core.work_ring[g_core.work_idx] = work;
    g_core.work_idx = (g_core.work_idx + 1) % WORK_RING;
    if (g_core.work_n < WORK_RING) g_core.work_n++;

    int n = g_core.work_n;
    int64_t tmp[WORK_RING];
    memcpy(tmp, g_core.work_ring, (size_t)n * sizeof(int64_t));
    sort_i64(tmp, n);

    /* p94 quantile: absorbs 94% of normal CPU variance while keeping input->present latency tight */
    int idx = (n * 94) / 100;
    if (idx >= n) idx = n - 1;
    int64_t est = tmp[idx];

    /* Fast upward response if the last 3 consecutive frames are all higher than est */
    if (n >= 3) {
        int64_t mn3 = g_core.work_ring[(g_core.work_idx + WORK_RING - 1) % WORK_RING];
        for (int k = 2; k <= 3; k++) {
            int64_t w = g_core.work_ring[(g_core.work_idx + WORK_RING - k) % WORK_RING];
            if (w < mn3) mn3 = w;
        }
        if (mn3 > est) est = mn3;
    }
    g_core.work_est = est;
}

static int64_t pc_stabilize_hold(int64_t pc, int64_t interval) {
    int64_t cap = interval / 16;
    if (cap > 400000) cap = 400000;
    if (pc < 0 || pc > cap * 2) return 0;
    g_core.pc_ring[g_core.pc_idx] = pc;
    g_core.pc_idx = (g_core.pc_idx + 1) % PC_RING;
    if (g_core.pc_n < PC_RING) g_core.pc_n++;
    if (g_core.pc_n < 6) return 0;

    int n = g_core.pc_n;
    int64_t tmp[PC_RING];
    memcpy(tmp, g_core.pc_ring, (size_t)n * sizeof(int64_t));
    sort_i64(tmp, n);
    int64_t p15 = tmp[n / 6];
    int64_t p85 = tmp[(n * 5) / 6];
    /* Only add a tiny stabilizing hold when present call actually jitters (> 40us spread) */
    if (p85 - p15 < 40000) return 0;
    if (p85 > cap) p85 = cap;
    return p85;
}

void pacer_pre_present(void) {
    if (!a_load32(&g_core.attached)) return;
    int64_t now = pacer_now_ns();
    bool en;
    uint32_t m;
    float fps;
    effective_cfg(&en, &m, &fps);

    int64_t waited = g_core.pending_wait;
    g_core.pending_wait = 0;

    if (!en || !(fps > 0.0f)) {
        g_core.target = 0;
        g_core.last_mode = 99u;
        record_frame(now, 0, false, 99u, 0.0f, 0);
        return;
    }
    int64_t interval = interval_for(fps);
    if (m != g_core.last_mode) {
        g_core.target = 0;
        g_core.work_est = 0;
        g_core.work_n = 0;
        g_core.work_idx = 0;
        g_core.wake_ns = 0;
        g_core.pre_release_ns = 0;
        g_core.pc_n = 0;
        g_core.pc_idx = 0;
        g_core.phase_debt = 0;
        g_core.last_mode = m;
    }

    if (m == PACER_MODE_SMOOTH || m == PACER_MODE_BALANCED) {
        if (m == PACER_MODE_BALANCED && g_core.wake_ns) {
            record_work_sample(now - g_core.wake_ns, interval);
        }
        int64_t dl = advance_deadline(g_core.target, now, interval);
        if (dl > now) {
            wait_until(dl);
            int64_t done = pacer_now_ns();
            waited += done - now;
            now = done;
        }
        g_core.pre_release_ns = now;
        g_core.target = next_grid_target(dl, interval);
    }
    record_frame(now, waited, en, m, fps, interval);
}

void pacer_post_present(void) {
    if (!a_load32(&g_core.attached)) return;
    bool en;
    uint32_t m;
    float fps;
    effective_cfg(&en, &m, &fps);
    if (!en || !(fps > 0.0f) || m != g_core.last_mode) {
        stats_start(pacer_now_ns());
        return;
    }
    int64_t interval = interval_for(fps);
    int64_t now = pacer_now_ns();

    if (m == PACER_MODE_SMOOTH && g_core.pre_release_ns) {
        /* Measure TRUE present call duration (excludes wait overshoot & OSD), stabilize only if jittery */
        int64_t pc = now - g_core.pre_release_ns;
        int64_t hold_dur = pc_stabilize_hold(pc, interval);
        if (hold_dur > 0) {
            int64_t hold = g_core.pre_release_ns + hold_dur;
            if (hold > now && hold - now < interval / 8) {
                wait_until(hold);
                int64_t after = pacer_now_ns();
                g_core.pending_wait += after - now;
                now = after;
            }
        }
        g_core.pre_release_ns = 0;
    } else if (m == PACER_MODE_LATENCY) {
        /* Pace frame start with smooth phase recovery: lowest input lag + zero average FPS drift */
        int64_t dl = g_core.target;
        if (dl == 0 && g_core.last_start > 0 && now - g_core.last_start > 0 &&
            now - g_core.last_start < interval) {
            dl = g_core.last_start + interval;
        }
        dl = advance_deadline(dl, now, interval);
        if (dl > now) {
            wait_until(dl);
            int64_t after = pacer_now_ns();
            g_core.pending_wait += after - now;
            now = after;
        }
        g_core.target = next_grid_target(dl, interval);
    } else if (m == PACER_MODE_BALANCED) {
        /* Spinless coarse sleep after present, waking just in time for the game to finish on target */
        int64_t margin = g_core.coarse_jitter_ns * 2 + 90000;
        if (margin < 110000) margin = 110000;
        if (margin > 300000) margin = 300000;
        int64_t wake = g_core.target - g_core.work_est - margin;
        if (g_core.target && wake > now && wake - now < interval * 2) {
            wait_coarse(wake);
            int64_t after = pacer_now_ns();
            g_core.pending_wait += after - now;
            now = after;
        }
        g_core.wake_ns = now;
    }
    stats_start(now);
}
