add_library(onion_sprx STATIC
  source/sprx_loader.cpp
  source/sprx_catalog.cpp
  source/sprx_plugin_manager.cpp
  source/ptrace_sprx_runtime.cpp
)
onion_configure_library(onion_sprx CXX_STANDARD 20 PROFILE sprx)
target_include_directories(onion_sprx
  PUBLIC  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  PRIVATE "${ONIONHEN_SOURCE_DIR}/libonion_platform/include"
)
target_link_libraries(onion_sprx PUBLIC onion_elfldr onion_proc)
