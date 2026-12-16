cmake_minimum_required(VERSION 3.14)

if (NOT DEFINED ENV{VITASDK} AND NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  message(FATAL_ERROR "Please define VITASDK env var to point to your SDK path or set CMAKE_TOOLCHAIN_FILE.")
endif ()

set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "Toolchain file")

project(asphalt5 C CXX)

include("${VITASDK}/share/vita.cmake" REQUIRED)

# Vita application configuration
set(VITA_APP_NAME "Asphalt 5")
set(VITA_TITLEID "ASPHALT05")
set(VITA_VPKNAME "asphalt5")
set(VITA_VERSION "01.30")
set(VITA_MKSFOEX_FLAGS "-d ATTRIBUTE2=12")

# Optional: used for "send" and "dump" targets
set(PSVITAIP "192.168.3.15" CACHE STRING "PSVita IP (for FTP access)")
set(PARSECOREPATH "$ENV{PARSECOREPATH}" CACHE STRING "vita-parse-core main.py")

# Game-specific definitions
set(DATA_PATH "ux0:data/asphalt5/" CACHE STRING "Path to data (with trailing /)")
set(SO_PATH "${DATA_PATH}libasphalt5.so" CACHE STRING "Path to .so")
# Game asset files (the ~327 .cnk/.glsnd/.bsprite/... resolved through
# GLResLoader) live in their own subfolder, separate from DATA_PATH's other
# tenants (.so, logs/, config.txt, shader cache) so the deploy folder isn't a
# flat pile of loose files.
set(RES_PATH "${DATA_PATH}data/" CACHE STRING "Path to game asset files (with trailing /)")
add_definitions(-DDATA_PATH="${DATA_PATH}" -DSO_PATH="${SO_PATH}" -DRES_PATH="${RES_PATH}")

option(USE_SCELIBC_IO "Use SceLibcBridge for IO and some other std functions" ON)
if (USE_SCELIBC_IO)
  add_definitions(-DUSE_SCELIBC_IO)
endif()

# On-device incremental log: one file per run, ux0:data/asphalt5/logs/
# asphalt5_001.log .. asphalt5_999.log. Keep this ON in Release too -- it is
# the only way to see what happened before a data abort, since a .psp2dmp only
# preserves the crashed frame.
option(ENABLE_FILE_LOG "Write an incremental per-run log file on the Vita" ON)
if (ENABLE_FILE_LOG)
  add_definitions(-DENABLE_FILE_LOG)
endif()

# Optional UDP log sink, wire-compatible with debugnet. Leave NETLOG_IP empty
# to keep it off by default; it can also be enabled at runtime, without a
# rebuild, by creating ux0:data/asphalt5/netlog.txt (see source/utils/netlog.h).
set(NETLOG_IP "" CACHE STRING "Default UDP log receiver IP (empty = disabled)")
set(NETLOG_PORT 18194 CACHE STRING "Default UDP log receiver port")
if (NOT NETLOG_IP STREQUAL "")
  add_definitions(-DNETLOG_IP="${NETLOG_IP}")
endif()
add_definitions(-DNETLOG_DEFAULT_PORT=${NETLOG_PORT})

# Streams FRAME/GPU/PHASE_ENTER/PHASE_EXIT/VGLPOOL lines over the netlog UDP
# sink (see NETLOG_IP above) to localize exactly which engine phase or GPU
# stall causes a frame collapse / the Bug #19-#22 vertex-pool GPU crash. Adds
# real overhead (sceGxmFinish forces a pipeline stall; the Scene:: phase hooks
# repatch/unpatch the .so's own code on every call) -- turn this OFF again
# once the current in-race collapse is diagnosed, don't ship it ON.
option(ENABLE_PERF_TELEMETRY "Stream frame/GPU/engine-phase timing over the netlog UDP sink (profiling builds only)" ON)
if (ENABLE_PERF_TELEMETRY)
  add_definitions(-DENABLE_PERF_TELEMETRY)
endif()

