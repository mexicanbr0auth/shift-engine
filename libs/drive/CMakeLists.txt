add_library(shift_drive STATIC
  src/vehicle.cpp
  src/from_bake.cpp
  src/mesh_ground.cpp
  src/from_physics.cpp
  src/profile_ground.cpp
  src/oracle_lap.cpp
  src/save.cpp
  src/cameras.cpp
  src/controls.cpp
  src/rumble.cpp
  src/ai_driver.cpp
  src/contact.cpp
  src/rewind.cpp
  src/driving_line.cpp
  src/lamps.cpp
  src/damage.cpp
  src/replay.cpp
  src/wheel_ffb.cpp
  src/dualsense.cpp
  src/head_tracking.cpp
  src/telemetry_udp.cpp
  src/netplay.cpp
  src/netplay_transport.cpp
  src/trainer.cpp
  src/motorsport_sim.cpp
  src/surface_types.cpp)
if(SHIFT_HAVE_X64_ASM)
  target_sources(shift_drive PRIVATE src/bvh8_avx2.asm)
elseif(SHIFT_HAVE_ARM64_ASM)
  target_sources(shift_drive PRIVATE src/bvh8_neon.S)
endif()
target_include_directories(shift_drive PUBLIC include)
target_link_libraries(shift_drive PUBLIC shift_cars PRIVATE shift_sqlite3)
if(WIN32)
  target_link_libraries(shift_drive PRIVATE dinput8 dxguid ws2_32)
endif()
if(MSVC)
  target_compile_options(shift_drive PRIVATE $<$<COMPILE_LANGUAGE:C,CXX>:/W4>)
else()
  target_compile_options(shift_drive PRIVATE -Wall -Wextra)
endif()
