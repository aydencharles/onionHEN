# OnionHEN platform leaves: fs / log / net / notify

add_library(onion_platform STATIC
  source/base64.c
  source/fs.c
  source/tree.c
  source/log.c
  source/net.c
  source/notify.c
  source/notify_i18n.c
  source/sha1.c
  source/runtime_bins.c
)
onion_configure_library(onion_platform C_STANDARD 11)
onion_add_i18n_catalog(
  TARGET onion_platform
  CATALOG notifications
  OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/notify_i18n_catalog.inc"
)
target_include_directories(onion_platform
  PUBLIC  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated"
)
target_link_libraries(onion_platform PUBLIC onion_cjson)