set(SHADER_FORMAT "GLSL" CACHE STRING "Preferred shader format (one of 'GLSL', 'CG', 'GXP')")
if (${SHADER_FORMAT} STREQUAL "GLSL")
  add_definitions(-DUSE_GLSL_SHADERS)
elseif (${SHADER_FORMAT} STREQUAL "CG")
  add_definitions(-DUSE_CG_SHADERS)
elseif (${SHADER_FORMAT} STREQUAL "GXP")
  add_definitions(-DUSE_GXP_SHADERS)
else()
  message(FATAL_ERROR "SHADER_FORMAT option can only be one of: 'GLSL', 'CG', 'GXP'")
endif()

set(valid_dump_formats GLSL CG)
option(DUMP_COMPILED_SHADERS "When using GLSL or CG shader format, cache compiled shaders on disk" ON)
if (DUMP_COMPILED_SHADERS)
  if (SHADER_FORMAT IN_LIST valid_dump_formats)
    add_definitions(-DDUMP_COMPILED_SHADERS)
  else()
    message(WARNING "DUMP_COMPILED_SHADERS has no effect for the chosen shader format ${SHADER_FORMAT}")
  endif()
endif()

# Unique debug definition for loader's logging to not interfere with anything
if (CMAKE_BUILD_TYPE STREQUAL "Debug")
  add_definitions(-DDEBUG_SOLOADER)
  # Uncomment this for verbose FalsoJNI logging:
  #add_definitions(-DFALSOJNI_DEBUGLEVEL=0)
endif()

# Space-separated flags passed to vitaGL's own Makefile (built from source,
# see the vitaGL_build target below -- not the vdpm prebuilt package).
# DRAW_SPEEDHACK=2 (-DSAFER_DRAW_SPEEDHACK, threshold 0x8000) is the fix for
# Bug #19/#20/#22: the generic vdpm vitaGL always copies every vertex
# attribute stream into its small circular temp pool before a draw
# (gpu_alloc_mapped_temp in ffp.c's _glDrawElements_FixedFunctionIMPL) --
# large draws (car meshes, multi-pass track geometry) are exactly what
# exhausts/corrupts that pool. With this flag, any stream over 32KB skips the
# temp-pool copy entirely and reads straight from the game's own vertex data.
# Matches the exact flag set asphalt8-vita-main uses successfully with a much
# heavier game on the same vitaGL/vitasdk combination.
set(VITAGL_MAKE_FLAGS "SOFTFP_ABI=1 NO_DEBUG=1 HAVE_SHADER_CACHE=1 NO_SPLASHSCREEN=1 DRAW_SPEEDHACK=2")

# makes sincos, sincosf, etc. visible
add_definitions(-D_GNU_SOURCE -D__POSIX_VISIBLE=999999)

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wl,-q -O3 -g -ffast-math -mfloat-abi=softfp -Wno-deprecated")
set(CMAKE_CXX_FLAGS "${CMAKE_C_FLAGS} -std=gnu++20 -Wno-write-strings -Wno-psabi")

add_executable(${CMAKE_PROJECT_NAME}
               source/main.c
               source/dynlib.c
               source/java.c
               source/jni_resloader.c
               source/jni_media.c
               source/jni_lifecycle.c
               source/audio.cpp
               source/input.c
               source/port_menu.c
               source/generated_jni_stubs.c
               source/utils/utils.c
               source/patch.c
               source/reimpl/bits/_ctype.c
               source/reimpl/egl.c
               source/reimpl/errno.c
               source/reimpl/io.c
               source/reimpl/log.c
               source/reimpl/mem.c
               source/reimpl/pthr.c
               source/reimpl/sys.c
               source/reimpl/time64.c
               source/reimpl/asset_manager.cpp
               source/video.cpp
               source/perf_telemetry_hooks.c
               source/utils/dialog.c
               source/utils/glutil.c
               source/utils/init.c
               source/utils/logger.c
               source/utils/netlog.c
               source/utils/settings.c
               source/utils/utils.c
               lib/falso_jni/FalsoJNI.c
               lib/falso_jni/FalsoJNI_ImplBridge.c
               lib/falso_jni/FalsoJNI_Logger.c
               lib/falso_jni/converter.c
               lib/sha1/sha1.c
               lib/fios/fios.c
               lib/so_util/so_util.c)

