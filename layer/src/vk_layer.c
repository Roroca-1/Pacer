/* pacer Vulkan implicit layer (pure C11, zero C++ / zero libm / lock-free hot path).
 * Hooks vkQueuePresentKHR for frame limiting and renders an optional cached OSD
 * BEFORE pacer_pre_present() so OSD fence/rasterization never perturbs present timing. */
#include "core.h"
#include "osd.h"
#include "vk_mini.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EXPORT __attribute__((visibility("default")))

#define MAX_INST  16
#define MAX_DEV   16
#define MAX_SWAP  64
#define MAX_QFAM  32
#define MAX_QUEUE 64
#define MAX_IMGS  16

static inline void *dkey(const void *h) { return *(void *const *)h; }

struct inst_data {
    void *key;
    VkInstance inst;
    PFN_vkGetInstanceProcAddr gipa;
    PFN_vkDestroyInstance DestroyInstance;
    PFN_vkGetPhysicalDeviceMemoryProperties GetMemProps;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties GetQFProps;
    PFN_vkGetPhysicalDeviceSurfacePresentModesKHR GetPresentModes;
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR GetSurfCaps;
    PFN_vkVoidFunction CreateXlibSurface, CreateXcbSurface;
};

struct xlib_surface_ci { VkStructureType sType; const void *pNext; VkFlags flags; void *dpy; unsigned long window; };
struct xcb_surface_ci  { VkStructureType sType; const void *pNext; VkFlags flags; void *conn; uint32_t window; };
typedef VkResult(VKAPI_PTR *pfn_create_surface)(VkInstance, const void *, const VkAllocationCallbacks *, VkSurfaceKHR *);

struct swap_img {
    VkImage        image;
    VkCommandBuffer cmd;
    VkFence        fence;
    VkSemaphore    sem;
    VkBuffer       buf;
    VkDeviceMemory mem;
    void          *map;
    bool           submitted;
    uint32_t       cached_gen;
};

struct swap_data {
    VkSwapchainKHR sc;
    VkDevice       dev;
    VkFormat       format;
    enum pacer_osd_fmt osd_fmt;
    VkExtent2D     extent;
    bool           osd_ok;
    uint32_t       qfam;
    VkCommandPool  pool;
    uint32_t       nimgs;
    struct swap_img imgs[MAX_IMGS];
    int            scale, box_w, box_h;
    uint32_t       bpp;
    /* cached OSD text (re-rasterized only on text/color change, <=4 Hz for measured FPS) */
    char           l0[32];
    char           l1[32];
    uint32_t       c0;
    uint32_t       gen;
    int64_t        last_fps_upd_ns;
};

struct queue_entry {
    VkQueue  q;
    uint32_t fam;
};

struct dev_data {
    void *key;
    VkDevice dev;
    VkPhysicalDevice phys;
    struct inst_data *inst;
    PFN_vkGetDeviceProcAddr gdpa;
    PFN_vkSetDeviceLoaderData setLoaderData;
    VkPhysicalDeviceMemoryProperties memprops;
    uint32_t nqfams;
    VkQueueFamilyProperties qfams[MAX_QFAM];
    uint32_t nqueues;
    struct queue_entry queues[MAX_QUEUE];
#define DF(n) PFN_vk##n n;
    DF(DestroyDevice) DF(GetDeviceQueue) DF(GetDeviceQueue2) DF(CreateSwapchainKHR)
    DF(DestroySwapchainKHR) DF(GetSwapchainImagesKHR) DF(QueuePresentKHR) DF(QueueSubmit)
    DF(CreateCommandPool) DF(DestroyCommandPool) DF(AllocateCommandBuffers) DF(BeginCommandBuffer)
    DF(EndCommandBuffer) DF(ResetCommandBuffer) DF(CmdPipelineBarrier) DF(CmdCopyBufferToImage)
    DF(CreateFence) DF(DestroyFence) DF(WaitForFences) DF(ResetFences) DF(CreateSemaphore)
    DF(DestroySemaphore) DF(CreateBuffer) DF(DestroyBuffer) DF(GetBufferMemoryRequirements)
    DF(AllocateMemory) DF(FreeMemory) DF(BindBufferMemory) DF(MapMemory) DF(UnmapMemory)
#undef DF
};

