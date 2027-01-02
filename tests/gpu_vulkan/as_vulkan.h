/* Put before the D3D11 back end's tests, so that the same pictures test the
 * Vulkan one: their RECOMP_GPU_BACKEND=d3d11 asks for vulkan, and their start
 * starts it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gpu_vulkan.h"

static inline int as_vulkan_putenv(const char *s)
{
    static char keep[8][64];
    static int n;
    char *k = keep[n++ & 7];
    snprintf(k, sizeof keep[0], "%s", strcmp(s, "RECOMP_GPU_BACKEND=d3d11") ? s : "RECOMP_GPU_BACKEND=vulkan");
#ifdef _WIN32
    return _putenv(k);
#else
    return putenv(k);
#endif
}
#define _putenv as_vulkan_putenv

static inline int as_vulkan_start(void) { return gpu_vulkan_backend_start() == GPU_VULKAN_ON; }
#define gpu_d3d11_backend_start as_vulkan_start
