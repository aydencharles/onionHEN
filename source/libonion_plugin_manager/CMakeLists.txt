add_library(onion_plugin_manager STATIC
  source/plugin_descriptor.cpp
  source/plugin_manager.cpp
)
onion_configure_library(onion_plugin_manager CXX_STANDARD 20)
target_include_directories(onion_plugin_manager PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
