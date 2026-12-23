cmake_minimum_required(VERSION 3.14)

if (NOT DEFINED ENV{VITASDK} AND NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  message(FATAL_ERROR "Please define VITASDK env var to point to your SDK path or set CMAKE_TOOLCHAIN_FILE.")
endif ()

set(CMAKE_TOOLCHAIN_FILE "${CMAKE_CURRENT_LIST_DIR}/cmake/vita-softfp.toolchain.cmake" CACHE PATH "Toolchain file")

project(abspace_vita C CXX)

include("${VITASDK}/share/vita.cmake" REQUIRED)

# Vita application configuration
set(VITA_APP_NAME "Angry Birds Space")
set(VITA_TITLEID "ABSP22140")
set(VITA_VPKNAME "angry_birds_space_vita")
set(VITA_VERSION "01.00")
set(VITA_MKSFOEX_FLAGS "-d ATTRIBUTE2=12")

# Optional: used for "send" and "dump" targets
set(PSVITAIP "" CACHE STRING "PSVita IP (for FTP access)")
set(PARSECOREPATH "$ENV{PARSECOREPATH}" CACHE STRING "vita-parse-core main.py")

# Game-specific definitions
set(DATA_PATH "ux0:data/abspace/" CACHE STRING "Path to game data (with trailing /)")
set(ABSPACE_MAX_FRAMES 0 CACHE STRING "Stop after this many guest update frames (0 = unlimited; for diagnostics)")
add_definitions(-DABSPACE_MAX_FRAMES=${ABSPACE_MAX_FRAMES})
set(ABSPACE_BUS_MHZ 111 CACHE STRING "Bus clock, see source/utils/clocks.h")
add_definitions(-DABSPACE_BUS_MHZ=${ABSPACE_BUS_MHZ})
set_source_files_properties(source/lua_fast.c PROPERTIES COMPILE_FLAGS
    "-marm -O3 -fno-fast-math -fno-gcse -fno-crossjumping")
option(ABSPACE_GL_THREAD "Run OpenGL on a thread of its own (utils/glqueue.c)" ON)
if (ABSPACE_GL_THREAD)
  add_definitions(-DABSPACE_GL_THREAD)
endif()
option(ABSPACE_CALLS "Count the scripts' calls into the engine (step.c)" OFF)
if (ABSPACE_CALLS)
  add_definitions(-DABSPACE_CALLS)
endif()
option(ABSPACE_SAMPLER "Profile the main thread on a real Vita (utils/sampler.c)" OFF)
if (ABSPACE_SAMPLER)
  add_definitions(-DABSPACE_SAMPLER)
  option(ABSPACE_SAMPLE_DRAW "The drawing thread instead" OFF)
  if (ABSPACE_SAMPLE_DRAW)
    add_definitions(-DABSPACE_SAMPLE_DRAW)
  endif()
endif()
option(ABSPACE_TOUCH_SCRIPT "Replay taps from ux0:data/abspace/touch.txt (unattended tests)" OFF)
if (ABSPACE_TOUCH_SCRIPT)
  add_definitions(-DABSPACE_TOUCH_SCRIPT)
  set(ABSPACE_TOUR "" CACHE STRING "Only the level tour, at full speed: seconds, levels per world, worlds to skip")
  if (ABSPACE_TOUR)
    add_definitions("-DABSPACE_TOUR=${ABSPACE_TOUR}")
  else()
    add_definitions(-DABSPACE_CHECKS -DABSPACE_AUDIO_DUMP)
  endif()
endif()
add_definitions(-DDATA_PATH="${DATA_PATH}")
# Players get no logs: their folder holds the APK and "save" only.
if (NOT CMAKE_BUILD_TYPE STREQUAL "Release" OR ABSPACE_TOUCH_SCRIPT OR ABSPACE_SAMPLER)
  add_definitions(-DABSPACE_LOGS)
endif()

# Port type
option(NDK_PORT "This should be on if the game is done with Android NDK (has an android_main entry point)" OFF)
if (NDK_PORT)
  add_definitions(-DNDK_PORT)
endif()

option(USE_SCELIBC_IO "Use SceLibcBridge for IO and some other std functions" ON)
if (USE_SCELIBC_IO)
  add_definitions(-DUSE_SCELIBC_IO)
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
option(DUMP_COMPILED_SHADERS "When using GLSL or CG shader format, cache compiled shaders on disk" OFF)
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
  add_definitions(-DFALSOJNI_DEBUGLEVEL=1)
  # Uncomment this for verbose FalsoJNI logging:
  #add_definitions(-DFALSOJNI_DEBUGLEVEL=0)
  # Uncomment this for OpenGL logging:
  #add_definitions(-DDEBUG_OPENGL)
  # Uncomment this for so_util logging:
  #add_definitions(-DSO_UTIL_VERBOSE=1)
  # Uncomment this for verbose FalsoNDK logging (separate things):
  #add_definitions(-DDEBUG_POLL_AND_WAKE=1)
  #add_definitions(-DDEBUG_EPOLL=1)
  #add_definitions(-DDEBUG_PIPEFD=1)
  #add_definitions(-DDEBUG_CALLBACKS=1)
  # Space-separated flags passed to vitaGL
  set(VITAGL_MAKE_FLAGS "SOFTFP_ABI=1 TEST=1 LOG_ERRORS=1 NO_SPLASHSCREEN=1 HAVE_SHADER_CACHE=1")
else()
  # Space-separated flags passed to vitaGL
  set(VITAGL_MAKE_FLAGS "SOFTFP_ABI=1 NO_DEBUG=1 NO_SPLASHSCREEN=1 HAVE_SHADER_CACHE=1")
endif()

# makes sincos, sincosf, etc. visible
add_definitions(-D_GNU_SOURCE -D__POSIX_VISIBLE=999999)

# Keep the build machine's paths out of messages
add_compile_options("-fmacro-prefix-map=${CMAKE_SOURCE_DIR}/=")

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wl,-q -mfloat-abi=softfp -std=gnu11 -Wno-deprecated -Werror=implicit-function-declaration")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wl,-q -mfloat-abi=softfp -std=gnu++20 -Wno-write-strings -Wno-psabi")

