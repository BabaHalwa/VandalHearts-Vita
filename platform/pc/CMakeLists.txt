# Vandal Hearts — native PC port build, the CMake twin of platform/pc/Makefile (same per-file
# flag groups, staging tree and mid-build data-segment generator; the Makefile is the reference).
# The matching-decomp build is separate. See docs/building.md, "How the port build works".

cmake_minimum_required(VERSION 3.16)
project(vandalhearts_pc C)

set(CMAKE_C_STANDARD 99)              # backend files are modern C; game files force -std=gnu89 per-source
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
    if(VITA)
        set(CMAKE_BUILD_TYPE RelWithDebInfo)
    else()
        set(CMAKE_BUILD_TYPE Debug)   # -g, matching the Makefile's default
    endif()
endif()

# Sanitizer flags, e.g. -DVH_SANITIZE="-fsanitize=bounds -fno-omit-frame-pointer" (the twin of
# `make ubsan`; 32-bit ASan stays in the Makefile). Applied to every compile, the link AND the
# generator's probe link (via VH_SAN) so its instrumented objects link.
set(VH_SANITIZE "" CACHE STRING "Sanitizer flags, e.g. -fsanitize=bounds -fno-omit-frame-pointer")
separate_arguments(VH_SAN_LIST NATIVE_COMMAND "${VH_SANITIZE}")

set(PC_DIR       ${CMAKE_CURRENT_SOURCE_DIR})
set(PROJECT_ROOT ${PC_DIR}/../..)
set(SRC_DIR      ${PROJECT_ROOT}/src)

# ---- REGION (mirrors the Makefile) ------------------------------------------------------------
# VH_REGION=us|jp selects the game-code tree; VH_UNIFIED_CORE=ON compiles this core for the
# unified binary. See docs/building.md, "The unified binary".
set(VH_REGION "us" CACHE STRING "Game region core: us or jp")
option(VH_UNIFIED_CORE "Compile for the unified binary (VH_UNIFIED: explicit bootstrap)" OFF)
option(VH_BLOB "Produce the prefix-renamed core_<region>.o instead of an executable" OFF)
option(VH_RUNTIME_DATA "Load original USA data and glyphs at startup" OFF)
option(VH_RUNTIME_FINAL_DATA "Load audited source-defined retail tables at startup" OFF)
option(VH_VITA_60FPS "Build the Vita battle camera presentation experiment" OFF)
option(VH_VITA_PUBLIC_BETA "Prepare the standalone v0.1.0-beta candidate" OFF)
option(VH_VITA_V020 "Package the Vita v0.2.0 release" OFF)
set(VH_V020_LIVEAREA_DIR "" CACHE PATH "Optional approved v0.2.0 LiveArea files")
set(VH_V020_PRIVATE_CARD_WAV "" CACHE FILEPATH "Private PCM for the separate v0.2.0 audio build")
if(VH_VITA_V020)
    set(VH_VITA_PUBLIC_BETA ON)
    set(VH_VITA_60FPS ON)
endif()
if(VH_VITA_60FPS AND (NOT VITA OR NOT VH_VITA_PUBLIC_BETA))
    message(FATAL_ERROR "VH_VITA_60FPS requires the Vita public beta build")
endif()
if(VH_VITA_PUBLIC_BETA)
    set(VH_RUNTIME_DATA ON)
    set(VH_RUNTIME_FINAL_DATA ON)
    add_compile_definitions(VH_VITA_PUBLIC_BETA)
endif()
set(VH_UNIFIED_CORES "" CACHE STRING "Final unified link: semicolon list of core_us.o;core_jp.o")
if(VH_RUNTIME_DATA)
    if(NOT VH_REGION STREQUAL "us" OR VH_UNIFIED_CORE OR VH_BLOB OR VH_UNIFIED_CORES)
        message(FATAL_ERROR "Runtime game data requires the standalone USA core")
    endif()
    add_compile_definitions(VH_RUNTIME_DATA)
endif()
if(VH_RUNTIME_FINAL_DATA)
    if(NOT VH_RUNTIME_DATA OR WIN32 OR APPLE)
        message(FATAL_ERROR "Final runtime data requires the USA runtime-data build and ELF")
    endif()
    add_compile_definitions(VH_RUNTIME_FINAL_DATA)
endif()
if(VITA AND (NOT VH_REGION STREQUAL "us" OR VH_UNIFIED_CORE OR VH_BLOB OR VH_UNIFIED_CORES))
    message(FATAL_ERROR "The Vita target supports the standalone US core")
endif()
if(VH_REGION STREQUAL "jp")
    set(GAME_ROOT ${PROJECT_ROOT}/jp)
    set(PSX_BASENAME SLPM_860.07)
    set(REGION_DEF VH_REGION_JP)
    set(GAME_DEFS "PERMUTER;PC_PORT;PC_FEAT;VH_REGION_JP")  # the JP core carries the full PC_FEAT set
else()
    set(GAME_ROOT ${PROJECT_ROOT})
    set(PSX_BASENAME SLUS_004.47)
    set(REGION_DEF VH_REGION_US)
    set(GAME_DEFS "PERMUTER;PC_PORT;PC_FEAT;VH_REGION_US")
endif()
set(GEN_DIR      ${CMAKE_BINARY_DIR}/datagen)     # generator's VH_BUILD_DIR (staging + work + output)
set(STAGE_DIR    ${GEN_DIR}/include_stage)
set(GEN_ASSET_DIR ${GEN_DIR}/generated_assets)
set(GEN_DATA_DIR ${GEN_DIR}/generated_sources)

set(VH_PSX_EXE "${GAME_ROOT}/${PSX_BASENAME}" CACHE FILEPATH "Original PS-X EXE of this region, used for generated data")
set(VH_KROM_SOURCE "${PROJECT_ROOT}/external/psy-q/3.6/PSYQ/BIN/KROMDAT.BIN" CACHE FILEPATH
    "PsyQ KROMDAT.BIN or a PS1 BIOS containing the same font data")

# Windows: force-include the MinGW compat shim (BSD u_char/u_short/... the PsyQ headers use) ahead of
# every TU, at directory scope so it precedes the per-source -std/-include options and reaches the
# backend files too. Linux/macOS never include it. See include/pc_win_compat.h.
if(WIN32)
    add_compile_options(-include ${PC_DIR}/include/pc_win_compat.h)
endif()

# ---- staging symlink tree (== the Makefile `stage:` target) -----------------------------------
# Shadows the real PsyQ headers with ours. Rebuilt at configure time; reconfigure if a project
# header is added/removed under ../../include.
file(MAKE_DIRECTORY ${STAGE_DIR})
file(GLOB _stage_hdrs "${PROJECT_ROOT}/include/*.h" "${PROJECT_ROOT}/include/*.inc")
foreach(_h ${_stage_hdrs})
    get_filename_component(_hn ${_h} NAME)
    file(CREATE_LINK ${_h} ${STAGE_DIR}/${_hn} SYMBOLIC)
endforeach()
if(VH_REGION STREQUAL "jp")
    # Shared-header rule: 11 headers stay the US gate-carrying copies staged above; the 4
    # genuinely different ones come from jp/include (field.h via the hand-merged region-jp
    # variant that keeps the US gate blocks). docs/building.md, "Region source selection".
    foreach(_rh audio.h card.h units.h)
        file(CREATE_LINK ${GAME_ROOT}/include/${_rh} ${STAGE_DIR}/${_rh} SYMBOLIC)
    endforeach()
    file(CREATE_LINK ${PC_DIR}/include/region-jp/field.h ${STAGE_DIR}/field.h SYMBOLIC)
endif()
file(CREATE_LINK ${PC_DIR}/include/PsyQ        ${STAGE_DIR}/PsyQ        SYMBOLIC)
file(CREATE_LINK ${PC_DIR}/include/types.h     ${STAGE_DIR}/types.h     SYMBOLIC)
file(CREATE_LINK ${PC_DIR}/include/inline_gte.h ${STAGE_DIR}/inline_gte.h SYMBOLIC)

