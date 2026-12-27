# CMakeLists.txt: build of Protector of Earth Recomp.
#
# What is built:
#   1. PS2Recomp (thirdparty/PS2Recomp, pinned submodule): the ps2_recomp
#      recompiler and the ps2_runtime library.
#   2. The ben10_codegen target: runs ps2_recomp with ben10_poe.toml and
#      writes the game's C++ into generated/default/ (never versioned).
#   3. The ben10_poe executable: the generated C++ + the runtime + the port's
#      own code in src/. It only exists once generated/default/ has files:
#      after the first codegen, run configure again.
#   4. The tests (tests/, GoogleTest): they do not need the game.
#
# Full step by step: docs/01-building.md.

cmake_minimum_required(VERSION 3.21)
# The version is VERSION.txt's, shared with the launcher (launcher/,
# decision D20), which builds the tag v<version>.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/VERSION.txt" BEN10_VERSION)
string(STRIP "${BEN10_VERSION}" BEN10_VERSION)
project(ProtectorOfEarthRecomp VERSION ${BEN10_VERSION} LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(BEN10_BUILD_GAME  "Build the game executable (needs generated/default)" ON)
option(BEN10_BUILD_TESTS "Build the automated tests" ON)

# ---------------------------------------------------------------------------
# Minimum CPU
# ---------------------------------------------------------------------------
# The generated code and the runtime use SSE4.1 intrinsics (_mm_blendv_ps,
# _mm_min_epi32...) for the EE's 128-bit registers. MSVC accepts intrinsics
# without a flag; GCC and Clang need to know the CPU has SSE4.
# x86-64-v2 = SSE4.2 + POPCNT: any x86-64 CPU since ~2009. Same choice as
# Gitaroo Man Native. Without it, the first build stopped with
# "inlining failed ... target specific option mismatch" (findings/14 s.3).
if(NOT MSVC AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
    set(BEN10_ARCH_FLAGS "-march=x86-64-v2" CACHE STRING "CPU flags for GCC/Clang")
    # -ffp-contract=off: with a CPU level that has FMA (x86-64-v3), GCC fuses
    # a * b + c by default and the VU results change (findings/19 s.13).
    add_compile_options(${BEN10_ARCH_FLAGS} -ffp-contract=off)
elseif(MSVC AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    # clang-cl (Windows): like GCC/Clang it needs to be told the CPU has
    # SSE4.2; the same x86-64-v2 level (findings/19 s.12). No contraction of
    # a * b + c into one FMA: PS2Recomp's runtime is built with /arch:AVX2,
    # where clang would fuse such expressions and round once instead of
    # twice (findings/19 s.13). clang-cl ignores a bare -ffp-contract=off
    # ("unknown argument ignored"), so it goes to the clang driver through
    # /clang:.
    set(BEN10_ARCH_FLAGS "-msse4.2;-mpopcnt" CACHE STRING "CPU flags for clang-cl")
    add_compile_options(${BEN10_ARCH_FLAGS} /clang:-ffp-contract=off)
endif()

# ---------------------------------------------------------------------------
# PS2Recomp
# ---------------------------------------------------------------------------
# Only the recompiler and the runtime. The options below apply to the
# submodule; the values chosen here are documented in docs/01-building.md.
set(PS2X_BUILD_RECOMP   ON  CACHE BOOL "" FORCE)
set(PS2X_BUILD_RUNTIME  ON  CACHE BOOL "" FORCE)
set(PS2X_BUILD_ANALYZER OFF CACHE BOOL "" FORCE)
set(PS2X_BUILD_TEST     OFF CACHE BOOL "" FORCE)
set(PS2X_BUILD_STUDIO   OFF CACHE BOOL "" FORCE)
# Per-function logs (PS2_FUNCTION_LOG_TRACKER) put a log call in every one of
# the ~20 thousand generated functions: much slower build and run.
# Off by default; turn it on to debug.
set(PS2X_ENABLE_AGRESSIVE_LOGS OFF CACHE BOOL "")
# PS2Recomp's ImGui debug panel: off until it is useful.
set(PS2X_ENABLE_DEBUG_UI OFF CACHE BOOL "")
# MPEG video decoding through FFmpeg: the game links libipu
# (findings/09 s.7), but it is not known yet whether it has videos. Off
# until needed (so FFmpeg does not have to be installed).
set(PS2X_ENABLE_FFMPEG OFF CACHE BOOL "")
# The window, keyboard, gamepads and sound on SDL3 instead of raylib
# (patch 0106, findings/38): the picture goes to the window through a
# Vulkan swapchain (src/host/vk_presenter.cpp), with SDL's 2D renderer as
# the fallback where Vulkan does not work. Downloads SDL3 (zlib licence)
# into the build folder at configure time.
set(PS2X_HOST_SDL3 ON CACHE BOOL "" FORCE)

# Our PS2Recomp fixes (patches/ps2recomp/, each with a header: what broke,
# why, the fix, how it was found). Applied here, in order: the submodule
# stays at the pinned commit and nobody has to apply anything by hand.
#
# A stamp file in the submodule records the SHA-256 of the patch set last
# applied. When the set changes (a patch added, edited, merged or renamed),
# the submodule's files are reset to the pinned commit and every patch is
# applied again; files that come out the same keep their old times. (Checking each patch alone, as before, failed when a new
# patch changed the same lines as an older one, or replaced it.)
# Do not keep work in thirdparty/PS2Recomp itself: a reset removes it. Make
# it a patch (AGENTS.md s.5). To undo all patches by hand:
#   git -C thirdparty/PS2Recomp checkout . && git -C thirdparty/PS2Recomp clean -fd
find_package(Git REQUIRED)
set(BEN10_PS2RECOMP_DIR "${CMAKE_SOURCE_DIR}/thirdparty/PS2Recomp")
set(BEN10_PATCH_STAMP "${BEN10_PS2RECOMP_DIR}/.ben10_patches_applied")
file(GLOB BEN10_PS2RECOMP_PATCHES "${CMAKE_SOURCE_DIR}/patches/ps2recomp/*.patch")
list(SORT BEN10_PS2RECOMP_PATCHES)
set(BEN10_PATCH_SET "")
foreach(BEN10_PATCH IN LISTS BEN10_PS2RECOMP_PATCHES)
    get_filename_component(BEN10_PATCH_NAME "${BEN10_PATCH}" NAME)
    file(SHA256 "${BEN10_PATCH}" BEN10_PATCH_HASH)
    string(APPEND BEN10_PATCH_SET "${BEN10_PATCH_NAME} ${BEN10_PATCH_HASH}\n")
endforeach()
string(SHA256 BEN10_PATCH_SET_HASH "${BEN10_PATCH_SET}")
set(BEN10_PATCH_STAMP_VALUE "")
if(EXISTS "${BEN10_PATCH_STAMP}")
    file(READ "${BEN10_PATCH_STAMP}" BEN10_PATCH_STAMP_VALUE)
    string(STRIP "${BEN10_PATCH_STAMP_VALUE}" BEN10_PATCH_STAMP_VALUE)
endif()
if(NOT BEN10_PATCH_STAMP_VALUE STREQUAL BEN10_PATCH_SET_HASH)
    message(STATUS "PS2Recomp: patch set changed, resetting the submodule's files and applying the patches")
    # The files the previous patch set produced, kept aside with their
    # modification times (file(COPY) keeps them): a file the new set
    # produces byte for byte the same gets its old time back below, so the
    # build compiles again only what the patch change really touched, not
    # the whole runtime and every generated file that includes its headers
    # (findings/58).
    set(BEN10_PATCHED_BACKUP "${CMAKE_BINARY_DIR}/ps2recomp-patched-files")
    file(REMOVE_RECURSE "${BEN10_PATCHED_BACKUP}")
    execute_process(COMMAND "${GIT_EXECUTABLE}" status --porcelain --untracked-files=all
        WORKING_DIRECTORY "${BEN10_PS2RECOMP_DIR}" OUTPUT_VARIABLE BEN10_PATCHED_STATUS)
    string(REPLACE "\n" ";" BEN10_PATCHED_STATUS "${BEN10_PATCHED_STATUS}")
    set(BEN10_PATCHED_FILES "")
    foreach(BEN10_STATUS_LINE IN LISTS BEN10_PATCHED_STATUS)
        string(LENGTH "${BEN10_STATUS_LINE}" BEN10_STATUS_LENGTH)
        if(BEN10_STATUS_LENGTH GREATER 3)
            string(SUBSTRING "${BEN10_STATUS_LINE}" 3 -1 BEN10_PATCHED_FILE)
            if(EXISTS "${BEN10_PS2RECOMP_DIR}/${BEN10_PATCHED_FILE}" AND NOT IS_DIRECTORY "${BEN10_PS2RECOMP_DIR}/${BEN10_PATCHED_FILE}"
               AND NOT BEN10_PATCHED_FILE STREQUAL ".ben10_patches_applied")
                get_filename_component(BEN10_PATCHED_SUBDIR "${BEN10_PATCHED_FILE}" DIRECTORY)
                file(COPY "${BEN10_PS2RECOMP_DIR}/${BEN10_PATCHED_FILE}" DESTINATION "${BEN10_PATCHED_BACKUP}/${BEN10_PATCHED_SUBDIR}")
                list(APPEND BEN10_PATCHED_FILES "${BEN10_PATCHED_FILE}")
            endif()
        endif()
    endforeach()
    execute_process(COMMAND "${GIT_EXECUTABLE}" checkout -- .
        WORKING_DIRECTORY "${BEN10_PS2RECOMP_DIR}" RESULT_VARIABLE BEN10_RESET_RESULT)
    execute_process(COMMAND "${GIT_EXECUTABLE}" clean -fdq
        WORKING_DIRECTORY "${BEN10_PS2RECOMP_DIR}")
    if(NOT BEN10_RESET_RESULT EQUAL 0)
        message(FATAL_ERROR "Could not reset thirdparty/PS2Recomp. Is the submodule there? (git submodule update --init)")
    endif()
    foreach(BEN10_PATCH IN LISTS BEN10_PS2RECOMP_PATCHES)
        get_filename_component(BEN10_PATCH_NAME "${BEN10_PATCH}" NAME)
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" apply "${BEN10_PATCH}"
            WORKING_DIRECTORY "${BEN10_PS2RECOMP_DIR}"
            RESULT_VARIABLE BEN10_PATCH_RESULT ERROR_VARIABLE BEN10_PATCH_ERROR)
        if(NOT BEN10_PATCH_RESULT EQUAL 0)
            message(FATAL_ERROR "Patch ${BEN10_PATCH_NAME} did not apply: ${BEN10_PATCH_ERROR}\n"
                "Is the submodule at the right commit? (git submodule update --init)")
        endif()
        message(STATUS "PS2Recomp: applied ${BEN10_PATCH_NAME}")
    endforeach()
    set(BEN10_PATCHED_KEPT 0)
    foreach(BEN10_PATCHED_FILE IN LISTS BEN10_PATCHED_FILES)
        set(BEN10_NEW "${BEN10_PS2RECOMP_DIR}/${BEN10_PATCHED_FILE}")
        set(BEN10_OLD "${BEN10_PATCHED_BACKUP}/${BEN10_PATCHED_FILE}")
        if(EXISTS "${BEN10_NEW}")
            file(SHA256 "${BEN10_NEW}" BEN10_NEW_HASH)
            file(SHA256 "${BEN10_OLD}" BEN10_OLD_HASH)
            if(BEN10_NEW_HASH STREQUAL BEN10_OLD_HASH)
                get_filename_component(BEN10_PATCHED_SUBDIR "${BEN10_PATCHED_FILE}" DIRECTORY)
                file(COPY "${BEN10_OLD}" DESTINATION "${BEN10_PS2RECOMP_DIR}/${BEN10_PATCHED_SUBDIR}")
                math(EXPR BEN10_PATCHED_KEPT "${BEN10_PATCHED_KEPT} + 1")
            endif()
        endif()
    endforeach()
    list(LENGTH BEN10_PATCHED_FILES BEN10_PATCHED_COUNT)
    if(BEN10_PATCHED_COUNT GREATER 0)
        message(STATUS "PS2Recomp: ${BEN10_PATCHED_KEPT} of ${BEN10_PATCHED_COUNT} patched files unchanged, their times kept")
    endif()
    file(REMOVE_RECURSE "${BEN10_PATCHED_BACKUP}")
    file(WRITE "${BEN10_PATCH_STAMP}" "${BEN10_PATCH_SET_HASH}\n")
endif()

add_subdirectory(thirdparty/PS2Recomp)

# Optimise the runtime and the IOP library even in -O0 builds.
# The presets build the ~20 thousand generated files at -O0 so they compile
# in minutes. The runtime and the IOP code, though, do per-byte and
# per-cycle work: at -O0 one IOP disc read spent nearly all the run time in
# a per-byte ownership check (IopMemory::ownsRamRange), so a guest frame
# took many seconds and the boot looked frozen (findings/15 s.12).
# GCC/Clang only: with MSVC, /O2 cannot be combined with the Debug /RTC1
# flags; not done there yet.
if(NOT MSVC)
    foreach(BEN10_FAST_TARGET ps2_runtime ps2_iop)
        if(TARGET ${BEN10_FAST_TARGET})
            # -g keeps them debuggable: the boot work reads the EE
            # scheduler's thread table with gdb (findings/15 s.14).
            target_compile_options(${BEN10_FAST_TARGET} PRIVATE -O2 -g)
        endif()
    endforeach()
endif()

# ---------------------------------------------------------------------------
# The port's SPU2 model (decision D18 step 1, findings/23)
# ---------------------------------------------------------------------------
# The sound chip as the port's own code. No dependency on the runtime, so the
# tests can use it without the game.
add_library(ben10_spu2 STATIC
    "${CMAKE_SOURCE_DIR}/src/audio/spu2/spu2_model.cpp"
    "${CMAKE_SOURCE_DIR}/src/audio/spu2/spu2_gauss.cpp")
target_include_directories(ben10_spu2 PUBLIC "${CMAKE_SOURCE_DIR}/src")
target_compile_features(ben10_spu2 PUBLIC cxx_std_20)
if(NOT MSVC)
    target_compile_options(ben10_spu2 PRIVATE -O2 -g)
endif()

# ---------------------------------------------------------------------------
# Translated VU1 code (decision D14, findings/21)
# ---------------------------------------------------------------------------
# The port's own VU model (src/vu/core/, findings/21 s.35, D17 step 8):
# the VU units of the runtime hand their programs to it
# (vu/core/vu_core_runner.h). Optimised in every build, like the runtime.
if(TARGET ps2_runtime)
    add_library(ben10_vu_core STATIC
        "${CMAKE_SOURCE_DIR}/src/vu/core/vu_core.cpp"
        "${CMAKE_SOURCE_DIR}/src/vu/core/vu_core_runner.cpp")
    target_include_directories(ben10_vu_core PUBLIC "${CMAKE_SOURCE_DIR}/src")
    target_link_libraries(ben10_vu_core PUBLIC ps2_runtime)
    if(NOT MSVC)
        target_compile_options(ben10_vu_core PRIVATE -O2 -g)
    endif()
endif()

# tools/vu1_translate reads the VU microprograms from the game's ELF and
# writes one C++ function per instruction pair into generated/vu1/ (the
# game's code: never versioned). ben10_vu1_native compiles them with the
# resolver that hands them to the port's VU model (src/vu/vu1_native.h).
set(BEN10_GAME_ELF "${CMAKE_SOURCE_DIR}/game/SLUS_216.61")
set(BEN10_VU1_GENERATED_DIR "${CMAKE_SOURCE_DIR}/generated/vu1")
if(TARGET ps2_runtime AND EXISTS "${BEN10_GAME_ELF}")
    add_executable(ben10_vu1_translate EXCLUDE_FROM_ALL tools/vu1_translate/vu1_translate.cpp)
    target_link_libraries(ben10_vu1_translate PRIVATE ben10_vu_core ps2_runtime)

    set(BEN10_VU1_GENERATED_SOURCES "${BEN10_VU1_GENERATED_DIR}/vu1_native_index.cpp"
        "${BEN10_VU1_GENERATED_DIR}/vu0_programs.cpp")
    # 32 files of pairs and 32 of blocks (findings/21 s.24), as kFileCount
    # in tools/vu1_translate/vu1_translate.cpp.
    foreach(BEN10_VU1_FILE RANGE 0 31)
        list(APPEND BEN10_VU1_GENERATED_SOURCES "${BEN10_VU1_GENERATED_DIR}/vu1_native_${BEN10_VU1_FILE}.cpp")
        list(APPEND BEN10_VU1_GENERATED_SOURCES "${BEN10_VU1_GENERATED_DIR}/vu1_native_blocks_${BEN10_VU1_FILE}.cpp")
    endforeach()
    add_custom_command(
        OUTPUT ${BEN10_VU1_GENERATED_SOURCES}
        COMMAND $<TARGET_FILE:ben10_vu1_translate> "${BEN10_GAME_ELF}" "${BEN10_VU1_GENERATED_DIR}"
        DEPENDS ben10_vu1_translate "${BEN10_GAME_ELF}"
        COMMENT "Translating the VU microprograms of game/SLUS_216.61 into generated/vu1/"
        VERBATIM)

    add_library(ben10_vu1_native STATIC
        ${BEN10_VU1_GENERATED_SOURCES}
        "${CMAKE_SOURCE_DIR}/src/vu/vu1_native_resolver.cpp")
    target_include_directories(ben10_vu1_native PUBLIC "${CMAKE_SOURCE_DIR}/src")
    target_link_libraries(ben10_vu1_native PUBLIC ben10_vu_core ps2_runtime)
    # Each translated file is heavy to optimise, and Ninja would otherwise
    # compile one per hardware thread at once: cap how many run together by
    # the machine's memory (BEN10_VU1_COMPILE_JOBS overrides; Ninja only).
    # Budget per file: 3 GB with MSVC, 1 GB with GCC/Clang (measured 0.7 GB
    # with GCC 13; findings/21 s.6).
    cmake_host_system_information(RESULT BEN10_HOST_MEMORY_MB QUERY TOTAL_PHYSICAL_MEMORY)
    if(MSVC)
        set(BEN10_VU1_FILE_BUDGET_MB 3072)
    else()
        set(BEN10_VU1_FILE_BUDGET_MB 1024)
    endif()
    math(EXPR BEN10_VU1_JOBS_DEFAULT "${BEN10_HOST_MEMORY_MB} / 2 / ${BEN10_VU1_FILE_BUDGET_MB}")
    if(BEN10_VU1_JOBS_DEFAULT LESS 1)
        set(BEN10_VU1_JOBS_DEFAULT 1)
    endif()
    set(BEN10_VU1_COMPILE_JOBS "${BEN10_VU1_JOBS_DEFAULT}" CACHE STRING
        "How many translated VU1 files may compile at once (default: half the RAM / budget per file)")
    set_property(GLOBAL APPEND PROPERTY JOB_POOLS ben10_vu1_compile=${BEN10_VU1_COMPILE_JOBS})
    set_property(TARGET ben10_vu1_native PROPERTY JOB_POOL_COMPILE ben10_vu1_compile)
    message(STATUS "Translated VU1 code: at most ${BEN10_VU1_COMPILE_JOBS} files compile at once (${BEN10_HOST_MEMORY_MB} MB RAM)")
    # No stack-protector cookies or CET branch markers in the translated
    # code: about 3% of its cost (findings/21 s.25). It is generated from the
    # game's VU programs and only has fixed-size local arrays and no outside
    # input; the rest of the port keeps the compiler's defaults.
    if(MSVC)
        target_compile_options(ben10_vu1_native PRIVATE /bigobj /GS-)
    else()
        # Optimised in every build, like the runtime (each pair's step must
        # be inlined and folded to be worth having).
        target_compile_options(ben10_vu1_native PRIVATE -O2 -g -fno-stack-protector -fcf-protection=none)
    endif()
endif()

# Offline replay of captured VU1 workloads (tools/vu1_replay, findings/20).
# Not part of "build all": build it with --target ben10_vu1_replay.
# --native runs them with the translated VU1 code (findings/21).
if(TARGET ps2_runtime)
    add_executable(ben10_vu1_replay EXCLUDE_FROM_ALL tools/vu1_replay/vu1_replay.cpp)
    target_link_libraries(ben10_vu1_replay PRIVATE ps2_runtime)
    if(TARGET ben10_vu1_native)
        target_link_libraries(ben10_vu1_replay PRIVATE ben10_vu1_native)
        target_compile_definitions(ben10_vu1_replay PRIVATE BEN10_HAVE_VU1_NATIVE=1)
    endif()
    # Random workloads for it: stores to a packet while PATH1 sends it
    # (findings/68). Same rule: --target ben10_xgkick_cases.
    add_executable(ben10_xgkick_cases EXCLUDE_FROM_ALL tools/vu1_replay/xgkick_cases.cpp)
    target_link_libraries(ben10_xgkick_cases PRIVATE ps2_runtime)
endif()

# Offline replay of recorded GS command streams (tools/gs_replay,
# findings/20 s.21): checks that GS backend changes draw the same thing,
# and times them on the same work. Not part of "build all": build it with
# --target ben10_gs_replay.
if(TARGET ps2_runtime)
    add_executable(ben10_gs_replay EXCLUDE_FROM_ALL
        tools/gs_replay/gs_replay.cpp
        src/gs/gs_async_backend.cpp
        src/gs/gs_record.cpp)
    target_include_directories(ben10_gs_replay PRIVATE "${CMAKE_SOURCE_DIR}/src/gs")
    target_link_libraries(ben10_gs_replay PRIVATE ps2_runtime)
    # Synthetic recordings with random draws (findings/20 s.24).
    add_executable(ben10_gs_synth EXCLUDE_FROM_ALL tools/gs_replay/gs_synth.cpp)
    target_include_directories(ben10_gs_synth PRIVATE "${CMAKE_SOURCE_DIR}/src/gs")
    target_link_libraries(ben10_gs_synth PRIVATE ps2_runtime)
endif()

# PS2Recomp also defines the generic ps2EntryRunner executable (no game).
# We do not use it: it stays out of "build all".
if(TARGET ps2EntryRunner)
    set_target_properties(ps2EntryRunner PROPERTIES EXCLUDE_FROM_ALL ON)
endif()

# ---------------------------------------------------------------------------
# Codegen: game ELF -> C++
# ---------------------------------------------------------------------------
add_custom_target(ben10_codegen
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_SOURCE_DIR}/generated/default"
    COMMAND $<TARGET_FILE:ps2_recomp> "${CMAKE_SOURCE_DIR}/ben10_poe.toml"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    DEPENDS ps2_recomp
    COMMENT "Recompiling game/SLUS_216.61 into generated/default/"
    VERBATIM)

# ---------------------------------------------------------------------------
# paraLLEl-GS: the GS on the GPU through Vulkan (decision D4, findings/27)
# ---------------------------------------------------------------------------
# On by default (decision D4 step 4, findings/31 s.6): the game draws with
# paraLLEl-GS and falls back to the CPU GS when no Vulkan device works
# (BEN10_GS_GPU=cpu chooses the CPU GS). -DBEN10_PARALLEL_GS=OFF builds the
# CPU GS alone, without downloading anything. With the option on,
# configure downloads paraLLEl-GS (LGPL-3.0+, Arntzen Software AS) and the
# parts of Granite (its Vulkan layer, MIT) a standalone build needs, each
# pinned to a commit, into the build folder (never into the repository),
# and src/gs/pgs_mirror.cpp feeds it the game's GIF data.
# The shaders come precompiled with paraLLEl-GS (gs/shaders/slangmosh.hpp):
# no shader compiler is needed. A Vulkan 1.3 driver is needed at run time.
option(BEN10_PARALLEL_GS "Build paraLLEl-GS (Vulkan GS), the default GS when a Vulkan device works (D4, findings/31)" ON)
if(BEN10_PARALLEL_GS)
    include(FetchContent)
    # paraLLEl-GS itself, without its submodules: only two of Granite's 18
    # submodules are needed, fetched below into the paths it expects.
    FetchContent_Declare(parallel_gs
        GIT_REPOSITORY https://github.com/Arntzen-Software/parallel-gs.git
        GIT_TAG        cc6184af7e0c03da603045ca371ffa5dae9b0655
        GIT_SUBMODULES ""
        SOURCE_SUBDIR  no-cmake-here) # populate only; added by hand below
    FetchContent_MakeAvailable(parallel_gs)
    # Granite at the commit paraLLEl-GS records for its submodule.
    set(BEN10_GRANITE_COMMIT 16e7395f6a4858c1783dbf6f521f90b9d5f82ac5)
    set(BEN10_GRANITE_DIR "${parallel_gs_SOURCE_DIR}/Granite")
    set(BEN10_GRANITE_STAMP "${BEN10_GRANITE_DIR}/.ben10_patches_applied")
    # A download at another commit still has our patches (below) in it. They
    # are taken out first: FetchContent would stash them and stop when they
    # do not fit the new commit ("Failed to unstash changes").
    if(EXISTS "${BEN10_GRANITE_DIR}/.git")
        execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse HEAD
            WORKING_DIRECTORY "${BEN10_GRANITE_DIR}" OUTPUT_VARIABLE BEN10_GRANITE_HEAD
            OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        if(BEN10_GRANITE_HEAD AND NOT BEN10_GRANITE_HEAD STREQUAL BEN10_GRANITE_COMMIT)
            execute_process(COMMAND "${GIT_EXECUTABLE}" checkout -- . WORKING_DIRECTORY "${BEN10_GRANITE_DIR}")
            file(REMOVE "${BEN10_GRANITE_STAMP}")
        endif()
    endif()
    FetchContent_Declare(pgs_granite
        GIT_REPOSITORY https://github.com/Themaister/Granite.git
        GIT_TAG        ${BEN10_GRANITE_COMMIT}
        GIT_SUBMODULES ""
        SOURCE_DIR     "${parallel_gs_SOURCE_DIR}/Granite"
        SOURCE_SUBDIR  no-cmake-here)
    FetchContent_MakeAvailable(pgs_granite)
    # Our Granite fixes (patches/granite/, findings/75), applied to the
    # download. As with PS2Recomp above, a stamp holds the SHA-256 of the set
    # last applied; when the set changes, the files are reset and patched
    # again. The stamp is in Granite's folder: a new download has none.
    file(GLOB BEN10_GRANITE_PATCHES "${CMAKE_SOURCE_DIR}/patches/granite/*.patch")
    list(SORT BEN10_GRANITE_PATCHES)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${BEN10_GRANITE_PATCHES})
    # The commit is part of the set: with another one the download changes.
    set(BEN10_GRANITE_SET "")
    execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse HEAD
        WORKING_DIRECTORY "${BEN10_GRANITE_DIR}" OUTPUT_VARIABLE BEN10_GRANITE_SET)
    foreach(BEN10_PATCH IN LISTS BEN10_GRANITE_PATCHES)
        get_filename_component(BEN10_PATCH_NAME "${BEN10_PATCH}" NAME)
        file(SHA256 "${BEN10_PATCH}" BEN10_PATCH_HASH)
        string(APPEND BEN10_GRANITE_SET "${BEN10_PATCH_NAME} ${BEN10_PATCH_HASH}\n")
    endforeach()
    string(SHA256 BEN10_GRANITE_SET_HASH "${BEN10_GRANITE_SET}")
    set(BEN10_GRANITE_STAMP_VALUE "")
    if(EXISTS "${BEN10_GRANITE_STAMP}")
        file(READ "${BEN10_GRANITE_STAMP}" BEN10_GRANITE_STAMP_VALUE)
        string(STRIP "${BEN10_GRANITE_STAMP_VALUE}" BEN10_GRANITE_STAMP_VALUE)
    endif()
    if(NOT BEN10_GRANITE_STAMP_VALUE STREQUAL BEN10_GRANITE_SET_HASH)
        # Granite lies inside paraLLEl-GS's own git folder: without its .git,
        # git would take the outer one, reset that, and skip the patches
        # without an error.
        execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --show-prefix
            WORKING_DIRECTORY "${BEN10_GRANITE_DIR}"
            RESULT_VARIABLE BEN10_GRANITE_RESULT OUTPUT_VARIABLE BEN10_GRANITE_PREFIX
            OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        if(NOT BEN10_GRANITE_RESULT EQUAL 0 OR NOT BEN10_GRANITE_PREFIX STREQUAL "")
            message(FATAL_ERROR "Granite's download in ${BEN10_GRANITE_DIR} is damaged. Delete the build folder's _deps and configure again.")
        endif()
        execute_process(COMMAND "${GIT_EXECUTABLE}" checkout -- .
            WORKING_DIRECTORY "${BEN10_GRANITE_DIR}" RESULT_VARIABLE BEN10_GRANITE_RESULT ERROR_VARIABLE BEN10_PATCH_ERROR)
        if(NOT BEN10_GRANITE_RESULT EQUAL 0)
            message(FATAL_ERROR "Could not reset Granite in ${BEN10_GRANITE_DIR}: ${BEN10_PATCH_ERROR}")
        endif()
        foreach(BEN10_PATCH IN LISTS BEN10_GRANITE_PATCHES)
            get_filename_component(BEN10_PATCH_NAME "${BEN10_PATCH}" NAME)
            execute_process(COMMAND "${GIT_EXECUTABLE}" apply "${BEN10_PATCH}"
                WORKING_DIRECTORY "${BEN10_GRANITE_DIR}"
                RESULT_VARIABLE BEN10_GRANITE_RESULT ERROR_VARIABLE BEN10_PATCH_ERROR)
            if(NOT BEN10_GRANITE_RESULT EQUAL 0)
                message(FATAL_ERROR "Patch ${BEN10_PATCH_NAME} did not apply to Granite: ${BEN10_PATCH_ERROR}")
            endif()
            message(STATUS "Granite: applied ${BEN10_PATCH_NAME}")
        endforeach()
        file(WRITE "${BEN10_GRANITE_STAMP}" "${BEN10_GRANITE_SET_HASH}\n")
    endif()
    # Granite's Vulkan loader and headers, at the commits Granite records.
    FetchContent_Declare(pgs_volk
        GIT_REPOSITORY https://github.com/zeux/volk.git
        GIT_TAG        47cddf7ed97b94118a08aacb548a411188e016cc
        SOURCE_DIR     "${parallel_gs_SOURCE_DIR}/Granite/third_party/volk"
        SOURCE_SUBDIR  no-cmake-here)
    FetchContent_Declare(pgs_vulkan_headers
        GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers.git
        GIT_TAG        11d6898377797e07dbd543aaaa367e4465074597
        SOURCE_DIR     "${parallel_gs_SOURCE_DIR}/Granite/third_party/khronos/vulkan-headers"
        SOURCE_SUBDIR  no-cmake-here)
    FetchContent_MakeAvailable(pgs_volk pgs_vulkan_headers)

    # A library build: no window system, no runtime shader compiler.
    set(PARALLEL_GS_STANDALONE ON CACHE BOOL "" FORCE)
    # paraLLEl-GS picks the static C runtime when none is set; the game uses
    # the DLL one (CMake's default), and the two cannot be linked together.
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
    add_subdirectory("${parallel_gs_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/parallel-gs" EXCLUDE_FROM_ALL)

    # The native renderer's shaders (decision D19, src/gs/native/shaders)
    # are GLSL compiled to SPIR-V at build time by glslang's command-line
    # compiler, fetched and built below (no Vulkan SDK needed; glslang's
    # build needs Python, already a prerequisite). Only the compiler is
    # built: no tests, no HLSL, no optimiser. Without Python the native renderer is left out (BEN10_GS_GPU=native
    # then logs that it is not built) and the rest builds as before.
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        set(BEN10_NATIVE_RENDERER ON)
    else()
        set(BEN10_NATIVE_RENDERER OFF)
        message(WARNING "Python 3 not found: the native renderer (BEN10_GS_GPU=native) is not built; install Python 3 and configure again to build it")
    endif()
