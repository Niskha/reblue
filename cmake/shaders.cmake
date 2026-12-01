# DIRECTX_DXC_TOOL is a plain path from vcpkg on Windows and a two-element
# "LD_LIBRARY_PATH=...;<dxc>" list from the vendored dxc-bin elsewhere, which
# works because Ninja runs commands through /bin/sh.
if(NOT REBLUE_DXC)
    if(DIRECTX_DXC_TOOL)
        set(REBLUE_DXC "${DIRECTX_DXC_TOOL}" CACHE STRING "dxc compiler command" FORCE)
    else()
        find_program(REBLUE_DXC NAMES dxc dxc.exe REQUIRED)
    endif()
endif()
message(STATUS "reblue: dxc at ${REBLUE_DXC}")

# The WebGPU backend's host shaders go through SPIR-V to WGSL with naga, and XenosRecomp's game
# shaders too. The WGSL fix-ups (cmake/wgsl.cmake, XenosRecomp's convertToWgsl) and the padding
# that works around naga dropping member offsets are written against naga 22 and dxc 1.8, so other
# versions are refused unless REBLUE_ALLOW_OTHER_SHADER_TOOLS is set (the constant layout check
# still runs then).
if(REBLUE_WEBGPU)
    option(REBLUE_ALLOW_OTHER_SHADER_TOOLS "Build with naga other than 22.x or dxc other than 1.8" OFF)
    find_program(REBLUE_NAGA naga REQUIRED)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    execute_process(COMMAND "${REBLUE_NAGA}" --version OUTPUT_VARIABLE naga_version
                    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    execute_process(COMMAND ${REBLUE_DXC} --version OUTPUT_VARIABLE dxc_version
                    ERROR_VARIABLE dxc_version OUTPUT_STRIP_TRAILING_WHITESPACE)
    message(STATUS "reblue: naga ${naga_version} at ${REBLUE_NAGA}; ${dxc_version}")
    if(NOT naga_version MATCHES "^22\\." OR NOT dxc_version MATCHES "dxcompiler[^:]*: 1\\.8")
        if(REBLUE_ALLOW_OTHER_SHADER_TOOLS)
            message(WARNING "reblue: shader tools are not naga 22 and dxc 1.8")
        else()
            message(FATAL_ERROR "reblue: the WebGPU build needs naga 22.x (cargo install naga-cli@22) "
                    "and dxc 1.8, found naga '${naga_version}' and '${dxc_version}'; "
                    "-DREBLUE_ALLOW_OTHER_SHADER_TOOLS=ON overrides")
        endif()
    endif()
endif()

set(REBLUE_HLSL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src/gpu/shaders/hlsl")

# reblue_host_shader(<stem> <profile> [dxc args...]) emits
# <stem>.hlsl.<dxil|spirv|wgsl>.h exposing g_<stem>_<dxil|spirv|wgsl>, once per backend
# in the build, and adds each header to the exes that consume that form.
function(reblue_host_shader STEM PROFILE)
    # dxc emits no header deps, so every sibling .hlsli is listed by hand.
    file(GLOB hlsl_includes "${REBLUE_HLSL_DIR}/*.hlsli")

    foreach(target_list IN ITEMS REBLUE_D3D12_TARGETS REBLUE_VULKAN_TARGETS REBLUE_WEBGPU_TARGETS)
        if(NOT ${target_list})
            continue()
        endif()

        if(target_list STREQUAL "REBLUE_WEBGPU_TARGETS")
            # WebGPU's clip space is D3D's, so no Y inversion. __WEBGPU__ selects
            # the shaders' fixed bindings in place of the bindless heaps.
            set(spv "${REBLUE_GEN_DIR}/src/gpu/shaders/hlsl/${STEM}.hlsl.wgsl.spv")
            set(wgsl "${REBLUE_GEN_DIR}/src/gpu/shaders/hlsl/${STEM}.hlsl.wgsl")
            set(out "${REBLUE_GEN_DIR}/src/gpu/shaders/hlsl/${STEM}.hlsl.wgsl.h")
            # A hand-written <stem>.wgsl stands in where naga can't convert.
            if(EXISTS "${REBLUE_HLSL_DIR}/${STEM}.wgsl")
                add_custom_command(
                    OUTPUT "${out}"
                    COMMAND ${CMAKE_COMMAND} -DWGSL=${REBLUE_HLSL_DIR}/${STEM}.wgsl
                            -DOUTPUT=${out} -DVAR_NAME=g_${STEM}_wgsl
                            -P "${PROJECT_SOURCE_DIR}/cmake/wgsl.cmake"
                    DEPENDS "${REBLUE_HLSL_DIR}/${STEM}.wgsl" "${PROJECT_SOURCE_DIR}/cmake/wgsl.cmake"
                    COMMENT "Embedding ${STEM}.wgsl"
                    VERBATIM)
                foreach(target IN LISTS ${target_list})
                    target_sources(${target} PRIVATE "${out}")
                endforeach()
                continue()
            endif()
            add_custom_command(
                OUTPUT "${out}"
                COMMAND ${REBLUE_DXC}
                        -T ${PROFILE} -HV 2021 -all-resources-bound
                        -Wno-ignored-attributes -spirv -fvk-use-dx-layout -D __WEBGPU__
                        -I "${CMAKE_CURRENT_SOURCE_DIR}"
                        -Fo "${spv}" "${REBLUE_HLSL_DIR}/${STEM}.hlsl" ${ARGN}
                COMMAND ${CMAKE_COMMAND} -DNAGA=${REBLUE_NAGA} -DPYTHON=${Python3_EXECUTABLE} -DINPUT=${spv}
                        -DWGSL=${wgsl} -DOUTPUT=${out} -DVAR_NAME=g_${STEM}_wgsl
                        -P "${PROJECT_SOURCE_DIR}/cmake/wgsl.cmake"
                DEPENDS "${REBLUE_HLSL_DIR}/${STEM}.hlsl" ${hlsl_includes} "${REBLUE_SHADER_COMMON_H}"
                        "${PROJECT_SOURCE_DIR}/cmake/wgsl.cmake" "${PROJECT_SOURCE_DIR}/cmake/spirv_uniform_layouts.py"
                COMMENT "Compiling ${STEM}.hlsl (${PROFILE}, wgsl)"
                VERBATIM)
            foreach(target IN LISTS ${target_list})
                target_sources(${target} PRIVATE "${out}")
            endforeach()
            continue()
        endif()

        if(target_list STREQUAL "REBLUE_D3D12_TARGETS")
            set(ext dxil)
            set(format_args "")
        else()
            set(ext spirv)
            # Keep cbuffer byte offsets identical to D3D, and match D3D clip space.
            set(format_args -spirv -fvk-use-dx-layout)
            if(PROFILE MATCHES "^vs")
                list(APPEND format_args -fvk-invert-y)
            endif()
        endif()

        set(out "${REBLUE_GEN_DIR}/src/gpu/shaders/hlsl/${STEM}.hlsl.${ext}.h")
        add_custom_command(
            OUTPUT "${out}"
            COMMAND ${REBLUE_DXC}
                    -T ${PROFILE} -HV 2021 -all-resources-bound
                    -Wno-ignored-attributes ${format_args}
                    -I "${CMAKE_CURRENT_SOURCE_DIR}"
                    -Fh "${out}" "${REBLUE_HLSL_DIR}/${STEM}.hlsl"
                    -Vn g_${STEM}_${ext} ${ARGN}
            DEPENDS "${REBLUE_HLSL_DIR}/${STEM}.hlsl" ${hlsl_includes} "${REBLUE_SHADER_COMMON_H}"
            COMMENT "Compiling ${STEM}.hlsl (${PROFILE}, ${ext})"
            VERBATIM)
        foreach(target IN LISTS ${target_list})
            target_sources(${target} PRIVATE "${out}")
        endforeach()
    endforeach()
endfunction()

# The runtime shader linker and reblue_prelink both load dxcompiler/dxil.
function(reblue_stage_dxc TARGET)
    get_filename_component(dxc_dir "${DIRECTX_DXC_TOOL}" DIRECTORY)
    add_custom_command(TARGET ${TARGET} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${dxc_dir}/dxcompiler.dll" "${dxc_dir}/dxil.dll"
            "$<TARGET_FILE_DIR:${TARGET}>"
        VERBATIM)
endfunction()
