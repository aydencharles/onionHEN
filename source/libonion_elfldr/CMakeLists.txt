# OnionHEN shared ptrace + ELF inject primitives (single authid policy).

add_library(onion_elfldr STATIC
  source/pt.c
  source/elfldr.c
)
onion_configure_library(onion_elfldr C_STANDARD 17 PROFILE nostdlib_c)
# Authid policy: no per-syscall flip in pt.c; injectors elevate once at entry.
target_compile_definitions(onion_elfldr PRIVATE ONION_ELFLDR_NO_PER_CALL_AUTHID=1)
target_include_directories(onion_elfldr
  PUBLIC  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  PRIVATE "${ONIONHEN_SOURCE_DIR}/libonion_platform/include"
)