/* Flat pointer tables: writers take g_lock; hot-path readers scan atomic slots lock-free! */
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static struct inst_data *g_inst[MAX_INST];
static struct dev_data  *g_dev[MAX_DEV];
static struct swap_data *g_swap[MAX_SWAP];

static struct inst_data *inst_of(void *k) {
    for (int i = 0; i < MAX_INST; i++) {
        struct inst_data *p = __atomic_load_n(&g_inst[i], __ATOMIC_ACQUIRE);
        if (p && p->key == k) return p;
    }
    return NULL;
}

static struct dev_data *dev_of(void *k) {
    for (int i = 0; i < MAX_DEV; i++) {
        struct dev_data *p = __atomic_load_n(&g_dev[i], __ATOMIC_ACQUIRE);
        if (p && p->key == k) return p;
    }
    return NULL;
}

static struct swap_data *swap_of(VkSwapchainKHR sc) {
    for (int i = 0; i < MAX_SWAP; i++) {
        struct swap_data *p = __atomic_load_n(&g_swap[i], __ATOMIC_ACQUIRE);
        if (p && p->sc == sc) return p;
    }
    return NULL;
}

static bool queue_fam_of(const struct dev_data *d, VkQueue q, uint32_t *out) {
    uint32_t n = __atomic_load_n(&d->nqueues, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < n && i < MAX_QUEUE; i++) {
        if (d->queues[i].q == q) { *out = d->queues[i].fam; return true; }
    }
    return false;
}

/* ---------------------------------------------------------------- OSD helpers */
static bool fmt_info(VkFormat f, uint32_t *bpp, enum pacer_osd_fmt *ofmt) {
    switch (f) {
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_R8G8B8A8_SRGB:
        *bpp = 4; *ofmt = PACER_OSD_RGBA8; return true;
    case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_B8G8R8A8_SRGB:
        *bpp = 4; *ofmt = PACER_OSD_BGRA8; return true;
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
        *bpp = 4; *ofmt = PACER_OSD_A2B10; return true;
    case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
        *bpp = 4; *ofmt = PACER_OSD_A2R10; return true;
    case VK_FORMAT_R16G16B16A16_SFLOAT:
        *bpp = 8; *ofmt = PACER_OSD_RGBA16F; return true;
    default:
        return false;
    }
}

static int32_t find_memtype(const struct dev_data *d, uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < d->memprops.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (d->memprops.memoryTypes[i].propertyFlags & want) == want)
            return (int32_t)i;
    return -1;
}

static void destroy_swap(struct dev_data *d, struct swap_data *s) {
    for (uint32_t i = 0; i < s->nimgs; i++) {
        struct swap_img *im = &s->imgs[i];
        if (im->fence) {
            if (im->submitted) d->WaitForFences(d->dev, 1, &im->fence, VK_TRUE, 1000000000ull);
            d->DestroyFence(d->dev, im->fence, NULL);
        }
        if (im->sem) d->DestroySemaphore(d->dev, im->sem, NULL);
        if (im->map) d->UnmapMemory(d->dev, im->mem);
        if (im->buf) d->DestroyBuffer(d->dev, im->buf, NULL);
        if (im->mem) d->FreeMemory(d->dev, im->mem, NULL);
    }
    if (s->pool) d->DestroyCommandPool(d->dev, s->pool, NULL);
    free(s);
}

