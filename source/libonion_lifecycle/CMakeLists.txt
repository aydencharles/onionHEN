add_library(onion_lifecycle STATIC
  source/app_lifecycle.cpp
  source/kqueue_reactor.cpp
)
onion_configure_library(onion_lifecycle CXX_STANDARD 20 NO_EXCEPTIONS)
target_include_directories(onion_lifecycle PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
