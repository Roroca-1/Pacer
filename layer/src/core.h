/* pacer core: pure C11 process-wide limiter state shared by the Vulkan layer
 * and the OpenGL preload hook. Zero C++ runtime / libm / libatomic dependencies. */
#ifndef PACER_CORE_H
#define PACER_CORE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum pacer_mode {
    PACER_MODE_SMOOTH   = 0, /* wait before present on an absolute grid: best frame pacing */
    PACER_MODE_LATENCY  = 1, /* wait after present: game samples input right before rendering */
    PACER_MODE_BALANCED = 2, /* predictive: spinless sleep after present, precise wake on grid */
    PACER_MODE_COUNT    = 3
};

enum { PACER_PM_KEEP = -1 };

struct pacer_osd_state {
    bool     visible;
    bool     enabled;
    uint32_t mode;
    float    fps;
    float    measured_fps;
};

int64_t     pacer_now_ns(void);
const char *pacer_mode_name(uint32_t mode);
uint32_t    pacer_mode_from_str(const char *s, uint32_t fallback);

/* Called once a swapchain / GL context exists. api: 1 vk, 2 glx, 3 egl. */
void    pacer_attach(uint32_t api);
bool    pacer_active(void);

/* Present hooks. pre_present right before real present, post_present right after. */
void    pacer_pre_present(void);
void    pacer_post_present(void);

int32_t pacer_present_mode_override(void);
void    pacer_set_effective_present_mode(uint32_t pm, uint32_t w, uint32_t h);

bool    pacer_osd_enabled(void);
bool    pacer_wants_osd(void);
bool    pacer_ignored(void);
void    pacer_get_osd_state(struct pacer_osd_state *out);

/* X11 window the app presents to (Vulkan xlib/xcb surface or GLX drawable), for focus detection. */
void    pacer_set_window(uint64_t win);

/* Force immediate preset reload (useful for tests). */
void    pacer_reload_now(void);

#ifdef __cplusplus
}
#endif

#endif /* PACER_CORE_H */
