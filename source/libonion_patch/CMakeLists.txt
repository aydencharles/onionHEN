add_library(onion_patch STATIC
  source/cheat_file_model.c
  source/cheat_applier.cpp
  source/patch_engine.cpp
  source/target_coordinator.cpp
)
onion_configure_library(onion_patch C_STANDARD 11 CXX_STANDARD 20)
target_include_directories(onion_patch PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(onion_patch PUBLIC onion_platform)
