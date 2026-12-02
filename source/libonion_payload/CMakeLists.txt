# OnionHEN user Payload helpers (strict private :9020 + exact PID files)

add_library(onion_payload STATIC
  source/payload.c
  source/payload_config.c
)
onion_configure_library(onion_payload C_STANDARD 11)
target_include_directories(onion_payload PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(onion_payload PUBLIC onion_proc onion_platform PRIVATE onion_cjson)