if (CMAKE_BUILD_TYPE STREQUAL "Debug")
    # Debug means logging here, not slow code: its timings should tell something
    # about Release.  CMake's own -O0 -DDEBUG (which also switches on dlmalloc's
    # self-checks) would come last and win.
    set(CMAKE_C_FLAGS_DEBUG "")
    set(CMAKE_CXX_FLAGS_DEBUG "")
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -O2 -g3 -fno-omit-frame-pointer")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -O2 -g3 -fno-omit-frame-pointer")
else ()
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -O3 -g0 -ffast-math")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -O3 -g0 -ffast-math")
endif()

# The port's Lua additions are embedded into the eboot.
find_package(Python3 COMPONENTS Interpreter REQUIRED)
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/generated/vita")
if (ABSPACE_TOUCH_SCRIPT)
  set(VITA_LUA_TEST "${CMAKE_SOURCE_DIR}/source/vita/tour.lua")
endif()
add_custom_command(
  OUTPUT "${CMAKE_BINARY_DIR}/generated/vita/vita_lua.h"
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/embed_lua.py"
          "${CMAKE_SOURCE_DIR}/source/vita/vita.lua" "${CMAKE_BINARY_DIR}/generated/vita/vita_lua.h" ${VITA_LUA_TEST}
  DEPENDS "${CMAKE_SOURCE_DIR}/source/vita/vita.lua" ${VITA_LUA_TEST} "${CMAKE_SOURCE_DIR}/tools/embed_lua.py"
  VERBATIM)

