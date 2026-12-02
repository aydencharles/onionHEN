# OnionHEN shared IPC client (injectee-side: shellui)

add_library(onion_ipc STATIC
  source/ipc_client.cpp
  source/ipc_router.cpp
  source/ipc_server.cpp
)
onion_configure_library(onion_ipc C_STANDARD 11 CXX_STANDARD 20 NO_EXCEPTIONS C_G0)
target_include_directories(onion_ipc PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(onion_ipc PUBLIC onion_platform PRIVATE onion_cjson)