# ---- external libs ----------------------------------------------------------------------------
find_package(Python3 REQUIRED COMPONENTS Interpreter)   # data-file + data-segment generators
# libgpu.c's threaded hi-res rasterizer (P1) uses pthreads. Threads::Threads resolves to -lpthread on
# Linux, winpthreads on MinGW (bundled as libwinpthread-1.dll), nothing on macOS -- so the link is
# correct on every target instead of relying on glibc>=2.34 folding libpthread into libc.
if(VITA)
    include("${VITASDK}/share/vita.cmake")
    option(VH_VITAGL "Use vitaGL primitive rendering" OFF)
    option(VH_VITA_RELEASE "Build the locally assembled Vita beta" OFF)
    if(VH_RUNTIME_DATA)
        set(VH_VITA_RELEASE ON)
    endif()
    if(VH_VITA_RELEASE)
        set(VH_VITA_DIAGNOSTICS ON)
        set(VH_VITA_HIRES_FAST ON)
        set(VH_VITA_WIDESCREEN ON)
        add_compile_definitions(VH_VITA_RELEASE)
    endif()
    option(VH_VITA_DIAGNOSTICS "Enable GXM hardware diagnostics by default" OFF)
    option(VH_VITA_HIRES_FAST "Build the experimental 2x GXM Fast renderer" OFF)
    option(VH_VITA_MULTICORE "Build the experimental Vita SPU worker candidate" OFF)
    option(VH_VITA_MULTICORE_V2 "Build the independent Vita multicore V2 candidate" OFF)
    option(VH_VITA_WIDESCREEN "Build the optimized Vita widescreen renderer" OFF)
    if(VH_VITA_WIDESCREEN)
        set(VH_VITA_MULTICORE_V2 ON)
    endif()
    if(VH_VITA_MULTICORE_V2)
        set(VH_VITA_MULTICORE ON)
    endif()
    if(VH_VITA_MULTICORE AND NOT VH_VITA_HIRES_FAST)
        message(FATAL_ERROR "VH_VITA_MULTICORE requires VH_VITA_HIRES_FAST")
    endif()
    if(VH_VITA_HIRES_FAST AND (NOT VH_VITA_DIAGNOSTICS OR VH_VITAGL))
        message(FATAL_ERROR "VH_VITA_HIRES_FAST requires direct GXM diagnostics")
    endif()
    if(VH_VITA_DIAGNOSTICS AND VH_VITAGL)
        message(FATAL_ERROR "The diagnostics candidate uses direct GXM")
    endif()
    if(VH_VITAGL)
        add_compile_definitions(VH_VITAGL)
        set(VH_PACKAGE VandalHearts-VitaGL)
        set(VH_TITLE_ID VHRT00007)
    elseif(VH_VITA_DIAGNOSTICS)
        add_compile_definitions(VH_VITA_DIAGNOSTICS VH_VITA_PLAYABLE_UV VH_VITA_FAST_GAMEPLAY)
        set(VH_PACKAGE VandalHearts-GXM-Fast)
        set(VH_TITLE_ID VHRT00019)
        if(VH_VITA_HIRES_FAST)
            add_compile_definitions(VH_VITA_HIRES_FAST)
            set(VH_PACKAGE VandalHearts-GXM-HiRes)
            set(VH_TITLE_ID VHRT00020)
            string(APPEND CMAKE_EXE_LINKER_FLAGS " -Wl,--wrap=sceGxmSetVertexStream")
        endif()
        if(VH_VITA_MULTICORE)
            add_compile_definitions(VH_SPU_ASYNC VH_XA_PREFETCH_WORKER)
            set(VH_PACKAGE VandalHearts-GXM-Multicore)
            set(VH_TITLE_ID VHRT00021)
        endif()
        if(VH_VITA_MULTICORE_V2)
            add_compile_definitions(VH_MULTICORE_V2)
            set(VH_PACKAGE VandalHearts-GXM-Multicore-V2)
            set(VH_TITLE_ID VHRT00022)
        endif()
        if(VH_VITA_WIDESCREEN)
            add_compile_definitions(VH_VITA_WIDESCREEN)
            set(VH_PACKAGE VandalHearts-GXM-FMV-Fix)
            set(VH_TITLE_ID VHRT00032)
        endif()
        option(VH_VITA_FAST_SPU "Use equivalent fast SPU interpolation and reverb arithmetic" ON)
        if(VH_VITA_FAST_SPU)
            add_compile_definitions(VH_VITA_FAST_SPU)
        endif()
    else()
        set(VH_PACKAGE VandalHearts-GXM-Next)
        set(VH_TITLE_ID VHRT00006)
    endif()
    if(VH_VITA_RELEASE)
        set(VH_PACKAGE VandalHearts)
        if(VH_RUNTIME_FINAL_DATA)
            set(VH_TITLE_ID VHRT00035)
            if(VH_VITA_60FPS)
                add_compile_definitions(VH_VITA_60FPS VH_VITA_RC1 VH_VITA_RC2)
                if(VH_VITA_V020)
                    add_compile_definitions(VH_PACKAGE_NAME="VandalHearts")
                    if(VH_V020_PRIVATE_CARD_WAV)
                        set(VH_PACKAGE VandalHearts-v0.2.0-Private-Audio)
                        set(VH_TITLE_ID VHRT00041)
                        set(VH_LIVEAREA_NAME "Vandal Hearts Private Audio")
                    endif()
                else()
                    add_compile_definitions(VH_PACKAGE_NAME="VandalHearts-v0.2.0-RC2")
                    set(VH_PACKAGE VandalHearts-v0.2.0-RC2)
                    set(VH_TITLE_ID VHRT00040)
                    set(VH_LIVEAREA_NAME "Vandal Hearts v0.2.0 RC2")
                endif()
                set(VH_LIVEAREA_VERSION "00.20")
                string(APPEND CMAKE_EXE_LINKER_FLAGS " -Wl,--wrap=sceGxmDisplayQueueAddEntry,--wrap=sceDisplaySetFrameBuf")
            elseif(VH_VITA_PUBLIC_BETA)
                add_compile_definitions(VH_PACKAGE_NAME="VandalHearts-Public-Beta")
            else()
                add_compile_definitions(VH_PACKAGE_NAME="VandalHearts-Distribution-Final")
            endif()
        elseif(VH_RUNTIME_DATA)
            set(VH_TITLE_ID VHRT00034)
            add_compile_definitions(VH_PACKAGE_NAME="VandalHearts-Distribution")
        else()
            set(VH_TITLE_ID VHRT00033)
            add_compile_definitions(VH_PACKAGE_NAME="VandalHearts-Beta")
        endif()
    else()
        add_compile_definitions(VH_PACKAGE_NAME="${VH_PACKAGE}")
    endif()
    if(NOT VH_VITAGL)
    string(APPEND CMAKE_EXE_LINKER_FLAGS
        " -Wl,--wrap=sceGxmCreateContext,--wrap=sceGxmColorSurfaceInit"
        ",--wrap=sceGxmShaderPatcherCreate,--wrap=sceGxmTextureInitLinear"
        ",--wrap=sceGxmSetVertexProgram,--wrap=sceGxmSetFragmentProgram,--wrap=sceGxmDraw,--wrap=sceGxmBeginScene,--wrap=sceGxmEndScene")
    endif()
    find_path(SDL2_INCLUDE_DIRS SDL2/SDL.h REQUIRED)
    find_library(VITA_SDL2_LIB SDL2 REQUIRED)
    # The SDK package .pc files may still point at /usr/local/vitasdk after relocation.
    # SDL2's GXM renderer and OpenAL both link statically against the Vita system stubs.
    set(VITA_SYSTEM_LIBS pthread SceGxm_stub SceDisplay_stub SceCtrl_stub SceAppMgr_stub
        SceAppUtil_stub SceAudio_stub SceAudioIn_stub SceSysmodule_stub SceIofilemgr_stub
        SceCommonDialog_stub SceTouch_stub SceHid_stub SceMotion_stub ScePower_stub
        SceProcessmgr_stub SceShaccCg_stub_weak)
    add_compile_definitions(SDL_MAIN_HANDLED AL_LIBTYPE_STATIC)
    if(VH_VITA_DIAGNOSTICS)
        list(APPEND VITA_SYSTEM_LIBS SceAvPlayer_stub)
        add_compile_definitions(VH_VITA_H264)
    endif()
    if(VH_VITA_HIRES_FAST)
        list(APPEND VITA_SYSTEM_LIBS SceSysmem_stub)
    endif()
    if(VH_VITAGL)
        list(PREPEND VITA_SYSTEM_LIBS vitaGL vitashark SceShaccCgExt taihen_stub mathneon stdc++ SceKernelDmacMgr_stub)
    endif()
