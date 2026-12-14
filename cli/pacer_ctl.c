/* pacer-ctl: pure C11 CLI to control running hooked games (<30 KB, <1 ms, zero Python).
 * Usage:
 *   pacer-ctl [--key KEY] up|down|toggle|on|off|mode [smooth|latency|balanced]
 *   pacer-ctl [--key KEY] set <fps>
 *   pacer-ctl status
 */
#define _GNU_SOURCE
#include "../layer/src/shm.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef PACER_VERSION
#define PACER_VERSION "0.3.0"
#endif

#define MAX_KV 64
#define MAX_VALUES 128
#define MAX_LIVE 64
#define FPS_MAX 20000.0

static const char *MODES[3] = {"smooth", "latency", "balanced"};
static const char *API_NAMES[4] = {"?", "Vulkan", "OpenGL", "OpenGL (EGL)"};

static const char *USAGE =
    "pacer-ctl: change the limit of the running game from a terminal or a\n"
    "desktop-environment global shortcut (works for native Wayland games too).\n\n"
    "  pacer-ctl up|down|toggle|on|off|mode [smooth|latency|balanced]\n"
    "  pacer-ctl set 72          # set fps\n"
    "  pacer-ctl status\n"
    "Options: --key <preset key> (default: the most recently presenting hooked game)\n";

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