static bool init_img(struct dev_data *d, struct swap_data *s, struct swap_img *im) {
    if (!s->pool) {
        VkCommandPoolCreateInfo pci;
        memset(&pci, 0, sizeof pci);
        pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pci.queueFamilyIndex = s->qfam;
        if (d->CreateCommandPool(d->dev, &pci, NULL, &s->pool) != VK_SUCCESS) return false;
    }
    VkCommandBufferAllocateInfo ai;
    memset(&ai, 0, sizeof ai);
    ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    ai.commandPool = s->pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    if (d->AllocateCommandBuffers(d->dev, &ai, &im->cmd) != VK_SUCCESS) return false;
    if (!d->setLoaderData || d->setLoaderData(d->dev, im->cmd) != VK_SUCCESS) return false;

    VkFenceCreateInfo fci;
    memset(&fci, 0, sizeof fci);
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    if (d->CreateFence(d->dev, &fci, NULL, &im->fence) != VK_SUCCESS) return false;

    VkSemaphoreCreateInfo sci;
    memset(&sci, 0, sizeof sci);
    sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    if (d->CreateSemaphore(d->dev, &sci, NULL, &im->sem) != VK_SUCCESS) return false;

    VkBufferCreateInfo bci;
    memset(&bci, 0, sizeof bci);
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = (VkDeviceSize)s->box_w * (VkDeviceSize)s->box_h * s->bpp;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (d->CreateBuffer(d->dev, &bci, NULL, &im->buf) != VK_SUCCESS) return false;

    VkMemoryRequirements mr;
    d->GetBufferMemoryRequirements(d->dev, im->buf, &mr);
    int32_t mt = find_memtype(d, mr.memoryTypeBits,
                              VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (mt < 0) return false;

    VkMemoryAllocateInfo mai;
    memset(&mai, 0, sizeof mai);
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = (uint32_t)mt;
    if (d->AllocateMemory(d->dev, &mai, NULL, &im->mem) != VK_SUCCESS) return false;
    if (d->BindBufferMemory(d->dev, im->buf, im->mem, 0) != VK_SUCCESS) return false;
    if (d->MapMemory(d->dev, im->mem, 0, VK_WHOLE_SIZE, 0, &im->map) != VK_SUCCESS) return false;
    return true;
}

static bool draw_osd(struct dev_data *d, VkQueue q, struct swap_data *s, uint32_t idx,
                     const VkPresentInfoKHR *pi, const struct pacer_osd_state *st,
                     VkSemaphore *out_sem) {
    if (!s->osd_ok || idx >= s->nimgs) return false;
    uint32_t qf = 0;
    if (!queue_fam_of(d, q, &qf)) return false;
    if (s->qfam == UINT32_MAX) {
        if (qf >= d->nqfams ||
            !(d->qfams[qf].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT))) {
            s->osd_ok = false;
            return false;
        }
        s->qfam = qf;
    }
    if (qf != s->qfam) return false;
    struct swap_img *im = &s->imgs[idx];
    if (!im->cmd && !init_img(d, s, im)) { s->osd_ok = false; return false; }

    if (im->submitted) {
        d->WaitForFences(d->dev, 1, &im->fence, VK_TRUE, UINT64_MAX);
        d->ResetFences(d->dev, 1, &im->fence);
        im->submitted = false;
    }

    char l0[32], l1[32];
    float rounded = (float)(int)(st->fps + 0.5f);
    float diff = st->fps - rounded;
    if (diff < 0.0f) diff = -diff;
    if (st->enabled && diff < 0.005f) snprintf(l0, sizeof l0, "LIMIT %.0f FPS", st->fps);
    else if (st->enabled)             snprintf(l0, sizeof l0, "LIMIT %.2f FPS", st->fps);
    else                              snprintf(l0, sizeof l0, "LIMIT OFF");

    uint32_t c0 = st->enabled ? 0xFF7CD42Bu : 0xFF8080FFu;
    int64_t now = pacer_now_ns();
    if (s->gen == 0 || strcmp(l0, s->l0) != 0 || c0 != s->c0 || (now - s->last_fps_upd_ns) >= 250000000LL) {
        snprintf(l1, sizeof l1, "%s %.0f FPS", pacer_mode_name(st->mode), st->measured_fps);
        if (s->gen == 0 || strcmp(l0, s->l0) != 0 || strcmp(l1, s->l1) != 0 || c0 != s->c0) {
            memcpy(s->l0, l0, sizeof s->l0);
            memcpy(s->l1, l1, sizeof s->l1);
            s->c0 = c0;
            s->gen++;
        }
        s->last_fps_upd_ns = now;
    }

    /* Zero-alloc cached direct rasterization: only writes im->map when text/color changed */
    if (im->cached_gen != s->gen) {
        const char *lines[2] = {s->l0, s->l1};
        uint32_t colors[2] = {s->c0, 0xFFD0D0D0u};
        pacer_osd_render_direct((uint8_t *)im->map, s->scale, s->box_w, s->box_h, s->osd_fmt, lines, colors);
        im->cached_gen = s->gen;
    }

    VkCommandBufferBeginInfo bi;
    memset(&bi, 0, sizeof bi);
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    d->ResetCommandBuffer(im->cmd, 0);
    d->BeginCommandBuffer(im->cmd, &bi);

    VkImageMemoryBarrier b;
    memset(&b, 0, sizeof b);
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = im->image;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.levelCount = 1;
    b.subresourceRange.layerCount = 1;
    d->CmdPipelineBarrier(im->cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                          0, 0, NULL, 0, NULL, 1, &b);

    uint32_t max_w = s->extent.width > 16u ? s->extent.width - 16u : 0u;
    uint32_t max_h = s->extent.height > 16u ? s->extent.height - 16u : 0u;
    uint32_t cw = (uint32_t)s->box_w < max_w ? (uint32_t)s->box_w : max_w;
    uint32_t ch = (uint32_t)s->box_h < max_h ? (uint32_t)s->box_h : max_h;
    int32_t m = 8 * s->scale;
    if (cw && ch && s->extent.width > (uint32_t)m && s->extent.height > (uint32_t)m) {
        VkBufferImageCopy c;
        memset(&c, 0, sizeof c);
        c.bufferRowLength = (uint32_t)s->box_w;
        c.bufferImageHeight = (uint32_t)s->box_h;
        c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        c.imageSubresource.layerCount = 1;
        c.imageOffset.x = m;
        c.imageOffset.y = m;
        uint32_t rw = s->extent.width - (uint32_t)m;
        uint32_t rh = s->extent.height - (uint32_t)m;
        c.imageExtent.width  = cw < rw ? cw : rw;
        c.imageExtent.height = ch < rh ? ch : rh;
        c.imageExtent.depth  = 1;
        d->CmdCopyBufferToImage(im->cmd, im->buf, im->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    }

    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.dstAccessMask = 0;
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    d->CmdPipelineBarrier(im->cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                          0, 0, NULL, 0, NULL, 1, &b);
    d->EndCommandBuffer(im->cmd);

    VkPipelineStageFlags stack_stages[16];
    VkPipelineStageFlags *stages = stack_stages;
    if (pi->waitSemaphoreCount > 16) {
        stages = (VkPipelineStageFlags *)malloc(pi->waitSemaphoreCount * sizeof(VkPipelineStageFlags));
        if (!stages) return false;
    }
    for (uint32_t i = 0; i < pi->waitSemaphoreCount; i++) stages[i] = VK_PIPELINE_STAGE_TRANSFER_BIT;

    VkSubmitInfo si;
    memset(&si, 0, sizeof si);
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.waitSemaphoreCount = pi->waitSemaphoreCount;
    si.pWaitSemaphores = pi->pWaitSemaphores;
    si.pWaitDstStageMask = stages;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &im->cmd;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &im->sem;

    VkResult sr = d->QueueSubmit(q, 1, &si, im->fence);
    if (stages != stack_stages) free(stages);
    if (sr != VK_SUCCESS) { s->osd_ok = false; return false; }
    im->submitted = true;
    *out_sem = im->sem;
    return true;
}

/* ---------------------------------------------------------------- device hooks */
static VKAPI_ATTR VkResult VKAPI_CALL pacer_QueuePresentKHR(VkQueue q, const VkPresentInfoKHR *pi) {
    struct dev_data *d = dev_of(dkey(q));
    if (!d) return VK_ERROR_INITIALIZATION_FAILED;
    VkPresentInfoKHR copy = *pi;
    VkSemaphore osd_sem = VK_NULL_HANDLE;

    /* Submit OSD BEFORE pacer_pre_present() so fence/rasterization happens inside wait slack,
     * never injecting jitter after the frame deadline! */
    if (pi->swapchainCount == 1 && pacer_osd_enabled() && !pacer_ignored()) {
        struct pacer_osd_state st;
        pacer_get_osd_state(&st);
        if (st.visible) {
            struct swap_data *s = swap_of(pi->pSwapchains[0]);
            if (s && draw_osd(d, q, s, pi->pImageIndices[0], pi, &st, &osd_sem)) {
                copy.waitSemaphoreCount = 1;
                copy.pWaitSemaphores = &osd_sem;
            }
        }
    }

    pacer_pre_present();
    VkResult r = d->QueuePresentKHR(q, &copy);
    pacer_post_present();
    return r;
}

static void note_queue(struct dev_data *d, VkQueue q, uint32_t fam) {
    if (!q || !d) return;
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < d->nqueues; i++) {
        if (d->queues[i].q == q) { d->queues[i].fam = fam; pthread_mutex_unlock(&g_lock); return; }
    }
    if (d->nqueues < MAX_QUEUE) {
        d->queues[d->nqueues].q = q;
        d->queues[d->nqueues].fam = fam;
        __atomic_store_n(&d->nqueues, d->nqueues + 1u, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&g_lock);
}

static VKAPI_ATTR void VKAPI_CALL pacer_GetDeviceQueue(VkDevice dev, uint32_t fam, uint32_t idx, VkQueue *q) {
    struct dev_data *d = dev_of(dkey(dev));
    d->GetDeviceQueue(dev, fam, idx, q);
    note_queue(d, *q, fam);
}

static VKAPI_ATTR void VKAPI_CALL pacer_GetDeviceQueue2(VkDevice dev, const VkDeviceQueueInfo2 *info, VkQueue *q) {
    struct dev_data *d = dev_of(dkey(dev));
    d->GetDeviceQueue2(dev, info, q);
    note_queue(d, *q, info->queueFamilyIndex);
}

static VKAPI_ATTR VkResult VKAPI_CALL pacer_CreateSwapchainKHR(VkDevice dev, const VkSwapchainCreateInfoKHR *ci,
                                                               const VkAllocationCallbacks *alloc, VkSwapchainKHR *out) {
    struct dev_data *d = dev_of(dkey(dev));
    pacer_attach(1);
    VkSwapchainCreateInfoKHR info = *ci;

    int32_t pm = pacer_present_mode_override();
    if (pm >= 0 && d->inst->GetPresentModes) {
        uint32_t n = 0;
        d->inst->GetPresentModes(d->phys, ci->surface, &n, NULL);
        VkPresentModeKHR modes[16];
        if (n > 16) n = 16;
        d->inst->GetPresentModes(d->phys, ci->surface, &n, modes);
        for (uint32_t i = 0; i < n; i++)
            if ((int32_t)modes[i] == pm) info.presentMode = modes[i];
    }

    uint32_t bpp = 4;
    enum pacer_osd_fmt ofmt = PACER_OSD_RGBA8;
    bool osd = pacer_wants_osd() && fmt_info(ci->imageFormat, &bpp, &ofmt) && ci->imageArrayLayers == 1;
    if (osd && d->inst->GetSurfCaps) {
        VkSurfaceCapabilitiesKHR caps;
        memset(&caps, 0, sizeof caps);
        if (d->inst->GetSurfCaps(d->phys, ci->surface, &caps) != VK_SUCCESS ||
            !(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
            osd = false;
    }
    if (osd) info.imageUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;

    VkResult r = d->CreateSwapchainKHR(dev, &info, alloc, out);
    if (r != VK_SUCCESS && osd) {
        info.imageUsage = ci->imageUsage;
        osd = false;
        r = d->CreateSwapchainKHR(dev, &info, alloc, out);
    }
    if (r != VK_SUCCESS) return r;

    struct swap_data *s = (struct swap_data *)calloc(1, sizeof *s);
    if (s) {
        s->sc = *out;
        s->dev = dev;
        s->format = ci->imageFormat;
        s->osd_fmt = ofmt;
        s->extent = ci->imageExtent;
        s->bpp = bpp;
        s->osd_ok = osd;
        s->qfam = UINT32_MAX;
        pacer_osd_dims(ci->imageExtent.height, &s->scale, &s->box_w, &s->box_h);
        if (osd) {
            uint32_t n = 0;
            d->GetSwapchainImagesKHR(dev, *out, &n, NULL);
            if (n > MAX_IMGS) n = MAX_IMGS;
            VkImage imgs[MAX_IMGS];
            d->GetSwapchainImagesKHR(dev, *out, &n, imgs);
            s->nimgs = n;
            for (uint32_t i = 0; i < n; i++) s->imgs[i].image = imgs[i];
        }
        pthread_mutex_lock(&g_lock);
        for (int i = 0; i < MAX_SWAP; i++) {
            if (!g_swap[i]) { __atomic_store_n(&g_swap[i], s, __ATOMIC_RELEASE); break; }
        }
        pthread_mutex_unlock(&g_lock);
    }
    pacer_set_effective_present_mode((uint32_t)info.presentMode, ci->imageExtent.width, ci->imageExtent.height);
    return r;
}

static VKAPI_ATTR void VKAPI_CALL pacer_DestroySwapchainKHR(VkDevice dev, VkSwapchainKHR sc,
                                                            const VkAllocationCallbacks *alloc) {
    struct dev_data *d = dev_of(dkey(dev));
    struct swap_data *s = NULL;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < MAX_SWAP; i++) {
        if (g_swap[i] && g_swap[i]->sc == sc) {
            s = g_swap[i];
            __atomic_store_n(&g_swap[i], NULL, __ATOMIC_RELEASE);
            break;
        }
    }
    pthread_mutex_unlock(&g_lock);
    if (s) destroy_swap(d, s);
    d->DestroySwapchainKHR(dev, sc, alloc);
}

static VKAPI_ATTR void VKAPI_CALL pacer_DestroyDevice(VkDevice dev, const VkAllocationCallbacks *alloc) {
    struct dev_data *d = dev_of(dkey(dev));
    if (!d) return;
    struct swap_data *mine[MAX_SWAP];
    int nmine = 0;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < MAX_SWAP; i++) {
        if (g_swap[i] && g_swap[i]->dev == dev) {
            mine[nmine++] = g_swap[i];
            __atomic_store_n(&g_swap[i], NULL, __ATOMIC_RELEASE);
        }
    }
    for (int i = 0; i < MAX_DEV; i++) {
        if (g_dev[i] == d) { __atomic_store_n(&g_dev[i], NULL, __ATOMIC_RELEASE); break; }
    }
    pthread_mutex_unlock(&g_lock);
    for (int i = 0; i < nmine; i++) destroy_swap(d, mine[i]);
    d->DestroyDevice(dev, alloc);
    free(d);
}

static PFN_vkVoidFunction dev_hook(const char *n);

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL pacer_GetDeviceProcAddr(VkDevice dev, const char *n) {
    PFN_vkVoidFunction f = dev_hook(n);
    if (f) return f;
    struct dev_data *d = dev_of(dkey(dev));
    return d ? d->gdpa(dev, n) : NULL;
}

static VKAPI_ATTR VkResult VKAPI_CALL pacer_CreateDevice(VkPhysicalDevice phys, const VkDeviceCreateInfo *ci,
                                                         const VkAllocationCallbacks *alloc, VkDevice *out) {
    struct inst_data *id = inst_of(dkey(phys));
    VkLayerDeviceCreateInfo *link = (VkLayerDeviceCreateInfo *)ci->pNext;
    while (link && !(link->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO && link->function == VK_LAYER_LINK_INFO))
        link = (VkLayerDeviceCreateInfo *)link->pNext;
    if (!link || !id) return VK_ERROR_INITIALIZATION_FAILED;
    PFN_vkGetInstanceProcAddr gipa = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    PFN_vkGetDeviceProcAddr gdpa = link->u.pLayerInfo->pfnNextGetDeviceProcAddr;
    link->u.pLayerInfo = link->u.pLayerInfo->pNext;
    PFN_vkCreateDevice create = (PFN_vkCreateDevice)gipa(id->inst, "vkCreateDevice");
    VkResult r = create(phys, ci, alloc, out);
    if (r != VK_SUCCESS) return r;

    VkLayerDeviceCreateInfo *ld = (VkLayerDeviceCreateInfo *)ci->pNext;
    while (ld && !(ld->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO && ld->function == VK_LOADER_DATA_CALLBACK))
        ld = (VkLayerDeviceCreateInfo *)ld->pNext;

    struct dev_data *d = (struct dev_data *)calloc(1, sizeof *d);
    if (!d) return VK_ERROR_OUT_OF_HOST_MEMORY;
    d->key = dkey(*out);
    d->dev = *out;
    d->phys = phys;
    d->inst = id;
    d->gdpa = gdpa;
    d->setLoaderData = ld ? ld->u.pfnSetDeviceLoaderData : NULL;
#define DF(n) d->n = (PFN_vk##n)gdpa(*out, "vk" #n);
    DF(DestroyDevice) DF(GetDeviceQueue) DF(GetDeviceQueue2) DF(CreateSwapchainKHR)
    DF(DestroySwapchainKHR) DF(GetSwapchainImagesKHR) DF(QueuePresentKHR) DF(QueueSubmit)
    DF(CreateCommandPool) DF(DestroyCommandPool) DF(AllocateCommandBuffers) DF(BeginCommandBuffer)
    DF(EndCommandBuffer) DF(ResetCommandBuffer) DF(CmdPipelineBarrier) DF(CmdCopyBufferToImage)
    DF(CreateFence) DF(DestroyFence) DF(WaitForFences) DF(ResetFences) DF(CreateSemaphore)
    DF(DestroySemaphore) DF(CreateBuffer) DF(DestroyBuffer) DF(GetBufferMemoryRequirements)
    DF(AllocateMemory) DF(FreeMemory) DF(BindBufferMemory) DF(MapMemory) DF(UnmapMemory)
#undef DF
    id->GetMemProps(phys, &d->memprops);
    uint32_t nq = 0;
    id->GetQFProps(phys, &nq, NULL);
    if (nq > MAX_QFAM) nq = MAX_QFAM;
    id->GetQFProps(phys, &nq, d->qfams);
    d->nqfams = nq;

    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < MAX_DEV; i++) {
        if (!g_dev[i]) { __atomic_store_n(&g_dev[i], d, __ATOMIC_RELEASE); break; }
    }
    pthread_mutex_unlock(&g_lock);
    return r;
}