else()
    find_package(SDL2 REQUIRED)
    if(NOT APPLE)
        find_package(OpenGL REQUIRED)
    endif()
    set(THREADS_PREFER_PTHREAD_FLAG ON)
    find_package(Threads REQUIRED)
endif()
find_library(OPENAL_LIB NAMES openal OpenAL32 REQUIRED)   # 'openal' on Linux, 'OpenAL32' on MinGW/Windows
if(NOT APPLE)
    find_path(OPENAL_INCLUDE_DIR AL/al.h REQUIRED)
else()
    # The SDK framework exposes headers as <OpenAL/al.h>; no Homebrew include path is needed.
    set(OPENAL_INCLUDE_DIR "")
endif()

# build_data_segment.py's own ValidatePsxExe() (region-aware md5 + size) now runs on every
# invocation, on every platform, so it is the single source of truth for a real, region-matching
# PS-X EXE. PSX_VALIDATION_DEP just names the exe file so the DEPENDS lists below stay unchanged.
set(PSX_VALIDATION_DEP ${VH_PSX_EXE})
if(VH_RUNTIME_DATA)
    unset(PSX_VALIDATION_DEP)
endif()
if(APPLE)
    # The data generator links outside CMake targets and needs a concrete SDL library path.
    find_library(SDL2_GEN_LIB NAMES SDL2 SDL2-2.0 REQUIRED)
endif()

# libwebp: standard HD-pack dependency (.webp is ~7x smaller than raw .hdi). -DVH_WEBP=OFF builds
# without it; the engine's `#ifdef VH_HD_WEBP` then loads only raw .hdi packs. Mirrors NO_WEBP.
if(VITA)
    set(VH_WEBP OFF)
    set(VH_HDVIDEO OFF)
else()
    option(VH_WEBP "libwebp HD-pack support (.webp replacements)" ON)
    option(VH_HDVIDEO "libav HD FMV support (.mp4 replacements)" ON)
endif()
if(VH_WEBP)
    find_library(WEBP_LIB NAMES webp REQUIRED)
    find_path(WEBP_INCLUDE_DIR webp/decode.h)
endif()

# libav (ffmpeg): standard HD-pack dependency (H.264 .mp4 movies replacing the STR FMVs).
# -DVH_HDVIDEO=OFF keeps the native MDEC path (engine `#ifdef VH_HD_VIDEO`). Mirrors NO_HDVIDEO.
if(VH_HDVIDEO)
    find_library(AVFORMAT_LIB NAMES avformat REQUIRED)
    find_library(AVCODEC_LIB  NAMES avcodec  REQUIRED)
    find_library(AVUTIL_LIB   NAMES avutil   REQUIRED)
    find_library(SWSCALE_LIB  NAMES swscale  REQUIRED)
    find_path(AVCODEC_INCLUDE_DIR libavcodec/avcodec.h)
endif()

# ---- source lists -----------------------------------------------------------------------------
if(NOT VH_UNIFIED_CORES)   # normal / blob modes; the unified-final link skips to the executable
# Inventory from the region's own tree; shared TUs (shared_tus.txt) always compile from the US
# tree so gated fixes land once; the rest from the region tree.
file(GLOB _game_inventory RELATIVE ${GAME_ROOT}/src CONFIGURE_DEPENDS
     ${GAME_ROOT}/src/*.c ${GAME_ROOT}/src/*/*.c)
set(GAME_SRCS "")
if(VH_REGION STREQUAL "jp")
    file(STRINGS ${PC_DIR}/shared_tus.txt _shared_tus REGEX "^[^#]")
    foreach(_rel ${_game_inventory})
        list(FIND _shared_tus "${_rel}" _shared_idx)
        if(_shared_idx GREATER -1)
            list(APPEND GAME_SRCS ${SRC_DIR}/${_rel})
        else()
            list(APPEND GAME_SRCS ${GAME_ROOT}/src/${_rel})
        endif()
    endforeach()
else()
    foreach(_rel ${_game_inventory})
        list(APPEND GAME_SRCS ${SRC_DIR}/${_rel})
    endforeach()
endif()
file(MAKE_DIRECTORY ${GEN_ASSET_DIR}/assets)
file(MAKE_DIRECTORY ${GEN_DATA_DIR})
set(PSX_INCLUDE_OUTPUTS
    ${GEN_ASSET_DIR}/assets/801009bc.inc
    ${GEN_ASSET_DIR}/assets/80100e9c.inc
    ${GEN_ASSET_DIR}/assets/801012e4.inc)
if(NOT VH_RUNTIME_DATA)
add_custom_command(
    OUTPUT ${PSX_INCLUDE_OUTPUTS}
    COMMAND ${Python3_EXECUTABLE} ${PC_DIR}/tools/gen_psx_includes.py
            ${VH_PSX_EXE} ${GEN_ASSET_DIR}/assets
    DEPENDS ${PC_DIR}/tools/gen_psx_includes.py ${PSX_VALIDATION_DEP}
    COMMENT "Generating build-local PS-X include assets"
    VERBATIM)
add_custom_target(vh_generated_assets DEPENDS ${PSX_INCLUDE_OUTPUTS})
endif()
if(APPLE)
    execute_process(
        COMMAND ${Python3_EXECUTABLE} ${PC_DIR}/tools/gen_apple_forward_decls.py
                ${SRC_DIR} ${STAGE_DIR}/apple_void_forward_decls.h
        COMMAND_ERROR_IS_FATAL ANY)
endif()

# Backend + hand-written data files, grouped by their Makefile compile profile.
set(BACKEND_PLAIN   pc_lang pc_lang_list pc_lang_font libcd libspu libkernel libgpu pc_raster pc_gpu_trace pc_hdpack libsn pc_bootstrap pc_xa pc_spu pc_mdec pc_kanji_font pc_overlay pc_saves pc_movie_subs pc_hdvideo)
if(VH_VITA_RELEASE)
    list(APPEND BACKEND_PLAIN pc_release_settings)
endif()
if(VH_REGION STREQUAL "jp")
    # Langpack is US-only by design; the JP core links the documented no-pack stubs instead.
    list(REMOVE_ITEM BACKEND_PLAIN pc_lang pc_lang_font)
    list(APPEND BACKEND_PLAIN pc_lang_stub)
endif()
set(DATA_PERM       pc_battle_data pc_unit_anim_data pc_sprite_box_quads pc_event_anim_data pc_evt_entities)
set(DATA_PLAIN      pc_spell_descriptions pc_item_descriptions pc_string_table)
if(VH_RUNTIME_DATA)
    list(REMOVE_ITEM BACKEND_PLAIN pc_kanji_font)
    list(APPEND BACKEND_PLAIN pc_retail pc_retail_tables)
    set(DATA_PERM "")
    set(DATA_PLAIN "")
endif()

