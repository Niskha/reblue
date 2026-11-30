# Runs the Xenos shader recompiler over INPUT_DIR at build time into OUTPUT_CPP.
# Defines reblue_shader_cache_gen, and reblue_shader_hlsl_dump for inspecting
# the intermediate HLSL. RECOMP_TARGET is either a target built here or, in a
# cross build, the path of a native executable.
function(reblue_shader_cache)
    # NAGA, if given, makes the recompiler emit the WGSL cache as well (WebGPU).
    cmake_parse_arguments(ARG "" "RECOMP_TARGET;INPUT_DIR;INCLUDE_FILE;OUTPUT_CPP;NAGA" "" ${ARGN})
    foreach(arg RECOMP_TARGET INPUT_DIR INCLUDE_FILE OUTPUT_CPP)
        if(NOT ARG_${arg})
            message(FATAL_ERROR "reblue_shader_cache: missing ${arg}")
        endif()
    endforeach()

    cmake_path(GET ARG_OUTPUT_CPP PARENT_PATH output_dir)
    file(MAKE_DIRECTORY "${output_dir}")

    if(TARGET ${ARG_RECOMP_TARGET})
        set(recomp_command $<TARGET_FILE:${ARG_RECOMP_TARGET}>)
        set(recomp_depends ${ARG_RECOMP_TARGET})
    else()
        set(recomp_command "${ARG_RECOMP_TARGET}")
        set(recomp_depends "${ARG_RECOMP_TARGET}")
    endif()
    if(ARG_NAGA)
        set(recomp_command ${CMAKE_COMMAND} -E env "XENOS_RECOMP_NAGA=${ARG_NAGA}" ${recomp_command})
    endif()

    file(GLOB_RECURSE shader_inputs CONFIGURE_DEPENDS
        "${ARG_INPUT_DIR}/*.vso" "${ARG_INPUT_DIR}/*.pso" "${ARG_INPUT_DIR}/*.xex")

    add_custom_command(
        OUTPUT "${ARG_OUTPUT_CPP}"
        COMMAND ${recomp_command}
                "${ARG_INPUT_DIR}" "${ARG_OUTPUT_CPP}" "${ARG_INCLUDE_FILE}"
        DEPENDS ${recomp_depends} "${ARG_INCLUDE_FILE}" ${shader_inputs}
        COMMENT "Recompiling Xenos shaders from ${ARG_INPUT_DIR}"
        USES_TERMINAL VERBATIM)
    add_custom_target(reblue_shader_cache_gen DEPENDS "${ARG_OUTPUT_CPP}")

    set(REBLUE_HLSL_DUMP_DIR "${CMAKE_BINARY_DIR}/hlsl_dump" CACHE PATH
        "Directory reblue_shader_hlsl_dump writes recompiled HLSL into")
    add_custom_target(reblue_shader_hlsl_dump
        COMMAND ${CMAKE_COMMAND} -E make_directory "${REBLUE_HLSL_DUMP_DIR}"
        COMMAND ${recomp_command}
                "${ARG_INPUT_DIR}" "${output_dir}/shader_cache.hlsldump.cpp"
                "${ARG_INCLUDE_FILE}" "${REBLUE_HLSL_DUMP_DIR}"
        COMMENT "Dumping recompiled HLSL to ${REBLUE_HLSL_DUMP_DIR}"
        USES_TERMINAL VERBATIM)
    if(TARGET ${ARG_RECOMP_TARGET})
        add_dependencies(reblue_shader_hlsl_dump ${ARG_RECOMP_TARGET})
    endif()
endfunction()
