/* Put before the D3D11 back end's tests, so that the same pictures test the
 * Vulkan one: their RECOMP_GPU_BACKEND=d3d11 asks for vulkan, and their start
 * starts it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gpu_vulkan.h"

static inline int as_vulkan_putenv(const char *s)
{
    static char keep[16][64];
    static int n;
    char *k = keep[n++ & 15];
    snprintf(k, sizeof keep[0], "%s", strcmp(s, "RECOMP_GPU_BACKEND=d3d11") ? s : "RECOMP_GPU_BACKEND=vulkan");
#ifdef _WIN32
    return _putenv(k);
#else
    return putenv(k);
#endif
}
#define _putenv as_vulkan_putenv

static inline int as_vulkan_putenv_s(const char *name, const char *value)
{
    char s[64];
    snprintf(s, sizeof s, "%s=%s", name, value);
    return as_vulkan_putenv(s);
}
#define _putenv_s as_vulkan_putenv_s

static inline int as_vulkan_start(void) { return gpu_vulkan_backend_start() == GPU_VULKAN_ON; }
#define gpu_d3d11_backend_start as_vulkan_start

/* For the dot stages' pictures, which the D3D11 test draws on one software
 * device and this one on whatever Vulkan driver is there. Drivers round a
 * filtered colour differently, and a stage that reads a texture at such a colour
 * multiplies that by about 2: five steps are two of the filter's. A coordinate
 * that falls between two texels takes either one, and it is the same along a
 * whole diagonal of these pictures: 16 pixels. */
#define STEPS 5
#define FURTHER 16

/* For the state pictures. The device "least" stands for has no border colour of
 * the title's own and no anisotropy. */
#ifdef GPU_VULKAN_LEAST
#define ANY_BORDER 0
#define ANISOTROPY 0
#endif