# Warning policy (mirrors the Makefile's GAME_WARN/PORT_WARN -- see the comment there): the decompiled
# game source gets its known-benign 1996-C warning classes silenced; PORT code compiles -Wall -Wextra
# and must stay warning-clean, so a new warning there is signal.
set(GAME_WARN "-Wno-incompatible-pointer-types;-Wno-builtin-declaration-mismatch;-Wno-discarded-qualifiers;-Wno-pointer-to-int-cast;-Wno-int-to-pointer-cast;-Wno-int-conversion")
if(APPLE)
    set(GAME_WARN "-Wno-incompatible-pointer-types;-Wno-ignored-qualifiers;-Wno-pointer-to-int-cast;-Wno-int-to-pointer-cast;-Wno-int-conversion;-Wno-error=implicit-function-declaration")
endif()
set(PORT_WARN "-Wall;-Wextra;-Wno-unused-parameter;-Wno-missing-field-initializers")
if(APPLE)
    # Treat warnings in port-owned translation units as errors on the Mac responsibility path. OpenAL
    # framework deprecation is a known SDK-level warning until that backend is replaced, not a source defect.
    list(APPEND PORT_WARN "-Werror" "-Wno-deprecated-declarations" "-Wno-macro-redefined"
         "-Wno-incompatible-library-redeclaration")
endif()

# GENERATED game/BIOS-derived data files (gitignored): reconstruct copyrighted content (Konami UI
# text, PS1 BIOS kanji glyphs) from the user's own byte-exact executable + PsyQ KROMDAT.BIN, so
# the source tree ships none of it. Mirrors the Makefile's gen rules.
set(GENERATED_DATA_C pc_kanji_font pc_spell_descriptions pc_item_descriptions pc_evt_entities pc_string_table)
if(VH_REGION STREQUAL "jp" OR VH_VITA_RELEASE)
    # The JP core regenerates ALL reconstructions from SLPM_860.07 (the src/ copies are the US
    # originals). The Vita source kit likewise regenerates the USA tables.
    list(APPEND GENERATED_DATA_C pc_battle_data pc_unit_anim_data pc_sprite_box_quads pc_event_anim_data)
endif()
if(VH_RUNTIME_DATA)
    set(GENERATED_DATA_C "")
endif()
foreach(_g ${GENERATED_DATA_C})
    string(REPLACE "pc_" "" _base "${_g}")   # gen_<base>.py, e.g. pc_string_table -> gen_string_table.py
    set(_generated_source ${GEN_DATA_DIR}/${_g}.c)
    add_custom_command(
        OUTPUT ${_generated_source}
        COMMAND ${CMAKE_COMMAND} -E env "VH_PSX_EXE=${VH_PSX_EXE}"
                "VH_KROM_SOURCE=${VH_KROM_SOURCE}"
                "VH_GENERATED_OUT=${_generated_source}"
                "VH_REGION=${VH_REGION}" "VH_GAME_ROOT=${GAME_ROOT}"
                ${Python3_EXECUTABLE} ${PC_DIR}/tools/gen_${_base}.py
        DEPENDS ${PC_DIR}/tools/gen_${_base}.py ${PSX_VALIDATION_DEP} ${VH_KROM_SOURCE}
        WORKING_DIRECTORY ${PC_DIR}
        COMMENT "Generating build-local ${_g}.c (from the byte-exact binary / PsyQ KROMDAT)"
        VERBATIM)
    set_source_files_properties(${_generated_source} PROPERTIES GENERATED TRUE)
endforeach()

function(vh_source_path output stem)
    list(FIND GENERATED_DATA_C "${stem}" _generated_idx)
    if(_generated_idx GREATER -1)
        set(${output} "${GEN_DATA_DIR}/${stem}.c" PARENT_SCOPE)
    else()
        set(${output} "${PC_DIR}/src/${stem}.c" PARENT_SCOPE)
    endif()
endfunction()

set(ALL_OBJ_SRCS ${GAME_SRCS})
if(VITA)
    list(APPEND BACKEND_PLAIN pc_vita_gpu pc_vita_log)
    if(VH_VITA_MULTICORE)
        list(APPEND BACKEND_PLAIN pc_xa_prefetch)
    endif()
    if(VH_VITA_DIAGNOSTICS)
        list(APPEND BACKEND_PLAIN pc_vita_video)
    endif()
    if(VH_VITAGL)
        list(APPEND BACKEND_PLAIN pc_vitagl)
    endif()
endif()
foreach(_b ${BACKEND_PLAIN} libetc pc_diag pc_battle_speed libsnd libgte pc_gpu_window pc_balance ${DATA_PERM} ${DATA_PLAIN})
    vh_source_path(_source "${_b}")
    list(APPEND ALL_OBJ_SRCS ${_source})
endforeach()

# ---- OBJECT library: everything except the generated data segment -----------------------------
# An OBJECT library so the generator can be handed the real object paths ($<TARGET_OBJECTS:...>);
# CMake's object layout does not match the Makefile glob the generator used to assume.
add_library(vh_objs OBJECT ${ALL_OBJ_SRCS})
if(NOT VH_REGION STREQUAL "jp" AND NOT VH_RUNTIME_DATA)
    add_dependencies(vh_objs vh_generated_assets)
endif()
# Region identity for every port TU (mirrors the Makefile's PORT_WARN += REGION_DEF), plus the
# unified-core flag that compiles pc_bootstrap.c's bootstrap constructors out.
target_compile_definitions(vh_objs PRIVATE ${REGION_DEF})
target_compile_definitions(vh_objs PRIVATE VH_FRAME_PROFILE)
if(VITA)
    target_compile_definitions(vh_objs PRIVATE VH_VITA_GPU)
    # Game code reuses byte-addressed work buffers as typed PS1 structures.
    target_compile_options(vh_objs PRIVATE -fno-strict-aliasing)
endif()
if(VH_UNIFIED_CORE)
    target_compile_definitions(vh_objs PRIVATE VH_UNIFIED)
endif()

# Common include dirs for our own backend/data files.
target_include_directories(vh_objs PRIVATE ${PC_DIR}/include ${STAGE_DIR}
                           ${SDL2_INCLUDE_DIRS} ${OPENAL_INCLUDE_DIR})
if(VH_WEBP)   # pc_hdpack.c's HD-pack loader (#ifdef VH_HD_WEBP) uses <webp/decode.h>
    target_compile_definitions(vh_objs PRIVATE VH_HD_WEBP)
    target_include_directories(vh_objs PRIVATE ${WEBP_INCLUDE_DIR})
endif()
if(VH_HDVIDEO)   # pc_hdvideo.c's HD FMV decoder (#ifdef VH_HD_VIDEO) uses <libav*/…>
    target_compile_definitions(vh_objs PRIVATE VH_HD_VIDEO)
    target_include_directories(vh_objs PRIVATE ${AVCODEC_INCLUDE_DIR})
endif()
# Sanitizer flags apply to every object (additive with the per-source options below).
if(VH_SAN_LIST)
    target_compile_options(vh_objs PRIVATE ${VH_SAN_LIST})
endif()

# -- game sources (../../src/*.c): the GAME_C_FLAGS profile --------------------------------------
# Folded into one force-included prelude (cmake_game_prelude.h) rather than repeated -include
# flags. See docs/building.md, "Game-source compile flags".
foreach(_g ${GAME_SRCS})
    if(VH_REGION STREQUAL "jp")
        # jp/assets holds ALL its own .inc/.bin extractions (incl. the 14 same-named ones that
        # must NOT resolve to the US copies), so GAME_ROOT replaces GEN_ASSET_DIR+PROJECT_ROOT.
        set(_game_incdirs "${STAGE_DIR};${PC_DIR}/include;${GAME_ROOT}")
    else()
        set(_game_incdirs "${STAGE_DIR};${GEN_ASSET_DIR};${PC_DIR}/include;${PROJECT_ROOT}")
    endif()
    set_source_files_properties(${_g} PROPERTIES
        COMPILE_DEFINITIONS "${GAME_DEFS}"
        COMPILE_OPTIONS "-std=gnu89;-fno-builtin-csqrt;-include;${PC_DIR}/include/cmake_game_prelude.h;${GAME_WARN}"
        INCLUDE_DIRECTORIES "${_game_incdirs}")
