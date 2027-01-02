/*
 * gpu_vulkan.c -- the NV2A pushbuffer executor's Vulkan back end.
 *
 * RECOMP_GPU_BACKEND=vulkan in a build with -DXBOXRECOMP_VULKAN=ON. The
 * executor (nv2a_pb_exec.c) decodes what a title asks of the GPU and hands it
 * here (nv2a_backend.h), and the host GPU draws it, on any system with a
 * Vulkan 1.1 driver. It follows gpu_d3d11.c's rules for surfaces, textures and
 * state, so the two draw the same picture, and shares its shader text:
 *
 *   - Shaders: gpu_hlsl.c's pipeline text, compiled to SPIR-V when the SDK is
 *     built (gpu_vulkan_shaders.cmake). One fragment shader interprets the
 *     register combiners, as there.
 *   - Vertex programs run on the CPU, in the executor, which hands over the
 *     transformed vertices. gpu_d3d11.c runs them on the GPU.
 *   - Culling (RECOMP_STRIP_ALT_WINDING) is decided here on the CPU from the
 *     projected positions, where gpu_d3d11.c has a geometry shader, and so is
 *     what a w-buffer needs of each triangle.
 *   - Colour surfaces, depth surfaces and textures are kept as in gpu_d3d11.c:
 *     by guest address and shape, read back or uploaded when the other side
 *     needs the bytes. The surface a flip shows is read back into guest
 *     memory, so the window and frame dumps work unchanged and no swapchain
 *     is needed.
 *   - Visibility tests are occlusion queries, read when the executor asks.
 *   - Depth is D24S8 where the device has it, else D32_SFLOAT_S8. Both keep
 *     window z / (2^24 - 1).
 *
 * Commands are recorded into one command buffer, submitted and waited for when
 * guest memory needs a picture, when the upload buffer or the descriptor pool
 * is full, and at each flip. So nothing the GPU still reads is ever written,
 * and whatever a flip's commands used is released after the flip.
 *
 * The Vulkan loader is opened at run time: a program built with this starts on
 * a PC without one, and the CPU rasteriser draws. So it does when there is no
 * usable device; if the device is lost later, the back end unregisters itself
 * at the next flip.
 */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#include <time.h>
#endif

#include "gpu_vulkan.h"
#include "gpu_hlsl.h"
#include "kernel/nv2a_backend.h"
#include "d3d/d3d8_swizzle.h"

/* SPIR-V as C arrays: spv_vs_screen, ... "_opt": with the executor's opt-in parts. */
#include "gpu_vulkan_vs_screen.h"
#include "gpu_vulkan_vs_quad.h"
#include "gpu_vulkan_ps_comb.h"
#include "gpu_vulkan_ps_comb_w.h"
#include "gpu_vulkan_ps_comb_z.h"
#include "gpu_vulkan_ps_comb_opt.h"
#include "gpu_vulkan_ps_comb_w_opt.h"
#include "gpu_vulkan_ps_comb_z_opt.h"
#include "gpu_vulkan_ps_fill.h"

extern ptrdiff_t xbox_GetMemoryOffset(void);

static uint8_t *guest(uint32_t va)
{
    return (uint8_t *)((uintptr_t)va + (uintptr_t)xbox_GetMemoryOffset());
}

#define LOG(...) do { fprintf(stderr, "  [GPU-VULKAN] " __VA_ARGS__); fflush(stderr); } while (0)
/* The 5 s counts go through the executor's report writer, as gpu_d3d11.c's. */
extern void nv2a_pb_exec_log(const char *fmt, ...);
#define STAT_LOG(...) nv2a_pb_exec_log("  [GPU-VULKAN] " __VA_ARGS__)

/* ---- the loader ------------------------------------------------------------ */

#define GLOBAL_FNS(X) X(vkCreateInstance) X(vkEnumerateInstanceVersion)
#define INSTANCE_FNS(X)                                                             \
    X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) \
    X(vkGetPhysicalDeviceFeatures) X(vkGetPhysicalDeviceMemoryProperties)           \
    X(vkGetPhysicalDeviceQueueFamilyProperties)                                     \
    X(vkGetPhysicalDeviceFormatProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr) \
    X(vkGetPhysicalDeviceFeatures2) X(vkGetPhysicalDeviceProperties2)               \
    X(vkEnumerateDeviceExtensionProperties)
#define DEVICE_FNS(X)                                                               \
    X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkQueueSubmit) X(vkCreateFence)        \
    X(vkWaitForFences) X(vkResetFences) X(vkCreateCommandPool)                      \
    X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer)       \
    X(vkResetCommandPool) X(vkAllocateMemory) X(vkFreeMemory) X(vkMapMemory)        \
    X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements)           \
    X(vkBindBufferMemory) X(vkCreateImage) X(vkDestroyImage)                        \
    X(vkGetImageMemoryRequirements) X(vkBindImageMemory) X(vkCreateImageView)       \
    X(vkDestroyImageView) X(vkCreateSampler) X(vkDestroySampler)                    \
    X(vkCreateShaderModule)                                                         \
    X(vkCreateRenderPass) X(vkCreateFramebuffer) X(vkDestroyFramebuffer)            \
    X(vkCreateDescriptorSetLayout) X(vkCreatePipelineLayout)                        \
    X(vkCreateDescriptorPool) X(vkResetDescriptorPool) X(vkAllocateDescriptorSets)  \
    X(vkUpdateDescriptorSets) X(vkCreateGraphicsPipelines) X(vkDestroyPipeline)     \
    X(vkCreatePipelineCache)                                                        \
    X(vkCmdPipelineBarrier) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer)     \
    X(vkCmdCopyImage) X(vkCmdClearColorImage) X(vkCmdClearDepthStencilImage)        \
    X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) X(vkCmdClearAttachments)          \
    X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdBindVertexBuffers)       \
    X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCmdSetBlendConstants)                \
    X(vkCmdSetStencilCompareMask) X(vkCmdSetStencilWriteMask)                       \
    X(vkCmdSetStencilReference) X(vkCmdSetDepthBias) X(vkCmdDraw)                   \
    X(vkCreateQueryPool) X(vkCmdResetQueryPool) X(vkCmdBeginQuery)                  \
    X(vkCmdEndQuery) X(vkGetQueryPoolResults)

/* Each as p_vkName, so that nothing here can call a linked-in loader. */
#define DECLARE(f) static PFN_##f p_##f;
GLOBAL_FNS(DECLARE)
INSTANCE_FNS(DECLARE)
DEVICE_FNS(DECLARE)

static PFN_vkGetInstanceProcAddr loader_open(void)
{
#if defined(_WIN32)
    HMODULE m = LoadLibraryA("vulkan-1.dll");
    return m ? (PFN_vkGetInstanceProcAddr)(void (*)(void))GetProcAddress(m, "vkGetInstanceProcAddr")
             : NULL;
#else
    void *m = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    PFN_vkGetInstanceProcAddr f = NULL;
    if (!m)
        m = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (m)
        *(void **)&f = dlsym(m, "vkGetInstanceProcAddr");
    return f;
#endif
}

static double now_ms(void)
{
#if defined(_WIN32)
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return (double)t.QuadPart * 1000.0 / (double)f.QuadPart;
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1000.0 + (double)t.tv_nsec / 1e6;
#endif
}

/* ---- the device ------------------------------------------------------------- */

#define COLOR_FORMAT VK_FORMAT_B8G8R8A8_UNORM
#define DS_ASPECT (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)

static VkInstance       s_inst;
static VkPhysicalDevice s_phys;
static VkDevice         s_dev;
static VkQueue          s_queue;
static uint32_t         s_family;
static VkPhysicalDeviceMemoryProperties s_memprops;
static VkFormat         s_zfmt;
static uint32_t         s_max_dim;      /* largest surface or texture side */
static uint32_t         s_max_3d;       /* largest volume texture side */
static int              s_has_bc, s_has_clamp, s_has_logic;
static int              s_has_precise;  /* occlusion queries count pixels, not just "any" */
static uint32_t         s_borders;      /* samplers with a border of any colour; 0: no such thing */
static float            s_max_aniso;    /* 1: none */
static float            s_max_bias;
static VkCommandPool    s_pool;
static VkCommandBuffer  s_cmd;
static VkFence          s_fence;
static int              s_recording;    /* s_cmd is open */
static int              s_lost;         /* a device call failed: draw nothing more */
static int              s_cull_ok;      /* RECOMP_STRIP_ALT_WINDING: strips wind as on hardware */
static uint32_t         s_frame = 1;    /* flips seen; 0 means "never" below */

static struct {
    uint64_t draws, tris, skipped, pipelines, submits, passes;
    uint64_t rb, up, tex_made, tex_redone, rt_reads, rt_copies;
    uint64_t occ;                       /* visibility tests answered */
    double   t_wait, t_draw;
} s_stat;

static int ok(VkResult r, const char *what)
{
    if (r == VK_SUCCESS)
        return 1;
    if (r == VK_ERROR_DEVICE_LOST)
        s_lost = 1;
    LOG("%s failed (VkResult %d)\n", what, (int)r);
    return 0;
}

/* The memory type among `bits` with every flag of `want`, and of `like` too if
 * there is one. */
static uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags like)
{
    uint32_t i, pass;
    for (pass = 0; pass < 2; pass++)
        for (i = 0; i < s_memprops.memoryTypeCount; i++) {
            VkMemoryPropertyFlags f = s_memprops.memoryTypes[i].propertyFlags;
            VkMemoryPropertyFlags need = pass ? want : want | like;
            if ((bits & (1u << i)) && (f & need) == need)
                return i;
        }
    return UINT32_MAX;
}

/* ---- image memory -------------------------------------------------------------- */

/* A driver allows only some thousands of allocations, and a title has more
 * textures than that, so images are cut from blocks. A block is a list of
 * spans in address order, used or free, first fit; free neighbours are joined. */
typedef struct Span {
    struct Span *prev, *next;
    struct Block *block;
    VkDeviceSize off, size;
    int used;
} Span;
typedef struct Block {
    struct Block *next;
    VkDeviceMemory mem;
    uint32_t type;
    Span *first;
} Block;
static Block *s_blocks;
#define BLOCK_BYTES ((VkDeviceSize)64 << 20)

static Span *span_in(Block *b, VkDeviceSize size, VkDeviceSize align)
{
    Span *s, *n;
    for (s = b->first; s; s = s->next) {
        VkDeviceSize at = (s->off + align - 1) & ~(align - 1), lead = at - s->off;
        if (s->used || s->size < lead + size)
            continue;
        if (lead) {                         /* the gap before stays free */
            if (!(n = (Span *)calloc(1, sizeof *n)))
                return NULL;
            n->block = b;
            n->off = at;
            n->size = s->size - lead;
            n->prev = s;
            n->next = s->next;
            if (n->next)
                n->next->prev = n;
            s->next = n;
            s->size = lead;
            s = n;
        }
        if (s->size > size && (n = (Span *)calloc(1, sizeof *n)) != NULL) {
            n->block = b;
            n->off = s->off + size;
            n->size = s->size - size;
            n->prev = s;
            n->next = s->next;
            if (n->next)
                n->next->prev = n;
            s->next = n;
            s->size = size;
        }
        s->used = 1;
        return s;
    }
    return NULL;
}

