cmake_minimum_required(VERSION 3.25)

project(shift_engine VERSION 0.3.5 LANGUAGES C CXX)
add_compile_definitions($<$<COMPILE_LANGUAGE:C,CXX>:SHIFT_ENGINE_VERSION="${PROJECT_VERSION}">)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(_shift_default_rt ON)
set(_shift_default_launcher ON)
set(_shift_default_tools ON)
set(_shift_default_tests ON)
if(ANDROID)
  set(_shift_default_rt OFF)
elseif(EMSCRIPTEN)
  set(_shift_default_rt OFF)
  set(_shift_default_launcher OFF)
  set(_shift_default_tools OFF)
  set(_shift_default_tests OFF)
endif()
option(SHIFT_BUILD_CARVIEW "Build the carview app (SDL3 + Vulkan/WebGPU)" ON)
option(SHIFT_BUILD_LAUNCHER "Build the unified cross-platform GUI launcher" ${_shift_default_launcher})
option(SHIFT_BUILD_TOOLS "Build desktop CLI helper apps (carbake, soundbake, corpus tools)" ${_shift_default_tools})
option(SHIFT_BUILD_TESTS "Build unit tests" ${_shift_default_tests})
option(SHIFT_ENABLE_RAY_TRACING "Compile Vulkan hardware ray tracing & path tracing backend" ${_shift_default_rt})
option(SHIFT_STATIC_RUNTIME "Link libstdc++/libgcc statically on Linux" ON)
option(SHIFT_MSVC_LTCG "Enable MSVC /GL + /LTCG whole-program optimization in Release" ON)
option(SHIFT_ENABLE_X64_ASM "Enable hand-written x86-64 AVX2/FMA/BMI1/F16C assembly kernels" ON)
option(SHIFT_ENABLE_ARM64_ASM "Enable hand-written ARM64 NEON/FP16 assembly kernels (Apple Silicon & ARM64)" ON)
set(SHIFT_ANDROID_ARM64_ARCH "armv8.2-a+lse+crc+fp16+dotprod" CACHE STRING
    "Android arm64-v8a -march target (use armv8-a for maximum legacy compatibility)")
set(SHIFT_WIN_ARCH "" CACHE STRING
    "Optional MSVC x64 SIMD target flag for Release builds (empty = baseline SSE2; AVX2/FMA/BMI1/F16C ASM kernels dispatch via CPUID)")

set(SHIFT_HAVE_X64_ASM OFF)
if(SHIFT_ENABLE_X64_ASM AND MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 8
   AND NOT CMAKE_VS_PLATFORM_NAME STREQUAL "ARM64"
   AND NOT CMAKE_SYSTEM_PROCESSOR MATCHES "ARM64|aarch64")
  enable_language(ASM_MASM)
  set(SHIFT_HAVE_X64_ASM ON)
endif()