endforeach()
if(APPLE)
    foreach(_g ${GAME_SRCS})
        set_property(SOURCE ${_g} APPEND PROPERTY COMPILE_OPTIONS "-fwritable-strings")
        get_filename_component(_apple_stem ${_g} NAME_WE)
        set_property(SOURCE ${_g} APPEND PROPERTY COMPILE_DEFINITIONS "VH_APPLE_TU_${_apple_stem}")
    endforeach()
endif()
# Always-on runtime-gated probes (Makefile: UNCONDITIONAL, self-gating at runtime).
set_property(SOURCE ${SRC_DIR}/ui/window.c ${SRC_DIR}/core/object.c ${SRC_DIR}/states/main_menu.c
             APPEND PROPERTY COMPILE_DEFINITIONS PC_DEBUG_UI_LOG)
# PC_DEBUG_PATH_STEP (src/battle/path_grids.c) is a diagnostic-only path probe, off by default:
# its remaining reports are benign map-boundary reads. Re-enable with a set_property(SOURCE ...
# APPEND PROPERTY COMPILE_DEFINITIONS PC_DEBUG_PATH_STEP) line here (mirrors the Makefile).

# -- backend files with special profiles --------------------------------------------------------
foreach(_e libetc pc_diag pc_battle_speed)   # pc_diag/pc_battle_speed: extracted from libetc.c, same profile
    set_source_files_properties(${PC_DIR}/src/${_e}.c PROPERTIES
        COMPILE_DEFINITIONS "PERMUTER"
        INCLUDE_DIRECTORIES "${PC_DIR}/include;${STAGE_DIR};${SDL2_INCLUDE_DIRS}")
endforeach()
set_source_files_properties(${PC_DIR}/src/libsnd.c PROPERTIES
    COMPILE_DEFINITIONS "PERMUTER"
    INCLUDE_DIRECTORIES "${PC_DIR}/include;${STAGE_DIR};${OPENAL_INCLUDE_DIR}")
set_source_files_properties(${PC_DIR}/src/libgte.c PROPERTIES COMPILE_OPTIONS "-fno-builtin")
set_source_files_properties(${PC_DIR}/src/pc_gpu_window.c PROPERTIES
    INCLUDE_DIRECTORIES "${PC_DIR}/include;${SDL2_INCLUDE_DIRS}")

# -- hand-written data files: DATA_PERM need gnu89+PERMUTER+stage -------------------------------
foreach(_d ${DATA_PERM})
    vh_source_path(_data_source "${_d}")
    set_source_files_properties(${_data_source} PROPERTIES
        COMPILE_DEFINITIONS "PERMUTER"
        COMPILE_OPTIONS "-std=gnu89;-fno-builtin-csqrt"
        INCLUDE_DIRECTORIES "${STAGE_DIR};${PC_DIR}/include")
endforeach()

# pc_balance.c is backend logic (the Tactical Mode balance patcher) that reads game structs and
# globals, so it needs the same gnu89+PERMUTER+stage profile as DATA_PERM (matches the Makefile).
set_source_files_properties(${PC_DIR}/src/pc_balance.c PROPERTIES
    COMPILE_DEFINITIONS "PERMUTER"
    COMPILE_OPTIONS "-std=gnu89"
    INCLUDE_DIRECTORIES "${STAGE_DIR};${PC_DIR}/include")

# pc_overlay.c's RETURN TO TITLE action rewrites engine state, so it takes the same staged
# profile as pc_balance.c (matches the Makefile rule).
set_source_files_properties(${PC_DIR}/src/pc_overlay.c PROPERTIES
    COMPILE_DEFINITIONS "PERMUTER"
    COMPILE_OPTIONS "-std=gnu89"
    INCLUDE_DIRECTORIES "${STAGE_DIR};${PC_DIR}/include")
if(VH_RUNTIME_DATA)
    set_source_files_properties(${PC_DIR}/src/pc_retail_tables.c PROPERTIES COMPILE_DEFINITIONS PERMUTER)
endif()

# -- warning policy on PORT code (the stems the Makefile treats as backend) -----------------------
# MUST come after every set_source_files_properties above: that call OVERWRITES COMPILE_OPTIONS,
# so these appends would otherwise be silently clobbered.
foreach(_b ${BACKEND_PLAIN} libetc pc_diag pc_battle_speed libsnd libgte pc_gpu_window pc_balance)
    vh_source_path(_port_source "${_b}")
    set_property(SOURCE ${_port_source} APPEND PROPERTY COMPILE_OPTIONS "${PORT_WARN}")
endforeach()
foreach(_b libetc libsnd pc_balance pc_overlay pc_diag pc_retail_tables)   # staged game headers -> game csqrt(int) decl
    set_property(SOURCE ${PC_DIR}/src/${_b}.c APPEND PROPERTY COMPILE_OPTIONS "-fno-builtin-csqrt")
endforeach()
if(VITA)
    # Optimize hot integer and NEON loops without changing floating-point semantics.
    foreach(_b pc_raster pc_gpu_window pc_mdec libgte)
        set_property(SOURCE ${PC_DIR}/src/${_b}.c APPEND PROPERTY
                     COMPILE_OPTIONS "$<$<NOT:$<CONFIG:Debug>>:-O3>"
                                     "$<$<NOT:$<CONFIG:Debug>>:-mtune=cortex-a9>")
    endforeach()
endif()

# ---- data-segment generator (mid-build) -------------------------------------------------------
# Link-probes the compiled objects for undefined symbols and emits generated_data.c.
# See docs/building.md, "The data-segment generator's width".
if(VITA)
    set(_GEN_GL_LIB "")
    set(_GEN_SDL_LIB "${VITA_SDL2_LIB}")
    set(_GEN_AL_LIB "${OPENAL_LIB}")
    foreach(_lib IN LISTS VITA_SYSTEM_LIBS)
        string(APPEND _GEN_AL_LIB " -l${_lib}")
    endforeach()
elseif(WIN32)
    set(_GEN_MINGW_SEARCH "")
    if(VH_MINGW_PREFIX)
        set(_GEN_MINGW_SEARCH "-L${VH_MINGW_PREFIX}/lib")
    endif()
    set(_GEN_GL_LIB "-lopengl32")
    set(_GEN_AL_LIB "-lOpenAL32")
    set(_GEN_SDL_LIB "-lSDL2")
elseif(APPLE)
    set(_GEN_GL_LIB "")
    set(_GEN_AL_LIB "-framework OpenAL")
    if(SDL2_GEN_LIB MATCHES "\\.framework$")
        # find_library returns the framework directory. A raw clang link needs -F/-framework;
        # passing the directory as though it were a dylib fails before undefined-symbol discovery.
        get_filename_component(_SDL2_FRAMEWORK_PARENT "${SDL2_GEN_LIB}" DIRECTORY)
        set(_GEN_SDL_LIB "-F${_SDL2_FRAMEWORK_PARENT} -framework SDL2")
    else()
        set(_GEN_SDL_LIB "${SDL2_GEN_LIB}")
    endif()
else()
    set(_GEN_GL_LIB "-lGL")
    set(_GEN_AL_LIB "-lopenal")
    set(_GEN_SDL_LIB "-lSDL2")
endif()
# pc_hdpack.o references WebPDecodeRGBA/WebPFree (under VH_HD_WEBP); the probe link must resolve
# them so they don't pollute the undefined-symbol list the generator harvests.
set(_GEN_WEBP_LIB "")
if(VH_WEBP)
    if(APPLE)
        set(_GEN_WEBP_LIB "${WEBP_LIB}")
    else()
        set(_GEN_WEBP_LIB "-lwebp")
    endif()
