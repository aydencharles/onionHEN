add_executable(onion_elfldr_server source/main.c)
onion_configure_executable(onion_elfldr_server
  C_STANDARD 17
  OUTPUT_NAME "onion_elfldr.elf"
  NO_GC_SECTIONS
  NO_CXX_PEDANTIC
  RELEASE_O3
)
target_compile_definitions(onion_elfldr_server PRIVATE
  _POSIX_SOURCE
  _POSIX_C_SOURCE=200112
  __BSD_VISIBLE=1
  __XSI_VISIBLE=500
)
target_compile_options(onion_elfldr_server PRIVATE
  $<$<NOT:$<CONFIG:Release>>:-O2>
)
target_link_libraries(onion_elfldr_server PRIVATE onion_platform onion_elfldr)