set(SHIFT_HAVE_ARM64_ASM OFF)
if(SHIFT_ENABLE_ARM64_ASM AND NOT MSVC AND NOT EMSCRIPTEN)
  if((APPLE AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64)$")
     OR (ANDROID AND CMAKE_ANDROID_ARCH_ABI STREQUAL "arm64-v8a")
     OR (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64)$"))
    enable_language(ASM)
    set(SHIFT_HAVE_ARM64_ASM ON)
    add_compile_definitions($<$<COMPILE_LANGUAGE:C,CXX>:SHIFT_HAVE_ARM64_ASM=1>)
  endif()
endif()

if(MSVC)
  add_compile_options(
    $<$<COMPILE_LANGUAGE:C,CXX>:/utf-8>
    $<$<COMPILE_LANGUAGE:C,CXX>:/permissive->
    $<$<COMPILE_LANGUAGE:C,CXX>:/Zc:__cplusplus>
    $<$<COMPILE_LANGUAGE:C,CXX>:/MP>
    $<$<COMPILE_LANGUAGE:CXX>:/EHsc>)
  add_compile_options(
    $<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<CONFIG:Release>>:/Gw>
    $<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<CONFIG:Release>>:/Gy>
    $<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<CONFIG:Release>>:/Oi>
    $<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<CONFIG:Release>>:/Ot>
    $<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<CONFIG:Release>>:/Zc:inline>
    $<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<CONFIG:Release>>:/fp:contract>)
  if(CMAKE_SIZEOF_VOID_P EQUAL 8 AND SHIFT_WIN_ARCH
     AND NOT CMAKE_VS_PLATFORM_NAME STREQUAL "ARM64"
     AND NOT CMAKE_SYSTEM_PROCESSOR MATCHES "ARM64|aarch64")
    add_compile_options($<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<CONFIG:Release>>:${SHIFT_WIN_ARCH}>)
  endif()
  add_link_options(
    $<$<CONFIG:Release>:/OPT:REF>
    $<$<CONFIG:Release>:/OPT:ICF>
    $<$<CONFIG:Release>:/INCREMENTAL:NO>)
  if(SHIFT_MSVC_LTCG)
    add_link_options($<$<CONFIG:Release>:/LTCG>)
    if(NOT CMAKE_STATIC_LINKER_FLAGS_RELEASE MATCHES "/LTCG")
      string(APPEND CMAKE_STATIC_LINKER_FLAGS_RELEASE " /LTCG")
    endif()
  endif()
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
  if(SHIFT_HAVE_X64_ASM)
    add_compile_definitions($<$<COMPILE_LANGUAGE:C,CXX>:SHIFT_HAVE_X64_ASM=1>)
  endif()
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND SHIFT_STATIC_RUNTIME)
  add_link_options(-static-libstdc++ -static-libgcc)
endif()
if(ANDROID)
  # Tuned for modern ARMv8.2+ mobile SoCs (Snapdragon 8 Gen 2 / Cortex-X3 on Odin 2)
  # with ThinLTO O3, hardware LSE atomics/CRC32/FP16/dotprod, section GC, and safe ICF.
  add_compile_options($<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<CONFIG:Release>>:-flto=thin>
                      $<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<CONFIG:Release>>:-fno-semantic-interposition>
                      $<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<CONFIG:Release>>:-ffunction-sections>
                      $<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<CONFIG:Release>>:-fdata-sections>
                      $<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<CONFIG:Release>>:-fno-math-errno>
                      $<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<CONFIG:Release>>:-fno-trapping-math>
                      $<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<CONFIG:Release>>:-gline-tables-only>)
  if(CMAKE_ANDROID_ARCH_ABI STREQUAL "arm64-v8a")
    if(SHIFT_ANDROID_ARM64_ARCH)
      add_compile_options($<$<CONFIG:Release>:-march=${SHIFT_ANDROID_ARM64_ARCH}>)
    endif()
    add_compile_options($<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<CONFIG:Release>>:-mtune=cortex-x3>)
  endif()
  add_link_options($<$<CONFIG:Release>:-flto=thin> $<$<CONFIG:Release>:-Wl,--lto-O3>
                   $<$<CONFIG:Release>:-Wl,--gc-sections> $<$<CONFIG:Release>:-Wl,--icf=safe>)
elseif(EMSCRIPTEN)
  # Standalone WebAssembly + WebGPU build: WASM SIMD128 + pthreads + WasmFS OPFS.
  add_compile_options(-pthread -msimd128
                      $<$<CONFIG:Release>:-O3>
                      $<$<CONFIG:Release>:-fno-math-errno>
                      $<$<CONFIG:Release>:-fno-trapping-math>)
  add_link_options(-pthread -msimd128 $<$<CONFIG:Release>:-O3>)
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(Dependencies)

if(ANDROID)
  # Internalize project symbols (SDL_main & JNIEXPORT stay visible) and drop
  # unused C++ RTTI tables across project libraries/carview (SDL3/adrenotools untouched).
  add_compile_options(-fvisibility=hidden $<$<COMPILE_LANGUAGE:CXX>:-fvisibility-inlines-hidden>
                      $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>)
elseif(MSVC)
  # Whole-program optimization (/GL -> /LTCG) and RTTI removal across project
  # libraries/apps (SDL3/third-party untouched).
  add_compile_options($<$<COMPILE_LANGUAGE:CXX>:/GR->)
  if(SHIFT_MSVC_LTCG)
    add_compile_options($<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<CONFIG:Release>>:/GL>)
  endif()