/* ---------------------------------------------------------------- instance hooks */
static VKAPI_ATTR VkResult VKAPI_CALL pacer_CreateInstance(const VkInstanceCreateInfo *ci,
                                                           const VkAllocationCallbacks *alloc, VkInstance *out) {
    VkLayerInstanceCreateInfo *link = (VkLayerInstanceCreateInfo *)ci->pNext;
    while (link && !(link->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO && link->function == VK_LAYER_LINK_INFO))
        link = (VkLayerInstanceCreateInfo *)link->pNext;
    if (!link) return VK_ERROR_INITIALIZATION_FAILED;
    PFN_vkGetInstanceProcAddr gipa = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    link->u.pLayerInfo = link->u.pLayerInfo->pNext;
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)gipa(VK_NULL_HANDLE, "vkCreateInstance");
    VkResult r = create(ci, alloc, out);
    if (r != VK_SUCCESS) return r;

    struct inst_data *id = (struct inst_data *)calloc(1, sizeof *id);
    if (!id) return VK_ERROR_OUT_OF_HOST_MEMORY;
    id->key = dkey(*out);
    id->inst = *out;
    id->gipa = gipa;
    id->DestroyInstance = (PFN_vkDestroyInstance)gipa(*out, "vkDestroyInstance");
    id->GetMemProps = (PFN_vkGetPhysicalDeviceMemoryProperties)gipa(*out, "vkGetPhysicalDeviceMemoryProperties");
    id->GetQFProps = (PFN_vkGetPhysicalDeviceQueueFamilyProperties)gipa(*out, "vkGetPhysicalDeviceQueueFamilyProperties");
    id->GetPresentModes = (PFN_vkGetPhysicalDeviceSurfacePresentModesKHR)gipa(*out, "vkGetPhysicalDeviceSurfacePresentModesKHR");
    id->GetSurfCaps = (PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR)gipa(*out, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
    id->CreateXlibSurface = gipa(*out, "vkCreateXlibSurfaceKHR");
    id->CreateXcbSurface = gipa(*out, "vkCreateXcbSurfaceKHR");

    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < MAX_INST; i++) {
        if (!g_inst[i]) { __atomic_store_n(&g_inst[i], id, __ATOMIC_RELEASE); break; }
    }
    pthread_mutex_unlock(&g_lock);
    return r;
}

