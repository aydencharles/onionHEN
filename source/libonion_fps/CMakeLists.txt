add_library(onion_fps STATIC
  source/fps_formula.cpp
  source/fps_dce.cpp
  source/fps_agc.cpp
  source/fps_publish.cpp
  source/fps_bc.cpp
  "${ONIONHEN_SOURCE_DIR}/libonion_detour/source/hde64.cpp"
)
onion_configure_library(onion_fps C_STANDARD 11 CXX_STANDARD 20 NO_EXCEPTIONS)
target_include_directories(onion_fps
  PUBLIC  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  PRIVATE "${ONIONHEN_SOURCE_DIR}/libonion_detour/include"
)
target_link_libraries(onion_fps PUBLIC onion_proc onion_rtld PRIVATE onion_platform)