endif()

# Refresh SHIFT_GIT_COMMIT automatically whenever HEAD or its active branch ref moves.
set(_shift_git_dir "${CMAKE_CURRENT_SOURCE_DIR}/.git")
if(EXISTS "${_shift_git_dir}" AND NOT IS_DIRECTORY "${_shift_git_dir}")
  file(READ "${_shift_git_dir}" _shift_gitdir_line)
  string(STRIP "${_shift_gitdir_line}" _shift_gitdir_line)
  if(_shift_gitdir_line MATCHES "^gitdir:[ \t]*(.+)$")
    set(_shift_git_dir "${CMAKE_MATCH_1}")
    if(NOT IS_ABSOLUTE "${_shift_git_dir}")
      get_filename_component(_shift_git_dir "${CMAKE_CURRENT_SOURCE_DIR}/${_shift_git_dir}" ABSOLUTE)
    endif()
  endif()
endif()
if(EXISTS "${_shift_git_dir}/HEAD")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_shift_git_dir}/HEAD")
  file(READ "${_shift_git_dir}/HEAD" _shift_git_head)
  string(STRIP "${_shift_git_head}" _shift_git_head)
  if(_shift_git_head MATCHES "^ref:[ \t]*(.+)$")
    set(_shift_git_ref "${_shift_git_dir}/${CMAKE_MATCH_1}")
    if(EXISTS "${_shift_git_ref}")
      set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_shift_git_ref}")
    elseif(EXISTS "${_shift_git_dir}/packed-refs")
      set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_shift_git_dir}/packed-refs")
    endif()
  endif()
endif()

add_subdirectory(libs/core)
add_subdirectory(libs/fh1data)
add_subdirectory(libs/vfs)
add_subdirectory(libs/data)
add_subdirectory(libs/catalog)
add_subdirectory(libs/cars)
add_subdirectory(libs/drive)
add_subdirectory(libs/world)
add_subdirectory(libs/audio)
add_subdirectory(libs/cutscene)
add_subdirectory(libs/traffic)
add_subdirectory(libs/freeroam)
add_subdirectory(libs/race)
add_subdirectory(libs/garage)
add_subdirectory(libs/profile)
add_subdirectory(libs/rhi)
add_subdirectory(libs/ui)
add_subdirectory(libs/setup)
add_subdirectory(games/fh1)
add_subdirectory(games/fh2)
add_subdirectory(games/fm3)
add_subdirectory(games/fm4)
add_subdirectory(games/demo_arcade)
if(SHIFT_BUILD_TOOLS)
  add_subdirectory(apps/fh1data-corpus)
  add_subdirectory(apps/event-restrictions-corpus)
  add_subdirectory(apps/car-corpus)
  add_subdirectory(apps/carbake)
  add_subdirectory(apps/drive)
  add_subdirectory(apps/soundbake)
  add_subdirectory(apps/traffic-census)
  add_subdirectory(apps/race-census)
  add_subdirectory(apps/profile-import)
  add_subdirectory(apps/re-tool)
endif()
if(SHIFT_BUILD_CARVIEW)
  add_subdirectory(apps/carview)
endif()
if(SHIFT_BUILD_LAUNCHER)
  add_subdirectory(apps/launcher)
endif()

if(ANDROID OR EMSCRIPTEN)
  foreach(_fp_target shift_audio shift_world shift_drive carview_render carview)
    if(TARGET ${_fp_target})
      target_compile_options(${_fp_target} PRIVATE $<$<CONFIG:Release>:-ffp-contract=fast>)
    endif()
  endforeach()
elseif(MSVC)
  # Keep shift_drive on /fp:contract (matching Android -ffp-contract=fast) so
  # IEEE-754 physics invariants and exact zero checks remain deterministic.
  foreach(_fp_target shift_audio shift_world carview_render carview shift_ffmpeg_avutil shift_ffmpeg_avcodec)
    if(TARGET ${_fp_target})
      target_compile_options(${_fp_target} PRIVATE $<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<CONFIG:Release>>:/fp:fast>)
    endif()
  endforeach()
endif()

if(SHIFT_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