endif()
if(BEN10_PARALLEL_GS AND BEN10_NATIVE_RENDERER)
    set(GLSLANG_TESTS OFF CACHE BOOL "" FORCE)
    set(GLSLANG_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
    set(ENABLE_HLSL OFF CACHE BOOL "" FORCE)
    set(ENABLE_OPT OFF CACHE BOOL "" FORCE)
    set(BUILD_EXTERNAL OFF CACHE BOOL "" FORCE)
    set(ENABLE_GLSLANG_BINARIES ON CACHE BOOL "" FORCE)
    set(ENABLE_SPVREMAPPER OFF CACHE BOOL "" FORCE)
    set(ENABLE_PCH OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(ben10_glslang
        GIT_REPOSITORY https://github.com/KhronosGroup/glslang.git
        GIT_TAG        d1af4663be4afac702c852479b233a93272165b9 # 16.7.0
        SOURCE_SUBDIR  no-cmake-here) # populate only; added below without "build all"
    FetchContent_MakeAvailable(ben10_glslang)
    add_subdirectory("${ben10_glslang_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/glslang" EXCLUDE_FROM_ALL)
endif()

# ---------------------------------------------------------------------------
# The game
# ---------------------------------------------------------------------------
file(GLOB BEN10_GENERATED_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/generated/default/*.cpp")

if(BEN10_BUILD_GAME AND BEN10_GENERATED_SOURCES)
    list(LENGTH BEN10_GENERATED_SOURCES BEN10_GENERATED_COUNT)
    message(STATUS "ben10_poe: ${BEN10_GENERATED_COUNT} generated files")

    # main() is PS2Recomp's runner: it loads the ELF, sets up the runtime and
    # calls the recompiled entry point. The port will have its own in src/
    # when it needs one (window, options, saves).
    file(GLOB_RECURSE BEN10_PORT_SOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/*.cpp")
    # The resolver is part of ben10_vu1_native (shared with the replay tool).
    list(FILTER BEN10_PORT_SOURCES EXCLUDE REGEX "/src/vu/vu1_native_resolver\\.cpp$")
    # The port's VU model is its own library (ben10_vu_core).
    list(FILTER BEN10_PORT_SOURCES EXCLUDE REGEX "/src/vu/core/")
    # The SPU2 model is its own library (ben10_spu2).
    list(FILTER BEN10_PORT_SOURCES EXCLUDE REGEX "/src/audio/spu2/")
    if(NOT TARGET ben10_vu1_native)
        list(FILTER BEN10_PORT_SOURCES EXCLUDE REGEX "/src/vu/vu1_native_install\\.cpp$")
    endif()
    # The paraLLEl-GS side (src/gs/pgs_*) is the ben10_pgs object library
    # below, built only with BEN10_PARALLEL_GS.
    list(FILTER BEN10_PORT_SOURCES EXCLUDE REGEX "/src/gs/pgs_[^/]*\\.cpp$")
    # The native renderer (src/gs/native, D19) and the window's Vulkan
    # presenter (src/host, findings/38) are the ben10_native library.
    list(FILTER BEN10_PORT_SOURCES EXCLUDE REGEX "/src/gs/native/")
    list(FILTER BEN10_PORT_SOURCES EXCLUDE REGEX "/src/host/")
    # The option list behind ben10_poe.ini and the PC Settings menu
    # (findings/41) is a library of its own: the game and ben10_native (the
    # menu) both use it.
    list(FILTER BEN10_PORT_SOURCES EXCLUDE REGEX "/src/settings/live_settings\\.cpp$")
    add_library(ben10_settings STATIC "${CMAKE_SOURCE_DIR}/src/settings/live_settings.cpp")
    target_include_directories(ben10_settings PUBLIC "${CMAKE_SOURCE_DIR}/src")

    add_executable(ben10_poe
        ${BEN10_GENERATED_SOURCES}
        ${BEN10_PORT_SOURCES}
        "${CMAKE_SOURCE_DIR}/thirdparty/PS2Recomp/ps2xRuntime/src/main.cpp")

    # The .exe's icon on Windows (src/ben10_poe.rc, assets/icons/game.ico).
    # Only with a resource compiler (rc.exe from the Visual Studio
    # environment, or MinGW's windres): without one the game builds as
    # before, without an icon.
    if(WIN32)
        include(CheckLanguage)
        check_language(RC)
        if(CMAKE_RC_COMPILER)
            enable_language(RC)
            target_sources(ben10_poe PRIVATE "${CMAKE_SOURCE_DIR}/src/ben10_poe.rc")
            # The icon's path is relative to the .rc file: its folder is an
            # include folder, where rc.exe and windres look for it.
            set_property(SOURCE "${CMAKE_SOURCE_DIR}/src/ben10_poe.rc" APPEND PROPERTY
                INCLUDE_DIRECTORIES "${CMAKE_SOURCE_DIR}/src")
            set_property(SOURCE "${CMAKE_SOURCE_DIR}/src/ben10_poe.rc" APPEND PROPERTY
                OBJECT_DEPENDS "${CMAKE_SOURCE_DIR}/assets/icons/game.ico")
        else()
            message(STATUS "No resource compiler: ben10_poe.exe gets no icon")
        endif()
    endif()

    target_include_directories(ben10_poe PRIVATE
        "${CMAKE_SOURCE_DIR}/generated/default"
        "${CMAKE_SOURCE_DIR}/src")
    target_link_libraries(ben10_poe PRIVATE ben10_vu_core ben10_spu2 ps2_runtime ben10_settings)
    # The version in the log and the window's title (src/diagnostics/
    # version.cpp): VERSION.txt and the source's commit at configure time,
    # given to that one file so that no other object changes with a commit.
    find_package(Git QUIET)
    set(BEN10_COMMIT "")
    if(GIT_FOUND)
        execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${CMAKE_SOURCE_DIR}" rev-parse --short HEAD
                        OUTPUT_VARIABLE BEN10_COMMIT OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    endif()
    set_property(SOURCE "${CMAKE_SOURCE_DIR}/src/diagnostics/version.cpp" APPEND PROPERTY COMPILE_DEFINITIONS
        "BEN10_VERSION_TEXT=\"${BEN10_VERSION}\"" "BEN10_COMMIT=\"${BEN10_COMMIT}\"")
    if(TARGET ben10_vu1_native)
        target_link_libraries(ben10_poe PRIVATE ben10_vu1_native)
    endif()
    if(BEN10_PARALLEL_GS)
        # The paraLLEl-GS side is a static library of its own, linking
        # paraLLEl-GS privately, so that Granite's include folders and
        # definitions reach only its own files and not the 21,000 generated
        # ones (whose flags, and so whose objects, stay the same with the
        # option on or off). The mirror file only registers a game override,
        # which nothing calls: the linker is told to keep it through one
        # symbol it defines (ben10_pgs_mirror_anchor).
        add_library(ben10_pgs STATIC
            "${CMAKE_SOURCE_DIR}/src/gs/pgs_device.cpp"
            "${CMAKE_SOURCE_DIR}/src/gs/pgs_mirror.cpp"
            "${CMAKE_SOURCE_DIR}/src/gs/pgs_view.cpp")
        target_include_directories(ben10_pgs PRIVATE "${CMAKE_SOURCE_DIR}/src")
        target_link_libraries(ben10_pgs PRIVATE parallel-gs ps2_runtime ben10_settings)
        target_link_libraries(ben10_poe PRIVATE ben10_pgs)

    endif()
    if(BEN10_PARALLEL_GS AND BEN10_NATIVE_RENDERER)
        # The native renderer (decision D19): the game's primitives drawn as
        # Vulkan triangles through Granite. Shaders compiled to SPIR-V
        # headers (C arrays) by glslang into the build folder.
        set(BEN10_NATIVE_SHADER_DIR "${CMAKE_SOURCE_DIR}/src/gs/native/shaders")
        set(BEN10_NATIVE_SHADER_OUT "${CMAKE_BINARY_DIR}/native_shaders")
        file(MAKE_DIRECTORY "${BEN10_NATIVE_SHADER_OUT}")
        set(BEN10_NATIVE_SHADER_HEADERS)
        # SMAA (findings/83): its shader and its two tables come with Granite.
        # The tables' files are a 64-byte header (magic, type, format, width,
        # height...) and the texels: written as C arrays.
        set(BEN10_SMAA_SHADER_DIR "${BEN10_GRANITE_DIR}/assets/shaders/post")
        set(BEN10_SMAA_TEXT "// Written by CMakeLists.txt from Granite's assets/textures/smaa.\n#pragma once\n#include <cstdint>\n")
        foreach(spec "area.gtx|Area|160|560|179200" "search.gtx|Search|64|16|1024")
            string(REPLACE "|" ";" parts "${spec}")
            list(GET parts 0 table_file)
            list(GET parts 1 table_name)
            list(GET parts 2 table_width)
            list(GET parts 3 table_height)
            list(GET parts 4 table_bytes)
            set(table_file "${BEN10_GRANITE_DIR}/assets/textures/smaa/${table_file}")
            file(SIZE "${table_file}" table_size)
            math(EXPR table_expected "${table_bytes} + 64")
            if(NOT table_size EQUAL table_expected)
                message(FATAL_ERROR "${table_file}: ${table_size} bytes, ${table_expected} expected")
            endif()
            file(READ "${table_file}" table_hex OFFSET 64 HEX)
            string(REPEAT "[0-9a-f]" 64 table_line)
            string(REGEX REPLACE "(${table_line})" "\\1\n" table_hex "${table_hex}")
            string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," table_hex "${table_hex}")
            string(APPEND BEN10_SMAA_TEXT
                "constexpr uint32_t kSmaa${table_name}Width = ${table_width}u, kSmaa${table_name}Height = ${table_height}u;\n"
                "constexpr uint8_t kSmaa${table_name}[${table_bytes}] = {${table_hex}};\n")
        endforeach()
        file(CONFIGURE OUTPUT "${BEN10_NATIVE_SHADER_OUT}/smaa_textures.h" CONTENT "${BEN10_SMAA_TEXT}" @ONLY)
        # name;source;variable;extra defines
        # name;source;variable;extra defines (sources in src/gs/native/shaders,
        # or src/host/shaders for the window's presenter)
        set(BEN10_HOST_SHADER_DIR "${CMAKE_SOURCE_DIR}/src/host/shaders")
        foreach(spec
                "prim_vert|prim.vert|kPrimVert|"
                "prim_frag|prim.frag|kPrimFrag|"
                "prim_frag_tex|prim.frag|kPrimFragTextured|-DTEXTURED"
                "present_vert|present.vert|kPresentVert|"
                "present_frag|present.frag|kPresentFrag|"
                "smaa_edges_vert|smaa.vert|kSmaaEdgesVert|-DSMAA_PASS=0"
                "smaa_edges_frag|smaa.frag|kSmaaEdgesFrag|-DSMAA_PASS=0"
                "smaa_weights_vert|smaa.vert|kSmaaWeightsVert|-DSMAA_PASS=1"
                "smaa_weights_frag|smaa.frag|kSmaaWeightsFrag|-DSMAA_PASS=1"
                "smaa_blend_vert|smaa.vert|kSmaaBlendVert|-DSMAA_PASS=2"
                "smaa_blend_frag|smaa.frag|kSmaaBlendFrag|-DSMAA_PASS=2"
                "blit_vert|host:blit.vert|kBlitVert|"
                "blit_frag|host:blit.frag|kBlitFrag|")
            string(REPLACE "|" ";" parts "${spec}")
            list(GET parts 0 out_name)
            list(GET parts 1 source)
            list(GET parts 2 variable)
            list(GET parts 3 defines)
            set(shader_dir "${BEN10_NATIVE_SHADER_DIR}")
            if(source MATCHES "^host:")
                string(SUBSTRING "${source}" 5 -1 source)
                set(shader_dir "${BEN10_HOST_SHADER_DIR}")
            endif()
            set(out_file "${BEN10_NATIVE_SHADER_OUT}/${out_name}.h")
            add_custom_command(OUTPUT "${out_file}"
                COMMAND $<TARGET_FILE:glslang-standalone> -V --target-env vulkan1.1
                        -I${BEN10_NATIVE_SHADER_DIR} -I${BEN10_SMAA_SHADER_DIR} ${defines} --vn ${variable}
                        -o "${out_file}" "${shader_dir}/${source}"
                DEPENDS glslang-standalone "${shader_dir}/${source}"
                        "${BEN10_NATIVE_SHADER_DIR}/prim_constants.glsl"
                        "${BEN10_NATIVE_SHADER_DIR}/smaa_common.glsl"
                COMMENT "SPIR-V: ${out_name}"
                VERBATIM)
            list(APPEND BEN10_NATIVE_SHADER_HEADERS "${out_file}")
        endforeach()
        add_custom_target(ben10_native_shaders DEPENDS ${BEN10_NATIVE_SHADER_HEADERS})
        add_library(ben10_native STATIC
            "${CMAKE_SOURCE_DIR}/src/host/vk_presenter.cpp"
            "${CMAKE_SOURCE_DIR}/src/gs/native/native_install.cpp"
            "${CMAKE_SOURCE_DIR}/src/gs/native/native_recorder.cpp"
            "${CMAKE_SOURCE_DIR}/src/gs/native/native_renderer.cpp")
        add_dependencies(ben10_native ben10_native_shaders)
        target_include_directories(ben10_native PRIVATE "${CMAKE_SOURCE_DIR}/src" "${BEN10_NATIVE_SHADER_OUT}")
        target_link_libraries(ben10_native PRIVATE granite-vulkan ps2_runtime ben10_settings)
        if(WIN32)
            # Granite's headers can bring in <windows.h>: without NOMINMAX
            # its min/max macros would break std::min and std::max here.
            target_compile_definitions(ben10_native PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        endif()
        # BEN10_GS_GPU=native is chosen in pgs_mirror.cpp's set-up.
        target_link_libraries(ben10_pgs PRIVATE ben10_native)
        target_compile_definitions(ben10_pgs PRIVATE BEN10_HAS_NATIVE_RENDERER=1)
    endif()
    if(BEN10_PARALLEL_GS)
        # gs_async_install.cpp leaves its band threads out with
        # BEN10_GS_GPU=gpu (findings/31); only this file gets the definition,
        # so the game's other sources keep their flags.
        set_source_files_properties("${CMAKE_SOURCE_DIR}/src/gs/gs_async_install.cpp"
            PROPERTIES COMPILE_DEFINITIONS BEN10_HAS_PARALLEL_GS=1)
        if(MSVC)
            target_link_options(ben10_poe PRIVATE "/INCLUDE:ben10_pgs_mirror_anchor")
        else()
            target_link_options(ben10_poe PRIVATE "-Wl,--undefined=ben10_pgs_mirror_anchor")
        endif()
        # Offline replay of a BEN10_GS_GPU=record recording into the CPU GS
        # and paraLLEl-GS, with comparisons (tools/pgs_compare, findings/30).
        # Not part of "build all": --target ben10_pgs_compare.
        add_executable(ben10_pgs_compare EXCLUDE_FROM_ALL tools/pgs_compare/pgs_compare.cpp)
        target_include_directories(ben10_pgs_compare PRIVATE "${CMAKE_SOURCE_DIR}/src")
        target_link_libraries(ben10_pgs_compare PRIVATE ben10_pgs ps2_runtime)
        if(TARGET ben10_native)
            target_link_libraries(ben10_pgs_compare PRIVATE ben10_native)
            target_compile_definitions(ben10_pgs_compare PRIVATE BEN10_HAS_NATIVE_RENDERER=1)
        endif()
    endif()

    # Like ps2EntryRunner: merges ~32 generated files per compilation unit and
    # precompiles the heavy headers. Without it, each of the ~20 thousand
    # files reprocesses the same headers.
    set_target_properties(ben10_poe PROPERTIES
        UNITY_BUILD ON
        UNITY_BUILD_BATCH_SIZE 32)
    target_precompile_headers(ben10_poe PRIVATE
        "${CMAKE_SOURCE_DIR}/thirdparty/PS2Recomp/ps2xRuntime/include/ps2_runtime_macros.h"
        "${CMAKE_SOURCE_DIR}/thirdparty/PS2Recomp/ps2xRuntime/include/ps2_runtime.h"
        "${CMAKE_SOURCE_DIR}/generated/default/ps2_recompiled_functions.h"
        "${CMAKE_SOURCE_DIR}/generated/default/ps2_recompiled_stubs.h"
        "${CMAKE_SOURCE_DIR}/thirdparty/PS2Recomp/ps2xRuntime/include/ps2_syscalls.h"
        "${CMAKE_SOURCE_DIR}/thirdparty/PS2Recomp/ps2xRuntime/include/ps2_stubs.h")

    # The sampling profiler, the crash report and the settings file include
    # <windows.h>, which clashes with raylib and the runtime's own Win32
    # declarations: compiled on their own.
    set_source_files_properties(
        "${CMAKE_SOURCE_DIR}/src/diagnostics/sample_profiler.cpp"
        "${CMAKE_SOURCE_DIR}/src/diagnostics/crash_report.cpp"
        "${CMAKE_SOURCE_DIR}/src/settings/settings_file.cpp" PROPERTIES
        SKIP_UNITY_BUILD_INCLUSION ON
        SKIP_PRECOMPILE_HEADERS ON)
    # The version file has definitions of its own: outside the unity batches
    # so that they reach it alone.
    set_source_files_properties("${CMAKE_SOURCE_DIR}/src/diagnostics/version.cpp" PROPERTIES
        SKIP_UNITY_BUILD_INCLUSION ON)

    if(MSVC)
        # Large generated functions exceed the COFF format's section limit.
        target_compile_options(ben10_poe PRIVATE /bigobj /FS)
        # A linker map (function name -> address) next to the executable, for
        # tools/perf/win_profile.py (the Release build has no debug symbols).
        target_link_options(ben10_poe PRIVATE "/MAP:$<TARGET_FILE_DIR:ben10_poe>/ben10_poe.map")
    endif()
elseif(BEN10_BUILD_GAME)
    message(STATUS "ben10_poe: generated/default/ is empty. Build the ben10_codegen target and configure again.")
endif()

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(BEN10_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
