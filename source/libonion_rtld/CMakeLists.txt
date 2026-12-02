add_library(onion_rtld STATIC source/rtld_inspector.cpp)
onion_configure_library(onion_rtld C_STANDARD 11 CXX_STANDARD 20)
target_include_directories(onion_rtld PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(onion_rtld PUBLIC onion_platform)