static VKAPI_ATTR void VKAPI_CALL pacer_DestroyInstance(VkInstance inst, const VkAllocationCallbacks *alloc) {
    struct inst_data *id = inst_of(dkey(inst));
    if (!id) return;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < MAX_INST; i++) {
        if (g_inst[i] == id) { __atomic_store_n(&g_inst[i], NULL, __ATOMIC_RELEASE); break; }
    }
    pthread_mutex_unlock(&g_lock);
    id->DestroyInstance(inst, alloc);
    free(id);
}

static VKAPI_ATTR VkResult VKAPI_CALL pacer_CreateXlibSurfaceKHR(VkInstance inst, const void *ci,
                                                                 const VkAllocationCallbacks *a, VkSurfaceKHR *s) {
    struct inst_data *id = inst_of(dkey(inst));
    if (!id || !id->CreateXlibSurface) return VK_ERROR_EXTENSION_NOT_PRESENT;
    VkResult r = ((pfn_create_surface)id->CreateXlibSurface)(inst, ci, a, s);
    if (r == VK_SUCCESS && ci) pacer_set_window(((const struct xlib_surface_ci *)ci)->window);
    return r;
}

static VKAPI_ATTR VkResult VKAPI_CALL pacer_CreateXcbSurfaceKHR(VkInstance inst, const void *ci,
                                                                const VkAllocationCallbacks *a, VkSurfaceKHR *s) {
    struct inst_data *id = inst_of(dkey(inst));
    if (!id || !id->CreateXcbSurface) return VK_ERROR_EXTENSION_NOT_PRESENT;
    VkResult r = ((pfn_create_surface)id->CreateXcbSurface)(inst, ci, a, s);
    if (r == VK_SUCCESS && ci) pacer_set_window(((const struct xcb_surface_ci *)ci)->window);
    return r;
}

