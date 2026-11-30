cmake_minimum_required(VERSION 3.20)

set(basename "onion_patch")
project(${basename} C CXX)

onion_module_prologue(C_STANDARD 11 CXX_STANDARD 20)
set(D_CWD "${PROJECT_SOURCE_DIR}")

add_library(${PROJECT_NAME} STATIC
  source/cheat_file_model.c
  source/cheat_applier.cpp
  source/patch_engine.cpp
  source/target_coordinator.cpp
)
set_target_properties(${PROJECT_NAME} PROPERTIES OUTPUT_NAME "${PROJECT_NAME}")
set(CMAKE_C_FLAGS "${ONION_PS5_TARGET_FLAGS_MARCH} -fPIC -fstack-protector-all -O2 -Wall -Wextra -Werror")
set(CMAKE_CXX_FLAGS "${ONION_PS5_TARGET_FLAGS_MARCH} -fPIC -fstack-protector-all -O2 -Wall -Wextra -Werror")

target_include_directories(${PROJECT_NAME}
  PUBLIC "${D_CWD}/include"
  PRIVATE "${D_CWD}/../libonion_platform/include"
)
target_link_libraries(${PROJECT_NAME} PUBLIC onion_platform)
add_dependencies(${PROJECT_NAME} onion_platform)