endif()
set(_GEN_AV_LIBS "")
if(VH_HDVIDEO)
    if(APPLE)
        # The probe is a raw compiler invocation, outside CMake's target link interface. Use the
        # concrete Homebrew/CMake results so it does not depend on a global /opt/homebrew search path.
        set(_GEN_AV_LIBS "${AVFORMAT_LIB} ${AVCODEC_LIB} ${AVUTIL_LIB} ${SWSCALE_LIB}")
    else()
        set(_GEN_AV_LIBS "-lavformat -lavcodec -lavutil -lswscale")
    endif()
    if(WIN32)
        # The STATIC libav lives outside the default MinGW lib path: without -L<prefix>/lib the probe
        # link hard-fails on "cannot find -lavformat" and the generator emits an EMPTY data segment.
        # + -lbcrypt for avutil's RNG; dependency order avformat->avcodec->swscale->avutil.
        set(_ff "${VH_MINGW_FFMPEG}")
        if(NOT _ff)
            set(_ff "$ENV{VH_MINGW_FFMPEG}")
        endif()
        if(_ff)
            set(_GEN_AV_LIBS "-L${_ff}/lib -lavformat -lavcodec -lswscale -lavutil -lbcrypt")
        endif()
    endif()
endif()
set(GENERATED_C ${GEN_DIR}/generated_data.c)
set(GENERATED_STAMP ${GEN_DIR}/generated_data.stamp)
set(GEN_ENV
    "VH_BUILD_DIR=${GEN_DIR}"
    "VH_CC=${CMAKE_C_COMPILER}"
    "VH_OBJ_FILES=$<JOIN:$<TARGET_OBJECTS:vh_objs>, >"
    "VH_PSX_EXE=${VH_PSX_EXE}"
    "VH_GAME_ROOT=${GAME_ROOT}"
    "VH_PSX_BASENAME=${PSX_BASENAME}"
    "VH_LINK_LIBS=${_GEN_MINGW_SEARCH} ${_GEN_SDL_LIB} ${_GEN_AL_LIB} ${_GEN_GL_LIB} -lm ${_GEN_WEBP_LIB} ${_GEN_AV_LIBS}")
if(VH_RUNTIME_DATA)
    list(APPEND GEN_ENV "VH_RUNTIME_DATA=1")
endif()
if(VITA)
    string(TOUPPER "${CMAKE_BUILD_TYPE}" _VITA_CONFIG)
    list(APPEND GEN_ENV "VH_SIZEOF_NM=${CMAKE_NM}"
         "VH_TARGET_MARCH=${CMAKE_C_FLAGS} ${CMAKE_C_FLAGS_${_VITA_CONFIG}}"
         "VH_LINK_FLAGS=${CMAKE_EXE_LINKER_FLAGS} ${CMAKE_EXE_LINKER_FLAGS_${_VITA_CONFIG}}")
elseif(APPLE AND CMAKE_OSX_ARCHITECTURES)
    # CMake adds -arch to its own compile/link commands, but the data generator invokes clang
    # directly. Keep its undefined-symbol link and executable sizeof probe on the same slice(s).
    set(_GEN_APPLE_ARCH_FLAGS "")
    foreach(_arch IN LISTS CMAKE_OSX_ARCHITECTURES)
        string(APPEND _GEN_APPLE_ARCH_FLAGS " -arch ${_arch}")
    endforeach()
    string(STRIP "${_GEN_APPLE_ARCH_FLAGS}" _GEN_APPLE_ARCH_FLAGS)
    list(APPEND GEN_ENV "VH_TARGET_MARCH=${_GEN_APPLE_ARCH_FLAGS}")
endif()
if(VH_SANITIZE)
    list(APPEND GEN_ENV "VH_SAN=${VH_SANITIZE}")
endif()
if(WIN32)
    # The generator's sizeof-probe compiles the staged PsyQ headers directly (not through CMake's
    # add_compile_options), so it needs the same MinGW compat shim force-included, or it hits the
    # u_char/u_short errors inside those headers.
    list(APPEND GEN_ENV "VH_EXTRA_CFLAGS=-include ${PC_DIR}/include/pc_win_compat.h")
    # The sizeof probe is compiled AND RUN, so it must build for the HOST, not the MinGW target
    # (a .exe cannot execute here); gcc gives the same pointer-free sizes as Win64. Without this
    # every symbol is left undefined and the final link fails.
    list(APPEND GEN_ENV "VH_HOST_CC=gcc")
endif()
add_custom_command(
    OUTPUT ${GENERATED_STAMP}
    BYPRODUCTS ${GENERATED_C}
    COMMAND ${CMAKE_COMMAND} -E env ${GEN_ENV}
            ${Python3_EXECUTABLE} ${PC_DIR}/tools/build_data_segment.py
    COMMAND ${CMAKE_COMMAND} -E touch ${GENERATED_STAMP}
    DEPENDS vh_objs $<TARGET_OBJECTS:vh_objs> ${PC_DIR}/tools/build_data_segment.py ${PSX_VALIDATION_DEP}
    WORKING_DIRECTORY ${PC_DIR}
    COMMENT "Generating data segment (generated_data.c)"
    VERBATIM)
set_source_files_properties(${GENERATED_C} PROPERTIES GENERATED TRUE
    OBJECT_DEPENDS ${GENERATED_STAMP}
    COMPILE_DEFINITIONS "PERMUTER"
    COMPILE_OPTIONS "-std=gnu89;-fno-builtin-csqrt"
    INCLUDE_DIRECTORIES "${STAGE_DIR};${PC_DIR}/include")
if(APPLE)
    set_property(SOURCE ${GENERATED_C} APPEND PROPERTY COMPILE_OPTIONS "-Wno-macro-redefined")
endif()

endif()   # NOT VH_UNIFIED_CORES (source lists / objects / generators)

# ---- final executable (or region-core blob) ---------------------------------------------------
if(VH_BLOB)
    # Unified core: partial-link this region's ENTIRE object set and prefix-rename every defined
    # external (incl. weak+common; COFF .refptr thunks re-keyed per blob -- see
    # tools/prefix_blob.py for the COMDAT-dedup hazard).
    add_library(vh_gen_obj OBJECT ${GENERATED_C})
    target_compile_definitions(vh_gen_obj PRIVATE ${REGION_DEF})
    foreach(_t NM OBJCOPY OBJDUMP LINKER)   # some toolchains leave these unset; fall back to PATH names
        if(NOT CMAKE_${_t})
            string(TOLOWER ${_t} _tl)
            if(_tl STREQUAL "linker")
                set(_tl ld)
            endif()
            set(CMAKE_${_t} ${_tl})
        endif()
    endforeach()
    set(_BLOB_DEFSYM "")
    if(VH_REGION STREQUAL "jp")
        set(_BLOB_DEFSYM --defsym DrawSjisText=DrawText --defsym MsgBox_IsFinished=ConsumeMsgBoxPagePause)
    endif()
    add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/core_${VH_REGION}.o
        COMMAND ${CMAKE_LINKER} -r -o ${CMAKE_BINARY_DIR}/core_${VH_REGION}_raw.o
                "$<TARGET_OBJECTS:vh_objs>" "$<TARGET_OBJECTS:vh_gen_obj>" ${_BLOB_DEFSYM}
        COMMAND ${Python3_EXECUTABLE} ${PC_DIR}/tools/prefix_blob.py
                ${CMAKE_BINARY_DIR}/core_${VH_REGION}_raw.o
                ${CMAKE_BINARY_DIR}/core_${VH_REGION}.o ${VH_REGION}_
                --nm=${CMAKE_NM} --objcopy=${CMAKE_OBJCOPY} --objdump=${CMAKE_OBJDUMP}
        DEPENDS vh_objs vh_gen_obj "$<TARGET_OBJECTS:vh_objs>" "$<TARGET_OBJECTS:vh_gen_obj>"
                ${PC_DIR}/tools/prefix_blob.py
        COMMAND_EXPAND_LISTS VERBATIM
        COMMENT "Partial-linking + prefix-renaming region core ${VH_REGION}")
    add_custom_target(vh_core ALL DEPENDS ${CMAKE_BINARY_DIR}/core_${VH_REGION}.o)
