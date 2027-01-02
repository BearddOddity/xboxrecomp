/* Writes gpu_hlsl.c's shared shader text to a file, for the SPIR-V build of the
 * Vulkan back end (gpu_vulkan_shaders.cmake). */
#include <stdio.h>
#include "gpu_hlsl.h"

int main(int argc, char **argv)
{
    FILE *f = argc == 2 ? fopen(argv[1], "wb") : NULL;
    if (!f || fputs(gpu_hlsl_pipeline(), f) < 0 || fclose(f) != 0) {
        fprintf(stderr, "gpu_hlsl_write: cannot write %s\n", argc == 2 ? argv[1] : "(no file named)");
        return 1;
    }
    return 0;
}
