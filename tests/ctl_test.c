/* Automated test harness for build/pacer-ctl in an isolated XDG sandbox,
 * including live flock-locked SHM scanning, edge cases, and path-traversal guards. */
#define _GNU_SOURCE
#include "shm.h"

#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int run_ctl(const char *cmd, char *out, size_t out_n) {
    FILE *p = popen(cmd, "r");
    assert(p != NULL);
    size_t n = fread(out, 1, out_n - 1, p);
    out[n] = '\0';
    int st = pclose(p);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static void read_file_str(const char *path, char *out, size_t n) {
    FILE *f = fopen(path, "r");
    assert(f != NULL);
    size_t r = fread(out, 1, n - 1, f);
    out[r] = '\0';
    fclose(f);
}

int main(void) {
    char cwd[1024];
    assert(getcwd(cwd, sizeof cwd) != NULL);
    char root[1100], cfg[1150], pre[1200], st[1150], run[1200];
    snprintf(root, sizeof root, "%s/build/tests/ctlsb", cwd);
    snprintf(cfg, sizeof cfg, "%s/config", root);
    snprintf(pre, sizeof pre, "%s/presets", cfg);
    snprintf(st, sizeof st, "%s/state", root);
    snprintf(run, sizeof run, "%s/run", st);
    mkdir(root, 0755); mkdir(cfg, 0755); mkdir(pre, 0755); mkdir(st, 0755); mkdir(run, 0755);
    setenv("PACER_CONFIG_DIR", cfg, 1);
    setenv("PACER_STATE_DIR", st, 1);

    char spath[1260], ppath[1260];
    snprintf(spath, sizeof spath, "%s/settings.conf", cfg);
    snprintf(ppath, sizeof ppath, "%s/testgame.conf", pre);
    FILE *f = fopen(spath, "w");
    assert(f);
    fputs("hotkey_values = 30, 60, 90, 120\nstep = 5\n", f);
    fclose(f);

    f = fopen(ppath, "w");
    assert(f);
    fputs("name = Test Game\nenabled = 1\nfps = 60\nmode = smooth\nbackground_fps = 30\ncustom_extra = keepme\n", f);
    fclose(f);

    char out[512], content[1024];

    assert(run_ctl("build/pacer-ctl --version", out, sizeof out) == 0);
    assert(strstr(out, "pacer-ctl ") != NULL);

    assert(run_ctl("build/pacer-ctl status", out, sizeof out) == 0);
    assert(strstr(out, "no hooked games running") != NULL);

    /* Path traversal & invalid set rejection */
    assert(run_ctl("build/pacer-ctl --key=../evil on 2>/dev/null", out, sizeof out) == 2);
    assert(run_ctl("build/pacer-ctl --key testgame set 120abc 2>/dev/null", out, sizeof out) == 2);
    assert(run_ctl("build/pacer-ctl --key testgame set inf 2>/dev/null", out, sizeof out) == 2);

    assert(run_ctl("build/pacer-ctl --key=testgame up", out, sizeof out) == 0);
    assert(strstr(out, "on 90 fps smooth") != NULL);

    assert(run_ctl("build/pacer-ctl --key testgame down", out, sizeof out) == 0);
    assert(strstr(out, "on 60 fps smooth") != NULL);

    assert(run_ctl("build/pacer-ctl --key testgame set 144", out, sizeof out) == 0);
    assert(strstr(out, "on 144 fps smooth") != NULL);

    assert(run_ctl("build/pacer-ctl --key testgame mode balanced", out, sizeof out) == 0);
    assert(strstr(out, "on 144 fps balanced") != NULL);

    assert(run_ctl("build/pacer-ctl --key testgame mode", out, sizeof out) == 0);
    assert(strstr(out, "on 144 fps smooth") != NULL);

    assert(run_ctl("build/pacer-ctl --key testgame off", out, sizeof out) == 0);
    assert(strstr(out, "off 144 fps smooth") != NULL);

    assert(run_ctl("build/pacer-ctl --key testgame toggle", out, sizeof out) == 0);
    assert(strstr(out, "on 144 fps smooth") != NULL);

    /* Verify unknown keys & background_fps preserved */
    read_file_str(ppath, content, sizeof content);
    assert(strstr(content, "background_fps = 30") != NULL);
    assert(strstr(content, "custom_extra = keepme") != NULL);
    assert(strstr(content, "name = Test Game") != NULL);

    /* Live SHM liveness test: one flock-locked live game + one unlocked stale file */
    char live_shm[1260], stale_shm[1260], live_preset[1260];
    snprintf(live_preset, sizeof live_preset, "%s/livegame.conf", pre);
    unlink(live_preset);
    snprintf(live_shm, sizeof live_shm, "%s/livegame.1234.shm", run);
    snprintf(stale_shm, sizeof stale_shm, "%s/stalegame.9999.shm", run);

    struct pacer_shm sh;
    memset(&sh, 0, sizeof sh);
    sh.magic = PACER_SHM_MAGIC;
    sh.version = PACER_SHM_VERSION;
    sh.pid = 1234;
    sh.api = 1;
    snprintf(sh.key, sizeof sh.key, "livegame");
    sh.enabled = 0;
    sh.mode = 2;
    sh.fps_target = 120.0f;
    sh.last_present_ns = 5000000000LL;
    sh.ring_head = 10;
    for (int i = 0; i < 10; i++) sh.frametime_ms[i] = 8.333f;

    int fd_live = open(live_shm, O_RDWR | O_CREAT | O_TRUNC, 0644);
    assert(fd_live >= 0);
    assert(write(fd_live, &sh, sizeof sh) == (ssize_t)sizeof sh);
    assert(flock(fd_live, LOCK_EX | LOCK_NB) == 0);

    sh.pid = 9999;
    snprintf(sh.key, sizeof sh.key, "stalegame");
    sh.last_present_ns = 9000000000LL;
    int fd_stale = open(stale_shm, O_RDWR | O_CREAT | O_TRUNC, 0644);
    assert(fd_stale >= 0);
    assert(write(fd_stale, &sh, sizeof sh) == (ssize_t)sizeof sh);
    close(fd_stale); /* unlocked -> must be ignored */

    assert(run_ctl("build/pacer-ctl status", out, sizeof out) == 0);
    assert(strstr(out, "livegame") != NULL);
    assert(strstr(out, "stalegame") == NULL);

    /* Auto-target livegame (currently OFF) with toggle -> should turn ON */
    assert(run_ctl("build/pacer-ctl toggle", out, sizeof out) == 0);
    assert(strstr(out, "livegame: on 120 fps balanced") != NULL);

    close(fd_live);
    unlink(live_shm);
    unlink(stale_shm);

    puts("ctl_test: ALL PASSED");
    return 0;
}