static bool valid_key(const char *k) {
    if (!k || !*k || !strcmp(k, ".") || !strcmp(k, "..")) return false;
    size_t n = strlen(k);
    if (n >= 64) return false;
    for (size_t i = 0; i < n; i++) {
        if (k[i] == '/' || k[i] == '\\') return false;
    }
    return true;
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

static char *trim_inplace(char *s) {
    while (*s && (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')) s++;
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r' || s[len - 1] == '\n'))
        s[--len] = '\0';
    return s;
}

struct kv_pair { char k[64]; char v[512]; };
struct kv_list { struct kv_pair items[MAX_KV]; int count; };

static bool read_kv(const char *path, struct kv_list *out) {
    out->count = 0;
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        char *l = trim_inplace(line);
        if (!*l || *l == '#' || *l == ';' || *l == '[') continue;
        char *eq = strchr(l, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = trim_inplace(l), *v = trim_inplace(eq + 1);
        if (!*k) continue;
        int idx = -1;
        for (int i = 0; i < out->count; i++)
            if (!strcmp(out->items[i].k, k)) { idx = i; break; }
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

static bool write_kv_atomic(const char *path, const struct kv_list *kv, const char *header) {
    char tmp[600];
    snprintf(tmp, sizeof tmp, "%s.tmp.%d", path, (int)getpid());
    FILE *f = fopen(tmp, "w");
    if (!f) return false;
    if (header && *header) fprintf(f, "# %s\n", header);
    for (int i = 0; i < kv->count; i++)
        fprintf(f, "%s = %s\n", kv->items[i].k, kv->items[i].v);
    bool err = ferror(f) != 0;
    if (fclose(f) != 0 || err) { unlink(tmp); return false; }
    if (rename(tmp, path) != 0) { unlink(tmp); return false; }
    return true;
}

static bool parse_bool(const char *s, bool def) {
    if (!s || !*s) return def;
    return !strcasecmp(s, "1") || !strcasecmp(s, "true") || !strcasecmp(s, "yes") || !strcasecmp(s, "on");
}

static int mode_index(const char *s) {
    if (!s) return 0;
    if (!strcasecmp(s, "smooth") || !strcmp(s, "0")) return 0;
    if (!strcasecmp(s, "latency") || !strcasecmp(s, "lowlatency") || !strcmp(s, "1")) return 1;
    if (!strcasecmp(s, "balanced") || !strcasecmp(s, "predictive") || !strcmp(s, "2")) return 2;
    return 0;
}

static double d_floor(double x) { int64_t i = (int64_t)x; return (x < (double)i) ? (double)(i - 1) : (double)i; }
static double d_ceil(double x)  { int64_t i = (int64_t)x; return (x > (double)i) ? (double)(i + 1) : (double)i; }
static double d_abs(double x)   { return x < 0.0 ? -x : x; }
static bool   d_finite(double x) { return x >= -1e300 && x <= 1e300; }

static int cmp_double(const void *a, const void *b) {
    double da = *(const double *)a, db = *(const double *)b;
    return (da > db) - (da < db);
}

static int parse_fps_list(const char *s, double out[MAX_VALUES]) {
    if (!s) return 0;
    int n = 0;
    const char *p = s;
    while (*p && n < MAX_VALUES) {
        if (!isdigit((unsigned char)*p)) { p++; continue; }
        char *end = NULL;
        double v = strtod(p, &end);
        if (end == p) { p++; continue; }
        if (d_finite(v) && v >= 1.0 && v <= FPS_MAX) out[n++] = v;
        p = end;
    }
    if (n > 1) {
        qsort(out, (size_t)n, sizeof(double), cmp_double);
        int w = 1;
        for (int i = 1; i < n; i++)
            if (d_abs(out[i] - out[w - 1]) >= 1e-3) out[w++] = out[i];
        n = w;
    }
    return n;
}

struct live_entry {
    char     key[64];
    uint32_t pid;
    uint32_t api;
    bool     enabled;
    uint32_t mode;
    float    fps_target;
    int64_t  last_present_ns;
    double   actual_fps;
};

static int scan_live(struct live_entry out[MAX_LIVE]) {
    char sdir[384], rdir[448];
    state_dir(sdir, sizeof sdir);
    snprintf(rdir, sizeof rdir, "%s/run", sdir);
    DIR *d = opendir(rdir);
    if (!d) return 0;
    int count = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && count < MAX_LIVE) {
        size_t nl = strlen(de->d_name);
        if (nl < 5 || strcmp(de->d_name + nl - 4, ".shm") != 0) continue;
        char path[700];
        snprintf(path, sizeof path, "%s/%s", rdir, de->d_name);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        struct stat st;
        if (fstat(fd, &st) != 0 || st.st_size < 2320) { close(fd); continue; }
        /* Live hooked process holds exclusive flock; LOCK_SH|LOCK_NB fails with EWOULDBLOCK/EAGAIN */
        if (flock(fd, LOCK_SH | LOCK_NB) == 0) {
            flock(fd, LOCK_UN);
            close(fd);
            continue;
        }
        if (errno != EWOULDBLOCK && errno != EAGAIN) {
            close(fd);
            continue;
        }
        struct pacer_shm shm;
        memset(&shm, 0, sizeof shm);
        size_t want = (size_t)st.st_size >= sizeof shm ? sizeof shm : 2320u;
        ssize_t rd = pread(fd, &shm, want, 0);
        close(fd);
        if (rd < 2320 || shm.magic != PACER_SHM_MAGIC) continue;

        struct live_entry *e = &out[count++];
        snprintf(e->key, sizeof e->key, "%.*s", 63, shm.key);
        e->pid = shm.pid;
        e->api = shm.api;
        e->enabled = shm.enabled != 0;
        e->mode = shm.mode;
        e->fps_target = shm.fps_target;
        e->last_present_ns = shm.last_present_ns;
        uint32_t head = shm.ring_head;
        double sum = 0.0;
        int n = 0;
        for (int i = 0; i < 120; i++) {
            float ft = shm.frametime_ms[(head + PACER_RING - 120u + (uint32_t)i) % PACER_RING];
            if (ft > 0.0f && ft < 1e6f) { sum += ft; n++; }
        }
        e->actual_fps = (n > 0 && sum > 0.0) ? (1000.0 * n / sum) : 0.0;
    }
    closedir(d);
    return count;
}

int main(int argc, char **argv) {
    const char *key_arg = NULL;
    const char *args[16];
    int nargs = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--version")) {
            printf("pacer-ctl %s\n", PACER_VERSION);
            return 0;
        }
        if (!strcmp(argv[i], "--key")) {
            if (i + 1 >= argc) { fputs("missing value for --key\n", stderr); return 2; }
            key_arg = argv[++i];
            continue;
        }
        if (!strncmp(argv[i], "--key=", 6)) {
            key_arg = argv[i] + 6;
            continue;
        }
        if (nargs < 16) args[nargs++] = argv[i];
    }

    if (nargs == 0 || !strcmp(args[0], "-h") || !strcmp(args[0], "--help")) {
        fputs(USAGE, stdout);
        return 0;
    }

    const char *cmd = args[0];
    struct live_entry live[MAX_LIVE];
    int nlive = scan_live(live);

    if (!strcmp(cmd, "status")) {
        if (nlive == 0) {
            puts("no hooked games running");
            return 0;
        }
        for (int i = 0; i < nlive; i++) {
            const struct live_entry *s = &live[i];
            const char *an = s->api < 4 ? API_NAMES[s->api] : "?";
            const char *mn = s->mode < 3 ? MODES[s->mode] : "?";
            printf("%-24s pid %-7u %-7s %s target %g mode %s  actual %.1f fps\n",
                   s->key, s->pid, an, s->enabled ? "ON " : "OFF", s->fps_target, mn, s->actual_fps);
        }
        return 0;
    }

    const struct live_entry *st = NULL;
    const char *key = key_arg;
    if (key) {
        if (!valid_key(key)) {
            fputs("invalid --key value\n", stderr);
            return 2;
        }
        for (int i = 0; i < nlive; i++)
            if (!strcmp(live[i].key, key)) { st = &live[i]; break; }
    } else if (nlive > 0) {
        st = &live[0];
        for (int i = 1; i < nlive; i++)
            if (live[i].last_present_ns > st->last_present_ns) st = &live[i];
        key = st->key;
    }

    if (!key) {
        fputs("no hooked game running (use --key NAME)\n", stderr);
        return 1;
    }

    char cdir[384], pdir[448], spath[448], ppath[560];
    config_dir(cdir, sizeof cdir);
    snprintf(pdir, sizeof pdir, "%s/presets", cdir);
    snprintf(spath, sizeof spath, "%s/settings.conf", cdir);
    snprintf(ppath, sizeof ppath, "%s/%s.conf", pdir, key);

    struct kv_list settings;
    read_kv(spath, &settings);

    const char *step_s = kv_get(&settings, "step");
    if (!step_s) step_s = kv_get(&settings, "hotkey_step");
    double step = step_s ? atof(step_s) : 5.0;
    if (!(step > 0.0 && d_finite(step))) step = 5.0;

    const char *dfps_s = kv_get(&settings, "default_fps");
    double def_fps = dfps_s ? atof(dfps_s) : 60.0;
    if (!(def_fps >= 1.0 && d_finite(def_fps))) def_fps = 60.0;

    double values[MAX_VALUES];
    int nvalues = 0;
    const char *cycle = kv_get(&settings, "hotkey_cycle");
    if (!cycle || strcasecmp(cycle, "step") != 0) {
        const char *hv = kv_get(&settings, "hotkey_values");
        if (!hv && cycle && !strcasecmp(cycle, "custom")) {
            hv = kv_get(&settings, "hotkey_custom_values");
            if (!hv) hv = kv_get(&settings, "hotkey_custom");
        }
        nvalues = parse_fps_list(hv, values);
    }

    struct kv_list pr;
    bool existed = read_kv(ppath, &pr);
    bool enabled = st ? st->enabled : parse_bool(kv_get(&settings, "default_enabled"), false);
    double fps = (st && st->fps_target >= 1.0f) ? (double)st->fps_target : def_fps;
    int mode = (st && st->mode < 3) ? (int)st->mode : mode_index(kv_get(&settings, "default_mode"));
    if (existed) {
        enabled = parse_bool(kv_get(&pr, "enabled"), true);
        const char *f = kv_get(&pr, "fps");
        fps = f ? atof(f) : 60.0;
        mode = mode_index(kv_get(&pr, "mode"));
    } else {
        kv_set(&pr, "name", key);
        kv_set(&pr, "present_mode", "keep");
    }
    if (!(fps >= 1.0 && d_finite(fps))) fps = 60.0;

    if (!strcmp(cmd, "up")) {
        if (nvalues > 0) {
            double nxt = values[nvalues - 1];
            for (int i = 0; i < nvalues; i++)
                if (values[i] > fps + 1e-3) { nxt = values[i]; break; }
            fps = nxt;
        } else {
            fps = d_floor(fps / step + 1e-3) * step + step;
        }
        enabled = true;
    } else if (!strcmp(cmd, "down")) {
        if (nvalues > 0) {
            double nxt = values[0];
            for (int i = nvalues - 1; i >= 0; i--)
                if (values[i] < fps - 1e-3) { nxt = values[i]; break; }
            fps = nxt;
        } else {
            fps = d_ceil(fps / step - 1e-3) * step - step;
            if (fps < 5.0) fps = 5.0;
        }
        enabled = true;
    } else if (!strcmp(cmd, "toggle")) {
        enabled = !enabled;
    } else if (!strcmp(cmd, "on") || !strcmp(cmd, "off")) {
        enabled = !strcmp(cmd, "on");
    } else if (!strcmp(cmd, "set") && nargs > 1) {
        char *end = NULL;
        double v = strtod(args[1], &end);
        while (end && isspace((unsigned char)*end)) end++;
        if (end == args[1] || !end || *end != '\0' || !d_finite(v) || !(v > 0.0)) {
            fputs("invalid fps value\n", stderr);
            return 2;
        }
        if (v < 1.0) v = 1.0;
        if (v > FPS_MAX) v = FPS_MAX;
        fps = v;
        enabled = true;
    } else if (!strcmp(cmd, "mode")) {
        if (nargs > 1 && (!strcasecmp(args[1], "smooth") || !strcasecmp(args[1], "latency") || !strcasecmp(args[1], "balanced")))
            mode = mode_index(args[1]);
        else
            mode = (mode + 1) % 3;
    } else {
        fputs(USAGE, stderr);
        return 2;
    }

    if (fps > FPS_MAX) fps = FPS_MAX;
    if (fps < 1.0) fps = 1.0;

    mkdirs(pdir);
    if (!kv_get(&pr, "name")) kv_set(&pr, "name", key);
    kv_set(&pr, "enabled", enabled ? "1" : "0");
    char fbuf[32];
    snprintf(fbuf, sizeof fbuf, "%g", fps);
    kv_set(&pr, "fps", fbuf);
    kv_set(&pr, "mode", MODES[mode]);
    if (!kv_get(&pr, "present_mode")) kv_set(&pr, "present_mode", "keep");

    if (!write_kv_atomic(ppath, &pr, "pacer preset")) {
        fprintf(stderr, "failed to write %s\n", ppath);
        return 1;
    }
    printf("%s: %s %g fps %s\n", key, enabled ? "on" : "off", fps, MODES[mode]);
    return 0;
}
