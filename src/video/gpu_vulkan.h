/*
 * gpu_vulkan.h -- the NV2A pushbuffer executor's Vulkan back end.
 *
 * Opt-in twice: built only with -DXBOXRECOMP_VULKAN=ON, and it draws only with
 * RECOMP_GPU_BACKEND=vulkan. See gpu_vulkan.c.
 */
#ifndef XBOXRECOMP_GPU_VULKAN_H
#define XBOXRECOMP_GPU_VULKAN_H

enum {
    GPU_VULKAN_NOT_ASKED = -1,  /* RECOMP_GPU_BACKEND is not vulkan */
    GPU_VULKAN_OFF = 0,         /* asked for, but it could not start: the CPU rasteriser draws */
    GPU_VULKAN_ON = 1           /* it draws */
};

/* Create the device and register the back end with the executor, once, when
 * RECOMP_GPU_BACKEND=vulkan. Safe to call from any thread, any number of
 * times. */
int gpu_vulkan_backend_start(void);

#endif /* XBOXRECOMP_GPU_VULKAN_H */