static PFN_vkVoidFunction dev_hook(const char *n) {
    if (!n) return NULL;
#define H(x) if (!strcmp(n, "vk" #x)) return (PFN_vkVoidFunction)pacer_##x;
    H(GetDeviceProcAddr) H(QueuePresentKHR) H(CreateSwapchainKHR) H(DestroySwapchainKHR)
    H(GetDeviceQueue) H(GetDeviceQueue2) H(DestroyDevice)
#undef H
    return NULL;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL pacer_GetInstanceProcAddr(VkInstance inst, const char *n) {
    if (!n) return NULL;
#define H(x) if (!strcmp(n, "vk" #x)) return (PFN_vkVoidFunction)pacer_##x;
    H(GetInstanceProcAddr) H(CreateInstance) H(DestroyInstance) H(CreateDevice)
#undef H
    PFN_vkVoidFunction f = dev_hook(n);
    if (f) return f;
    if (!inst) return NULL;
    struct inst_data *id = inst_of(dkey(inst));
    if (!id) return NULL;
    if (!strcmp(n, "vkCreateXlibSurfaceKHR"))
        return id->CreateXlibSurface ? (PFN_vkVoidFunction)pacer_CreateXlibSurfaceKHR : NULL;
    if (!strcmp(n, "vkCreateXcbSurfaceKHR"))
        return id->CreateXcbSurface ? (PFN_vkVoidFunction)pacer_CreateXcbSurfaceKHR : NULL;
    return id->gipa(inst, n);
}

EXPORT VKAPI_ATTR VkResult VKAPI_CALL pacer_NegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface *v) {
    if (v->loaderLayerInterfaceVersion > 2) v->loaderLayerInterfaceVersion = 2;
    v->pfnGetInstanceProcAddr = pacer_GetInstanceProcAddr;
    v->pfnGetDeviceProcAddr = pacer_GetDeviceProcAddr;
    v->pfnGetPhysicalDeviceProcAddr = NULL;
    return VK_SUCCESS;
}

EXPORT VKAPI_ATTR VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface *v) {
    return pacer_NegotiateLoaderLayerInterfaceVersion(v);
}
