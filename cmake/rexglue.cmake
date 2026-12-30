# From `rexglue init` (ShiftGlue 101ad468), extended with Lavender Shift's
# build-time performance and verification knobs: output under .local/generated,
# title-update patches applied (--xex_apply_patches=true), CPU baseline checks,
# IPO/PGO/BOLT, ABI poison/probe isolation, and SDK artifact isolation.

set(LAVENDER_SHIFT_CPU_BASELINE "sse4.1" CACHE STRING
    "Minimum AMD64 CPU feature baseline used by the host and source-built SDK")
set_property(CACHE LAVENDER_SHIFT_CPU_BASELINE PROPERTY STRINGS "sse4.1" "fma" "v3")

# Android (docs/ANDROID.md) and Linux ARM64: every handheld the build targets
# is ARMv8.2 or later, so atomics compile to LSE instructions, in the SDK and
# its libraries too. Every Android library in the package is position
# independent.
if(ANDROID)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()
if(ANDROID OR (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$"))
    set(LAVENDER_SHIFT_ANDROID_MARCH "armv8.2-a" CACHE STRING
        "-march for every Android and Linux ARM64 target, the SDK and its libraries included")
    add_compile_options(-march=${LAVENDER_SHIFT_ANDROID_MARCH})
    set(REXGLUE_ARM64_MARCH ${LAVENDER_SHIFT_ANDROID_MARCH})
endif()

# The 0xE0000000 physical view starts 4 KB into the physical heap. On 4 KB-page
# kernels the runtime maps it there and generated code adds nothing to a guest
# access; a build with this option refuses to start on a 16 KB-page kernel
# instead of paying a run-time offset on every access.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR CMAKE_SYSTEM_NAME STREQUAL "Android")
    option(LAVENDER_SHIFT_PHYSICAL_HEAP_4K_PAGES
        "Assume 4 KB memory pages: no run-time host offset on 0xE0000000 guest accesses" ON)
    if(LAVENDER_SHIFT_PHYSICAL_HEAP_4K_PAGES)
        add_compile_definitions(REX_PHYSICAL_HEAP_4K_PAGES=1)
    endif()
endif()

# Release optimization for this project's targets (the translated game, the
# facades and our sources), as the SDK sets it for its own directory. The
# targets otherwise take it only from CMAKE_CXX_FLAGS_RELEASE, and an empty
# cache value would compile at -O0.
if(NOT MSVC)
    add_compile_options($<$<CONFIG:Release>:-O3> $<$<CONFIG:Release>:-DNDEBUG>)
endif()

# CI has no game, so no generated code: configure only the SDK runtime and
# the host-side tests, which need neither.
option(LAVENDER_SHIFT_HOST_TESTS_ONLY
    "Configure only host-side tests without generated game code" OFF)
option(LAVENDER_SHIFT_FROZEN_CODEGEN
    "Use an existing generated snapshot without invoking the code generator" OFF)

# Recomp IPO & PGO build knobs (off by default).
option(LAVENDER_SHIFT_RECOMP_IPO
    "Enable interprocedural optimization for generated game code and host" OFF)
set(LAVENDER_SHIFT_RECOMP_PGO "OFF" CACHE STRING "Recomp PGO mode: OFF, GENERATE, USE")
set_property(CACHE LAVENDER_SHIFT_RECOMP_PGO PROPERTY STRINGS OFF GENERATE USE)
set(LAVENDER_SHIFT_RECOMP_PROFILE "" CACHE FILEPATH "Merged LLVM profile for PGO USE")
if(NOT LAVENDER_SHIFT_RECOMP_PGO MATCHES "^(OFF|GENERATE|USE)$")
    message(FATAL_ERROR "Invalid recomp PGO mode: '${LAVENDER_SHIFT_RECOMP_PGO}' (expected OFF, GENERATE, or USE)")
endif()
if(NOT LAVENDER_SHIFT_RECOMP_PGO STREQUAL "OFF" AND
   NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    message(FATAL_ERROR "Recomp PGO currently requires Clang")
endif()
if(LAVENDER_SHIFT_RECOMP_PGO STREQUAL "USE" AND
   NOT EXISTS "${LAVENDER_SHIFT_RECOMP_PROFILE}")
    message(FATAL_ERROR "PGO USE requires an existing merged LLVM profile")
endif()

function(lavender_shift_apply_recomp_profile target_name)
    if(LAVENDER_SHIFT_RECOMP_PGO STREQUAL "GENERATE")
        target_compile_options(${target_name} PRIVATE -fprofile-generate -fprofile-update=atomic)
        target_link_options(${target_name} PRIVATE -fprofile-generate)
    elseif(LAVENDER_SHIFT_RECOMP_PGO STREQUAL "USE")
        target_compile_options(${target_name} PRIVATE "-fprofile-use=${LAVENDER_SHIFT_RECOMP_PROFILE}")
        target_link_options(${target_name} PRIVATE "-fprofile-use=${LAVENDER_SHIFT_RECOMP_PROFILE}")
    endif()
endfunction()

if(LAVENDER_SHIFT_RECOMP_IPO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT _lavender_ipo_supported OUTPUT _lavender_ipo_error LANGUAGES CXX)
    if(NOT _lavender_ipo_supported)
        message(FATAL_ERROR "Recomp IPO is unavailable: ${_lavender_ipo_error}")
    endif()
endif()

# Validate AMD64 CPU feature baseline flags and deterministic linking.
set(_lavender_is_amd64 FALSE)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64" AND NOT ANDROID AND NOT CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
    set(_lavender_is_amd64 TRUE)
endif()
if(_lavender_is_amd64)
    if(NOT LAVENDER_SHIFT_CPU_BASELINE MATCHES "^(sse4\\.1|fma|v3)$")
        message(FATAL_ERROR
            "Lavender Shift supports the audited SSE4.1 AMD64 baseline, its FMA3 "
            "variant and the x86-64-v3 variant (LAVENDER_SHIFT_CPU_BASELINE sse4.1, fma or v3)")
    endif()
    if(NOT CMAKE_C_FLAGS MATCHES "(^| )-msse4\\.1($| )" OR
       NOT CMAKE_CXX_FLAGS MATCHES "(^| )-msse4\\.1($| )")
        message(FATAL_ERROR
            "The AMD64 source build must explicitly compile C and C++ with "
            "-msse4.1; use the checked-in CMake presets")
    endif()
    if(LAVENDER_SHIFT_CPU_BASELINE STREQUAL "fma")
        foreach(_flags IN ITEMS CMAKE_C_FLAGS CMAKE_CXX_FLAGS)
            if(NOT ${_flags} MATCHES "(^| )-mfma($| )" OR
               NOT ${_flags} MATCHES "(^| )-ffp-contract=off($| )")
                message(FATAL_ERROR
                    "The fma baseline must compile with -msse4.1 -mfma -ffp-contract=off")
            endif()
            if(${_flags} MATCHES "(^| )-march=")
                message(FATAL_ERROR "-march needs LAVENDER_SHIFT_CPU_BASELINE=v3")
            endif()
        endforeach()
        add_compile_definitions(LAVENDER_SHIFT_CPU_BASELINE_FMA=1)
    elseif(LAVENDER_SHIFT_CPU_BASELINE STREQUAL "v3")
        foreach(_flags IN ITEMS CMAKE_C_FLAGS CMAKE_CXX_FLAGS)
            if(NOT ${_flags} MATCHES "(^| )-mfma($| )" OR
               NOT ${_flags} MATCHES "(^| )-ffp-contract=off($| )" OR
               NOT ${_flags} MATCHES "(^| )-march=x86-64-v3($| )")
                message(FATAL_ERROR
                    "The v3 baseline must compile with -msse4.1 -mfma -ffp-contract=off "
                    "-march=x86-64-v3")
            endif()
        endforeach()
        add_compile_definitions(LAVENDER_SHIFT_CPU_BASELINE_FMA=1 LAVENDER_SHIFT_CPU_BASELINE_V3=1)
    elseif(CMAKE_C_FLAGS MATCHES "(^| )-mfma($| )" OR CMAKE_CXX_FLAGS MATCHES "(^| )-mfma($| )")
        message(FATAL_ERROR "-mfma needs LAVENDER_SHIFT_CPU_BASELINE=fma or v3")
    endif()
    if(WIN32 AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        # LLD otherwise writes the wall clock into each PE/COFF image; /Brepro
        # makes identical source and generated trees produce byte-identical links.
        add_link_options("LINKER:/Brepro")
    endif()
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT ANDROID)
    # Align code segments modulo 2 MiB so the kernel can back generated code
    # with 2 MiB huge pages (code_huge_pages), reducing iTLB misses.
    add_link_options("LINKER:-z,max-page-size=0x200000")
    option(LAVENDER_SHIFT_EMIT_RELOCS "Link the Linux game with --emit-relocs for BOLT" OFF)
    find_program(LAVENDER_SHIFT_LLVM_BOLT NAMES llvm-bolt llvm-bolt-20
        DOC "llvm-bolt for the post-link layout pass (LAVENDER_SHIFT_BOLT)")
    option(LAVENDER_SHIFT_BOLT "Rewrite the Linux game's code layout with llvm-bolt" OFF)
    if(LAVENDER_SHIFT_BOLT AND NOT LAVENDER_SHIFT_LLVM_BOLT)
        message(FATAL_ERROR "LAVENDER_SHIFT_BOLT needs llvm-bolt: set LAVENDER_SHIFT_LLVM_BOLT")
    endif()
    if(LAVENDER_SHIFT_EMIT_RELOCS OR LAVENDER_SHIFT_BOLT)
        add_link_options("LINKER:--emit-relocs")
    endif()
endif()

set(LAVENDER_SHIFT_STAGE_FILE_SCRIPT "${CMAKE_CURRENT_LIST_DIR}/LavenderStageFile.cmake")

# SDK version
# Set REXSDK_VERSION to pin a specific SDK version.
# Otherwise, the version of the SDK that generated this file is used.
set(REXSDK_VERSION "" CACHE STRING "Override SDK version (leave empty for default)")

# Find SDK
set(REXSDK_DIR "" CACHE PATH "Path to rexglue-sdk source tree")
set(LAVENDER_SHIFT_SHIFTGLUE_KIT "" CACHE PATH "Unpacked prebuilt ShiftGlue kit")
if(REXSDK_DIR)
    # Isolate consumer runtime/GPU artifacts inside this build directory so the
    # SDK's standalone out/ build cannot be overwritten by a host relink.
    set(REXGLUE_OUTPUT_DIRECTORY
        "${CMAKE_CURRENT_BINARY_DIR}/rexglue-artifacts"
        CACHE PATH "ReXGlue artifacts for the Lavender Shift host build" FORCE)
    add_subdirectory("${REXSDK_DIR}" rexglue-sdk EXCLUDE_FROM_ALL)
    # Calls inside the runtime libraries bind locally instead of through the
    # PLT, as libmain's do (Pinyon Shift's NN-3.6).
    if(ANDROID OR (UNIX AND NOT APPLE))
        foreach(_lavender_runtime IN ITEMS rexruntime rexgpu-fh1)
            if(TARGET ${_lavender_runtime})
                target_link_options(${_lavender_runtime} PRIVATE -Wl,-Bsymbolic-functions)
            endif()
        endforeach()
    endif()
    message(STATUS "Using ReXGlue SDK from source tree: ${REXSDK_DIR}")
    set(LAVENDER_SHIFT_SDK_SOURCE_DIR "${REXSDK_DIR}")
elseif(LAVENDER_SHIFT_SHIFTGLUE_KIT)
    # RL-10 (docs/RELEASE_BACKLOG.md): the prebuilt ShiftGlue kit
    # (tools/build-shiftglue-kit.ps1) instead of the source tree, as in Pinyon
    # Shift. It holds the generator, the runtime and graphics backend with
    # their CMake package, and the few SDK headers the game compiles against.
    # It must be built from the pinned ShiftGlue revision.
    if(NOT EXISTS "${LAVENDER_SHIFT_SHIFTGLUE_KIT}/kit.json")
        message(FATAL_ERROR "${LAVENDER_SHIFT_SHIFTGLUE_KIT} is not an unpacked ShiftGlue kit.")
    endif()
    file(READ "${LAVENDER_SHIFT_SHIFTGLUE_KIT}/kit.json" _lavender_kit)
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/config/release-toolchain.json" _lavender_toolchain)
    string(JSON _lavender_kit_revision GET "${_lavender_kit}" shiftglue_revision)
    string(JSON _lavender_pinned_revision GET "${_lavender_toolchain}" rexglue revision)
    if(NOT _lavender_kit_revision STREQUAL _lavender_pinned_revision)
        message(FATAL_ERROR
            "The ShiftGlue kit was built from ${_lavender_kit_revision}, but "
            "config/release-toolchain.json pins ${_lavender_pinned_revision}.")
    endif()
    set_property(DIRECTORY "${PROJECT_SOURCE_DIR}" APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${LAVENDER_SHIFT_SHIFTGLUE_KIT}/kit.json")
    # The kit is on the build host: a cross toolchain's sysroot (the NDK, for
    # the Android shell) would otherwise re-root the search under itself, for
    # the kit and for the dependencies its package finds through its prefix.
    set(_lavender_find_root_mode "${CMAKE_FIND_ROOT_PATH_MODE_PACKAGE}")
    set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE BOTH)
    include("${CMAKE_CURRENT_LIST_DIR}/LavenderShiftKitPackages.cmake")
    lavender_shift_use_kit_packages("${LAVENDER_SHIFT_SHIFTGLUE_KIT}")
    find_package(rexglue CONFIG REQUIRED NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH
        PATHS "${LAVENDER_SHIFT_SHIFTGLUE_KIT}")
    set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE "${_lavender_find_root_mode}")
    set(LAVENDER_SHIFT_SDK_SOURCE_DIR "${LAVENDER_SHIFT_SHIFTGLUE_KIT}/share/rexglue/source")
    # The upscaler runtimes are vendor binaries no release ships
    # (docs/LEGAL.md): the kit's copies of the SDK's fetch modules download
    # them here, pinned and hashed, as a source build does.
    foreach(_lavender_module IN ITEMS rexglue_ffx_api_headers rexglue_dlss)
        set(_lavender_module "${LAVENDER_SHIFT_SHIFTGLUE_KIT}/share/rexglue/cmake/${_lavender_module}.cmake")
        if(WIN32 AND EXISTS "${_lavender_module}")
            include("${_lavender_module}")
        endif()
    endforeach()
    if(REXGLUE_FFX_RUNTIME_DLL)
        set(REXGLUE_FFX_LICENSE "${LAVENDER_SHIFT_SHIFTGLUE_KIT}/share/rexglue/upscalers/fidelityfx/LICENSE.txt")
    endif()
    message(STATUS "Using the prebuilt ShiftGlue kit: ${LAVENDER_SHIFT_SHIFTGLUE_KIT}")
else()
    if(REXSDK_VERSION)
        find_package(rexglue ${REXSDK_VERSION} EXACT QUIET CONFIG)
    else()
        find_package(rexglue 0.10.0 QUIET CONFIG)
    endif()
    if(NOT rexglue_FOUND)
        message(FATAL_ERROR
            "ReXGlue SDK not found. Either:\n"
            "  - Set REXSDK_DIR to the rexglue-sdk source tree (e.g. thirdparty/rexglue-sdk)\n"
            "  - Install the SDK package and ensure it is on CMAKE_PREFIX_PATH")
    endif()
    message(STATUS "Found ReXGlue SDK ${REXGLUE_VERSION_STRING} at ${rexglue_DIR}")
endif()

# Host target name used by the codegen-emitted dll_targets.cmake to colocate
# guest DLLs with the host EXE. Defaults to PROJECT_NAME (which the
# manifest-first init flow sets equal to the host target name).
if(NOT DEFINED REXGLUE_HOST_TARGET)
    set(REXGLUE_HOST_TARGET ${PROJECT_NAME})
endif()

# Checking & profiling build modes (ABI poison / call-count probe).
option(LAVENDER_SHIFT_RECOMP_ABI_POISON
    "Checking build: PowerPC ABI preservation checks and register poisoning around guest calls" OFF)
option(LAVENDER_SHIFT_RECOMP_PROBE
    "Probe build: per-function call counts and indirect call targets (probe.json)" OFF)
if(LAVENDER_SHIFT_RECOMP_ABI_POISON AND LAVENDER_SHIFT_RECOMP_PROBE)
    message(FATAL_ERROR
        "LAVENDER_SHIFT_RECOMP_ABI_POISON and LAVENDER_SHIFT_RECOMP_PROBE are mutually exclusive")
endif()

set(LAVENDER_SHIFT_CODEGEN_EXTRA_ARGS --xex_apply_patches=true)
if(LAVENDER_SHIFT_RECOMP_ABI_POISON)
    set(_lavender_default_generated ".local/generated-abipoison")
    add_compile_definitions(LAVENDER_SHIFT_RECOMP_ABI_POISON=1)
    list(APPEND LAVENDER_SHIFT_CODEGEN_EXTRA_ARGS --abi-poison)
    set(_lavender_codegen_log_suffix "-abipoison")
elseif(LAVENDER_SHIFT_RECOMP_PROBE)
    set(_lavender_default_generated ".local/generated-probe")
    add_compile_definitions(LAVENDER_SHIFT_RECOMP_PROBE=1)
    list(APPEND LAVENDER_SHIFT_CODEGEN_EXTRA_ARGS --probes)
    set(_lavender_codegen_log_suffix "-probe")
else()
    set(_lavender_default_generated ".local/generated")
    set(_lavender_codegen_log_suffix "")
endif()

set(LAVENDER_SHIFT_MANIFEST
    "${CMAKE_CURRENT_SOURCE_DIR}/lavender_shift_manifest.toml"
    CACHE FILEPATH "ReXGlue manifest used by the codegen convenience target")
set(LAVENDER_SHIFT_GENERATED_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/${_lavender_default_generated}"
    CACHE PATH "Root containing the user-local generated main and module trees")
set(LAVENDER_SHIFT_GENERATED_DIR
    "${LAVENDER_SHIFT_GENERATED_ROOT}/default"
    CACHE PATH "Generated main-XEX source tree")
set(LAVENDER_SHIFT_CODEGEN_LOG
    "${CMAKE_CURRENT_SOURCE_DIR}/.local/logs/codegen${_lavender_codegen_log_suffix}.log"
    CACHE FILEPATH "ReXGlue code-generation log")

set(REXGLUE_RECOMP_DEBUG_INFO "line-tables-only" CACHE STRING
    "Debug info level for generated code: line-tables-only, full, or none")

# Guest SEH scopes emit __try/__except, which traps hardware faults only under
# asynchronous EH. clang++ spells that flag the GNU way. Codegen emits no SEH
# scope for FH2 (generate_exception_handlers is off), so the flag is opt-in,
# as in Pinyon Shift. Generated units also get -fno-strict-aliasing, as the
# SDK's own sources do: guest memory is read through casts of byte pointers.
option(LAVENDER_RECOMP_SEH
    "Compile the generated units for asynchronous (SEH) exceptions" OFF)
option(LAVENDER_SHIFT_RECOMP_FP_STRICT
    "Compile the generated units with -ffp-model=strict (no FP motion across MXCSR writes)" OFF)
option(LAVENDER_SHIFT_RECOMP_NO_STRICT_ALIASING
    "Compile the generated units with -fno-strict-aliasing" ON)
option(LAVENDER_SHIFT_RECOMP_PLAIN_STACK
    "Compile guest stack accesses as plain (non-volatile) loads and stores" OFF)
set(LAVENDER_SHIFT_RECOMP_EXTRA_OPTIONS "" CACHE STRING
    "Extra compile options for the generated units, appended last")

set(REXGLUE_RECOMP_OPTIONS "")
if(LAVENDER_SHIFT_RECOMP_PLAIN_STACK)
    list(APPEND REXGLUE_RECOMP_OPTIONS -DREX_PLAIN_STACK)
endif()
if(WIN32 AND LAVENDER_RECOMP_SEH)
    if(MSVC)
        list(APPEND REXGLUE_RECOMP_OPTIONS /EHa)
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        list(APPEND REXGLUE_RECOMP_OPTIONS -fasync-exceptions)
    endif()
endif()
if(LAVENDER_SHIFT_RECOMP_FP_STRICT AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    list(APPEND REXGLUE_RECOMP_OPTIONS -ffp-model=strict)
endif()
if(LAVENDER_SHIFT_RECOMP_NO_STRICT_ALIASING AND CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    list(APPEND REXGLUE_RECOMP_OPTIONS -fno-strict-aliasing)
endif()
if(REXGLUE_RECOMP_DEBUG_INFO STREQUAL "none")
    list(APPEND REXGLUE_RECOMP_OPTIONS
        $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-g0>)
elseif(REXGLUE_RECOMP_DEBUG_INFO STREQUAL "line-tables-only")
    list(APPEND REXGLUE_RECOMP_OPTIONS
        $<$<CXX_COMPILER_ID:Clang,AppleClang>:-gline-tables-only>)
endif()
list(APPEND REXGLUE_RECOMP_OPTIONS ${LAVENDER_SHIFT_RECOMP_EXTRA_OPTIONS})

if(NOT LAVENDER_SHIFT_HOST_TESTS_ONLY)
# Include entrypoint generated code if codegen has been run.
if(EXISTS "${LAVENDER_SHIFT_GENERATED_DIR}/sources.cmake")
    include("${LAVENDER_SHIFT_GENERATED_DIR}/sources.cmake")
    set(REXGLUE_ENTRYPOINT_GENERATED_SOURCES ${GENERATED_SOURCES})
    # The runtime registers the entrypoint image through PPCFuncMappings
    # (lavender_shift_init.cpp); nothing calls the generated
    # lavender_shift_RegisterFunctions, whose 4.5 MB unit was the slowest
    # in the build (29 minutes on an M4 Pro). Pinyon Shift leaves it out too.
    list(FILTER REXGLUE_ENTRYPOINT_GENERATED_SOURCES EXCLUDE REGEX "/lavender_shift_register\\.cpp$")
    set(REXGLUE_ENTRYPOINT_INCLUDE_DIR "${LAVENDER_SHIFT_GENERATED_DIR}")

    # Carried on the sources so they hold for whichever target compiles them.
    set_source_files_properties(${REXGLUE_ENTRYPOINT_GENERATED_SOURCES}
        PROPERTIES COMPILE_OPTIONS "${REXGLUE_RECOMP_OPTIONS}")
endif()

# The options go on the target as well: CMake compiles the header from its own
# cmake_pch.hxx.cxx, which carries none of the source properties above, and
# clang rejects a PCH whose EH mode disagrees with the TU including it.
function(rexglue_apply_recomp_settings target_name pch_header)
    target_precompile_headers(${target_name} PRIVATE "${pch_header}")
    target_compile_options(${target_name} PRIVATE ${REXGLUE_RECOMP_OPTIONS})
endfunction()

# Configure a rexglue target with SDK libraries and platform settings.
# Call after add_executable() in your CMakeLists.txt.
# Usage: rexglue_setup_target(<target> [GPU_PLUGINS fh1])
macro(rexglue_setup_target target_name)
    if(LAVENDER_SHIFT_RECOMP_PGO STREQUAL "GENERATE")
        target_compile_definitions(${target_name} PRIVATE LAVENDER_SHIFT_PGO_GENERATE=1)
    endif()
    if(REXGLUE_ENTRYPOINT_GENERATED_SOURCES)
        add_library(${target_name}_recomp OBJECT
            ${REXGLUE_ENTRYPOINT_GENERATED_SOURCES})
        lavender_shift_apply_recomp_profile(${target_name}_recomp)
        if(LAVENDER_SHIFT_RECOMP_IPO)
            set_property(TARGET ${target_name}_recomp
                PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
        endif()
        target_include_directories(${target_name}_recomp PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}
            ${CMAKE_CURRENT_SOURCE_DIR}/src
            ${REXGLUE_ENTRYPOINT_INCLUDE_DIR}
        )
        target_link_libraries(${target_name}_recomp PRIVATE rex::runtime)
        rexglue_apply_target_settings(${target_name}_recomp)
        rexglue_apply_recomp_settings(${target_name}_recomp
            "${REXGLUE_ENTRYPOINT_INCLUDE_DIR}/lavender_shift_pch.h")
        add_dependencies(${target_name}_recomp lavender_shift_codegen)
        target_link_libraries(${target_name} PRIVATE
            ${target_name}_recomp)
    endif()
    lavender_shift_apply_recomp_profile(${target_name})
    if(LAVENDER_SHIFT_RECOMP_IPO)
        set_property(TARGET ${target_name}
            PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
    endif()
    # Also on the host, so a tree that has never run codegen still generates it.
    add_dependencies(${target_name} lavender_shift_codegen)
    target_include_directories(${target_name} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${REXGLUE_ENTRYPOINT_INCLUDE_DIR}
    )
    target_link_libraries(${target_name} PRIVATE rex::runtime)
    target_compile_definitions(${target_name} PRIVATE
        LAVENDER_SHIFT_CPU_BASELINE="${LAVENDER_SHIFT_CPU_BASELINE}")
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/metadata/icons")
        rexglue_embed_metadata(${target_name}
            DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/metadata/icons"
            PREFIX "icons")
    endif()
    rexglue_configure_target(${target_name} ${ARGN})
    if(REXSDK_DIR)
        set(_lavender_runtime rexruntime)
        set(_lavender_gpu rexgpu-fh1)
        set(_lavender_stage_depends ${target_name} rexruntime rexgpu-fh1)
    else()
        set(_lavender_runtime rex::runtime)
        set(_lavender_gpu rex::gpu-fh1)
        set(_lavender_stage_depends ${target_name})
    endif()
    set(_lavender_runtime_file $<TARGET_FILE:${_lavender_runtime}>)
    set(_lavender_gpu_file $<TARGET_FILE:${_lavender_gpu}>)
    if(LAVENDER_SHIFT_BOLT AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT ANDROID)
        set(_bolt_dir "${PROJECT_SOURCE_DIR}/config/performance/bolt")
        set(_bolt_flags -reorder-blocks=ext-tsp -reorder-functions=cdsort -split-functions
            -split-all-cold -infer-stale-profile)
        if(REXSDK_DIR)
            foreach(_bolt_lib IN ITEMS rexruntime rexgpu-fh1)
                set(_bolt_out "${CMAKE_CURRENT_BINARY_DIR}/bolt/lib${_bolt_lib}.so")
                add_custom_command(OUTPUT "${_bolt_out}"
                    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/bolt"
                    COMMAND ${LAVENDER_SHIFT_LLVM_BOLT} $<TARGET_FILE:${_bolt_lib}> -o "${_bolt_out}"
                        -data=${_bolt_dir}/${_bolt_lib}.yaml ${_bolt_flags}
                    DEPENDS ${_bolt_lib} "${_bolt_dir}/${_bolt_lib}.yaml"
                    COMMENT "Rewriting the code layout of ${_bolt_lib} with llvm-bolt"
                    VERBATIM)
                add_custom_target(${target_name}_bolt_${_bolt_lib} DEPENDS "${_bolt_out}")
                list(APPEND _lavender_stage_depends ${target_name}_bolt_${_bolt_lib})
            endforeach()
            set(_lavender_runtime_file "${CMAKE_CURRENT_BINARY_DIR}/bolt/librexruntime.so")
            set(_lavender_gpu_file "${CMAKE_CURRENT_BINARY_DIR}/bolt/librexgpu-fh1.so")
        endif()
    endif()
    add_custom_target(${target_name}_stage_rexruntime ALL
        COMMAND ${CMAKE_COMMAND}
            -DSOURCE=${_lavender_runtime_file}
            -DDESTINATION=$<TARGET_FILE_DIR:${target_name}>/$<TARGET_FILE_NAME:${_lavender_runtime}>
            -P ${LAVENDER_SHIFT_STAGE_FILE_SCRIPT}
        COMMAND ${CMAKE_COMMAND}
            -DSOURCE=${_lavender_gpu_file}
            -DDESTINATION=$<TARGET_FILE_DIR:${target_name}>/$<TARGET_FILE_NAME:${_lavender_gpu}>
            -P ${LAVENDER_SHIFT_STAGE_FILE_SCRIPT}
        DEPENDS ${_lavender_stage_depends}
        COMMENT "Staging the current ReXGlue runtime and graphics backend beside ${target_name}"
        VERBATIM)
endmacro()

# A cross build (Android) runs the generator built for this PC: the SDK's
# standalone build (out/<os>-<arch>/Release), which the PC build made.
set(LAVENDER_SHIFT_CODEGEN "$<TARGET_FILE:rex::rexglue>")
if(CMAKE_CROSSCOMPILING)
    if(CMAKE_HOST_WIN32)
        set(_lavender_host_os win)
    elseif(CMAKE_HOST_APPLE)
        set(_lavender_host_os mac)
    else()
        set(_lavender_host_os linux)
    endif()
    if(CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
        set(_lavender_host_arch amd64)
    else()
        set(_lavender_host_arch arm64)
    endif()
    set(LAVENDER_SHIFT_HOST_CODEGEN
        "${REXSDK_DIR}/out/${_lavender_host_os}-${_lavender_host_arch}/Release/rexglue${CMAKE_HOST_EXECUTABLE_SUFFIX}"
        CACHE FILEPATH "The ReXGlue generator built for the build host")
    if(NOT EXISTS "${LAVENDER_SHIFT_HOST_CODEGEN}")
        message(FATAL_ERROR "The host generator is missing: ${LAVENDER_SHIFT_HOST_CODEGEN}. "
            "Build the game on this PC first (tools/build.ps1).")
    endif()
    set(LAVENDER_SHIFT_CODEGEN "${LAVENDER_SHIFT_HOST_CODEGEN}")
endif()

# Codegen runs as part of the build, re-running only when an input in codegen.d
# changes. Build it alone with 'cmake --build . --target lavender_shift_codegen'.
# Listing the sources as outputs orders any target that compiles them after
# codegen, including one a project assembles itself rather than taking the
# library rexglue_setup_target() builds. The stamp comes first: the DEPFILE
# names it.
if(NOT LAVENDER_SHIFT_FROZEN_CODEGEN)
    add_custom_command(
        OUTPUT "${LAVENDER_SHIFT_GENERATED_DIR}/codegen.build.stamp"
               ${REXGLUE_ENTRYPOINT_GENERATED_SOURCES}
        COMMAND ${CMAKE_COMMAND} -E make_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/.local/logs"
        COMMAND ${LAVENDER_SHIFT_CODEGEN}
            --log-level info
            --log-file "${LAVENDER_SHIFT_CODEGEN_LOG}"
            codegen "${LAVENDER_SHIFT_MANIFEST}" ${LAVENDER_SHIFT_CODEGEN_EXTRA_ARGS}
        DEPENDS "${LAVENDER_SHIFT_MANIFEST}"
        DEPFILE "${LAVENDER_SHIFT_GENERATED_DIR}/codegen.d"
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        COMMENT "Generating recompiled code for lavender_shift"
        VERBATIM
    )
    add_custom_target(lavender_shift_codegen
        DEPENDS "${LAVENDER_SHIFT_GENERATED_DIR}/codegen.build.stamp")
else()
    if(NOT EXISTS "${LAVENDER_SHIFT_GENERATED_DIR}/codegen.build.stamp")
        message(FATAL_ERROR "Frozen codegen requires a complete generated snapshot")
    endif()
    add_custom_target(lavender_shift_codegen)
endif()

# Include DLL module shared library targets if codegen has generated them
if(EXISTS "${LAVENDER_SHIFT_GENERATED_DIR}/dll_targets.cmake")
    include("${LAVENDER_SHIFT_GENERATED_DIR}/dll_targets.cmake")
endif()
endif()  # NOT LAVENDER_SHIFT_HOST_TESTS_ONLY