elseif(VH_UNIFIED_CORES)
    # Unified final link: the shared layer + both prefixed cores. All platform link logic below
    # (libs, -mconsole, DLL bundling) applies to this target exactly as to the normal exe.
    add_executable(vandalhearts_pc ${PC_DIR}/src/pc_region_main.c ${VH_UNIFIED_CORES})
    set_source_files_properties(${PC_DIR}/src/pc_region_main.c PROPERTIES
        COMPILE_OPTIONS "${PORT_WARN}")
else()
add_executable(vandalhearts_pc $<TARGET_OBJECTS:vh_objs> ${GENERATED_C})
if(VH_REGION STREQUAL "jp")
    # The JP binary carries these two names for one address each (see the Makefile).
    target_link_options(vandalhearts_pc PRIVATE
        "LINKER:--defsym,DrawSjisText=DrawText"
        "LINKER:--defsym,MsgBox_IsFinished=ConsumeMsgBoxPagePause")
endif()
endif()
if(NOT VH_BLOB)   # everything below configures the executable target
if(VITA)
    target_link_libraries(vandalhearts_pc PRIVATE ${VITA_SDL2_LIB} ${OPENAL_LIB} ${VITA_SYSTEM_LIBS} m)
    set_target_properties(vandalhearts_pc PROPERTIES SUFFIX ".elf")
    if(VH_VITA_DIAGNOSTICS)
        set(VITA_METADATA_GAP "${PC_DIR}/vita_metadata_gap.ld")
        target_link_options(vandalhearts_pc PRIVATE "-Wl,-T,${VITA_METADATA_GAP}")
        set_property(TARGET vandalhearts_pc APPEND PROPERTY LINK_DEPENDS "${VITA_METADATA_GAP}")
    endif()
    # Older SDK macros assume a CMake target's filename has no suffix.
    vita_create_self(eboot.bin ${CMAKE_CURRENT_BINARY_DIR}/vandalhearts_pc.elf STRIPPED)
    if(VH_VITA_RELEASE)
        set(assets "${CMAKE_CURRENT_BINARY_DIR}/beta-livearea")
        configure_file("${PC_DIR}/packaging/vita-beta/vandalhearts-defaults.ini"
                       "${CMAKE_CURRENT_BINARY_DIR}/vandalhearts-beta-defaults.ini" COPYONLY)
        if(VH_VITA_60FPS)
            list(APPEND release_assets FILE "${PC_DIR}/packaging/vita-beta/port-credit.bmp" port-credit.bmp)
        endif()
        if(VH_VITA_V020)
            if(VH_V020_PRIVATE_CARD_WAV)
                list(APPEND release_assets FILE "${VH_V020_PRIVATE_CARD_WAV}" card.wav)
            elseif(EXISTS "${PC_DIR}/packaging/vita-beta/card.wav")
                list(APPEND release_assets FILE "${PC_DIR}/packaging/vita-beta/card.wav" card.wav)
            endif()
            if(VH_V020_LIVEAREA_DIR)
                set(assets "${VH_V020_LIVEAREA_DIR}")
                list(APPEND release_assets
                    FILE "${assets}/bg0.png" sce_sys/livearea/contents/bg0.png
                    FILE "${assets}/pic0.png" sce_sys/pic0.png)
            endif()
        elseif(VH_VITA_60FPS)
            configure_file("${PC_DIR}/packaging/vita-beta/vandalhearts-v0.2.0-RC2.ini"
                           "${CMAKE_CURRENT_BINARY_DIR}/vandalhearts-v0.2.0-RC2.ini" COPYONLY)
            set(VH_RC2_LOCAL_CARD_WAV "" CACHE FILEPATH "Optional private PCM for local credit-card testing")
            if(VH_RC2_LOCAL_CARD_WAV)
                list(APPEND release_assets FILE "${VH_RC2_LOCAL_CARD_WAV}" card.wav)
            endif()
        endif()
        if(NOT (VH_VITA_V020 AND VH_V020_LIVEAREA_DIR))
            file(MAKE_DIRECTORY "${assets}")
            execute_process(COMMAND ${Python3_EXECUTABLE} "${PC_DIR}/tools/vita_beta_assets.py" "${assets}"
                            RESULT_VARIABLE beta_assets)
            if(NOT beta_assets EQUAL 0)
                message(FATAL_ERROR "Could not generate beta LiveArea placeholders")
            endif()
        endif()
        set(local_notice ${PC_DIR}/vita-beta-notice.txt)
        if(VH_RUNTIME_DATA)
            set(local_notice ${PC_DIR}/vita-distribution-notice.txt)
        endif()
        if(VH_VITA_V020)
            set(local_notice ${PC_DIR}/vita-v0.2.0-notice.txt)
        endif()
        if(NOT VH_LIVEAREA_NAME)
            set(VH_LIVEAREA_NAME "Vandal Hearts")
        endif()
        if(NOT VH_LIVEAREA_VERSION)
            set(VH_LIVEAREA_VERSION "00.10")
        endif()
        vita_create_vpk(${VH_PACKAGE}.vpk ${VH_TITLE_ID} eboot.bin
            NAME "${VH_LIVEAREA_NAME}" VERSION "${VH_LIVEAREA_VERSION}"
            FILE ${assets}/icon0.png sce_sys/icon0.png
            FILE ${assets}/bg.png sce_sys/livearea/contents/bg.png
            FILE ${assets}/startup.png sce_sys/livearea/contents/startup.png
            FILE ${assets}/template.xml sce_sys/livearea/contents/template.xml
            ${release_assets}
            FILE ${PROJECT_ROOT}/LICENSE LICENSE.txt
            FILE ${PROJECT_ROOT}/NOTICE NOTICE.txt
            FILE ${PROJECT_ROOT}/CREDITS CREDITS.txt
            FILE ${local_notice} BETA.txt)
    else()
        vita_create_vpk(${VH_PACKAGE}.vpk ${VH_TITLE_ID} eboot.bin
            NAME "${VH_PACKAGE}" VERSION "01.00"
            FILE ${PC_DIR}/vandalhearts.ini vandalhearts.ini)
    endif()
else()
    target_link_libraries(vandalhearts_pc PRIVATE SDL2::SDL2 ${OPENAL_LIB} m Threads::Threads)
    if(NOT APPLE)
        target_link_libraries(vandalhearts_pc PRIVATE OpenGL::GL)
    endif()
endif()
if(VH_WEBP)
    target_link_libraries(vandalhearts_pc PRIVATE ${WEBP_LIB})
endif()
if(VH_HDVIDEO)
    if(WIN32)
        # The Windows build links a STATIC libav (tools/build-ffmpeg-static.sh). The four archives
        # cross-reference, so they go in a link group; +bcrypt for avutil's BCryptGenRandom. Harmless
        # on a shared libav. See docs/cross-platform.md, "Toolchain".
        target_link_libraries(vandalhearts_pc PRIVATE
            -Wl,--start-group ${AVFORMAT_LIB} ${AVCODEC_LIB} ${SWSCALE_LIB} ${AVUTIL_LIB} -Wl,--end-group
            bcrypt)
    else()
        target_link_libraries(vandalhearts_pc PRIVATE ${AVFORMAT_LIB} ${AVCODEC_LIB} ${AVUTIL_LIB} ${SWSCALE_LIB})
    endif()
endif()
if(UNIX AND NOT APPLE)
    # -rdynamic: the crash-dump backtrace in pc_bootstrap.c needs dynamic symbols. Linux/POSIX only
    # -- the Windows build has no backtrace()/signal path, and MinGW ld does not take -rdynamic.
    target_link_options(vandalhearts_pc PRIVATE -rdynamic)