add_custom_command(
  OUTPUT "${CMAKE_BINARY_DIR}/generated/vita/menu_lua.h"
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/embed_lua.py"
          "${CMAKE_SOURCE_DIR}/source/vita/menu.lua" "${CMAKE_BINARY_DIR}/generated/vita/menu_lua.h"
  DEPENDS "${CMAKE_SOURCE_DIR}/source/vita/menu.lua" "${CMAKE_SOURCE_DIR}/tools/embed_lua.py"
  VERBATIM)

file(GLOB LIVEAREA_FRAMES "${CMAKE_SOURCE_DIR}/extras/livearea/frame*.png")
add_custom_command(
  OUTPUT "${CMAKE_BINARY_DIR}/generated/vita/livearea.h"
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/make_livearea.py"
          "${CMAKE_SOURCE_DIR}/extras/livearea" "${VITA_APP_NAME}" "${CMAKE_BINARY_DIR}/generated/vita/livearea.h"
  DEPENDS "${CMAKE_SOURCE_DIR}/tools/make_livearea.py"
          "${CMAKE_SOURCE_DIR}/extras/livearea/icon0.png" "${CMAKE_SOURCE_DIR}/extras/livearea/pic0.png"
          "${CMAKE_SOURCE_DIR}/extras/livearea/startup.png" "${CMAKE_SOURCE_DIR}/extras/livearea/bg0.png"
          "${CMAKE_SOURCE_DIR}/extras/livearea/template.xml" ${LIVEAREA_FRAMES}
  VERBATIM)