add_subdirectory(lib/libc_bridge)
add_dependencies(${CMAKE_PROJECT_NAME} SceLibcBridge)

# VitaGL built from lib/vitagl (git submodule) via its own Makefile, instead
# of linking the generic vdpm-installed prebuilt package -- so VITAGL_MAKE_FLAGS
# above (DRAW_SPEEDHACK=2 in particular) actually takes effect. Also makes
# testing further vitaGL build-flag changes fast without touching vitasdk itself.
separate_arguments(VITAGL_MAKE_ARGS UNIX_COMMAND "${VITAGL_MAKE_FLAGS}")

set(VITAGL_DIR ${CMAKE_SOURCE_DIR}/lib/vitagl)
set(VITAGL_LIB ${VITAGL_DIR}/libvitaGL.a)

# Force a full rebuild of vitaGL whenever VITAGL_MAKE_FLAGS change
set(VITAGL_FLAGS_STAMP ${CMAKE_BINARY_DIR}/vitagl_flags.stamp)
set(vitagl_old_flags "")
if (EXISTS ${VITAGL_FLAGS_STAMP})
  file(READ ${VITAGL_FLAGS_STAMP} vitagl_old_flags)
endif()
if (NOT vitagl_old_flags STREQUAL VITAGL_MAKE_FLAGS)
  file(GLOB_RECURSE vitagl_stale_objs ${VITAGL_DIR}/source/*.o)
  file(REMOVE ${vitagl_stale_objs} ${VITAGL_LIB})
  file(WRITE ${VITAGL_FLAGS_STAMP} "${VITAGL_MAKE_FLAGS}")
endif()

# Keep VitaGL builds deterministic and within the port's low-memory budget.
set(VITAGL_NPROC 1)

add_custom_target(vitaGL_build
                  COMMAND make -C ${VITAGL_DIR} -j${VITAGL_NPROC} ${VITAGL_MAKE_ARGS}
                  BYPRODUCTS ${VITAGL_LIB}
                  COMMENT "Building VitaGL"
                  VERBATIM)

add_library(vitaGL STATIC IMPORTED)
set_target_properties(vitaGL PROPERTIES
                      IMPORTED_LOCATION ${VITAGL_LIB}
                      INTERFACE_INCLUDE_DIRECTORIES ${VITAGL_DIR}/source)
add_dependencies(${CMAKE_PROJECT_NAME} vitaGL_build)

# vita_extras_menu: central module, auto-updated from GitHub.
# A local sibling checkout (../menu-extras-vita) wins when present;
# otherwise FetchContent clones `main` at configure time.
if(NOT DEFINED VITA_EXTRAS_MENU_GIT_TAG)
    set(VITA_EXTRAS_MENU_GIT_TAG main)
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../menu-extras-vita/CMakeLists.txt")
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../menu-extras-vita" vita_extras_menu)
else()
    include(FetchContent)
    FetchContent_Declare(vita_extras_menu
        GIT_REPOSITORY https://github.com/MetalSyntax/menu-extras-vita.git
        GIT_TAG ${VITA_EXTRAS_MENU_GIT_TAG})
    FetchContent_MakeAvailable(vita_extras_menu)
endif()
target_include_directories(vita_extras_menu BEFORE PRIVATE ${VITAGL_DIR}/source)

target_include_directories(${CMAKE_PROJECT_NAME} SYSTEM
                           PUBLIC ${CMAKE_SOURCE_DIR}/lib
                           )

target_include_directories(${CMAKE_PROJECT_NAME}
                           PUBLIC ${CMAKE_SOURCE_DIR}/source
                           )

target_link_libraries(${CMAKE_PROJECT_NAME}
                      -Wl,--whole-archive pthread -Wl,--no-whole-archive
                      stdc++
                      vita_extras_menu
                      vitaGL
                      vitashark
                      SceShaccCgExt
                      taihen_stub
                      SceShaccCg_stub
                      z
                      m
                      ScePgf_stub
                      mathneon
                      kubridge_stub
                      ${CMAKE_BINARY_DIR}/lib/libc_bridge/stubs/libSceLibcBridge_stub.a
                      SceHid_stub
                      SceTouch_stub
                      SceMotion_stub
                      SceAppMgr_stub
                      SceAppUtil_stub
                      SceAudio_stub
                      SceAudioIn_stub
                      SceCommonDialog_stub
                      SceDisplay_stub
                      SceKernelDmacMgr_stub
                      SceFios2_stub
                      SceCtrl_stub
                      SceGxm_stub
                      ScePower_stub
                      SceTouch_stub
                      SceVshBridge_stub
                      SceNet_stub
                      SceNetCtl_stub
                      SceSysmodule_stub
                      # Cutscene video/audio decode is done entirely in
                      # software via FFmpeg (see source/video.cpp's file
                      # header for why: the Vita's hardware SceVideodec/
                      # SceAvPlayer path only supports H.264, and this
                      # game's original .mp4 assets are MPEG-4 Part 2,
                      # which the port must play unmodified). Requires the
                      # vita-portlibs "ffmpeg" package -- install once with
                      # `vdpm ffmpeg` (see https://github.com/vitasdk/vdpm)
                      # before building. SceAvPlayer_stub/SceVideodec_stub
                      # are intentionally NOT linked -- nothing in this
                      # port calls into them anymore.
                      avformat
                      avcodec
                      avutil
                      swresample
                      # vita-portlibs' avcodec.a is built with the MP3 (LAME)
                      # ENCODER compiled in, so it's a hard link-time
                      # dependency even though this port only ever decodes
                      # (never encodes) -- confirmed via a real link error;
                      # install with `vdpm lame`.
                      mp3lame
                      )

# --- Slimmer VPK: quantize the packaged manual pages at build time ---
# The 960x544 RGB screenshots in extras/manual/ are ~200 KB each and the
# VPK carries 18 entries of them (en x3 dirs, es, pt x2 dirs), so they
# outweigh eboot.bin 2:1. Nothing in the repo is touched: pngquant writes
# 256-colour copies under build/manual_opt/ (PSNR ~43 dB, ~50 KB/page)
# and those are what gets packaged. Without pngquant the originals are
# packaged as-is.
find_program(VITA_PNGQUANT pngquant)
set(MANUAL_SRC_EN ${CMAKE_SOURCE_DIR}/extras/manual/en)
set(MANUAL_SRC_ES ${CMAKE_SOURCE_DIR}/extras/manual/es)
set(MANUAL_SRC_PT ${CMAKE_SOURCE_DIR}/extras/manual/pt)
if(VITA_PNGQUANT)
    set(MANUAL_OPT_DIR ${CMAKE_BINARY_DIR}/manual_opt)
    set(_manual_opt_files "")
    foreach(lang en es pt)
        foreach(page 001 002 003)
            set(_src ${CMAKE_SOURCE_DIR}/extras/manual/${lang}/${page}.png)
            set(_dst ${MANUAL_OPT_DIR}/${lang}/${page}.png)
            add_custom_command(OUTPUT ${_dst}
                COMMAND ${CMAKE_COMMAND} -E make_directory ${MANUAL_OPT_DIR}/${lang}
                COMMAND ${VITA_PNGQUANT} --quality=80-95 --speed 1 --force --output ${_dst} ${_src}
                DEPENDS ${_src}
                COMMENT "Quantize manual ${lang}/${page}.png for VPK"
                VERBATIM)
            list(APPEND _manual_opt_files ${_dst})
        endforeach()
    endforeach()
    add_custom_target(manual_opt DEPENDS ${_manual_opt_files})
    set(MANUAL_SRC_EN ${MANUAL_OPT_DIR}/en)
    set(MANUAL_SRC_ES ${MANUAL_OPT_DIR}/es)
    set(MANUAL_SRC_PT ${MANUAL_OPT_DIR}/pt)
endif()

vita_create_self(eboot.bin ${CMAKE_PROJECT_NAME} UNSAFE NOASLR)
vita_create_vpk(${VITA_VPKNAME}.vpk ${VITA_TITLEID} eboot.bin
                VERSION ${VITA_VERSION}
                NAME ${VITA_APP_NAME}
                FILE ${CMAKE_SOURCE_DIR}/extras/cpuinfo cpuinfo
                ${CMAKE_SOURCE_DIR}/extras/meminfo meminfo
                ${CMAKE_SOURCE_DIR}/extras/livearea/icon0.png sce_sys/icon0.png
                ${CMAKE_SOURCE_DIR}/extras/livearea/startup.png sce_sys/livearea/contents/startup.png
                ${CMAKE_SOURCE_DIR}/extras/livearea/bg0.png sce_sys/livearea/contents/bg0.png
                ${CMAKE_SOURCE_DIR}/extras/livearea/template.xml sce_sys/livearea/contents/template.xml
                ${MANUAL_SRC_EN}/001.png sce_sys/manual/001.png
                ${MANUAL_SRC_EN}/002.png sce_sys/manual/002.png
                ${MANUAL_SRC_EN}/003.png sce_sys/manual/003.png
                ${MANUAL_SRC_EN}/001.png sce_sys/manual/01/001.png
                ${MANUAL_SRC_EN}/002.png sce_sys/manual/01/002.png
                ${MANUAL_SRC_EN}/003.png sce_sys/manual/01/003.png
                ${MANUAL_SRC_EN}/001.png sce_sys/manual/18/001.png
                ${MANUAL_SRC_EN}/002.png sce_sys/manual/18/002.png
                ${MANUAL_SRC_EN}/003.png sce_sys/manual/18/003.png
                ${MANUAL_SRC_ES}/001.png sce_sys/manual/03/001.png
                ${MANUAL_SRC_ES}/002.png sce_sys/manual/03/002.png
                ${MANUAL_SRC_ES}/003.png sce_sys/manual/03/003.png
                ${MANUAL_SRC_PT}/001.png sce_sys/manual/07/001.png
                ${MANUAL_SRC_PT}/002.png sce_sys/manual/07/002.png
                ${MANUAL_SRC_PT}/003.png sce_sys/manual/07/003.png
                ${MANUAL_SRC_PT}/001.png sce_sys/manual/17/001.png
                ${MANUAL_SRC_PT}/002.png sce_sys/manual/17/002.png
                ${MANUAL_SRC_PT}/003.png sce_sys/manual/17/003.png
                )

if(VITA_PNGQUANT)
    add_dependencies(${VITA_VPKNAME}.vpk-vpk manual_opt)
endif()

add_custom_target(send
                  COMMAND echo destroy | nc ${PSVITAIP} 1338
                  COMMAND echo destroy | nc ${PSVITAIP} 1338
                  COMMAND curl -T eboot.bin ftp://${PSVITAIP}:1337/ux0:/app/${VITA_TITLEID}/
                  COMMAND echo launch ${VITA_TITLEID} | nc ${PSVITAIP} 1338
                  DEPENDS ${VITA_VPKNAME}.vpk-vpk
                  )

add_custom_target(send_kvdb
                  COMMAND echo destroy | nc ${PSVITAIP} 1338
                  COMMAND curl -T eboot.bin ftp://${PSVITAIP}:1337/ux0:/app/${VITA_TITLEID}/
                  COMMAND echo launch ux0:/app/${VITA_TITLEID}/eboot.bin | nc ${PSVITAIP} 1338
                  DEPENDS ${VITA_VPKNAME}.vpk-vpk
                  )

add_custom_target(dump
                  COMMAND ${CMAKE_SOURCE_DIR}/extras/scripts/get_dump.sh ${PSVITAIP}
                  COMMAND python3 ${PARSECOREPATH} coredump ${CMAKE_PROJECT_NAME}
                  )

add_custom_target(reboot
                  COMMAND echo reboot | nc ${PSVITAIP} 1338
                  )