endif()
if(WIN32)
    # SDL renames main->SDL_main via SDL_main.h wherever SDL.h is included (pc_gpu_window.c); the
    # real entry point is the game's own main() in src/core/main.c, so tell SDL to keep its hands off.
    target_compile_definitions(vandalhearts_pc PRIVATE SDL_MAIN_HANDLED)
    # CONSOLE subsystem: SDL2's cmake target adds -mwindows (GUI), which hides the game's stderr
    # diagnostics (disc mount, window open, errors). The SDL game window opens either way;
    # -mwindows would give a console-free end-user launch.
    target_link_options(vandalhearts_pc PRIVATE -mconsole -Wl,--no-insert-timestamp)

    # Bundle the runtime DLLs next to the .exe so it runs on a stock Windows box: SDL2/OpenAL plus
    # the MinGW GCC runtime (winpthread, gcc_s_seh, stdc++ for OpenAL-soft, ssp), none of which are
    # OS DLLs. The UCRT and OPENGL32/KERNEL32 are. See docs/cross-platform.md, "The distributable".
    set(_MINGW_RUNTIME_DIRS /usr/${MINGW_TARGET}/bin
        ${VH_MINGW_ROOT}/${MINGW_TARGET}/bin ${VH_MINGW_ROOT}/${MINGW_TARGET}/lib
        ${VH_MINGW_ROOT}/mingw/bin ${VH_MINGW_ROOT}/mingw/lib)
    if(VH_MINGW_PREFIX)
        list(PREPEND _MINGW_RUNTIME_DIRS ${VH_MINGW_PREFIX}/bin ${VH_MINGW_PREFIX}/lib)
    endif()
    foreach(_runtime_probe libwinpthread-1.dll libgcc_s_seh-1.dll libstdc++-6.dll libssp-0.dll)
        execute_process(COMMAND ${CMAKE_C_COMPILER} -print-file-name=${_runtime_probe}
            OUTPUT_VARIABLE _runtime_path OUTPUT_STRIP_TRAILING_WHITESPACE)
        if(IS_ABSOLUTE "${_runtime_path}" AND EXISTS "${_runtime_path}")
            get_filename_component(_runtime_dir "${_runtime_path}" DIRECTORY)
            list(APPEND _MINGW_RUNTIME_DIRS "${_runtime_dir}")
        endif()
    endforeach()
    list(REMOVE_DUPLICATES _MINGW_RUNTIME_DIRS)
    foreach(_dll SDL2.dll OpenAL32.dll libwinpthread-1.dll libgcc_s_seh-1.dll libstdc++-6.dll libssp-0.dll)
        unset(_MINGW_DLL CACHE)
        find_file(_MINGW_DLL NAMES ${_dll} PATHS ${_MINGW_RUNTIME_DIRS} NO_DEFAULT_PATH)
        if(_MINGW_DLL)
            add_custom_command(TARGET vandalhearts_pc POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        ${_MINGW_DLL} $<TARGET_FILE_DIR:vandalhearts_pc>
                COMMENT "Bundling ${_dll} next to the .exe")
        endif()
    endforeach()
    # libwebp + its sharpyuv split-out. Only the core decode lib is needed (NOT the webpdecoder/
    # demux/mux siblings), and the SONAME digit varies by distro (libwebp.dll vs libwebp-7.dll),
    # so match "libwebp.dll" and "libwebp-<n>.dll" but not "libwebpdecoder.dll".
    if(VH_WEBP)
        set(_WEBP_DLLS)
        foreach(_runtime_dir ${_MINGW_RUNTIME_DIRS})
            file(GLOB _found_webp ${_runtime_dir}/libwebp.dll ${_runtime_dir}/libwebp-*.dll
                                  ${_runtime_dir}/libsharpyuv.dll ${_runtime_dir}/libsharpyuv-*.dll)
            list(APPEND _WEBP_DLLS ${_found_webp})
        endforeach()
        list(REMOVE_DUPLICATES _WEBP_DLLS)
        foreach(_wd ${_WEBP_DLLS})
            add_custom_command(TARGET vandalhearts_pc POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_wd} $<TARGET_FILE_DIR:vandalhearts_pc>
                COMMENT "Bundling ${_wd} next to the .exe")
        endforeach()
    endif()
    # libav DLLs, only present with a SHARED libav (the release links it statically and ships none).
    # The SONAME suffix varies (avcodec-62.dll / libavcodec.dll), so GLOB the av*/sw* set; a missing
    # transitive codec DLL shows as a load error at launch.
    if(VH_HDVIDEO)
        set(_AV_DLLS)
        foreach(_runtime_dir ${_MINGW_RUNTIME_DIRS})
            file(GLOB _found_av ${_runtime_dir}/avformat*.dll ${_runtime_dir}/avcodec*.dll
                                ${_runtime_dir}/avutil*.dll ${_runtime_dir}/swscale*.dll
                                ${_runtime_dir}/swresample*.dll ${_runtime_dir}/libavformat*.dll
                                ${_runtime_dir}/libavcodec*.dll ${_runtime_dir}/libavutil*.dll
                                ${_runtime_dir}/libswscale*.dll)
            list(APPEND _AV_DLLS ${_found_av})
        endforeach()
        list(REMOVE_DUPLICATES _AV_DLLS)
        foreach(_ad ${_AV_DLLS})
            add_custom_command(TARGET vandalhearts_pc POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_ad} $<TARGET_FILE_DIR:vandalhearts_pc>
                COMMENT "Bundling ${_ad} next to the .exe")
        endforeach()
    endif()
endif()
# generated_data.c is compiled into this target (not vh_objs), so sanitizer flags land here; the
# sanitizer runtime must also be on the link line.
if(VH_SAN_LIST)
    target_compile_options(vandalhearts_pc PRIVATE ${VH_SAN_LIST})
    target_link_options(vandalhearts_pc PRIVATE ${VH_SAN_LIST})
endif()
set_target_properties(vandalhearts_pc PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})

# Ship the user config template next to the binary (all platforms). copy_if_different, so a user's
# edited copy in the build dir is not clobbered on rebuild.
if(NOT VITA)
add_custom_command(TARGET vandalhearts_pc POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${PC_DIR}/vandalhearts.ini $<TARGET_FILE_DIR:vandalhearts_pc>
    COMMENT "Copying vandalhearts.ini next to the binary")
endif()

if(APPLE)
    string(REPLACE ";" "," _MAC_ARCHITECTURES "${CMAKE_OSX_ARCHITECTURES}")
    if(NOT _MAC_ARCHITECTURES)
        set(_MAC_ARCHITECTURES "native")
    endif()
    # This deliberately runs on every default build.  Git can become dirty, or HEAD can move,
    # without changing an object-file timestamp; tying the manifest only to the link step would
    # therefore leave plausible-looking but stale provenance beside an unchanged executable.
    add_custom_target(vh_macos_buildinfo ALL
        COMMAND ${Python3_EXECUTABLE} ${PC_DIR}/tools/gen_macos_buildinfo.py
                --repo ${PROJECT_ROOT}
                --binary $<TARGET_FILE:vandalhearts_pc>
                --psx ${VH_PSX_EXE}
                --krom ${VH_KROM_SOURCE}
                --output $<TARGET_FILE_DIR:vandalhearts_pc>/VH_BUILDINFO.txt
                --compiler ${CMAKE_C_COMPILER}
                --architectures ${_MAC_ARCHITECTURES}
                --build-type ${CMAKE_BUILD_TYPE}
                --webp ${VH_WEBP}
                --hdvideo ${VH_HDVIDEO}
        DEPENDS vandalhearts_pc ${PC_DIR}/tools/gen_macos_buildinfo.py
        COMMENT "Writing macOS reproducibility manifest"
        VERBATIM)
endif()
endif()   # NOT VH_BLOB