file(GLOB LANG_FILES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/source/vita/lang/*.txt")
add_custom_command(
  OUTPUT "${CMAKE_BINARY_DIR}/generated/vita/i18n_data.h"
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/make_lang.py"
          "${CMAKE_SOURCE_DIR}/source/vita/lang" "${CMAKE_BINARY_DIR}/generated/vita/i18n_data.h"
  DEPENDS ${LANG_FILES} "${CMAKE_SOURCE_DIR}/tools/make_lang.py"
  VERBATIM)

set(SOURCES
    source/main.c
    source/fusion.c
    source/audio.c
    source/dynlib.c
    source/java.c
    source/patch.c
    source/lookup.c
    source/lua_fast.c
    source/preload.c
    source/particles.c
    source/physics.c
    source/step.c
    source/sprites.c
    source/binding.c
    source/flush.c
    source/draw.c
    source/vita/overlay.c
    source/vita/credit.c
    source/vita/shortcut.c
    ${CMAKE_BINARY_DIR}/generated/vita/livearea.h
    ${CMAKE_BINARY_DIR}/generated/vita/vita_lua.h
    ${CMAKE_BINARY_DIR}/generated/vita/menu_lua.h
    source/vita/i18n.c
    ${CMAKE_BINARY_DIR}/generated/vita/i18n_data.h
    source/reimpl/apk.c
    source/reimpl/bits/_ctype.c
    source/reimpl/compat_extra.c
    source/reimpl/errno.c
    source/reimpl/fast_sincos.c
    source/reimpl/io.c
    source/reimpl/saves.c
    source/reimpl/log.c
    source/reimpl/mem.c
    source/reimpl/net_offline.c
    source/reimpl/pthr.c
    source/reimpl/sys.c
    source/reimpl/time64.c
    source/utils/clocks.c
    source/utils/dialog.c
    source/utils/glutil.c
    source/utils/glqueue.c
    source/utils/init.c
    source/utils/logger.c
    source/utils/stats.c
    source/utils/sampler.c
    source/utils/utils.c
    lib/falso_jni/FalsoJNI.c
    lib/falso_jni/FalsoJNI_ImplBridge.c
    lib/falso_jni/FalsoJNI_Logger.c
    lib/falso_jni/converter.c
    lib/sha1/sha1.c
    lib/dlmalloc/dlmalloc.c
    lib/so_util/so_util.c)

if(NOT NDK_PORT)
list(APPEND SOURCES
  source/reimpl/asset_manager.cpp
  source/reimpl/controls.c
  source/reimpl/controls.h)
endif()

add_executable(${CMAKE_PROJECT_NAME} ${SOURCES})
set_source_files_properties(source/reimpl/fast_sincos.c source/physics.c PROPERTIES COMPILE_OPTIONS "-fno-fast-math")
set_source_files_properties(source/step.c PROPERTIES COMPILE_OPTIONS "-marm;-fno-fast-math")
set_source_files_properties(source/draw.c PROPERTIES COMPILE_OPTIONS "-marm")
set_source_files_properties(source/sprites.c source/binding.c PROPERTIES COMPILE_OPTIONS "-marm;-O3;-fno-fast-math;-ffp-contract=off")
set_source_files_properties(lib/dlmalloc/dlmalloc.c PROPERTIES
  COMPILE_DEFINITIONS "USE_DL_PREFIX=1;USE_LOCKS=0;HAVE_MMAP=0;HAVE_MREMAP=0;MORECORE=abspace_dl_morecore;malloc_getpagesize=4096")

add_subdirectory(lib/libc_bridge)
add_dependencies(${CMAKE_PROJECT_NAME} SceLibcBridge)

if(NDK_PORT)
  add_subdirectory(lib/falso_ndk)
  add_dependencies(${CMAKE_PROJECT_NAME} FalsoNDK)
endif()

# VitaGL built from lib/vitagl via its own Makefile.
# Made this way so that testing quick adjustments to VitaGL is possible,
# as well as changing build flags in a fast and efficient way.
separate_arguments(VITAGL_MAKE_ARGS UNIX_COMMAND "${VITAGL_MAKE_FLAGS}")

set(VITAGL_DIR ${CMAKE_SOURCE_DIR}/lib/vitagl)
set(VITAGL_LIB ${VITAGL_DIR}/libvitaGL.a)

# vitaGL builds inside its own source tree, which every build directory shares.
# Check the flags at build time so Release never links objects left by Debug.
include(ProcessorCount)
ProcessorCount(VITAGL_NPROC)
if (VITAGL_NPROC EQUAL 0)
  set(VITAGL_NPROC 4)
endif()

find_program(VITAGL_MAKE_EXECUTABLE NAMES make gmake mingw32-make REQUIRED)

add_custom_target(vitaGL_build
                  COMMAND ${CMAKE_COMMAND} -DVITAGL_DIR=${VITAGL_DIR} -DVITAGL_LIB=${VITAGL_LIB}
                          -DFLAGS=${VITAGL_MAKE_FLAGS} -DSTAMP=${CMAKE_SOURCE_DIR}/.vitagl_flags.tmp
                          -P ${CMAKE_SOURCE_DIR}/cmake/vitagl-stamp.cmake
                  COMMAND ${VITAGL_MAKE_EXECUTABLE} -C ${VITAGL_DIR} -j${VITAGL_NPROC} ${VITAGL_MAKE_ARGS}
                  BYPRODUCTS ${VITAGL_LIB}
                  COMMENT "Building VitaGL"
                  VERBATIM)

add_library(vitaGL STATIC IMPORTED)
set_target_properties(vitaGL PROPERTIES
                      IMPORTED_LOCATION ${VITAGL_LIB}
                      INTERFACE_INCLUDE_DIRECTORIES ${VITAGL_DIR}/source)
add_dependencies(${CMAKE_PROJECT_NAME} vitaGL_build)

target_include_directories(${CMAKE_PROJECT_NAME} SYSTEM
                           PUBLIC ${CMAKE_SOURCE_DIR}/lib
                           )

target_include_directories(${CMAKE_PROJECT_NAME}
                           PUBLIC ${CMAKE_SOURCE_DIR}/source ${CMAKE_BINARY_DIR}/generated
                           )

if(NDK_PORT)
  target_link_libraries(${CMAKE_PROJECT_NAME}
                        FalsoNDK
                        )
endif()

target_link_libraries(${CMAKE_PROJECT_NAME}
                      -Wl,--whole-archive pthread -Wl,--no-whole-archive
                      OpenSLES
                      sndfile
                      mp3lame
                      mpg123
                      opus
                      vorbis
                      ogg
                      vorbisenc
                      vorbisfile
                      FLAC
                      stdc++
                      vitaGL
                      vitashark
                      SceShaccCgExt
                      taihen_stub
                      SceKernelThreadMgr_stub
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
                      )

vita_create_self(eboot.bin ${CMAKE_PROJECT_NAME} UNSAFE NOASLR)

find_package(Python3 COMPONENTS Interpreter REQUIRED)
find_program(VITA_MKSFOEX_EXECUTABLE NAMES vita-mksfoex REQUIRED)
find_program(VITA_PACK_VPK_EXECUTABLE NAMES vita-pack-vpk REQUIRED)
set(ABSPACE_VPK_PATH "${CMAKE_BINARY_DIR}/${VITA_VPKNAME}.vpk")
set(ABSPACE_SFO_PATH "${CMAKE_BINARY_DIR}/${VITA_VPKNAME}_param.sfo")
add_custom_command(
  OUTPUT "${ABSPACE_VPK_PATH}"
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/package_vpk.py"
          --output "${ABSPACE_VPK_PATH}"
          --eboot "${CMAKE_BINARY_DIR}/eboot.bin"
          --sfo "${ABSPACE_SFO_PATH}"
          --mksfoex "${VITA_MKSFOEX_EXECUTABLE}"
          --vpk-tool "${VITA_PACK_VPK_EXECUTABLE}"
          --extras "${CMAKE_SOURCE_DIR}/extras"
          --title-id "${VITA_TITLEID}"
          --app-name "${VITA_APP_NAME}"
          --version "${VITA_VERSION}"
  DEPENDS eboot.bin
          "${CMAKE_SOURCE_DIR}/tools/package_vpk.py"
          "${CMAKE_SOURCE_DIR}/extras/cpuinfo"
          "${CMAKE_SOURCE_DIR}/extras/meminfo"
          "${CMAKE_SOURCE_DIR}/extras/urandom"
          "${CMAKE_SOURCE_DIR}/extras/livearea/icon0.png"
          "${CMAKE_SOURCE_DIR}/extras/livearea/pic0.png"
          "${CMAKE_SOURCE_DIR}/extras/livearea/startup.png"
          "${CMAKE_SOURCE_DIR}/extras/livearea/bg0.png"
          "${CMAKE_SOURCE_DIR}/extras/livearea/template.xml" ${LIVEAREA_FRAMES}
  COMMENT "Packaging ${VITA_VPKNAME}.vpk (wrapper files only)"
  VERBATIM)
add_custom_target(${VITA_VPKNAME}_vpk ALL DEPENDS "${ABSPACE_VPK_PATH}")

add_custom_target(send
                  COMMAND echo destroy | nc ${PSVITAIP} 1338
                  COMMAND echo destroy | nc ${PSVITAIP} 1338
                  COMMAND curl -T eboot.bin ftp://${PSVITAIP}:1337/ux0:/app/${VITA_TITLEID}/
                  COMMAND echo launch ${VITA_TITLEID} | nc ${PSVITAIP} 1338
                  DEPENDS ${ABSPACE_VPK_PATH}
                  )

add_custom_target(send_kvdb
                  COMMAND echo destroy | nc ${PSVITAIP} 1338
                  COMMAND curl -T eboot.bin ftp://${PSVITAIP}:1337/ux0:/app/${VITA_TITLEID}/
                  COMMAND echo launch ux0:/app/${VITA_TITLEID}/eboot.bin | nc ${PSVITAIP} 1338
                  DEPENDS ${ABSPACE_VPK_PATH}
                  )

add_custom_target(dump
                  COMMAND ${CMAKE_SOURCE_DIR}/extras/scripts/get_dump.sh ${PSVITAIP}
                  COMMAND python3 ${PARSECOREPATH} coredump ${CMAKE_PROJECT_NAME}
                  )

add_custom_target(reboot
                  COMMAND echo reboot | nc ${PSVITAIP} 1338
                  )