static Span *span_alloc(const VkMemoryRequirements *r)
{
    uint32_t type = mem_type(r->memoryTypeBits, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    Block *b;
    Span *s;

    for (b = s_blocks; b; b = b->next)
        if (b->type == type && (s = span_in(b, r->size, r->alignment)) != NULL)
            return s;
    b = (Block *)calloc(1, sizeof *b);
    s = (Span *)calloc(1, sizeof *s);
    ai.allocationSize = r->size > BLOCK_BYTES ? r->size : BLOCK_BYTES;
    ai.memoryTypeIndex = type;
    if (!b || !s || type == UINT32_MAX
        || !ok(p_vkAllocateMemory(s_dev, &ai, NULL, &b->mem), "vkAllocateMemory")) {
        free(b);
        free(s);
        return NULL;
    }
    b->type = type;
    b->first = s;
    s->block = b;
    s->size = ai.allocationSize;
    b->next = s_blocks;
    s_blocks = b;
    return span_in(b, r->size, r->alignment);
}

static void span_free(Span *s)
{
    Span *n;
    Block *b = s->block, **at;

    s->used = 0;
    if ((n = s->next) != NULL && !n->used) {
        s->size += n->size;
        s->next = n->next;
        if (s->next)
            s->next->prev = s;
        free(n);
    }
    if ((n = s->prev) != NULL && !n->used) {
        n->size += s->size;
        n->next = s->next;
        if (n->next)
            n->next->prev = n;
        free(s);
        s = n;
    }
    if (s->prev || s->next)
        return;
    for (at = &s_blocks; *at != b; at = &(*at)->next)
        ;
    if (b->next || at != &s_blocks) {       /* keep the last block for the next image */
        *at = b->next;
        p_vkFreeMemory(s_dev, b->mem, NULL);
        free(s);
        free(b);
    }
}

/* ---- images ------------------------------------------------------------------------ */

typedef struct {
    VkImage            img;
    Span              *mem;
    VkImageView        view;        /* what a shader reads (a depth image: its depth) */
    VkImageView        target;      /* what a pass draws on; 0 for a texture */
    VkImageAspectFlags aspect;
    VkImageLayout      layout;
    uint32_t           w, h, levels, layers;
} Img;

/* What the commands recorded since the last flip may still use. */
typedef struct {
    VkImage img;
    Span *mem;
    VkImageView view[2];
    VkFramebuffer fb;
} Dead;
static Dead    *s_dead;
static uint32_t s_dead_n, s_dead_cap;

static void dead_add(const Dead *d)
{
    if (s_dead_n == s_dead_cap) {
        uint32_t cap = s_dead_cap ? s_dead_cap * 2 : 256;
        Dead *p = (Dead *)realloc(s_dead, cap * sizeof *p);
        if (!p)
            return;                         /* leaked, not freed under the GPU */
        s_dead = p;
        s_dead_cap = cap;
    }
    s_dead[s_dead_n++] = *d;
}

/* Only when the GPU is idle and no draw is half set up: at a flip. */
static void dead_release(void)
{
    uint32_t i;
    for (i = 0; i < s_dead_n; i++) {
        Dead *d = &s_dead[i];
        if (d->fb) p_vkDestroyFramebuffer(s_dev, d->fb, NULL);
        if (d->view[0]) p_vkDestroyImageView(s_dev, d->view[0], NULL);
        if (d->view[1]) p_vkDestroyImageView(s_dev, d->view[1], NULL);
        if (d->img) p_vkDestroyImage(s_dev, d->img, NULL);
        if (d->mem) span_free(d->mem);
    }
    s_dead_n = 0;
}

typedef struct { VkImageView color, depth; VkFramebuffer fb; uint32_t used; } Frame;
#define MAX_FRAMES 128
static Frame s_frames[MAX_FRAMES];

static void frame_drop(Frame *f)
{
    Dead d;
    memset(&d, 0, sizeof d);
    d.fb = f->fb;
    if (d.fb)
        dead_add(&d);
    memset(f, 0, sizeof *f);
}

static void img_free(Img *m)
{
    Dead d;
    int i;

    if (m->target)
        for (i = 0; i < MAX_FRAMES; i++)
            if (s_frames[i].fb && (s_frames[i].color == m->target || s_frames[i].depth == m->target))
                frame_drop(&s_frames[i]);
    memset(&d, 0, sizeof d);
    d.img = m->img;
    d.mem = m->mem;
    d.view[0] = m->view;
    d.view[1] = m->target;
    if (d.img || d.view[0])
        dead_add(&d);
    memset(m, 0, sizeof *m);
}

static VkImageView view_make(VkImage img, VkFormat fmt, VkImageViewType type,
                             VkImageAspectFlags aspect, uint32_t levels, uint32_t layers)
{
    VkImageViewCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    VkImageView v = VK_NULL_HANDLE;
    ci.image = img;
    ci.viewType = type;
    ci.format = fmt;
    ci.subresourceRange.aspectMask = aspect;
    ci.subresourceRange.levelCount = levels;
    ci.subresourceRange.layerCount = layers;
    return ok(p_vkCreateImageView(s_dev, &ci, NULL, &v), "vkCreateImageView") ? v : VK_NULL_HANDLE;
}

enum { IMG_TEXTURE, IMG_COLOR, IMG_DEPTH };

enum { TEX_2D, TEX_CUBE, TEX_VOLUME };

/* d: a volume's slices, else 1. */
static int img_make(Img *m, int kind, VkFormat fmt, uint32_t w, uint32_t h, uint32_t levels,
                    int shape, uint32_t d)
{
    VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    VkMemoryRequirements r;

    memset(m, 0, sizeof *m);
    ci.flags = shape == TEX_CUBE ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
    ci.imageType = shape == TEX_VOLUME ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    ci.format = fmt;
    ci.extent.width = w;
    ci.extent.height = h;
    ci.extent.depth = d;
    ci.mipLevels = levels;
    ci.arrayLayers = shape == TEX_CUBE ? 6 : 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT
             | (kind == IMG_COLOR ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT
                                    | VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0)
             | (kind == IMG_DEPTH ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                                    | VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0);
    m->aspect = kind == IMG_DEPTH ? DS_ASPECT : VK_IMAGE_ASPECT_COLOR_BIT;
    m->layout = VK_IMAGE_LAYOUT_UNDEFINED;
    m->w = w;
    m->h = h;
    m->levels = levels;
    m->layers = ci.arrayLayers;
    if (!ok(p_vkCreateImage(s_dev, &ci, NULL, &m->img), "vkCreateImage")) {
        m->img = VK_NULL_HANDLE;
        return 0;
    }
    p_vkGetImageMemoryRequirements(s_dev, m->img, &r);
    if (!(m->mem = span_alloc(&r))
        || !ok(p_vkBindImageMemory(s_dev, m->img, m->mem->block->mem, m->mem->off), "vkBindImageMemory")
        || !(m->view = view_make(m->img, fmt, shape == TEX_CUBE ? VK_IMAGE_VIEW_TYPE_CUBE
                                               : shape == TEX_VOLUME ? VK_IMAGE_VIEW_TYPE_3D
                                                                     : VK_IMAGE_VIEW_TYPE_2D,
                                 kind == IMG_DEPTH ? VK_IMAGE_ASPECT_DEPTH_BIT
                                                   : VK_IMAGE_ASPECT_COLOR_BIT, levels, m->layers))
        || (kind != IMG_TEXTURE
            && !(m->target = view_make(m->img, fmt, VK_IMAGE_VIEW_TYPE_2D, m->aspect, 1, 1)))) {
        img_free(m);
        return 0;
    }
    return 1;
}

/* ---- commands ------------------------------------------------------------------------ */

static VkImageView s_pass_color, s_pass_depth;
static int         s_in_pass;

/* One host-visible buffer for everything that goes up: pixels, vertices and
 * constants, each after the last; it starts again when the GPU is done. */
typedef struct {
    VkBuffer buf;
    VkDeviceMemory mem;
    uint8_t *p;
    uint32_t size, pos;
} HostBuf;
/* GPU_VULKAN_LEAST, for the tests: small enough that most pictures fill it. */
#ifdef GPU_VULKAN_LEAST
#define UP_MIN (16u << 10)
#define MAX_SETS 8
#else
#define UP_MIN (32u << 20)
#define MAX_SETS 4096
#endif
static HostBuf s_up, s_down;            /* uploads; read-backs */

/* Constants and descriptors the open command buffer already holds. */
static VkDescriptorPool s_dpool;
static uint32_t         s_sets;
/* Textures t0-t3, cube maps t4-t7, volumes t8-t11, the target before the draw t12.
 * The last five only for a shader with the opt-in parts: none otherwise. */
#define VIEWS 13
static struct { VkImageView v[VIEWS]; VkSampler s[4]; VkDescriptorSet set; } s_last_set;
static struct { int have; uint32_t at; GpuDrawCB d; } s_last_draw;
static struct { int have; uint32_t at; GpuCombCB c; } s_last_comb;

/* Visibility tests. Each count the executor asks for (Nv2aRenderState.zpass_id)
 * is one occlusion query, or several: a query ends with its pass, and when
 * something that does not count is drawn. flush() adds up what they counted. */
#ifdef GPU_VULKAN_LEAST
#define MAX_QUERIES 4u
#else
#define MAX_QUERIES 1024u
#endif
typedef struct { uint32_t id; uint64_t n; } Occ;
static VkQueryPool s_qpool;
static uint32_t    s_q_id[MAX_QUERIES]; /* the count each query belongs to */
static uint32_t    s_q_n;               /* queries the open command buffer uses */
static uint32_t    s_q_stale = MAX_QUERIES;     /* queries to reset before the next use */
static Occ        *s_occ;               /* counts not asked for yet */
static uint32_t    s_occ_n, s_occ_cap;
static uint32_t    s_occ_on;            /* the count of the query that is open; 0 none */
static uint64_t    s_occ_lost;          /* a count some of whose draws could not be counted */

/* Count what this pass draws from here on towards id (0: nothing). There has to
 * be a query left: s_q_n < MAX_QUERIES. */
static void occ_count(uint32_t id)
{
    if (id == s_occ_on)
        return;
    if (s_occ_on)
        p_vkCmdEndQuery(s_cmd, s_qpool, s_q_n - 1);
    s_occ_on = id;
    if (!id)
        return;
    s_q_id[s_q_n] = id;
    p_vkCmdBeginQuery(s_cmd, s_qpool, s_q_n++, s_has_precise ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
}

/* n more pixels for count id. */
static void occ_add(uint32_t id, uint64_t n)
{
    uint32_t i;

    for (i = s_occ_n; i-- && s_occ[i].id != id;)
        ;
    if (i == UINT32_MAX) {
        if (s_occ_n == s_occ_cap) {
            uint32_t cap = s_occ_cap ? s_occ_cap * 2 : 64;
            Occ *p = (Occ *)realloc(s_occ, cap * sizeof *p);
            if (!p) {
                s_occ_lost = id;
                return;
            }
            s_occ = p;
            s_occ_cap = cap;
        }
        i = s_occ_n++;
        s_occ[i].id = id;
        s_occ[i].n = 0;
    }
    s_occ[i].n += n;
}

static int cmd(void)
{
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    if (s_lost)
        return 0;
    if (s_recording)
        return 1;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (!ok(p_vkBeginCommandBuffer(s_cmd, &bi), "vkBeginCommandBuffer")) {
        s_lost = 1;
        return 0;
    }
    if (s_q_stale)
        p_vkCmdResetQueryPool(s_cmd, s_qpool, 0, s_q_stale);
    s_q_stale = 0;
    return s_recording = 1;
}

static void pass_end(void)
{
    if (s_in_pass) {
        occ_count(0);
        p_vkCmdEndRenderPass(s_cmd);
    }
    s_in_pass = 0;
}

/* The GPU is done: what did the queries count? */
static int occ_read(void)
{
    static uint64_t n[MAX_QUERIES];
    uint32_t i;

    if (!s_q_n)
        return 1;
    if (!ok(p_vkGetQueryPoolResults(s_dev, s_qpool, 0, s_q_n, sizeof n, n, sizeof n[0],
                                    VK_QUERY_RESULT_64_BIT), "vkGetQueryPoolResults"))
        return 0;
    for (i = 0; i < s_q_n; i++)
        occ_add(s_q_id[i], n[i]);
    s_q_stale = s_q_n;
    s_q_n = 0;
    return 1;
}

/* Submit what is recorded and wait for it. */
static int flush(void)
{
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    double t0;
    int good;

    if (!s_recording)
        return !s_lost;
    pass_end();
    s_recording = 0;
    t0 = now_ms();
    si.commandBufferCount = 1;
    si.pCommandBuffers = &s_cmd;
    good = ok(p_vkEndCommandBuffer(s_cmd), "vkEndCommandBuffer")
        && ok(p_vkQueueSubmit(s_queue, 1, &si, s_fence), "vkQueueSubmit")
        && ok(p_vkWaitForFences(s_dev, 1, &s_fence, VK_TRUE, UINT64_MAX), "vkWaitForFences")
        && ok(p_vkResetFences(s_dev, 1, &s_fence), "vkResetFences")
        && ok(p_vkResetCommandPool(s_dev, s_pool, 0), "vkResetCommandPool")
        && ok(p_vkResetDescriptorPool(s_dev, s_dpool, 0), "vkResetDescriptorPool")
        && occ_read();
    s_stat.t_wait += now_ms() - t0;
    s_stat.submits++;
    s_up.pos = 0;
    s_sets = 0;
    memset(&s_last_set, 0, sizeof s_last_set);
    s_last_draw.have = s_last_comb.have = 0;
    if (!good)
        s_lost = 1;
    return good;
}

/* The executor asks for count id, once. One that cannot be read says "seen": a
 * title leaves out what it believes hidden. */
static uint32_t occ_result(uint32_t id)
{
    uint64_t n = id == s_occ_lost;
    uint32_t i;

    for (i = 0; i < s_q_n && s_q_id[i] != id; i++)
        ;
    if (i < s_q_n)
        flush();
    if (s_lost)
        return 1;
    for (i = 0; i < s_occ_n && s_occ[i].id != id; i++)
        ;
    if (i < s_occ_n) {
        n += s_occ[i].n;
        memmove(&s_occ[i], &s_occ[i + 1], (--s_occ_n - i) * sizeof *s_occ);
    }
    s_stat.occ++;
    return n > UINT32_MAX ? UINT32_MAX : (uint32_t)n;
}

static int hostbuf_make(HostBuf *b, uint32_t size, int down)
{
    VkBufferCreateInfo ci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    VkMemoryRequirements r;

    if (b->buf) p_vkDestroyBuffer(s_dev, b->buf, NULL);
    if (b->mem) p_vkFreeMemory(s_dev, b->mem, NULL);
    memset(b, 0, sizeof *b);
    ci.size = size;
    ci.usage = down ? VK_BUFFER_USAGE_TRANSFER_DST_BIT
                    : VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT
                      | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    if (!ok(p_vkCreateBuffer(s_dev, &ci, NULL, &b->buf), "vkCreateBuffer"))
        return b->buf = VK_NULL_HANDLE, 0;
    p_vkGetBufferMemoryRequirements(s_dev, b->buf, &r);
    ai.allocationSize = r.size;
    ai.memoryTypeIndex = mem_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                                  | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                  down ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : 0);
    if (!ok(p_vkAllocateMemory(s_dev, &ai, NULL, &b->mem), "vkAllocateMemory"))
        return b->mem = VK_NULL_HANDLE, 0;
    if (!ok(p_vkBindBufferMemory(s_dev, b->buf, b->mem, 0), "vkBindBufferMemory")
        || !ok(p_vkMapMemory(s_dev, b->mem, 0, VK_WHOLE_SIZE, 0, (void **)&b->p), "vkMapMemory"))
        return b->p = NULL, 0;
    b->size = size;
    return 1;
}

/* Make sure `bytes` fit in the upload buffer. This may flush, so it comes
 * before anything of the same draw goes into the buffer. */
static int up_room(size_t bytes)
{
    if (bytes > 0x40000000u)
        return 0;
    if (s_up.p && s_up.pos <= s_up.size && s_up.size - s_up.pos >= bytes)
        return 1;
    if (!flush())
        return 0;
    if (!s_up.p || s_up.size < bytes) {
        uint32_t n = s_up.size ? s_up.size : UP_MIN;
        while (n < bytes)
            n *= 2;
        return hostbuf_make(&s_up, n, 0);
    }
    return 1;
}

/* Room that up_room() made sure of. 256: the largest alignment a device may
 * ask of a uniform buffer. */
#define UP_ALIGN 256u
static uint8_t *up_take(uint32_t bytes, uint32_t *at)
{
    *at = s_up.pos;
    s_up.pos += (bytes + UP_ALIGN - 1) & ~(UP_ALIGN - 1);
    return s_up.p + *at;
}

/* Everything before is done and seen by everything after, and the image is in
 * `to`. Ends the pass: a barrier cannot be inside one. */
static void img_to(Img *m, VkImageLayout to)
{
    VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };

    if ((m->layout == to && to != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) || !cmd())
        return;
    pass_end();
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.oldLayout = m->layout;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = m->img;
    b.subresourceRange.aspectMask = m->aspect;
    b.subresourceRange.levelCount = m->levels;
    b.subresourceRange.layerCount = m->layers;
    p_vkCmdPipelineBarrier(s_cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                           VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    m->layout = to;
}

#define TO_DST(m)  img_to(m, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)
#define TO_SRC(m)  img_to(m, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)
#define TO_READ(m) img_to(m, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)

/* The pixels both have, from the top left. */
static void img_copy(Img *to, Img *from, uint32_t layer)
{
    VkImageCopy c;

    TO_SRC(from);
    TO_DST(to);
    if (!cmd())
        return;
    memset(&c, 0, sizeof c);
    c.srcSubresource.aspectMask = c.dstSubresource.aspectMask = from->aspect;
    c.srcSubresource.layerCount = c.dstSubresource.layerCount = 1;
    c.dstSubresource.baseArrayLayer = layer;
    c.extent.width = from->w < to->w ? from->w : to->w;
    c.extent.height = from->h < to->h ? from->h : to->h;
    c.extent.depth = 1;
    p_vkCmdCopyImage(s_cmd, from->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to->img,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    TO_READ(to);
}

/* ---- small helpers ---------------------------------------------------------------------- */

static uint64_t hash_bytes(const uint8_t *p, size_t n)
{
    uint64_t h = 0xcbf29ce484222325ull;
    size_t i = 0;

    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        memcpy(&w, p + i, 8);
        h = (h ^ w) * 0x100000001b3ull;
        h ^= h >> 29;
    }
    for (; i < n; i++)
        h = (h ^ p[i]) * 0x100000001b3ull;
    return h ? h : 1;
}

static void argb_to_rgba(uint32_t c, float o[4])
{
    o[0] = (float)((c >> 16) & 0xFF) / 255.0f;
    o[1] = (float)((c >> 8) & 0xFF) / 255.0f;
    o[2] = (float)(c & 0xFF) / 255.0f;
    o[3] = (float)(c >> 24) / 255.0f;
}

static uint32_t from565(uint16_t p)
{
    uint32_t r = (p >> 11) & 0x1F, g = (p >> 5) & 0x3F, b = p & 0x1F;
    return 0xFF000000u | (((r << 3) | (r >> 2)) << 16) | (((g << 2) | (g >> 4)) << 8)
         | ((b << 3) | (b >> 2));
}

static uint16_t to565(uint32_t c)
{
    return (uint16_t)(((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x001F));
}

/* ---- colour surfaces (the rules are gpu_d3d11.c's) ------------------------------------------ */

typedef struct {
    uint32_t va, w, h, pitch, bpp, swz;     /* swz: swizzled (w, h powers of two) */
    uint32_t bytes;                          /* the guest bytes it covers */
    Img      img, copy;
    int      fresh;          /* nothing in it yet: its first use decides what */
    int      dirty;          /* drawn on since its guest bytes were made */
    uint64_t guest_hash;     /* the guest bytes when they last matched it; 0 none */
    uint64_t wseq;           /* order of its last draw or clear; 0 never */
    uint64_t copy_seq;       /* wseq the copy was taken at */
    uint32_t checked;        /* frame the guest bytes were last compared */
    uint32_t used;
} Surf;

#define MAX_SURF 96
static Surf     s_surf[MAX_SURF];
static uint64_t s_wseq;
static uint64_t s_rb_seq;    /* read-backs so far */
/* The surface the flip shows, chosen as the executor chooses the one it hands
 * the window: the largest clip drawn since the last flip, the later on a tie. */
static Surf    *s_show;
static uint32_t s_show_area;
static int      s_show_stale = 1;

static void surf_free(Surf *s)
{
    img_free(&s->img);
    img_free(&s->copy);
    if (s_show == s)
        s_show = NULL;
    memset(s, 0, sizeof *s);
}

/* The guest byte offset of every pixel in row order; a swizzled surface steps
 * its Morton offsets ((x - mask) & mask is the next x). */
#define SURF_FOR_EACH(s, x, y, off, body) do {                                    \
        uint32_t mx_ = 0, my_ = 0, xs_, ys_ = 0;                                    \
        if ((s)->swz)                                                                \
            xbox_swizzle_masks((s)->w, (s)->h, &mx_, &my_);                          \
        for ((y) = 0; (y) < (s)->h; (y)++) {                                         \
            xs_ = 0;                                                                 \
            for ((x) = 0; (x) < (s)->w; (x)++) {                                     \
                size_t off = (s)->swz ? (size_t)(xs_ | ys_) * (s)->bpp               \
                                      : (size_t)(y) * (s)->pitch + (size_t)(x) * (s)->bpp; \
                body                                                                 \
                xs_ = (xs_ - mx_) & mx_;                                             \
            }                                                                        \
            ys_ = (ys_ - my_) & my_;                                                 \
        }                                                                            \
    } while (0)

static VkBufferImageCopy whole_copy(const Surf *s, uint32_t at)
{
    VkBufferImageCopy c;
    memset(&c, 0, sizeof c);
    c.bufferOffset = at;
    c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    c.imageSubresource.layerCount = 1;
    c.imageExtent.width = s->w;
    c.imageExtent.height = s->h;
    c.imageExtent.depth = 1;
    return c;
}

/* Guest bytes into the surface. */
static void surf_upload(Surf *s)
{
    uint32_t bytes = s->w * s->h * 4, at, x, y;
    const uint8_t *g = guest(s->va);
    VkBufferImageCopy c;
    uint32_t *rows;

    if (!up_room((size_t)bytes + UP_ALIGN))
        return;
    rows = (uint32_t *)up_take(bytes, &at);
    if (!s->swz && s->bpp == 4) {
        for (y = 0; y < s->h; y++)
            memcpy(rows + (size_t)y * s->w, g + (size_t)y * s->pitch, (size_t)s->w * 4);
    } else {
        SURF_FOR_EACH(s, x, y, off, {
            uint32_t v;
            if (s->bpp == 4) {
                memcpy(&v, g + off, 4);
            } else {
                uint16_t p;
                memcpy(&p, g + off, 2);
                v = from565(p);
            }
            rows[(size_t)y * s->w + x] = v;
        });
    }
    TO_DST(&s->img);
    if (!cmd())
        return;
    c = whole_copy(s, at);
    p_vkCmdCopyBufferToImage(s_cmd, s_up.buf, s->img.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    s_stat.up++;
}

/* The surface into guest memory, as the CPU rasteriser leaves it. */
static void surf_readback(Surf *s)
{
    VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    uint32_t bytes = s->w * s->h * 4, x, y;
    const uint32_t *rows;
    uint8_t *g = guest(s->va);
    VkBufferImageCopy c;

    if (!s->dirty || s_lost)
        return;
    /* Every read-back waits for its copy, so the buffer is free here. */
    if ((!s_down.p || s_down.size < bytes) && !hostbuf_make(&s_down, bytes, 1))
        return;
    TO_SRC(&s->img);
    if (!cmd())
        return;
    c = whole_copy(s, 0);
    p_vkCmdCopyImageToBuffer(s_cmd, s->img.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s_down.buf, 1, &c);
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    p_vkCmdPipelineBarrier(s_cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                           1, &mb, 0, NULL, 0, NULL);
    if (!flush())
        return;
    rows = (const uint32_t *)s_down.p;
    if (!s->swz && s->bpp == 4) {
        for (y = 0; y < s->h; y++)
            memcpy(g + (size_t)y * s->pitch, rows + (size_t)y * s->w, (size_t)s->w * 4);
    } else {
        SURF_FOR_EACH(s, x, y, off, {
            uint32_t v = rows[(size_t)y * s->w + x];
            if (s->bpp == 4) {
                memcpy(g + off, &v, 4);
            } else {
                uint16_t p = to565(v);
                memcpy(g + off, &p, 2);
            }
        });
    }
    s->guest_hash = hash_bytes(g, s->bytes);
    s->checked = s_frame;
    s->dirty = 0;
    s_rb_seq++;
    s_stat.rb++;
}

static int spans_meet(uint32_t a, uint32_t an, uint32_t b, uint32_t bn)
{
    return a < b + bn && b < a + an;
}

static Surf *surf_new(uint32_t va, uint32_t w, uint32_t h, uint32_t pitch, uint32_t bpp,
                      uint32_t swz)
{
    Surf *s = NULL;
    int i;

    for (i = 0; i < MAX_SURF; i++) {
        Surf *c = &s_surf[i];
        if (!c->img.img) { s = c; break; }
        if (!s || c->used < s->used)
            s = c;
    }
    if (s->img.img) {
        surf_readback(s);
        surf_free(s);
    }
    if (!img_make(&s->img, IMG_COLOR, COLOR_FORMAT, w, h, 1, TEX_2D, 1))
        return NULL;
    s->va = va;
    s->w = w;
    s->h = h;
    s->pitch = pitch;
    s->bpp = bpp;
    s->swz = swz;
    s->bytes = swz ? w * h * bpp : pitch * h;
    s->fresh = 1;
    s->used = s_frame;
    return s;
}

/* The target for the surface the executor is drawing into. A linear one is as
 * wide as its pitch and as tall as the lowest clip drawn into it, so a title
 * narrowing its clip keeps the same target; a swizzled one is its full size.
 * NULL: the batch is skipped. */
static Surf *surf_get(const Nv2aSurface *ns)
{
    uint32_t bpp = ns->bytes_per_pixel, swz = ((ns->format >> 8) & 0xF) == 2;
    uint32_t w, h;
    int i;

    if ((bpp != 2 && bpp != 4) || !ns->color_va)
        return NULL;
    if (swz) {
        w = 1u << ((ns->format >> 16) & 0xF);
        h = 1u << ((ns->format >> 24) & 0xF);
    } else {
        if (!ns->pitch || ns->pitch % bpp)
            return NULL;
        w = ns->pitch / bpp;
        h = ns->clip_y + ns->height;
        if (ns->clip_x + ns->width > w)
            return NULL;
    }
    if (!w || !h || w > s_max_dim || h > s_max_dim)
        return NULL;
    for (i = 0; i < MAX_SURF; i++) {
        Surf *s = &s_surf[i];
        if (!s->img.img || s->va != ns->color_va || s->bpp != bpp || s->swz != swz)
            continue;
        if (swz ? (s->w != w || s->h != h) : s->pitch != ns->pitch)
            continue;
        if (!swz && s->h < h) {
            /* Taller than before: start again from guest memory. */
            surf_readback(s);
            surf_free(s);
            break;
        }
        s->used = s_frame;
        return s;
    }
    return surf_new(ns->color_va, w, h, ns->pitch, bpp, swz);
}

/* The title's CPU wrote a surface that matched its guest bytes: start from
 * them. Compared once a frame. */
static void surf_refresh(Surf *s)
{
    uint64_t h;

    if (s->fresh || s->dirty || s->checked == s_frame)
        return;
    s->checked = s_frame;
    h = hash_bytes(guest(s->va), s->bytes);
    if (h != s->guest_hash) {
        surf_upload(s);
        s->guest_hash = h;
    }
}

/* Before a draw or clear: a new surface starts from guest memory, unless the
 * clear covers it all. Other shapes drawn over the same bytes put them there
 * first. */
static void surf_begin(Surf *s, int whole)
{
    int i;

    if (!s->fresh) {
        surf_refresh(s);
        return;
    }
    s->fresh = 0;
    s->checked = s_frame;
    s->guest_hash = 0;
    if (whole)
        return;
    for (i = 0; i < MAX_SURF; i++) {
        Surf *o = &s_surf[i];
        if (o != s && o->img.img && o->dirty && spans_meet(o->va, o->bytes, s->va, s->bytes))
            surf_readback(o);
    }
    surf_upload(s);
    s->guest_hash = hash_bytes(guest(s->va), s->bytes);
}

static void surf_wrote(Surf *s)
{
    s->dirty = 1;
    s->wseq = ++s_wseq;
    s->used = s_frame;
}

static void note_show(Surf *s, const Nv2aSurface *ns)
{
    uint32_t area = ns->width * ns->height;
    if (!s_show_stale && s_show && area < s_show_area)
        return;
    s_show_stale = 0;
    s_show = s;
    s_show_area = area;
}

/* Of the surfaces drawn over [lo, hi), the one drawn last. */
static Surf *surf_over(uint32_t lo, uint32_t hi)
{
    Surf *best = NULL;
    int i;
    for (i = 0; i < MAX_SURF; i++) {
        Surf *s = &s_surf[i];
        if (s->img.img && s->wseq && spans_meet(s->va, s->bytes, lo, hi - lo)
            && (!best || s->wseq > best->wseq))
            best = s;
    }
    return best;
}

/* Every surface drawn over [lo, hi) and not yet in guest memory, into it in
 * the order they were drawn. */
static void surf_readback_over(uint32_t lo, uint32_t hi)
{
    for (;;) {
        Surf *first = NULL;
        int i;
        for (i = 0; i < MAX_SURF; i++) {
            Surf *s = &s_surf[i];
            if (s->img.img && s->dirty && spans_meet(s->va, s->bytes, lo, hi - lo)
                && (!first || s->wseq < first->wseq))
                first = s;
        }
        if (!first)
            return;
        surf_readback(first);
        if (first->dirty)
            return;                 /* could not read it: leave memory as it is */
    }
}

/* Whether texture t reads surface s as it is: the same texel size and layout,
 * all of t inside s. uvx: t's coordinates scaled and offset into s. */
static int surf_reads(const Surf *s, const Nv2aTexture *t, float uvx[4])
{
    uint32_t off, x0, y0;

    if (d3d8_nv_texel_bytes(t->color) != s->bpp)
        return 0;
    switch (t->color) {
    case 0x09: case 0x0A: case 0x15: case 0x17: case 0x18: case 0x28:
        return 0;                           /* two signed bytes: not what an R5G6B5 target holds */
    default:
        break;
    }
    if (!t->pitch) {
        if (!s->swz || t->offset != s->va || t->width != s->w || t->height != s->h)
            return 0;
        uvx[0] = uvx[1] = 1.0f;
        uvx[2] = uvx[3] = 0.0f;
        return 1;
    }
    if (s->swz || t->pitch != s->pitch || t->offset < s->va)
        return 0;
    off = t->offset - s->va;
    if (off % s->bpp)
        return 0;
    y0 = off / s->pitch;
    x0 = (off % s->pitch) / s->bpp;
    if (x0 + t->width > s->w || y0 + t->height > s->h)
        return 0;
    uvx[0] = (float)t->width / (float)s->w;
    uvx[1] = (float)t->height / (float)s->h;
    uvx[2] = (float)x0 / (float)s->w;
    uvx[3] = (float)y0 / (float)s->h;
    return 1;
}

/* A surface or depth surface a draw reads while it is bound: a copy, taken
 * again when it was drawn on since. */
static Img *bound_copy(Img *from, Img *copy, uint64_t wseq, uint64_t *copy_seq, int kind, VkFormat fmt)
{
    if (!copy->img) {
        if (!img_make(copy, kind, fmt, from->w, from->h, 1, TEX_2D, 1))
            return NULL;
        *copy_seq = 0;
    }
    if (*copy_seq != wseq || copy->layout == VK_IMAGE_LAYOUT_UNDEFINED) {
        img_copy(copy, from, 0);
        *copy_seq = wseq;
        s_stat.rt_copies++;
    }
    return copy;
}

/* ---- depth surfaces ---------------------------------------------------------------------------- */

typedef struct {
    uint32_t va, w, h, bits, used;          /* bits: 24 (Z24S8) or 16 */
    Img      img, copy;
    uint64_t wseq, copy_seq;                /* as Surf's */
} Zeta;

#define MAX_ZETA 24
static Zeta s_zeta[MAX_ZETA];

static uint32_t zeta_bits(const Nv2aSurface *ns)
{
    return ((ns->format >> 4) & 0xF) == 1 ? 16u : 24u;
}

/* A pass wants a depth buffer as high as its colour surface, so one address has
 * a surface here for each height. They are the same memory to the title: what
 * was last written goes along to the one about to be used. */
static void zeta_follow(Zeta *z)
{
    Zeta *last = z;
    int i;

    for (i = 0; i < MAX_ZETA; i++) {
        Zeta *o = &s_zeta[i];
        if (o->img.img && o->va == z->va && o->w == z->w && o->bits == z->bits
            && o->wseq > last->wseq)
            last = o;
    }
    if (last == z)
        return;
    img_copy(&z->img, &last->img, 0);
    z->wseq = last->wseq;
}

static Zeta *zeta_get(uint32_t va, uint32_t w, uint32_t h, uint32_t bits)
{
    VkClearDepthStencilValue far_z = { 1.0f, 0 };
    VkImageSubresourceRange r = { DS_ASPECT, 0, 1, 0, 1 };
    Zeta *z, *victim = NULL;
    int i;

    for (i = 0; i < MAX_ZETA; i++) {
        z = &s_zeta[i];
        if (z->img.img && z->va == va && z->w == w && z->h == h) {
            z->used = s_frame;
            z->bits = bits;
            zeta_follow(z);
            return z;
        }
    }
    for (i = 0; i < MAX_ZETA; i++) {
        z = &s_zeta[i];
        if (!z->img.img) { victim = z; break; }
        if (!victim || z->used < victim->used)
            victim = z;
    }
    z = victim;
    img_free(&z->img);
    img_free(&z->copy);
    memset(z, 0, sizeof *z);
    if (!img_make(&z->img, IMG_DEPTH, s_zfmt, w, h, 1, TEX_2D, 1))
        return NULL;
    /* A depth buffer nothing has cleared yet is all "far". */
    TO_DST(&z->img);
    if (!cmd())
        return NULL;
    p_vkCmdClearDepthStencilImage(s_cmd, z->img.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                  &far_z, 1, &r);
    z->va = va;
    z->w = w;
    z->h = h;
    z->bits = bits;
    z->used = s_frame;
    zeta_follow(z);
    return z;
}

/* The depth surface of a pass with no colour surface: as wide as its own pitch
 * says, and as high as the clip needs or as it was already drawn. */
static Zeta *zeta_alone(const Nv2aSurface *ns, uint32_t va)
{
    uint32_t bits = zeta_bits(ns), w = ns->zeta_pitch / (bits == 16 ? 2 : 4);
    uint32_t h = ns->clip_y + ns->height;
    int i;

    if (((ns->format >> 8) & 0xF) == 2) {
        w = 1u << ((ns->format >> 16) & 0xF);
        h = 1u << ((ns->format >> 24) & 0xF);
    }
    if (!va || !w || !h || w > s_max_dim || h > s_max_dim)
        return NULL;
    for (i = 0; i < MAX_ZETA; i++)
        if (s_zeta[i].img.img && s_zeta[i].va == va && s_zeta[i].w == w && s_zeta[i].h > h)
            h = s_zeta[i].h;
    return zeta_get(va, w, h, bits);
}

static uint32_t tex_depth_bits(uint32_t color)
{
    switch (color) {
    case 0x2A: case 0x2E: return 24;        /* D24S8, LIN_D24S8 */
    case 0x2C: case 0x30: return 16;        /* D16, LIN_D16 */
    default:              return 0;
    }
}

/* The depth surface a texture reads: the one drawn last at its address, if
 * nothing was drawn over it since. For a colour texture only a linear 32-bit
 * one of the surface's pitch, and only while the title still draws there. */
static Zeta *zeta_read(const Nv2aTexture *t, const Surf *s)
{
    Zeta *z = NULL;
    int i;

    for (i = 0; i < MAX_ZETA; i++)
        if (s_zeta[i].img.img && s_zeta[i].va == t->offset && s_zeta[i].wseq
            && (!z || s_zeta[i].wseq > z->wseq))
            z = &s_zeta[i];
    if (!z || (s && s->wseq > z->wseq))
        return NULL;
    if (tex_depth_bits(t->color)) {
        z->used = s_frame;
        return z;
    }
    return (t->color == 0x12 || t->color == 0x1E) && z->bits == 24
        && t->pitch == z->w * 4 && s_frame - z->used <= 2 ? z : NULL;
}

/* ---- textures -------------------------------------------------------------------------------------- */

typedef struct {
    uint32_t offset, w, h, pitch, color, levels, palette, palette_len;
    uint32_t shape, stride, depth;      /* TEX_*; a cube's bytes per face, a volume's slices */
    VkFormat fmt;
    uint64_t hash;
    uint64_t face_seq[6];               /* cube: wseq of the target copied into each face */
    uint64_t rb_seq;                    /* s_rb_seq when last compared */
    uint32_t checked, used;
    int      bad;                       /* format the decoder does not know */
    Img      img;
} Tex;

#define TEX_SLOTS 8192u
static Tex *s_tex;

/* Guest bytes of one face (all its levels), or of the texture. */
static size_t tex_face_bytes(const Nv2aTexture *t, uint32_t levels)
{
    uint32_t off, lw, lh;
    if (t->pitch)
        return (size_t)t->pitch * t->height;
    if (d3d8_mip_level(t->color, t->width, t->height, levels, &off, &lw, &lh))
        return off;
    return (size_t)t->width * t->height * 4;
}

/* A volume's level: where it starts after level 0 and its size. Each level is
 * half the one before it in all three directions. 0: an unknown format. */
static int volume_level(const Nv2aTexture *t, uint32_t level, uint32_t *off,
                        uint32_t *lw, uint32_t *lh, uint32_t *ld)
{
    uint32_t i, one, w = t->width, h = t->height, d = t->depth;

    *off = 0;
    for (i = 0; i < level; i++) {
        if (!d3d8_mip_level(t->color, w, h, 1, &one, lw, lh))
            return 0;
        *off += one * d;                    /* one: the bytes of a slice */
        w = w > 1 ? w / 2 : 1;
        h = h > 1 ? h / 2 : 1;
        d = d > 1 ? d / 2 : 1;
    }
    *lw = w;
    *lh = h;
    *ld = d;
    return 1;
}

static size_t tex_bytes(const Nv2aTexture *t, uint32_t levels, int shape)
{
    uint32_t off, w, h, d;

    if (shape == TEX_VOLUME)
        return volume_level(t, levels, &off, &w, &h, &d) ? off
             : (size_t)t->width * t->height * t->depth * 4;
    return shape == TEX_CUBE ? (size_t)t->face_stride * 5 + tex_face_bytes(t, levels)
                             : tex_face_bytes(t, levels);
}

static uint64_t tex_hash(const Nv2aTexture *t, uint32_t levels, int shape)
{
    uint64_t h = hash_bytes(guest(t->offset), tex_bytes(t, levels, shape));
    if (t->palette && t->palette_len)
        h ^= hash_bytes(guest(t->palette), (size_t)t->palette_len * 4) * 31;
    return h ? h : 1;
}

/* Formats with no alpha read alpha 1 (the executor's decoder). */
static int alpha_one(uint32_t color)
{
    switch (color) {
    case 0x03: case 0x05: case 0x07: case 0x11: case 0x1C: case 0x1E:
    case 0x08: case 0x14:                   /* X8L8V8U8 */
        return 1;
    default:
        return 0;
    }
}

/* One level into 0xAARRGGBB rows: 32-bit formats and depths straight from
 * memory, the rest through the executor's decoder (every format it samples). */
static int tex_decode_level(const Nv2aTexture *lv, uint32_t *out)
{
    const uint8_t *g = guest(lv->offset);
    uint32_t x, y, a1 = alpha_one(lv->color) ? 0xFF000000u : 0u;
    int d16 = tex_depth_bits(lv->color) == 16;      /* the depth in the low 16 bits */

    if (d16 || ((lv->color == 0x06 || lv->color == 0x07 || lv->color == 0x2A) && !lv->pitch)
        || ((lv->color == 0x12 || lv->color == 0x1E || lv->color == 0x2E) && lv->pitch)) {
        uint32_t mx = 0, my = 0, xs, ys = 0, b = d16 ? 2 : 4;
        if (!lv->pitch)
            xbox_swizzle_masks(lv->width, lv->height, &mx, &my);
        for (y = 0; y < lv->height; y++) {
            xs = 0;
            for (x = 0; x < lv->width; x++) {
                size_t off = lv->pitch ? (size_t)y * lv->pitch + (size_t)x * b : (size_t)(xs | ys) * b;
                uint32_t c = 0;
                memcpy(&c, g + off, b);
                out[(size_t)y * lv->width + x] = c | a1;
                xs = (xs - mx) & mx;
            }
            ys = (ys - my) & my;
        }
        return 1;
    }
    return nv2a_backend_decode_texture(lv, out);
}

/* DXT stays compressed: BC1-3 are the same blocks. Level 0 must be a whole
 * number of blocks. */
static VkFormat tex_bc_format(const Nv2aTexture *t)
{
    if (!s_has_bc || t->pitch || (t->width & 3) || (t->height & 3))
        return VK_FORMAT_UNDEFINED;
    switch (t->color) {
    case 0x0C: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
    case 0x0E: return VK_FORMAT_BC2_UNORM_BLOCK;
    case 0x0F: return VK_FORMAT_BC3_UNORM_BLOCK;
    default:   return VK_FORMAT_UNDEFINED;
    }
}

/* Every level of every face into e->img. A level below the first that cannot
 * be decoded ends the chain there. */
static int tex_build(Tex *e, const Nv2aTexture *t, uint32_t levels, int cube)
{
    VkBufferImageCopy c[6 * 16];
    VkFormat bc = tex_bc_format(t), fmt = bc != VK_FORMAT_UNDEFINED ? bc : COLOR_FORMAT;
    uint32_t faces = cube ? 6u : 1u, f, i, n = 0, have = levels > 16 ? 16 : levels;
    uint32_t bb = bc != VK_FORMAT_UNDEFINED ? d3d8_format_dxt_block_bytes(t->color) : 0;
    uint32_t off, lw, lh, at;
    size_t total = 0, pos = 0;
    uint8_t *pix;
    int good = 0;

    for (i = 0; i < have; i++) {
        if (!i || !d3d8_mip_level(t->color, t->width, t->height, i, &off, &lw, &lh)) {
            lw = t->width;
            lh = t->height;
        }
        total += bb ? (size_t)((lw + 3) / 4) * ((lh + 3) / 4) * bb : (size_t)lw * lh * 4;
    }
    total *= faces;
    if (!(pix = (uint8_t *)malloc(total)))
        return 0;
    memset(c, 0, sizeof c);
    for (f = 0; f < faces; f++) {
        for (i = 0; i < have; i++) {
            Nv2aTexture lv = *t;
            size_t bytes;
            off = 0;
            lw = t->width;
            lh = t->height;
            if (i && !d3d8_mip_level(t->color, t->width, t->height, i, &off, &lw, &lh))
                break;
            lv.offset = t->offset + f * t->face_stride + off;
            lv.width = lw;
            lv.height = lh;
            lv.levels = 1;
            bytes = bb ? (size_t)((lw + 3) / 4) * ((lh + 3) / 4) * bb : (size_t)lw * lh * 4;
            if (bb)
                memcpy(pix + pos, guest(lv.offset), bytes);
            else if (!tex_decode_level(&lv, (uint32_t *)(pix + pos)))
                break;
            c[n].bufferOffset = pos;
            c[n].imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            c[n].imageSubresource.mipLevel = i;
            c[n].imageSubresource.baseArrayLayer = f;
            c[n].imageSubresource.layerCount = 1;
            c[n].imageExtent.width = lw;
            c[n].imageExtent.height = lh;
            c[n].imageExtent.depth = 1;
            n++;
            pos += bytes;
        }
        if (!i)
            goto out;                   /* level 0 of a face would not decode */
        if (i < have)
            have = i;                   /* every face keeps the same levels */
    }
    for (i = 0, f = 0; i < n; i++)      /* an earlier face may have had more */
        if (c[i].imageSubresource.mipLevel < have)
            c[f++] = c[i];
    n = f;
    if (!e->img.img || e->img.levels != have || e->fmt != fmt) {
        img_free(&e->img);
        if (!img_make(&e->img, IMG_TEXTURE, fmt, t->width, t->height, have, cube ? TEX_CUBE : TEX_2D, 1))
            goto out;
        e->fmt = fmt;
    }
    if (!up_room(pos + UP_ALIGN))
        goto out;
    memcpy(up_take((uint32_t)pos, &at), pix, pos);
    for (i = 0; i < n; i++)
        c[i].bufferOffset += at;
    TO_DST(&e->img);
    if (!cmd())
        goto out;
    p_vkCmdCopyBufferToImage(s_cmd, s_up.buf, e->img.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, n, c);
    TO_READ(&e->img);
    memset(e->face_seq, 0, sizeof e->face_seq);
    good = 1;
out:
    free(pix);
    return good;
}

/* A volume texture, every level decoded by the executor. */
static int tex_build_volume(Tex *e, const Nv2aTexture *t, uint32_t levels)
{
    VkBufferImageCopy c[16];
    uint32_t i, off, lw, lh, ld, at;
    size_t total = 0, pos = 0;
    uint8_t *pix;
    int good = 0;

    if (levels > 16)
        levels = 16;
    for (i = 0; i < levels; i++) {
        if (!volume_level(t, i, &off, &lw, &lh, &ld))
            return 0;
        total += (size_t)lw * lh * ld * 4;
    }
    if (total > UINT32_MAX / 2 || !(pix = (uint8_t *)malloc(total)))
        return 0;
    memset(c, 0, sizeof c);
    for (i = 0; i < levels; i++) {
        Nv2aTexture lv = *t;
        volume_level(t, i, &off, &lv.width, &lv.height, &lv.depth);
        lv.offset = t->offset + off;
        lv.levels = 1;
        if (!nv2a_backend_decode_texture(&lv, (uint32_t *)(pix + pos)))
            break;
        c[i].bufferOffset = pos;
        c[i].imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        c[i].imageSubresource.mipLevel = i;
        c[i].imageSubresource.layerCount = 1;
        c[i].imageExtent.width = lv.width;
        c[i].imageExtent.height = lv.height;
        c[i].imageExtent.depth = lv.depth;
        pos += (size_t)lv.width * lv.height * lv.depth * 4;
    }
    levels = i;
    if (!levels)
        goto out;
    if (!e->img.img || e->img.levels != levels) {
        img_free(&e->img);
        if (!img_make(&e->img, IMG_TEXTURE, COLOR_FORMAT, t->width, t->height, levels, TEX_VOLUME,
                      t->depth))
            goto out;
        e->fmt = COLOR_FORMAT;
    }
    if (!up_room(pos + UP_ALIGN))
        goto out;
    memcpy(up_take((uint32_t)pos, &at), pix, pos);
    for (i = 0; i < levels; i++)
        c[i].bufferOffset += at;
    TO_DST(&e->img);
    if (!cmd())
        goto out;
    p_vkCmdCopyBufferToImage(s_cmd, s_up.buf, e->img.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             levels, c);
    TO_READ(&e->img);
    good = 1;
out:
    free(pix);
    return good;
}

/* A cube map's faces that the title drew as targets: their pixels are on the
 * GPU, newer than guest memory. */
static void cube_faces_from_targets(Tex *e, const Nv2aTexture *t, const Surf *target)
{
    uint32_t f;
    int i;
    if (e->fmt != COLOR_FORMAT)
        return;
    for (f = 0; f < 6; f++) {
        uint32_t va = t->offset + f * t->face_stride;
        for (i = 0; i < MAX_SURF; i++) {
            Surf *s = &s_surf[i];
            if (!s->img.img || s->va != va || !s->swz || s->w != t->width || s->h != t->height
                || s->wseq <= e->face_seq[f] || s == target)
                continue;
            img_copy(&e->img, &s->img, f);
            e->face_seq[f] = s->wseq;
            s->used = s_frame;
            break;
        }
    }
}

/* Whether cache entry e holds texture t as the stage reads it. */
static int tex_is(const Tex *e, const Nv2aTexture *t, uint32_t levels, int shape)
{
    return e->offset == t->offset && e->w == t->width && e->h == t->height
        && e->pitch == t->pitch && e->color == t->color && e->levels == levels
        && e->palette == t->palette && e->palette_len == t->palette_len
        && e->shape == (uint32_t)shape && e->stride == (shape == TEX_CUBE ? t->face_stride : 0u)
        && e->depth == (shape == TEX_VOLUME ? t->depth : 0u);
}

/* What a stage reads. A texture's image is always ready to be read, and its
 * view lives until the flip even if a later stage takes its cache slot; a
 * surface's (img) is made ready once every stage has been looked up. */
typedef struct { VkImageView view; Img *img; } Bound;

static Bound bound_img(Img *m)
{
    Bound b = { VK_NULL_HANDLE, NULL };
    if (m) {
        b.view = m->view;
        b.img = m;
    }
    return b;
}

/* The image for a stage, or none (the stage then reads as a failed fetch, as
 * on the CPU path). *on gets the stage's flags (1 texture, 2 alpha reads 1,
 * 4 cube map, 8 volume), uvx where its coordinates land in what is bound. */
static Bound tex_bound(const Nv2aTexture *t, uint32_t mode, Surf *target, uint32_t *on, float uvx[4])
{
    const Bound none = { VK_NULL_HANDLE, NULL };
    Bound b = none;
    uint32_t levels, slot, most = 1, big;
    uint64_t key;
    Tex *e;
    Surf *s;
    int over = 0, shape = t->cube && mode == 3 ? TEX_CUBE : t->depth && mode == 2 ? TEX_VOLUME : TEX_2D;

    if (!t->offset || !t->width || !t->height || t->width > s_max_dim || t->height > s_max_dim)
        return none;
    if (shape == TEX_CUBE && (!t->face_stride || t->width != t->height))
        return none;
    if (shape == TEX_VOLUME && (t->pitch || t->width > s_max_3d || t->height > s_max_3d
                                || t->depth > s_max_3d))
        return none;
    levels = t->pitch ? 1 : (t->levels ? t->levels : 1);
    big = t->width > t->height ? t->width : t->height;
    if (shape == TEX_VOLUME && t->depth > big)
        big = t->depth;
    while (big >> most)
        most++;
    if (levels > most)
        levels = most;              /* a level smaller than 1x1 cannot be made */
    if (shape != TEX_CUBE
        && (s = surf_over(t->offset, t->offset + (uint32_t)tex_bytes(t, levels, shape))) != NULL) {
        if (shape == TEX_2D && surf_reads(s, t, uvx) && (s->bpp == 4 || !tex_depth_bits(t->color))) {
            *on = 1u | (alpha_one(t->color) ? 2u : 0u);
            surf_refresh(s);
            s->used = s_frame;
            s_stat.rt_reads++;
            return bound_img(s != target ? &s->img
                : bound_copy(&s->img, &s->copy, s->wseq, &s->copy_seq, IMG_COLOR, COLOR_FORMAT));
        }
        /* Read in another shape: from guest memory, where every target drawn
         * over the bytes puts them first. */
        surf_readback_over(t->offset, t->offset + (uint32_t)tex_bytes(t, levels, shape));
        uvx[0] = uvx[1] = 1.0f;
        uvx[2] = uvx[3] = 0.0f;
        over = 1;
    }
    key = (uint64_t)t->offset * 0x9E3779B97F4A7C15ull
        ^ ((uint64_t)t->color << 48) ^ ((uint64_t)t->width << 32)
        ^ ((uint64_t)t->height << 16) ^ t->pitch ^ ((uint64_t)levels << 60)
        ^ ((uint64_t)t->palette * 0xC2B2AE3D27D4EB4Full) ^ ((uint64_t)shape << 58);
    /* Two ways per set: the one used longer ago makes room. */
    slot = (uint32_t)(key ^ (key >> 29) ^ (key >> 47)) & (TEX_SLOTS - 2);
    e = &s_tex[slot];
    if (!tex_is(e, t, levels, shape)) {
        Tex *o = &s_tex[slot + 1];
        if (tex_is(o, t, levels, shape) || (!o->img.img && !o->bad)
            || ((e->img.img || e->bad) && (int32_t)(e->used - o->used) > 0))
            e = o;
    }
    if (!tex_is(e, t, levels, shape)) {
        img_free(&e->img);
        memset(e, 0, sizeof *e);
        e->offset = t->offset;
        e->w = t->width;
        e->h = t->height;
        e->pitch = t->pitch;
        e->color = t->color;
        e->levels = levels;
        e->palette = t->palette;
        e->palette_len = t->palette_len;
        e->shape = (uint32_t)shape;
        e->stride = shape == TEX_CUBE ? t->face_stride : 0u;
        e->depth = shape == TEX_VOLUME ? t->depth : 0u;
    }
    e->used = s_frame;
    if (e->bad)
        return none;
    if (e->checked != s_frame || (over && e->rb_seq != s_rb_seq)) {
        uint64_t h = tex_hash(t, levels, shape);
        e->checked = s_frame;
        e->rb_seq = s_rb_seq;
        if (h != e->hash || !e->img.img) {
            if (e->img.img)
                s_stat.tex_redone++;
            else
                s_stat.tex_made++;
            if (shape == TEX_VOLUME ? tex_build_volume(e, t, levels)
                                : tex_build(e, t, levels, shape == TEX_CUBE))
                e->hash = h;
            else if (!e->img.img || e->img.layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
                img_free(&e->img);
                e->bad = 1;
                return none;
            }
        }
    }
    if (shape == TEX_CUBE)
        cube_faces_from_targets(e, t, target);
    *on = 1u | (shape == TEX_CUBE ? 4u : shape == TEX_VOLUME ? 8u : 0u);
    b.view = e->img.view;
    return b;
}

/* What stage texture t binds: a depth surface, or tex_bound()'s. zt is the
 * shader's GpuCombCB.zt for the stage. `own`: the draw's own depth surface. */
static Bound stage_bound(const Nv2aTexture *t, uint32_t mode, Surf *target, const Zeta *own,
                         uint32_t *on, float uvx[4], uint32_t zt[4])
{
    uint32_t bits = tex_depth_bits(t->color), what = 0;
    Bound b = { VK_NULL_HANDLE, NULL };
    Zeta *z = NULL;

    if (mode == 2 && t->depth)
        bits = 0;                           /* a volume texture holds no depths */
    else if (mode == 1 || mode == 2)
        z = zeta_read(t, surf_over(t->offset, t->offset + 4));
    else if (bits)
        return b;                           /* only a projective stage compares */
    if (z) {
        *on = 1u | (alpha_one(t->color) ? 2u : 0u);
        what = bits ? GPU_DEPTH_COMPARE : GPU_DEPTH_WORD;
        b = bound_img(z != own ? &z->img
                : bound_copy(&z->img, &z->copy, z->wseq, &z->copy_seq, IMG_DEPTH, s_zfmt));
    } else {
        b = tex_bound(t, mode, target, on, uvx);
        what = bits ? GPU_DEPTH_COMPARE | GPU_DEPTH_PACKED : 0;
    }
    if (!b.view || !what)
        return b;
    zt[0] = t->width;
    zt[1] = t->height;
    zt[2] = what | (t->shadow_func & 7) | (bits == 16 ? GPU_DEPTH_16 : 0)
          | (((t->filter >> 24) & 0xF) == 1 ? GPU_DEPTH_NEAREST : 0)
          | (bits && t->border_on ? GPU_DEPTH_BORDER : 0)
          | (t->addr_u & 0xF) << 12 | (t->addr_v & 0xF) << 16;
    zt[3] = bits == 24 ? t->border >> 8 : t->border & 0xFFFF;
    return b;
}

/* Textures not used for a while give their memory back. */
static void tex_sweep(void)
{
    uint32_t i;
    for (i = 0; i < TEX_SLOTS; i++)
        if ((s_tex[i].img.img || s_tex[i].bad) && s_frame - s_tex[i].used > 1800) {
            img_free(&s_tex[i].img);
            memset(&s_tex[i], 0, sizeof s_tex[i]);
        }
}

/* ---- samplers ------------------------------------------------------------------------------------------ */

typedef struct { uint32_t k[4]; VkSampler s; } SampSlot;
#define SAMP_SLOTS 1024u
static SampSlot  s_samp[SAMP_SLOTS];
static uint32_t  s_samps, s_samps_border;   /* made; with a colour of the title's own */
static int       s_samp_full;               /* be_flip makes room */
static VkSampler s_plain;                   /* for a stage with no texture */

static VkSamplerAddressMode addr_mode(uint32_t a)
{
    switch (a) {
    case 2:  return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case 3:  return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    case 4:  return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    case 5:  return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    default: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    }
}

/* A border colour every device has, the nearest to argb. */
static uint32_t border_near(uint32_t argb)
{
    uint32_t sum = ((argb >> 16) & 0xFF) + ((argb >> 8) & 0xFF) + (argb & 0xFF);
    return argb >> 24 < 0x80 ? 0 : sum >= 3 * 0x80 ? 0xFFFFFFFFu : 0xFF000000u;
}

/* SET_TEXTURE_FILTER: MIN in bits 16-23 (1 nearest, 2 linear, 3-6 the
 * mipmapped forms, 7 convolution), MAG in bits 24-27 (1 nearest, 2 linear,
 * 4 convolution), the mip level's bias in bits 0-12 (signed, 1/256 of a
 * level). SET_TEXTURE_CONTROL0 limits the level and sets the anisotropy. A
 * BORDER axis shows the title's colour, or clamps when it gave none, as on
 * the CPU rasteriser. */
static VkSampler sampler(const Nv2aTexture *t)
{
    uint32_t min = (t->filter >> 16) & 7, mag = (t->filter >> 24) & 7;
    uint32_t au = t->addr_u == 4 && !t->border_on ? 3 : t->addr_u & 7;
    uint32_t av = t->addr_v == 4 && !t->border_on ? 3 : t->addr_v & 7;
    uint32_t aw = !t->depth ? 1 : t->addr_w == 4 && !t->border_on ? 3 : t->addr_w & 7;
    uint32_t c0 = (t->control0 >> 30) & 1 ? t->control0 & 0x3FFFFFF0u : 0x0003FFC0u;
    int mips = min >= 3 && min <= 6, own;
    uint32_t k[4], i;
    VkSamplerCreateInfo ci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    VkSamplerCustomBorderColorCreateInfoEXT bc = {
        VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT };
    SampSlot *e;

    k[0] = min | mag << 3 | au << 6 | av << 9 | aw << 12;
    k[1] = mips ? t->filter & 0x1FFF : 0;
    k[2] = mips ? c0 : 0x0003FFC0u | (c0 & 0x30);
    k[3] = au == 4 || av == 4 || aw == 4 ? t->border : 0;
    own = k[3] != border_near(k[3]);
    if (own && s_samps_border >= s_borders) {
        s_samp_full |= s_borders != 0;
        k[3] = border_near(k[3]);
        own = 0;
    }
    i = k[0] * 31u + k[1] * 131u + k[2] * 1031u + k[3] * 7u;
    i = (i ^ (i >> 10) ^ (i >> 20)) & (SAMP_SLOTS - 1);
    for (; s_samp[i].s; i = (i + 1) & (SAMP_SLOTS - 1))
        if (!memcmp(s_samp[i].k, k, sizeof k))
            return s_samp[i].s;
    if (s_samps >= SAMP_SLOTS / 2) {
        s_samp_full = 1;
        return s_plain;
    }
    e = &s_samp[i];
    ci.minFilter = min == 2 || min == 4 || min == 6 || min == 7 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    ci.magFilter = mag == 2 || mag == 4 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    ci.mipmapMode = min == 5 || min == 6 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    ci.addressModeU = addr_mode(au);
    ci.addressModeV = addr_mode(av);
    ci.addressModeW = addr_mode(aw);
    ci.maxAnisotropy = 1;
    if (ci.minFilter == VK_FILTER_LINEAR && ((c0 >> 4) & 3) && s_max_aniso > 1) {
        ci.anisotropyEnable = VK_TRUE;
        ci.maxAnisotropy = fminf((float)(1u << ((c0 >> 4) & 3)), s_max_aniso);
    }
    if (mips) {
        float bias = (float)((int)(k[1] ^ 0x1000) - 0x1000) / 256.0f;
        ci.mipLodBias = fmaxf(-s_max_bias, fminf(bias, s_max_bias));
        ci.minLod = (float)((c0 >> 18) & 0xFFF) / 256.0f;
        ci.maxLod = fmaxf((float)((c0 >> 6) & 0xFFF) / 256.0f, ci.minLod);
    }
    /* Level 0 only: 0.25 rather than 0, which would always take the magnifying
     * filter (the Vulkan specification's note on VkSampler). */
    if (ci.maxLod == 0) {
        ci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        ci.maxLod = 0.25f;
    }
    ci.borderColor = k[3] == 0xFFFFFFFFu ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE
                   : k[3] == 0xFF000000u ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK
                                         : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    if (own) {
        argb_to_rgba(k[3], bc.customBorderColor.float32);
        ci.pNext = &bc;
        ci.borderColor = VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
    }
    if (!ok(p_vkCreateSampler(s_dev, &ci, NULL, &e->s), "vkCreateSampler")) {
        e->s = VK_NULL_HANDLE;
        return s_plain;
    }
    memcpy(e->k, k, sizeof k);
    s_samps++;
    s_samps_border += own;
    return e->s;
}

/* Only when the GPU is idle: at a flip. */
static void samplers_drop(void)
{
    uint32_t i;

    for (i = 0; i < SAMP_SLOTS; i++)
        if (s_samp[i].s)
            p_vkDestroySampler(s_dev, s_samp[i].s, NULL);
    memset(s_samp, 0, sizeof s_samp);
    s_samps = s_samps_border = 0;
    s_samp_full = 0;
}

/* ---- passes and pipelines ------------------------------------------------------------------------------------ */

enum { HAS_COLOR = 1, HAS_DEPTH = 2 };
static VkRenderPass          s_rp[4];           /* by HAS_* */
static VkDescriptorSetLayout s_dsl;
static VkPipelineLayout      s_pl;
static VkPipelineCache       s_pcache;          /* the one big shader is compiled once, where the driver can */
enum { PS_Z, PS_W, PS_REPLACE, PS_OPT };        /* where the depth is from; PS_OPT more: opt-in parts */
static VkShaderModule        s_vs_screen, s_vs_quad, s_ps_comb[2 * PS_OPT], s_ps_fill;
static Img                   s_none, s_none_cube, s_none_3d;   /* for a stage with no texture */

static int make_pass(uint32_t has)
{
    VkAttachmentDescription a[2];
    VkAttachmentReference cr = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkAttachmentReference dr = { 0, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sp;
    VkSubpassDependency d;
    VkRenderPassCreateInfo ci = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
    uint32_t i, n = 0;

    memset(a, 0, sizeof a);
    memset(&sp, 0, sizeof sp);
    memset(&d, 0, sizeof d);
    sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    if (has & HAS_COLOR) {
        a[n].format = COLOR_FORMAT;
        a[n].initialLayout = a[n].finalLayout = cr.layout;
        cr.attachment = n++;
        sp.colorAttachmentCount = 1;
        sp.pColorAttachments = &cr;
    }
    if (has & HAS_DEPTH) {
        a[n].format = s_zfmt;
        a[n].initialLayout = a[n].finalLayout = dr.layout;
        dr.attachment = n++;
        sp.pDepthStencilAttachment = &dr;
    }
    for (i = 0; i < n; i++) {
        a[i].samples = VK_SAMPLE_COUNT_1_BIT;
        a[i].loadOp = a[i].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        a[i].storeOp = a[i].stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
    }
    /* After the pass before it that drew on the same surface. */
    d.srcSubpass = VK_SUBPASS_EXTERNAL;
    d.srcStageMask = d.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
        | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    d.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    d.dstAccessMask = d.srcAccessMask | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT
                    | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
    ci.attachmentCount = n;
    ci.pAttachments = a;
    ci.subpassCount = 1;
    ci.pSubpasses = &sp;
    ci.dependencyCount = 1;
    ci.pDependencies = &d;
    return ok(p_vkCreateRenderPass(s_dev, &ci, NULL, &s_rp[has]), "vkCreateRenderPass");
}

/* Be in a pass that draws on c and z (either may be NULL, not both). */
static int pass_begin(Img *c, Img *z)
{
    VkRenderPassBeginInfo bi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    VkImageView cv = c ? c->target : VK_NULL_HANDLE, zv = z ? z->target : VK_NULL_HANDLE;
    Frame *f = NULL;
    int i;

    if (c) img_to(c, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    if (z) img_to(z, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    if (!cmd())
        return 0;
    if (s_in_pass && s_pass_color == cv && s_pass_depth == zv)
        return 1;
    pass_end();
    for (i = 0; i < MAX_FRAMES; i++) {
        Frame *e = &s_frames[i];
        if (e->fb && e->color == cv && e->depth == zv) {
            f = e;
            break;
        }
        if (!f || (f->fb && (!e->fb || e->used < f->used)))
            f = e;
    }
    if (!f->fb || f->color != cv || f->depth != zv) {
        VkFramebufferCreateInfo ci = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
        VkImageView at[2];
        frame_drop(f);
        if (c) at[ci.attachmentCount++] = cv;
        if (z) at[ci.attachmentCount++] = zv;
        ci.renderPass = s_rp[(c ? HAS_COLOR : 0) | (z ? HAS_DEPTH : 0)];
        ci.pAttachments = at;
        ci.width = c ? c->w : z->w;
        ci.height = c ? c->h : z->h;
        ci.layers = 1;
        if (!ok(p_vkCreateFramebuffer(s_dev, &ci, NULL, &f->fb), "vkCreateFramebuffer")) {
            f->fb = VK_NULL_HANDLE;
            return 0;
        }
        f->color = cv;
        f->depth = zv;
    }
    f->used = s_frame;
    bi.renderPass = s_rp[(c ? HAS_COLOR : 0) | (z ? HAS_DEPTH : 0)];
    bi.framebuffer = f->fb;
    bi.renderArea.extent.width = c ? c->w : z->w;
    bi.renderArea.extent.height = c ? c->h : z->h;
    p_vkCmdBeginRenderPass(s_cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
    s_in_pass = 1;
    s_pass_color = cv;
    s_pass_depth = zv;
    s_stat.passes++;
    return 1;
}

static VkBlendFactor blend_factor(uint32_t f)
{
    switch (f) {
    case 0:      return VK_BLEND_FACTOR_ZERO;
    case 1:      return VK_BLEND_FACTOR_ONE;
    case 0x300:  return VK_BLEND_FACTOR_SRC_COLOR;
    case 0x301:  return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case 0x302:  return VK_BLEND_FACTOR_SRC_ALPHA;
    case 0x303:  return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case 0x304:  return VK_BLEND_FACTOR_DST_ALPHA;
    case 0x305:  return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case 0x306:  return VK_BLEND_FACTOR_DST_COLOR;
    case 0x307:  return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case 0x308:  return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case 0x8001: return VK_BLEND_FACTOR_CONSTANT_COLOR;
    case 0x8002: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case 0x8003: return VK_BLEND_FACTOR_CONSTANT_ALPHA;
    case 0x8004: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    default:     return VK_BLEND_FACTOR_ONE;
    }
}

static VkBlendOp blend_op(uint32_t e)
{
    switch (e) {
    case 0x800A: return VK_BLEND_OP_SUBTRACT;
    case 0x800B: return VK_BLEND_OP_REVERSE_SUBTRACT;
    case 0x8007: return VK_BLEND_OP_MIN;
    case 0x8008: return VK_BLEND_OP_MAX;
    default:     return VK_BLEND_OP_ADD;
    }
}

static VkCompareOp compare(uint32_t f)          /* GL_NEVER .. GL_ALWAYS, in Vulkan's order */
{
    return f >= 0x200 && f <= 0x207 ? (VkCompareOp)(f - 0x200) : VK_COMPARE_OP_ALWAYS;
}

static VkStencilOp stencil_op(uint32_t op)
{
    switch (op) {
    case 0:      return VK_STENCIL_OP_ZERO;
    case 0x1E01: return VK_STENCIL_OP_REPLACE;
    case 0x1E02: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
    case 0x1E03: return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
    case 0x150A: return VK_STENCIL_OP_INVERT;
    case 0x8507: return VK_STENCIL_OP_INCREMENT_AND_WRAP;
    case 0x8508: return VK_STENCIL_OP_DECREMENT_AND_WRAP;
    default:     return VK_STENCIL_OP_KEEP;
    }
}

static VkLogicOp logic_op(uint32_t op)
{
    static const uint8_t vk[16] = {         /* GL_CLEAR 0x1500 and on */
        VK_LOGIC_OP_CLEAR, VK_LOGIC_OP_AND, VK_LOGIC_OP_AND_REVERSE, VK_LOGIC_OP_COPY,
        VK_LOGIC_OP_AND_INVERTED, VK_LOGIC_OP_NO_OP, VK_LOGIC_OP_XOR, VK_LOGIC_OP_OR,
        VK_LOGIC_OP_NOR, VK_LOGIC_OP_EQUIVALENT, VK_LOGIC_OP_INVERT, VK_LOGIC_OP_OR_REVERSE,
        VK_LOGIC_OP_COPY_INVERTED, VK_LOGIC_OP_OR_INVERTED, VK_LOGIC_OP_NAND, VK_LOGIC_OP_SET };
    return (VkLogicOp)vk[op & 15];
}

/* fog[1..3] is the triangle's, for a w-buffer: see wbuffer_triangle(). */
typedef struct { float pos[4], d0[4], d1[4], t[4][4], fog[4]; } ScreenVertex;

/* All a pipeline depends on, in the title's own values; what a state that is
 * off would have said is 0. */
typedef struct {
    uint32_t quad, has, color_mask;
    uint32_t blend, src, dst, eq;
    uint32_t ztest, zfunc, zwrite;
    uint32_t stencil, sfunc, sfail, szfail, szpass;
    uint32_t offset;            /* polygon offset has a slope part */
    uint32_t ps;                /* which of s_ps_comb */
    uint32_t logic;             /* GL_CLEAR 0x1500 .. GL_SET 0x150F */
} PipeKey;
typedef struct { PipeKey k; VkPipeline p; } PipeSlot;
#define PIPE_SLOTS 4096u
static PipeSlot s_pipe[PIPE_SLOTS];
static uint32_t s_pipes;

static VkPipeline pipe_make(const PipeKey *k)
{
    static const VkDynamicState dyn[] = {
        VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
        VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
        VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_DEPTH_BIAS };
    static const char *const ps_name[PS_OPT] = { "ps_comb", "ps_comb_w", "ps_comb_z" };
    VkPipelineShaderStageCreateInfo st[2];
    VkVertexInputBindingDescription vb = { 0, sizeof(ScreenVertex), VK_VERTEX_INPUT_RATE_VERTEX };
    VkVertexInputAttributeDescription va[8];
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
    VkPipelineColorBlendAttachmentState ba;
    VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    VkPipelineDynamicStateCreateInfo dy = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    VkGraphicsPipelineCreateInfo ci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    VkPipeline p = VK_NULL_HANDLE;
    uint32_t i;

    memset(st, 0, sizeof st);
    st[0].sType = st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    st[0].module = k->quad ? s_vs_quad : s_vs_screen;
    st[0].pName = k->quad ? "vs_quad" : "vs_screen";
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    st[1].module = k->quad ? s_ps_fill : s_ps_comb[k->ps];
    st[1].pName = k->quad ? "ps_fill" : ps_name[k->ps % PS_OPT];
    for (i = 0; i < 8; i++) {               /* eight float4, in the shader's order */
        va[i].location = i;
        va[i].binding = 0;
        va[i].format = VK_FORMAT_R32G32B32A32_SFLOAT;
        va[i].offset = 16 * i;
    }
    if (!k->quad) {
        vi.vertexBindingDescriptionCount = 1;
        vi.pVertexBindingDescriptions = &vb;
        vi.vertexAttributeDescriptionCount = 8;
        vi.pVertexAttributeDescriptions = va;
    }
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    vp.viewportCount = vp.scissorCount = 1;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;                /* be_draw decides */
    rs.depthClampEnable = s_has_clamp ? VK_TRUE : VK_FALSE;     /* only SET_CLIP_MIN/MAX clip z */
    rs.depthBiasEnable = k->offset != 0;
    rs.lineWidth = 1.0f;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    /* The CPU rasteriser writes depth whenever depth writes are on, test or no
     * test; the same here (a test that always passes). */
    ds.depthTestEnable = k->ztest || k->zwrite;
    ds.depthWriteEnable = k->zwrite != 0;
    ds.depthCompareOp = k->ztest ? compare(k->zfunc) : VK_COMPARE_OP_ALWAYS;
    ds.stencilTestEnable = k->stencil != 0;
    ds.front.failOp = stencil_op(k->sfail);
    ds.front.depthFailOp = stencil_op(k->szfail);
    ds.front.passOp = stencil_op(k->szpass);
    ds.front.compareOp = compare(k->sfunc);
    ds.back = ds.front;
    memset(&ba, 0, sizeof ba);
    ba.blendEnable = k->blend != 0;
    ba.srcColorBlendFactor = ba.srcAlphaBlendFactor = blend_factor(k->src);
    ba.dstColorBlendFactor = ba.dstAlphaBlendFactor = blend_factor(k->dst);
    ba.colorBlendOp = ba.alphaBlendOp = blend_op(k->eq);
    ba.colorWriteMask = ((k->color_mask & 0x00010000u) ? VK_COLOR_COMPONENT_R_BIT : 0)
                      | ((k->color_mask & 0x00000100u) ? VK_COLOR_COMPONENT_G_BIT : 0)
                      | ((k->color_mask & 0x00000001u) ? VK_COLOR_COMPONENT_B_BIT : 0)
                      | ((k->color_mask & 0x01000000u) ? VK_COLOR_COMPONENT_A_BIT : 0);
    cb.logicOpEnable = k->logic != 0;
    cb.logicOp = logic_op(k->logic);
    cb.attachmentCount = k->has & HAS_COLOR ? 1 : 0;
    cb.pAttachments = &ba;
    dy.dynamicStateCount = sizeof dyn / sizeof dyn[0];
    dy.pDynamicStates = dyn;
    ci.stageCount = 2;
    ci.pStages = st;
    ci.pVertexInputState = &vi;
    ci.pInputAssemblyState = &ia;
    ci.pViewportState = &vp;
    ci.pRasterizationState = &rs;
    ci.pMultisampleState = &ms;
    ci.pDepthStencilState = k->has & HAS_DEPTH ? &ds : NULL;
    ci.pColorBlendState = &cb;
    ci.pDynamicState = &dy;
    ci.layout = s_pl;
    ci.renderPass = s_rp[k->has];
    s_stat.pipelines++;
    return ok(p_vkCreateGraphicsPipelines(s_dev, s_pcache, 1, &ci, NULL, &p),
              "vkCreateGraphicsPipelines") ? p : VK_NULL_HANDLE;
}

static VkPipeline pipe_get(const PipeKey *k)
{
    uint64_t h = hash_bytes((const uint8_t *)k, sizeof *k);
    uint32_t i = (uint32_t)(h ^ (h >> 32)) & (PIPE_SLOTS - 1);

    for (; s_pipe[i].p; i = (i + 1) & (PIPE_SLOTS - 1))
        if (!memcmp(&s_pipe[i].k, k, sizeof *k))
            return s_pipe[i].p;
    if (s_pipes >= PIPE_SLOTS / 2)
        return VK_NULL_HANDLE;              /* be_flip makes room */
    if ((s_pipe[i].p = pipe_make(k)) != VK_NULL_HANDLE) {
        s_pipe[i].k = *k;
        s_pipes++;
    }
    return s_pipe[i].p;
}

/* ---- the per-draw constants ------------------------------------------------------------------------------------ */

/* How tex_bound binds the texture of a stage in a dot-product, dependent or bump
 * mode (the executor's rc_dot_stage and BUMPENVMAP): as mode 3, the cube map, or
 * as mode 1. */
static uint32_t stage_reads(uint32_t mode)
{
    switch (mode) {
    case 0x0B: case 0x0C: case 0x0E: case 0x12: return 3;
    case 0x06: case 0x07:
    case 0x09: case 0x0D: case 0x0F: case 0x10: return 1;
    default: return mode;
    }
}

/* What the shader's dstage needs of stage i. */
static uint32_t stage_dot_bits(const Nv2aCombiner *rc, int i, const Nv2aTexture *t)
{
    uint32_t mode = (rc->stage_program >> (i * 5)) & 31, from;

    if (!i || (mode != 0x11 && mode != 0x0A && stage_reads(mode) == mode))
        return 0;
    from = i == 1 ? 0 : (rc->other_stage_input >> (8 + i * 4)) & 15;
    return GPU_STAGE_DOT | GPU_STAGE_INPUT(from) | (t && t->pitch ? GPU_STAGE_TEXELS : 0)
         | GPU_STAGE_MAPPING((rc->dot_mapping >> (i * 4 - 4)) & 7);
}

/* What the executor hands over only under a switch of its own: window clip, logic
 * ops, depth replacement, alpha kill and colour keys. `cc->texon` and `cc->zt`
 * are the stages' as bound: a stage that reads depths has no texels to cut by. */
static void opt_fill(GpuCombCB *c, const Nv2aRenderState *r, const Nv2aTexture *const st[4],
                     int z16)
{
    /* GL_CLEAR 0x1500 to GL_SET 0x150F as GPU_LOGIC wants them. */
    static const uint8_t logic[16] = { 0x0, 0x8, 0x4, 0xC, 0x2, 0xA, 0x6, 0xE,
                                       0x1, 0x9, 0x5, 0xD, 0x3, 0xB, 0x7, 0xF };
    int i, j;

    c->opt[0] = r->window_clip;
    c->opt[1] = r->logic_op && !s_has_logic ? GPU_LOGIC(logic[r->logic_op & 15]) : 0;
    c->opt[2] = r->depth_replace_stage;
    c->zlim[0] = 0.0f;
    c->zlim[1] = z16 ? 65535.0f : 16777215.0f;
    if (r->depth_max > r->depth_min) {
        c->zlim[0] = r->depth_min;
        c->zlim[1] = r->depth_max;
    }
    if (r->window_clip)
        for (i = 0; i < 8; i++)
            for (j = 0; j < 4; j++)
                c->wclip[i][j] = r->window_clip_rects[i][j];
    for (i = 0; i < 4; i++) {
        if (!st[i] || !st[i]->texel_kill || !(c->texon[i] & 1) || c->zt[i][2])
            continue;
        c->cut[i][0] = (st[i]->texel_kill & 7) | GPU_CUT_ADDR(st[i]->addr_u, st[i]->addr_v)
                     | (alpha_one(st[i]->color) ? GPU_CUT_NO_ALPHA : 0);
        if (st[i]->depth)
            c->cut[i][0] &= ~3u;            /* a volume has no key, as on the CPU route */
        c->cut[i][1] = st[i]->color_key;
        c->cut[i][2] = st[i]->width;
        c->cut[i][3] = st[i]->height;
    }
}

static void comb_fill(GpuCombCB *c, const Nv2aCombiner *rc)
{
    int i;
    memset(c, 0, sizeof *c);
    for (i = 0; i < 8; i++) {
        c->cw[i][0] = rc->color_icw[i];
        c->cw[i][1] = rc->color_ocw[i];
        c->cw[i][2] = rc->alpha_icw[i];
        c->cw[i][3] = rc->alpha_ocw[i];
        argb_to_rgba(rc->factor0[i], c->k0[i]);
        argb_to_rgba(rc->factor1[i], c->k1[i]);
    }
    argb_to_rgba(rc->final_c0, c->k0[8]);
    argb_to_rgba(rc->final_c1, c->k1[8]);
    c->misc[0] = rc->control;
    c->misc[1] = rc->final0;
    c->misc[2] = rc->final1;
    c->misc[3] = rc->stage_program;
    /* SET_FOG_COLOR keeps red in bits 0-7. */
    c->fogc[0] = (float)(rc->fog_color & 0xFF) / 255.0f;
    c->fogc[1] = (float)((rc->fog_color >> 8) & 0xFF) / 255.0f;
    c->fogc[2] = (float)((rc->fog_color >> 16) & 0xFF) / 255.0f;
    c->fogc[3] = (float)(rc->fog_color >> 24) / 255.0f;
    memcpy(&c->qz[1], rc->eye, sizeof rc->eye);
    for (i = 0; i < 4; i++) {
        c->uvx[i][0] = c->uvx[i][1] = 1.0f;
        memcpy(c->bump[i], rc->bump[i], sizeof c->bump[i]);
        memcpy(c->bumpl[i], &rc->bump[i][4], 2 * sizeof(float));
    }
}

/* A batch with no combiner registers (only if the executor could not give
 * them): texture 0 times the diffuse. */
static void comb_default(Nv2aCombiner *rc, int textured)
{
    memset(rc, 0, sizeof *rc);
    rc->control = 1;
    rc->stage_program = textured ? 1u : 0u;
    rc->color_icw[0] = textured ? 0x04080000u : 0x04200000u;
    rc->alpha_icw[0] = textured ? 0x14180000u : 0x14200000u;
    rc->color_ocw[0] = 0x00000C00u;
    rc->alpha_ocw[0] = 0x00000C00u;
}

static void draw_fill(GpuDrawCB *c, uint32_t w, uint32_t h, const Nv2aRenderState *r)
{
    int i;
    memset(c, 0, sizeof *c);
    c->scr[0] = (float)w;
    c->scr[1] = (float)h;
    c->scr[2] = 1.0f / 16777215.0f;
    c->zclip[0] = r->depth_min;
    c->zclip[1] = r->depth_max;
    c->zclip[2] = 1e-6f;
    c->zclip[3] = r->depth_max > r->depth_min ? 1.0f : 0.0f;
    c->fogp[3] = r->poly_offset_bias;       /* the slope part is the pipeline's */
    if (r->depth_replace_stage)             /* ps_comb_z: z neither counts nor clips */
        c->scr[2] = c->zclip[3] = 0.0f;
    else if (r->w_buffer)
        c->zclip[3] += 2.0f;
    c->aa[0] = c->aa[1] = 1.0f;
    for (i = 0; i < 4; i++)
        c->ts[i][0] = c->ts[i][1] = 1.0f;
    c->atest[0] = r->alpha_test_enable ? 1u : 0u;
    c->atest[1] = r->alpha_func;
    c->atest[2] = r->alpha_ref & 0xFF;
}

/* Where gpu_vulkan_shaders.cmake puts the HLSL's t0 and s0; b0 is binding 0. */
#define T_BINDING 10u
#define S_BINDING 30u

/* Room for both constant buffers, which every draw and masked clear sets. */
#define CB_ROOM (2u * UP_ALIGN + sizeof(GpuDrawCB) + sizeof(GpuCombCB))

/* Bind the constants, written only when they changed, and the stages. After
 * up_room(), and only when s_sets < MAX_SETS. */
static int bind_set(const GpuDrawCB *d, const GpuCombCB *c, const VkImageView v[VIEWS],
                    const VkSampler smp[4])
{
    uint32_t at[2], i;

    if (!s_last_draw.have || memcmp(&s_last_draw.d, d, sizeof *d)) {
        memcpy(up_take(sizeof *d, &s_last_draw.at), d, sizeof *d);
        s_last_draw.d = *d;
        s_last_draw.have = 1;
    }
    if (!s_last_comb.have || memcmp(&s_last_comb.c, c, sizeof *c)) {
        memcpy(up_take(sizeof *c, &s_last_comb.at), c, sizeof *c);
        s_last_comb.c = *c;
        s_last_comb.have = 1;
    }
    at[0] = s_last_draw.at;
    at[1] = s_last_comb.at;
    if (!s_last_set.set || memcmp(s_last_set.v, v, sizeof s_last_set.v)
        || memcmp(s_last_set.s, smp, sizeof s_last_set.s)) {
        VkDescriptorSetAllocateInfo ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        VkDescriptorBufferInfo bi[2];
        VkDescriptorImageInfo ii[VIEWS], si[4];
        VkWriteDescriptorSet w[2 + VIEWS + 4];
        uint32_t n = 2;
        VkDescriptorSet set;

        ai.descriptorPool = s_dpool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &s_dsl;
        if (!ok(p_vkAllocateDescriptorSets(s_dev, &ai, &set), "vkAllocateDescriptorSets"))
            return 0;
        s_sets++;
        memset(bi, 0, sizeof bi);
        memset(ii, 0, sizeof ii);
        memset(si, 0, sizeof si);
        memset(w, 0, sizeof w);
        bi[0].buffer = bi[1].buffer = s_up.buf;
        bi[0].range = sizeof(GpuDrawCB);
        bi[1].range = sizeof(GpuCombCB);
        w[0].pBufferInfo = &bi[0];
        w[1].pBufferInfo = &bi[1];
        w[1].dstBinding = 1;
        w[0].descriptorType = w[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        for (i = 0; i < VIEWS; i++) {
            if (!v[i])
                continue;
            ii[i].imageView = v[i];
            ii[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            w[n].dstBinding = T_BINDING + i;
            w[n].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
            w[n++].pImageInfo = &ii[i];
        }
        for (i = 0; i < 4; i++) {
            si[i].sampler = smp[i];
            w[n].dstBinding = S_BINDING + i;
            w[n].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
            w[n++].pImageInfo = &si[i];
        }
        for (i = 0; i < n; i++) {
            w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w[i].dstSet = set;
            w[i].descriptorCount = 1;
        }
        p_vkUpdateDescriptorSets(s_dev, n, w, 0, NULL);
        memcpy(s_last_set.v, v, sizeof s_last_set.v);
        memcpy(s_last_set.s, smp, sizeof s_last_set.s);
        s_last_set.set = set;
    }
    p_vkCmdBindDescriptorSets(s_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_pl, 0, 1, &s_last_set.set,
                              2, at);
    return 1;
}

/* The viewport over a rectangle, y up as in D3D: the shaders are D3D's. */
static void set_viewport(float x, float y, float w, float h)
{
    VkViewport vp = { 0, 0, 0, 0, 0.0f, 1.0f };
    vp.x = x;
    vp.y = y + h;
    vp.width = w;
    vp.height = -h;
    p_vkCmdSetViewport(s_cmd, 0, 1, &vp);
}

static void set_scissor(uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1)
{
    VkRect2D r;
    r.offset.x = (int32_t)x0;
    r.offset.y = (int32_t)y0;
    r.extent.width = x1 > x0 ? x1 - x0 : 0;
    r.extent.height = y1 > y0 ? y1 - y0 : 0;
    p_vkCmdSetScissor(s_cmd, 0, 1, &r);
}

/* ---- draw ------------------------------------------------------------------------------------------------------------ */

static ScreenVertex *s_sv;
static uint32_t      s_sv_cap;

/* Whether the title culls this triangle. Decided from the projected positions,
 * as the NV2A does (the surface's y points down: a positive area is
 * clockwise), where a GPU would decide after clipping; gpu_hlsl.c's gs_cull. */
static int culled(const Nv2aRenderState *r, const Nv2aVertex *v)
{
    float area = (v[1].x - v[0].x) * (v[2].y - v[0].y) - (v[2].x - v[0].x) * (v[1].y - v[0].y);
    int front = r->front_face == 0x0901 ? area < 0 : area > 0;

    if (r->cull_face == 0x0408 || area == 0 || area != area)
        return 1;
    return r->cull_face == 0x0404 ? front : r->cull_face == 0x0405 ? !front : 0;
}

/* What a whole triangle shares with a w-buffer, for ps_comb_w: the least and the
 * largest w of its corners, and polygon offset with its one slope of w. This is
 * gpu_hlsl.c's gs_cull and w_slope(), which say why; the rule is
 * nv2a_wbuffer_slope()'s. */
static void wbuffer_triangle(const Nv2aSurface *ns, const Nv2aRenderState *r, const Nv2aVertex *v,
                             float out[3])
{
    double x1 = (double)v[1].x - v[0].x, y1 = (double)v[1].y - v[0].y;
    double x2 = (double)v[2].x - v[0].x, y2 = (double)v[2].y - v[0].y;
    double area = x1 * y2 - x2 * y1, iw[3], lo = 1e30, hi = 0, gx, gy, at, slope = 0;
    float w[3];
    int k, top = -1;

    for (k = 0; k < 3; k++) {
        float rhw = v[k].rhw;
        w[k] = rhw != 0 && isfinite(rhw) ? 1.0f / rhw : 1.0f;
        if (fabsf(w[k] - roundf(w[k])) < w[k] * 2e-7f)
            w[k] = roundf(w[k]);
        iw[k] = 1.0 / w[k];
        if (w[k] > 0) {
            lo = fmin(lo, iw[k]);
            if (top < 0 || v[k].y < v[top].y || (v[k].y == v[top].y && v[k].x < v[top].x))
                top = k;
        }
        hi = fmax(hi, w[k] > 0 ? iw[k] : 1e6);
    }
    if (r->poly_offset_scale != 0 && top >= 0) {
        double rx = fmin(fmax(floor(v[top].x), ns->clip_x), (double)ns->clip_x + ns->width - 1);
        double ry = fmin(fmax(floor(v[top].y), ns->clip_y), (double)ns->clip_y + ns->height - 1);
        gx = ((iw[1] - iw[0]) * y2 - (iw[2] - iw[0]) * y1) / area;
        gy = ((iw[2] - iw[0]) * x1 - (iw[1] - iw[0]) * x2) / area;
        at = iw[0] + gx * (2 * floor(rx / 2) + 1 - v[0].x) + gy * (2 * floor(ry / 2) + 1 - v[0].y);
        at = fmin(fmax(at, lo), hi);
        slope = fmax(fabs(gx), fabs(gy)) / (at * at);
    }
    out[0] = fminf(w[0], fminf(w[1], w[2]));
    out[1] = fmaxf(w[0], fmaxf(w[1], w[2]));
    out[2] = (float)(r->poly_offset_scale * slope) + r->poly_offset_bias;
}

static uint32_t vertices(const Nv2aSurface *ns, const Nv2aBatch *b)
{
    const Nv2aRenderState *r = b->state;
    int wbuf = r->w_buffer && !r->depth_replace_stage;
    float wr[3] = { 0, 0, 0 };
    int culls = s_cull_ok && r->cull_enable && (r->cull_face == 0x0404 || r->cull_face == 0x0405
                                                || r->cull_face == 0x0408);
    uint32_t i, k, n = 0;

    if (b->count > s_sv_cap) {
        ScreenVertex *p = (ScreenVertex *)realloc(s_sv, (size_t)b->count * sizeof *p);
        if (!p)
            return 0;
        s_sv = p;
        s_sv_cap = b->count;
    }
    for (i = 0; i < b->count; i++) {
        const Nv2aVertex *v = &b->vertices[i];
        ScreenVertex *o;
        if (culls && i % 3 == 0 && i + 2 < b->count && culled(r, v)) {
            i += 2;
            continue;
        }
        if (wbuf && i % 3 == 0) {
            if (i + 2 >= b->count)
                break;
            if ((v[1].x - v[0].x) * (v[2].y - v[0].y) == (v[2].x - v[0].x) * (v[1].y - v[0].y)) {
                i += 2;                     /* a line: no slope */
                continue;
            }
            wbuffer_triangle(ns, r, v, wr);
        }
        o = &s_sv[n++];
        o->pos[0] = v->x; o->pos[1] = v->y; o->pos[2] = v->z; o->pos[3] = v->rhw;
        if (b->ex) {
            const Nv2aVertexEx *x = &b->ex[i];
            memcpy(o->d0, x->d0, sizeof o->d0);
            memcpy(o->d1, x->d1, sizeof o->d1);
            memcpy(o->t, x->t, sizeof o->t);
            o->fog[0] = x->fog;
        } else {
            argb_to_rgba(v->diffuse, o->d0);
            o->d1[0] = o->d1[1] = o->d1[2] = 0.0f;
            o->d1[3] = 1.0f;
            memset(o->t, 0, sizeof o->t);
            if (b->texture) {
                o->t[0][0] = v->u / (float)b->texture->width;
                o->t[0][1] = v->v / (float)b->texture->height;
            }
            for (k = 0; k < 4; k++)
                o->t[k][3] = 1.0f;
            o->fog[0] = 1.0f;
        }
        memcpy(&o->fog[1], wr, sizeof wr);
    }
    return n;
}

static int draw(const Nv2aSurface *ns, const Nv2aBatch *b)
{
    const Nv2aRenderState *r = b->state;
    const Nv2aCombiner *rc = b->comb;
    const Nv2aTexture *st[4];
    Nv2aCombiner rc_default;
    Surf *s = NULL;
    Zeta *z = NULL;
    GpuDrawCB dc;
    GpuCombCB cc;
    PipeKey k;
    VkPipeline p;
    VkImageView v[VIEWS];
    VkSampler smp[4];
    Img *reads[5] = { NULL };
    VkDeviceSize vat;
    uint32_t w, h, i, n, at, opt_in;
    float bf[4];

    for (i = 0; i < 4; i++)
        st[i] = b->ex ? b->stages[i] : (i == 0 ? b->texture : NULL);
    if (!rc) {
        comb_default(&rc_default, st[0] != NULL);
        rc = &rc_default;
    }
    if (ns->color_va) {
        if (!(s = surf_get(ns)))
            return 0;
        surf_begin(s, 0);
        w = s->w;
        h = s->h;
        if (r->zeta_va)
            z = zeta_get(r->zeta_va, w, h, zeta_bits(ns));
    } else {
        if (!(z = zeta_alone(ns, r->zeta_va)))
            return 0;
        w = z->w;
        h = z->h;
    }
    if (!r->depth_test_enable && !r->stencil_enable)
        z = NULL;                           /* not touched: a stage may read it */
    if (!s && !z)
        return 1;                           /* nothing to draw on */
    comb_fill(&cc, rc);
    memset(v, 0, sizeof v);
    for (i = 0; i < 4; i++) {
        uint32_t on = 0;
        Bound t = { VK_NULL_HANDLE, NULL };

        v[i] = s_none.view;
        v[4 + i] = s_none_cube.view;
        smp[i] = VK_NULL_HANDLE;
        if (st[i]) {
            uint32_t as = (rc->stage_program >> (i * 5)) & 31;
            t = stage_bound(st[i], as == 0x0D && st[i]->depth ? 2 : stage_reads(as), s, z, &on,
                            cc.uvx[i], cc.zt[i]);
            smp[i] = sampler(st[i]);
        }
        if (t.view) {
            v[on & 4 ? 4 + i : on & 8 ? 8 + i : i] = t.view;
            reads[i] = t.img;
        } else {
            on = 0;
            memset(cc.zt[i], 0, sizeof cc.zt[i]);
        }
        if (!smp[i])
            smp[i] = s_plain;
        cc.texon[i] = on | GPU_STAGE_CLIP(rc->clip_plane_mode, i) | stage_dot_bits(rc, (int)i, st[i]);
    }
    opt_fill(&cc, r, st, zeta_bits(ns) == 16);
    if (cc.opt[1] && s) {                   /* a logic op the device cannot do */
        Bound t = bound_img(bound_copy(&s->img, &s->copy, s->wseq, &s->copy_seq, IMG_COLOR,
                                       COLOR_FORMAT));
        if (!t.view)
            return 0;
        v[12] = t.view;
        reads[4] = t.img;
    }
    opt_in = cc.opt[0] || cc.opt[1];
    for (i = 0; i < 4; i++)
        opt_in |= cc.cut[i][0] || (cc.texon[i] & 8);
    if (opt_in)                             /* this shader wants something everywhere */
        for (i = 8; i < VIEWS; i++)
            if (!v[i])
                v[i] = i < 12 ? s_none_3d.view : s_none.view;
    for (i = 0; i < 5; i++)
        if (reads[i])
            TO_READ(reads[i]);
    draw_fill(&dc, w, h, r);

    n = vertices(ns, b);
    memset(&k, 0, sizeof k);
    k.has = (s ? HAS_COLOR : 0) | (z ? HAS_DEPTH : 0);
    k.color_mask = s ? r->color_mask & 0x01010101u : 0;
    k.ps = (opt_in ? PS_OPT : 0) + (r->depth_replace_stage ? PS_REPLACE : z && r->w_buffer ? PS_W : PS_Z);
    if (s && r->logic_op)                   /* in place of blending */
        k.logic = s_has_logic ? r->logic_op : 0;
    else if (s && (k.blend = r->blend_enable != 0) != 0) {
        k.src = r->blend_src;
        k.dst = r->blend_dst;
        k.eq = r->blend_eq;
    }
    if (z) {
        if ((k.ztest = r->depth_test_enable != 0) != 0)
            k.zfunc = r->depth_func;
        k.zwrite = r->depth_write != 0;
        if ((k.stencil = r->stencil_enable != 0) != 0) {
            k.sfunc = r->stencil_func;
            k.sfail = r->stencil_fail;
            k.szfail = r->stencil_zfail;
            k.szpass = r->stencil_zpass;
        }
        k.offset = k.ps % PS_OPT == PS_Z && r->poly_offset_scale != 0 && isfinite(r->poly_offset_scale);
    }
    if (n) {
        if ((s_sets >= MAX_SETS || s_q_n >= MAX_QUERIES) && !flush())
            return 0;
        if (!(p = pipe_get(&k)) || !up_room(n * sizeof(ScreenVertex) + UP_ALIGN + CB_ROOM)
            || !pass_begin(s ? &s->img : NULL, z ? &z->img : NULL) || !bind_set(&dc, &cc, v, smp))
            return 0;
        memcpy(up_take(n * (uint32_t)sizeof(ScreenVertex), &at), s_sv, n * sizeof(ScreenVertex));
        vat = at;
        p_vkCmdBindPipeline(s_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
        p_vkCmdBindVertexBuffers(s_cmd, 0, 1, &s_up.buf, &vat);
        set_viewport(0, 0, (float)w, (float)h);
        /* The CPU rasteriser draws nothing outside the clip. */
        set_scissor(ns->clip_x, ns->clip_y,
                    ns->clip_x + ns->width < w ? ns->clip_x + ns->width : w,
                    ns->clip_y + ns->height < h ? ns->clip_y + ns->height : h);
        argb_to_rgba(r->blend_color, bf);
        p_vkCmdSetBlendConstants(s_cmd, bf);
        p_vkCmdSetStencilCompareMask(s_cmd, VK_STENCIL_FACE_FRONT_AND_BACK, r->stencil_func_mask & 0xFF);
        p_vkCmdSetStencilWriteMask(s_cmd, VK_STENCIL_FACE_FRONT_AND_BACK, r->stencil_write_mask & 0xFF);
        p_vkCmdSetStencilReference(s_cmd, VK_STENCIL_FACE_FRONT_AND_BACK, r->stencil_ref & 0xFF);
        /* The steeper of the two slopes, as the NV2A takes it, or the driver's
         * own measure (the specification allows both). */
        if (k.offset)
            p_vkCmdSetDepthBias(s_cmd, 0, 0, r->poly_offset_scale);
        occ_count(r->zpass_id);
        p_vkCmdDraw(s_cmd, n, 1, 0, 0);
        s_stat.tris += n / 3;
    }
    if (z && ((r->depth_test_enable && r->depth_write) || r->stencil_enable))
        z->wseq = ++s_wseq;
    if (s) {
        surf_wrote(s);
        note_show(s, ns);
    }
    return 1;
}

static void be_draw(const Nv2aSurface *ns, const Nv2aBatch *b)
{
    double t0;
    if (s_lost || !b->count)
        return;
    t0 = now_ms();
    if (draw(ns, b))
        s_stat.draws++;
    else {
        s_stat.skipped++;
        if (b->state->zpass_id)
            s_occ_lost = b->state->zpass_id;
    }
    s_stat.t_draw += now_ms() - t0;
}

/* ---- clear --------------------------------------------------------------------------------------------------------------- */

/* Some of the colour channels (bits R 1, G 2, B 4, A 8) over a rectangle:
 * vkCmdClearAttachments has no write mask, so a triangle draws it. */
static void masked_clear(Surf *s, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1,
                         uint32_t bits, const float c[4])
{
    static const float none[4];
    VkImageView v[VIEWS];
    VkSampler smp[4];
    VkPipeline p;
    GpuDrawCB dc;
    GpuCombCB cc;
    PipeKey k;
    int i;

    memset(v, 0, sizeof v);
    memset(&dc, 0, sizeof dc);
    memset(&cc, 0, sizeof cc);
    memcpy(cc.fill, c, sizeof cc.fill);
    memset(&k, 0, sizeof k);
    k.quad = 1;
    k.has = HAS_COLOR;
    k.color_mask = (bits & 1) << 16 | (bits & 2) << 7 | (bits & 4) >> 2 | (bits & 8) << 21;
    for (i = 0; i < 4; i++) {
        v[i] = s_none.view;
        v[4 + i] = s_none_cube.view;
        smp[i] = s_plain;
    }
    if ((s_sets >= MAX_SETS && !flush()) || !(p = pipe_get(&k)) || !up_room(CB_ROOM)
        || !pass_begin(&s->img, NULL) || !bind_set(&dc, &cc, v, smp))
        return;
    p_vkCmdBindPipeline(s_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    set_viewport((float)x0, (float)y0, (float)(x1 - x0), (float)(y1 - y0));
    set_scissor(x0, y0, x1, y1);
    p_vkCmdSetBlendConstants(s_cmd, none);
    p_vkCmdSetStencilCompareMask(s_cmd, VK_STENCIL_FACE_FRONT_AND_BACK, 0xFF);
    p_vkCmdSetStencilWriteMask(s_cmd, VK_STENCIL_FACE_FRONT_AND_BACK, 0xFF);
    p_vkCmdSetStencilReference(s_cmd, VK_STENCIL_FACE_FRONT_AND_BACK, 0);
    occ_count(0);                           /* a clear is not what a test asks about */
    p_vkCmdDraw(s_cmd, 3, 1, 0, 0);
}

/* CLEAR_SURFACE: Z 0x1, stencil 0x2, colour R 0x10 G 0x20 B 0x40 A 0x80, over
 * the rectangle the CPU rasteriser clears. */
static void be_clear(const Nv2aSurface *ns, const Nv2aRenderState *rs,
                     uint32_t flags, uint32_t argb, uint32_t zstencil)
{
    VkClearAttachment ca[2];
    VkClearRect cr;
    Surf *s = NULL;
    Zeta *z = NULL;
    float c[4];
    uint32_t cbits = (flags >> 4) & 0xF, what = 0, n = 0, w, h;
    uint32_t x0 = ns->clear_x0, y0 = ns->clear_y0, x1 = ns->clear_x1, y1 = ns->clear_y1;

    if (s_lost || (ns->color_va && !(s = surf_get(ns))))
        return;
    if (rs && rs->zeta_va && (!s || (flags & 3)))
        z = s ? zeta_get(rs->zeta_va, s->w, s->h, zeta_bits(ns)) : zeta_alone(ns, rs->zeta_va);
    if (!s) {
        if (!z)
            return;
        cbits = 0;
    }
    w = s ? s->w : z->w;
    h = s ? s->h : z->h;
    if (x1 > w) x1 = w;
    if (y1 > h) y1 = h;
    if (x0 >= x1 || y0 >= y1)
        return;
    argb_to_rgba(argb, c);
    memset(ca, 0, sizeof ca);
    if ((flags & 3) && z) {
        int z16 = zeta_bits(ns) == 16;
        what = ((flags & 1) ? 1u : 0u) | ((flags & 2) && !z16 ? 2u : 0u);
        if (what) {
            ca[n].aspectMask = ((what & 1) ? VK_IMAGE_ASPECT_DEPTH_BIT : 0)
                             | ((what & 2) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
            ca[n].clearValue.depthStencil.depth =
                (float)(z16 ? (zstencil & 0xFFFF) : (zstencil >> 8)) / 16777215.0f;
            ca[n].clearValue.depthStencil.stencil = zstencil & 0xFF;
            n++;
            z->wseq = ++s_wseq;
        }
    }
    if (cbits) {
        surf_begin(s, x0 == 0 && y0 == 0 && x1 == w && y1 == h && cbits == 0xF);
        if (cbits == 0xF) {
            ca[n].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            memcpy(ca[n].clearValue.color.float32, c, sizeof c);
            n++;
        } else {
            masked_clear(s, x0, y0, x1, y1, cbits, c);
        }
        surf_wrote(s);
    }
    if (n && pass_begin(cbits == 0xF ? &s->img : NULL, what ? &z->img : NULL)) {
        memset(&cr, 0, sizeof cr);
        cr.rect.offset.x = (int32_t)x0;
        cr.rect.offset.y = (int32_t)y0;
        cr.rect.extent.width = x1 - x0;
        cr.rect.extent.height = y1 - y0;
        cr.layerCount = 1;
        occ_count(0);
        p_vkCmdClearAttachments(s_cmd, n, ca, 1, &cr);
    }
    if (s)
        s->used = s_frame;
}

/* ---- the 2D engine's copy ---------------------------------------------------------------------- */

/* Target to target, when the source is one (the usual case: a title copies the
 * scene it has just drawn). Anything else, such as a source the title's CPU
 * wrote, goes through guest memory: both rectangles are brought up to date
 * there, and what is kept of them is compared with it again. */
static int be_blit(const Nv2aBlit *b)
{
    uint32_t sb = (b->h - 1) * b->src_pitch + b->w * b->bytes_per_pixel;
    uint32_t db = (b->h - 1) * b->dst_pitch + b->w * b->bytes_per_pixel;
    uint32_t i, off, x, y;
    Surf *s, *d;

    if (s_lost)
        return 0;
    s = surf_over(b->src_va, b->src_va + sb);
    if (s && !s->swz && s->bpp == b->bytes_per_pixel && s->pitch == b->src_pitch
        && b->src_va >= s->va && (b->src_va - s->va) % s->bpp == 0
        && !spans_meet(b->src_va, sb, b->dst_va, db)) {
        Nv2aSurface ns;

        off = b->src_va - s->va;
        x = off % s->pitch / s->bpp;
        y = off / s->pitch;
        /* The target the destination is part of, or one of its own. */
        memset(&ns, 0, sizeof ns);
        d = surf_over(b->dst_va, b->dst_va + db);
        ns.color_va = d && !d->swz && d->pitch == b->dst_pitch && d->va <= b->dst_va
                      ? d->va : b->dst_va;
        off = b->dst_va - ns.color_va;
        ns.pitch = b->dst_pitch;
        ns.bytes_per_pixel = b->bytes_per_pixel;
        ns.clip_x = off % b->dst_pitch / b->bytes_per_pixel;
        ns.clip_y = off / b->dst_pitch;
        ns.width = b->w;
        ns.height = b->h;
        d = NULL;
        if (x + b->w <= s->w && y + b->h <= s->h && off % b->bytes_per_pixel == 0) {
            s->used = s_frame;              /* not the one a new target replaces */
            surf_refresh(s);
            d = surf_get(&ns);
        }
        /* Making room for the destination can have replaced the source. */
        if (d && d != s && s->img.img) {
            VkImageCopy c;

            surf_begin(d, !ns.clip_x && !ns.clip_y && b->w == d->w && b->h == d->h);
            TO_SRC(&s->img);
            TO_DST(&d->img);
            if (!cmd())
                return 0;
            memset(&c, 0, sizeof c);
            c.srcSubresource.aspectMask = c.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            c.srcSubresource.layerCount = c.dstSubresource.layerCount = 1;
            c.srcOffset.x = (int32_t)x;
            c.srcOffset.y = (int32_t)y;
            c.dstOffset.x = (int32_t)ns.clip_x;
            c.dstOffset.y = (int32_t)ns.clip_y;
            c.extent.width = b->w;
            c.extent.height = b->h;
            c.extent.depth = 1;
            p_vkCmdCopyImage(s_cmd, s->img.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, d->img.img,
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
            surf_wrote(d);
            s_stat.rt_copies++;
            return 1;
        }
    }
    surf_readback_over(b->src_va, b->src_va + sb);
    surf_readback_over(b->dst_va, b->dst_va + db);
    for (i = 0; i < MAX_SURF; i++)
        if (s_surf[i].img.img && spans_meet(s_surf[i].va, s_surf[i].bytes, b->dst_va, db))
            s_surf[i].checked = s_frame - 1;
    for (i = 0; i < TEX_SLOTS; i++)
        s_tex[i].checked = s_frame - 1;
    return 0;
}

/* ---- flip and present -------------------------------------------------------------------------------------------------------- */

/* Before the flip's window copy: the surface the window will show into guest
 * memory. */
static void be_present_sync(void)
{
    if (!s_lost && s_show)
        surf_readback(s_show);
}

static void be_flip(void)
{
    static double last;
    double now;
    uint32_t i;

    flush();
    if (s_lost) {
        LOG("the device was lost: the CPU rasteriser draws from here on\n");
        nv2a_backend_register(NULL);
        return;
    }
    dead_release();
    if (s_pipes >= PIPE_SLOTS / 2) {        /* more states than any title was seen to use */
        for (i = 0; i < PIPE_SLOTS; i++)
            if (s_pipe[i].p)
                p_vkDestroyPipeline(s_dev, s_pipe[i].p, NULL);
        memset(s_pipe, 0, sizeof s_pipe);
        s_pipes = 0;
    }
    if (s_samp_full)
        samplers_drop();
    s_frame++;
    if (!s_frame)
        s_frame = 1;
    s_show_stale = 1;               /* as the executor's drawn surface goes stale */
    if ((s_frame & 511) == 0)
        tex_sweep();
    now = now_ms();
    if (!last)
        last = now;
    if (now - last >= 5000.0) {
        STAT_LOG("%.1f s: %llu draws, %llu triangles, %llu batches skipped; %llu passes, %llu "
            "pipelines made, %llu submits; %.0f ms in draws, %.0f ms waiting for the GPU\n",
            (now - last) / 1000.0, (unsigned long long)s_stat.draws, (unsigned long long)s_stat.tris,
            (unsigned long long)s_stat.skipped, (unsigned long long)s_stat.passes,
            (unsigned long long)s_stat.pipelines, (unsigned long long)s_stat.submits,
            s_stat.t_draw, s_stat.t_wait);
        STAT_LOG("  targets: %llu read back, %llu uploaded, %llu sampled in place, %llu copied; "
            "textures: %llu made, %llu re-made\n",
            (unsigned long long)s_stat.rb, (unsigned long long)s_stat.up,
            (unsigned long long)s_stat.rt_reads, (unsigned long long)s_stat.rt_copies,
            (unsigned long long)s_stat.tex_made, (unsigned long long)s_stat.tex_redone);
        if (s_stat.occ)
            STAT_LOG("  visibility tests: %llu counted\n", (unsigned long long)s_stat.occ);
        memset(&s_stat, 0, sizeof s_stat);
        last = now;
    }
}

/* ---- start ----------------------------------------------------------------------------------------------------------------------- */

static const Nv2aBackend s_backend = {
    be_clear, be_draw, be_flip,
    NV2A_BACKEND_WANT_PIPELINE | NV2A_BACKEND_CLIPS_HOMOGENEOUS | NV2A_BACKEND_CUBE_MAPS
        | NV2A_BACKEND_VOLUME_TEXTURES,
    NULL,                       /* draw_vp: vertex programs run in the executor */
    be_blit
};

static VkShaderModule module(const uint32_t *code, size_t bytes)
{
    VkShaderModuleCreateInfo ci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    VkShaderModule m = VK_NULL_HANDLE;
    ci.codeSize = bytes;
    ci.pCode = code;
    return ok(p_vkCreateShaderModule(s_dev, &ci, NULL, &m), "vkCreateShaderModule") ? m : VK_NULL_HANDLE;
}

static int make_layouts(void)
{
    VkDescriptorSetLayoutBinding b[2 + VIEWS + 4];
    VkDescriptorSetLayoutCreateInfo li = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    VkPipelineLayoutCreateInfo pi = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    VkDescriptorPoolCreateInfo di = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    VkPipelineCacheCreateInfo ci = { VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO };
    VkDescriptorPoolSize ps[3] = {
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 2 * MAX_SETS },
        { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VIEWS * MAX_SETS },
        { VK_DESCRIPTOR_TYPE_SAMPLER, 4 * MAX_SETS } };
    uint32_t i;

    memset(b, 0, sizeof b);
    for (i = 0; i < 2 + VIEWS + 4; i++) {
        b[i].binding = i < 2 ? i : i < 2 + VIEWS ? T_BINDING + (i - 2) : S_BINDING + (i - 2 - VIEWS);
        b[i].descriptorType = i < 2 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC
                            : i < 2 + VIEWS ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLER;
        b[i].descriptorCount = 1;
        b[i].stageFlags = i < 2 ? VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT
                                : VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    li.bindingCount = 2 + VIEWS + 4;
    li.pBindings = b;
    if (!ok(p_vkCreateDescriptorSetLayout(s_dev, &li, NULL, &s_dsl), "vkCreateDescriptorSetLayout"))
        return 0;
    pi.setLayoutCount = 1;
    pi.pSetLayouts = &s_dsl;
    di.maxSets = MAX_SETS;
    di.poolSizeCount = 3;
    di.pPoolSizes = ps;
    return ok(p_vkCreatePipelineLayout(s_dev, &pi, NULL, &s_pl), "vkCreatePipelineLayout")
        && ok(p_vkCreatePipelineCache(s_dev, &ci, NULL, &s_pcache), "vkCreatePipelineCache")
        && ok(p_vkCreateDescriptorPool(s_dev, &di, NULL, &s_dpool), "vkCreateDescriptorPool")
        && make_pass(HAS_COLOR) && make_pass(HAS_DEPTH) && make_pass(HAS_COLOR | HAS_DEPTH)
        && (s_vs_screen = module(spv_vs_screen, sizeof spv_vs_screen)) != VK_NULL_HANDLE
        && (s_vs_quad = module(spv_vs_quad, sizeof spv_vs_quad)) != VK_NULL_HANDLE
        && (s_ps_comb[PS_Z] = module(spv_ps_comb, sizeof spv_ps_comb)) != VK_NULL_HANDLE
        && (s_ps_comb[PS_W] = module(spv_ps_comb_w, sizeof spv_ps_comb_w)) != VK_NULL_HANDLE
        && (s_ps_comb[PS_REPLACE] = module(spv_ps_comb_z, sizeof spv_ps_comb_z)) != VK_NULL_HANDLE
        && (s_ps_comb[PS_OPT + PS_Z] = module(spv_ps_comb_opt, sizeof spv_ps_comb_opt)) != VK_NULL_HANDLE
        && (s_ps_comb[PS_OPT + PS_W] = module(spv_ps_comb_w_opt, sizeof spv_ps_comb_w_opt)) != VK_NULL_HANDLE
        && (s_ps_comb[PS_OPT + PS_REPLACE] = module(spv_ps_comb_z_opt, sizeof spv_ps_comb_z_opt)) != VK_NULL_HANDLE
        && (s_ps_fill = module(spv_ps_fill, sizeof spv_ps_fill)) != VK_NULL_HANDLE;
}

/* One white texel, for the stages no texture is bound to (the shader does not
 * read them, but every binding must have an image). */
static int make_none(Img *m, int shape)
{
    VkClearColorValue white = { { 1, 1, 1, 1 } };
    VkImageSubresourceRange r = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    if (!img_make(m, IMG_TEXTURE, COLOR_FORMAT, 1, 1, 1, shape, 1))
        return 0;
    r.layerCount = m->layers;
    TO_DST(m);
    if (!cmd())
        return 0;
    p_vkCmdClearColorImage(s_cmd, m->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &white, 1, &r);
    TO_READ(m);
    return 1;
}

static int format_does(VkPhysicalDevice d, VkFormat f, VkFormatFeatureFlags want)
{
    VkFormatProperties p;
    p_vkGetPhysicalDeviceFormatProperties(d, f, &p);
    return (p.optimalTilingFeatures & want) == want;
}

/* How good a device is, 0 if it cannot be used: a graphics card before the one
 * built into the processor, before software. */
static int device_score(VkPhysicalDevice d, uint32_t *family)
{
    VkQueueFamilyProperties q[16];
    VkPhysicalDeviceProperties p;
    VkPhysicalDeviceFeatures f;
    uint32_t i, n = 16;

    p_vkGetPhysicalDeviceProperties(d, &p);
    p_vkGetPhysicalDeviceFeatures(d, &f);
    p_vkGetPhysicalDeviceQueueFamilyProperties(d, &n, q);
    for (i = 0; i < n && !(q[i].queueFlags & VK_QUEUE_GRAPHICS_BIT); i++)
        ;
    if (i == n || p.apiVersion < VK_API_VERSION_1_1 || !f.shaderClipDistance)
        return 0;
    *family = i;
    switch (p.deviceType) {
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:   return 5;
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return 4;
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:    return 3;
    case VK_PHYSICAL_DEVICE_TYPE_CPU:            return 1;
    default:                                     return 2;
    }
}

#define GET_GLOBAL(f)   && (p_##f = (PFN_##f)gipa(NULL, #f)) != NULL
#define GET_INSTANCE(f) && (p_##f = (PFN_##f)gipa(s_inst, #f)) != NULL
#define GET_DEVICE(f)   && (p_##f = (PFN_##f)p_vkGetDeviceProcAddr(s_dev, #f)) != NULL

static char s_device_name[256];

#ifndef GPU_VULKAN_LEAST
/* Whether the device's samplers take a border of any colour, and how many of
 * them (VK_EXT_custom_border_color). 0: the three colours of Vulkan itself. */
static uint32_t borders_own(void)
{
    VkPhysicalDeviceCustomBorderColorFeaturesEXT f = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT };
    VkPhysicalDeviceCustomBorderColorPropertiesEXT p = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_PROPERTIES_EXT };
    VkPhysicalDeviceFeatures2 f2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
    VkPhysicalDeviceProperties2 p2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
    VkExtensionProperties *x;
    uint32_t n = 0, i;
    int has = 0;

    if (p_vkEnumerateDeviceExtensionProperties(s_phys, NULL, &n, NULL) != VK_SUCCESS || !n
        || !(x = (VkExtensionProperties *)calloc(n, sizeof *x)))
        return 0;
    if (p_vkEnumerateDeviceExtensionProperties(s_phys, NULL, &n, x) >= 0)
        for (i = 0; i < n; i++)
            has |= !strcmp(x[i].extensionName, VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME);
    free(x);
    if (!has)
        return 0;
    f2.pNext = &f;
    p2.pNext = &p;
    p_vkGetPhysicalDeviceFeatures2(s_phys, &f2);
    p_vkGetPhysicalDeviceProperties2(s_phys, &p2);
    return f.customBorderColors && f.customBorderColorWithoutFormat
         ? p.maxCustomBorderColorSamplers : 0;
}
#endif

static int device_start(void)
{
    const VkFormatFeatureFlags depth_use = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT
        | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    PFN_vkGetInstanceProcAddr gipa = loader_open();
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    VkInstanceCreateInfo ii = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    VkDeviceQueueCreateInfo qi = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    VkDeviceCreateInfo di = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    VkCommandPoolCreateInfo pi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    VkCommandBufferAllocateInfo ai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    VkFenceCreateInfo fi = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkQueryPoolCreateInfo oi = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
    VkSamplerCreateInfo si = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    VkPhysicalDeviceCustomBorderColorFeaturesEXT bf = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT };
    VkPhysicalDeviceFeatures have, want;
    VkPhysicalDeviceProperties props;
    VkPhysicalDevice devs[16];
    const char *e;
    float prio = 1.0f;
    uint32_t n = 16, i, family;
    int best = 0;

    if (!gipa) {
        LOG("there is no Vulkan loader here (it comes with the graphics driver)\n");
        return 0;
    }
    if (!(1 GLOBAL_FNS(GET_GLOBAL))) {
        LOG("the Vulkan loader is older than Vulkan 1.1\n");
        return 0;
    }
    app.pApplicationName = "xboxrecomp";
    app.apiVersion = VK_API_VERSION_1_1;
    ii.pApplicationInfo = &app;
    if (!ok(p_vkCreateInstance(&ii, NULL, &s_inst), "vkCreateInstance") || !(1 INSTANCE_FNS(GET_INSTANCE)))
        return 0;
    if (p_vkEnumeratePhysicalDevices(s_inst, &n, devs) < 0)     /* VK_INCOMPLETE is fine */
        n = 0;
    for (i = 0; i < n; i++) {
        int score = device_score(devs[i], &family);
        if (score > best) {
            best = score;
            s_phys = devs[i];
            s_family = family;
        }
    }
    if (!best) {
        LOG("no device with Vulkan 1.1, a graphics queue and clip distances\n");
        return 0;
    }
    p_vkGetPhysicalDeviceProperties(s_phys, &props);
    p_vkGetPhysicalDeviceFeatures(s_phys, &have);
    p_vkGetPhysicalDeviceMemoryProperties(s_phys, &s_memprops);
    s_max_3d = props.limits.maxImageDimension3D < 2048 ? props.limits.maxImageDimension3D : 2048;
    s_max_dim = props.limits.maxImageDimension2D < 8192 ? props.limits.maxImageDimension2D : 8192;
#ifdef GPU_VULKAN_LEAST                     /* a test: none of what only some devices have */
    have.textureCompressionBC = have.depthClamp = have.samplerAnisotropy = have.logicOp = VK_FALSE;
    s_zfmt = VK_FORMAT_D32_SFLOAT_S8_UINT;
#else
    s_borders = borders_own();
    s_zfmt = format_does(s_phys, VK_FORMAT_D24_UNORM_S8_UINT, depth_use) ? VK_FORMAT_D24_UNORM_S8_UINT
                                                                       : VK_FORMAT_D32_SFLOAT_S8_UINT;
#endif
    if (!format_does(s_phys, s_zfmt, depth_use)) {
        LOG("%s has no depth format this can use\n", props.deviceName);
        return 0;
    }
    memset(&want, 0, sizeof want);
    want.shaderClipDistance = VK_TRUE;
    want.textureCompressionBC = have.textureCompressionBC;
    want.depthClamp = have.depthClamp;
    want.logicOp = have.logicOp;
    s_has_logic = have.logicOp;
    want.samplerAnisotropy = have.samplerAnisotropy;
    want.occlusionQueryPrecise = have.occlusionQueryPrecise;
    s_has_precise = have.occlusionQueryPrecise;
    s_max_aniso = have.samplerAnisotropy ? props.limits.maxSamplerAnisotropy : 1.0f;
    s_max_bias = props.limits.maxSamplerLodBias;
    if (s_borders) {
        static const char *const ext[] = { VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME };
        bf.customBorderColors = bf.customBorderColorWithoutFormat = VK_TRUE;
        di.pNext = &bf;
        di.enabledExtensionCount = 1;
        di.ppEnabledExtensionNames = ext;
    }
    s_has_bc = have.textureCompressionBC;
    s_has_clamp = have.depthClamp;
    qi.queueFamilyIndex = s_family;
    qi.queueCount = 1;
    qi.pQueuePriorities = &prio;
    di.queueCreateInfoCount = 1;
    di.pQueueCreateInfos = &qi;
    di.pEnabledFeatures = &want;
    if (!ok(p_vkCreateDevice(s_phys, &di, NULL, &s_dev), "vkCreateDevice") || !(1 DEVICE_FNS(GET_DEVICE)))
        return 0;
    p_vkGetDeviceQueue(s_dev, s_family, 0, &s_queue);
    pi.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    pi.queueFamilyIndex = s_family;
    if (!ok(p_vkCreateCommandPool(s_dev, &pi, NULL, &s_pool), "vkCreateCommandPool"))
        return 0;
    ai.commandPool = s_pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    oi.queryType = VK_QUERY_TYPE_OCCLUSION;
    oi.queryCount = MAX_QUERIES;
    si.maxAnisotropy = 1;
    if (!ok(p_vkAllocateCommandBuffers(s_dev, &ai, &s_cmd), "vkAllocateCommandBuffers")
        || !ok(p_vkCreateFence(s_dev, &fi, NULL, &s_fence), "vkCreateFence")
        || !(s_tex = (Tex *)calloc(TEX_SLOTS, sizeof *s_tex)) || !make_layouts()
        || !ok(p_vkCreateQueryPool(s_dev, &oi, NULL, &s_qpool), "vkCreateQueryPool")
        || !ok(p_vkCreateSampler(s_dev, &si, NULL, &s_plain), "vkCreateSampler")
        || !hostbuf_make(&s_up, UP_MIN, 0) || !make_none(&s_none, TEX_2D) || !make_none(&s_none_cube, TEX_CUBE)
        || !make_none(&s_none_3d, TEX_VOLUME)
        || !flush())
        return 0;
    e = getenv("RECOMP_STRIP_ALT_WINDING");
    s_cull_ok = e && strcmp(e, "0") != 0;
    snprintf(s_device_name, sizeof s_device_name, "%s", props.deviceName);
    LOG("drawing on %s (Vulkan %u.%u, depth %s); culling %s\n", props.deviceName,
        (unsigned)VK_VERSION_MAJOR(props.apiVersion), (unsigned)VK_VERSION_MINOR(props.apiVersion),
        s_zfmt == VK_FORMAT_D24_UNORM_S8_UINT ? "D24S8" : "D32S8",
        s_cull_ok ? "as the title asks" : "off (RECOMP_STRIP_ALT_WINDING is not on)");
    return 1;
}

const char *gpu_vulkan_device_name(void)
{
    return s_device_name;
}

static int asked(void)
{
    static const char name[] = "vulkan";
    const char *e = getenv("RECOMP_GPU_BACKEND");
    size_t i;
    if (!e)
        return 0;
    for (i = 0; i < sizeof name; i++)           /* the 0 at the end too */
        if ((e[i] >= 'A' && e[i] <= 'Z' ? e[i] + 32 : e[i]) != name[i])
            return 0;
    return 1;
}

int gpu_vulkan_backend_start(void)
{
#if defined(_WIN32)
    static volatile LONG state;     /* 0 not tried, 1 starting, 2 running, 3 off */
#define SWAP(to, from) InterlockedCompareExchange(&state, to, from)
#else
    static volatile int state;
#define SWAP(to, from) __sync_val_compare_and_swap(&state, from, to)
#endif
    if (!asked())
        return GPU_VULKAN_NOT_ASKED;
    if (SWAP(1, 0) != 0)
        return state == 2 ? GPU_VULKAN_ON : GPU_VULKAN_OFF;
    if (!device_start()) {
        LOG("RECOMP_GPU_BACKEND=vulkan is off: the CPU rasteriser draws\n");
        SWAP(3, 1);
        return GPU_VULKAN_OFF;
    }
    nv2a_backend_register_with_present_sync(&s_backend, be_present_sync);
    nv2a_backend_set_zpass_result(occ_result);
    SWAP(2, 1);
    return GPU_VULKAN_ON;
}
