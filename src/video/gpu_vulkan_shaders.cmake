# The Vulkan back end's shaders: gpu_hlsl.c's text, the same the D3D11 back end
# compiles, turned into SPIR-V while building. Nothing generated is kept in the
# repository, so the two back ends cannot drift apart.
#
#   gpu_vulkan_sources(<target>)   adds gpu_vulkan.c and what it needs to a target
#
# Needs the Vulkan headers and glslangValidator: the Vulkan SDK, or on Linux
# the packages libvulkan-dev and glslang-tools. A player needs neither.
set(_gpu_vulkan_dir ${CMAKE_CURRENT_LIST_DIR})

function(gpu_vulkan_sources target)
    find_package(Vulkan QUIET)
    find_program(GLSLANG_VALIDATOR NAMES glslangValidator glslang
                 HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin")
    if(NOT Vulkan_INCLUDE_DIR OR NOT GLSLANG_VALIDATOR)
        message(FATAL_ERROR "XBOXRECOMP_VULKAN needs the Vulkan SDK (vulkan.lunarg.com), or on "
                            "Linux the packages libvulkan-dev and glslang-tools.")
    endif()
    set(out ${CMAKE_BINARY_DIR}/gpu_vulkan_shaders)
    file(MAKE_DIRECTORY ${out})
    if(NOT TARGET gpu-hlsl-write)
        add_executable(gpu-hlsl-write ${_gpu_vulkan_dir}/gpu_hlsl_write.c ${_gpu_vulkan_dir}/gpu_hlsl.c)
        target_include_directories(gpu-hlsl-write PRIVATE ${_gpu_vulkan_dir})
        if(NOT WIN32)
            target_link_libraries(gpu-hlsl-write PRIVATE m)
        endif()
        add_custom_command(OUTPUT ${out}/pipeline.hlsl
            COMMAND gpu-hlsl-write ${out}/pipeline.hlsl
            DEPENDS gpu-hlsl-write)
        set(made)
        # The registers b0, t0 and s0 become bindings 0, 10 and 30. The third word
        # names the version with the executor's opt-in parts (gpu_hlsl.h).
        foreach(e IN ITEMS "vert;vs_screen" "vert;vs_quad" "frag;ps_fill"
                           "frag;ps_comb" "frag;ps_comb_w" "frag;ps_comb_z"
                           "frag;ps_comb;_opt" "frag;ps_comb_w;_opt" "frag;ps_comb_z;_opt")
            list(GET e 0 stage)
            list(GET e 1 entry)
            set(opt)
            set(def)
            if(e MATCHES "_opt$")
                set(opt _opt)
                set(def -DGPU_OPT_IN=1)
            endif()
            add_custom_command(OUTPUT ${out}/gpu_vulkan_${entry}${opt}.h
                COMMAND ${GLSLANG_VALIDATOR} -D ${def} -V -Os --target-env vulkan1.1 -S ${stage} -e ${entry}
                        --auto-map-locations --shift-cbuffer-binding 0 --shift-texture-binding 10
                        --shift-sampler-binding 30 --vn spv_${entry}${opt}
                        -o ${out}/gpu_vulkan_${entry}${opt}.h ${out}/pipeline.hlsl
                DEPENDS ${out}/pipeline.hlsl)
            list(APPEND made ${out}/gpu_vulkan_${entry}${opt}.h)
        endforeach()
        add_custom_target(gpu-vulkan-shaders DEPENDS ${made})
    endif()
    add_dependencies(${target} gpu-vulkan-shaders)
    target_sources(${target} PRIVATE ${_gpu_vulkan_dir}/gpu_vulkan.c)
    target_include_directories(${target} PRIVATE ${out} ${Vulkan_INCLUDE_DIR})
    target_link_libraries(${target} PRIVATE ${CMAKE_DL_LIBS})
endfunction()
