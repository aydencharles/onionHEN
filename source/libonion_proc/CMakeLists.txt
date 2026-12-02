add_library(onion_proc STATIC
  source/proc.cpp
  source/ucred.cpp
  source/proc_query.cpp
  source/proc_dmap.cpp
)
onion_configure_library(onion_proc C_STANDARD 11 CXX_STANDARD 20 NO_EXCEPTIONS)
target_include_directories(onion_proc PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(onion_proc PRIVATE onion_platform)
