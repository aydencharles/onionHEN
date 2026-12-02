# Foreign payload conflict detection (process-name strategies)

add_library(onion_conflict STATIC source/conflict.c)
onion_configure_library(onion_conflict C_STANDARD 11)
target_include_directories(onion_conflict PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(onion_conflict PUBLIC onion_proc)
