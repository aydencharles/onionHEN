# OnionHEN shared Detour + hde64 (shellui injectees)

add_library(onion_detour STATIC
  source/detour.cpp
  source/hde64.cpp
  source/hotpatch.cpp
  source/trampoline_arena.cpp
  source/x64_relocator.cpp
)
onion_configure_library(onion_detour C_STANDARD 11 CXX_STANDARD 20 NO_EXCEPTIONS C_G0)
target_include_directories(onion_detour PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
# Logging symbols (shellui_log) come from onion_ipc at final link.
target_link_libraries(onion_detour PUBLIC onion_platform PRIVATE onion_ipc)
