add_library(onion_plugin_ui STATIC source/plugin_ui.cpp)
onion_configure_library(onion_plugin_ui CXX_STANDARD 20 NO_EXCEPTIONS)
target_include_directories(onion_plugin_ui PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
