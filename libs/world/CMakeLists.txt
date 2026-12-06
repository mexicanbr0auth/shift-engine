add_library(shift_world STATIC
  src/world.cpp
  src/stream.cpp
  src/road_follow.cpp
  src/collision.cpp
  src/tod.cpp
  src/vfx.cpp
  src/smashables.cpp
  src/world_anim.cpp
  src/world_pvs.cpp
  src/cell_streamer.cpp
  src/world_backend.cpp
  src/sky_lighting.cpp
  src/material_profile.cpp)
if(SHIFT_HAVE_X64_ASM)
  target_sources(shift_world PRIVATE src/spectator_skin_avx2.asm)
elseif(SHIFT_HAVE_ARM64_ASM)
  target_sources(shift_world PRIVATE src/spectator_skin_neon.S)
endif()
target_include_directories(shift_world PUBLIC include)
target_link_libraries(shift_world PUBLIC fh1data shift_drive shift_vfs)
if(ANDROID)
  # stream.cpp uses dynamic_cast to recognize the fallback ground streamer.
  # Keep RTTI disabled project-wide on Android, but enable it for this TU.
  set_source_files_properties(src/stream.cpp PROPERTIES COMPILE_OPTIONS "-frtti")
endif()
if(MSVC)
  target_compile_options(shift_world PRIVATE $<$<COMPILE_LANGUAGE:C,CXX>:/W4>)
else()
  target_compile_options(shift_world PRIVATE -Wall -Wextra)
endif()
