/*
 * gpu_d3d11.h -- the NV2A pushbuffer executor's Direct3D 11 back end.
 *
 * Opt-in with RECOMP_GPU_BACKEND=d3d11 (Windows). See gpu_d3d11.c.
 */
#ifndef XBOXRECOMP_GPU_D3D11_H
#define XBOXRECOMP_GPU_D3D11_H

/* Create the device and register the back end with the executor, once, when
 * RECOMP_GPU_BACKEND=d3d11. Returns 1 when the back end draws, 0 when it is
 * not asked for or could not start (the CPU rasteriser then draws, as
 * before). Safe to call from any thread, any number of times. */
int gpu_d3d11_backend_start(void);

#endif /* XBOXRECOMP_GPU_D3D11_H */
