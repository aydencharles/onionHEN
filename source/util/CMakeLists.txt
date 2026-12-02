file(GLOB _util_sources CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/source/*.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/source/*.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/source/*.s"
  "${CMAKE_CURRENT_SOURCE_DIR}/source/cheats/*.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/source/cheats/*.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/source/cheats/sync/*.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/include/*.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/include/*.hpp"
)
file(GLOB _util_cheat_support_sources CONFIGURE_DEPENDS
  "${ONIONHEN_THIRD_PARTY_DIR}/cheat_support/*.c"
)

add_executable(util ${_util_sources} ${_util_cheat_support_sources})
onion_configure_executable(util C_STANDARD 11 CXX_STANDARD 20)
target_compile_options(util PRIVATE
  -Wno-unused-const-variable
  -Wno-deprecated-declarations
)

set(ONION_CURL_ROOT "${PS5_PAYLOAD_SDK}/target/user/homebrew")
set(ONION_CURL_CA_BUNDLE "${ONION_CURL_ROOT}/etc/ca-bundle.crt")
if(NOT EXISTS "${ONION_CURL_ROOT}/include/curl/curl.h" OR
   NOT EXISTS "${ONION_CURL_ROOT}/lib/libcurl.a" OR
   NOT EXISTS "${ONION_CURL_CA_BUNDLE}")
  message(FATAL_ERROR
    "PS5 payload SDK libcurl and CA bundle are required for cheat catalog HTTP "
    "(looked in ${ONION_CURL_ROOT}).")
endif()

# CBC for MC4 / ShnExt AES; CA bundle embedded via .incbin.
target_compile_definitions(util PRIVATE
  CBC=1
  CURL_STATICLIB
  ONION_CURL_CA_BUNDLE="${ONION_CURL_CA_BUNDLE}"
)
set_source_files_properties(
  "${CMAKE_CURRENT_SOURCE_DIR}/source/cheats/sync/http_transport_ps5.cpp"
  PROPERTIES OBJECT_DEPENDS "${ONION_CURL_CA_BUNDLE}"
)

target_include_directories(util PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  "${ONIONHEN_THIRD_PARTY_DIR}/cheat_support"
  "${ONIONHEN_THIRD_PARTY_DIR}/keystone/include"
)
target_include_directories(util SYSTEM PRIVATE "${ONION_CURL_ROOT}/include")
target_link_directories(util PRIVATE
  "${ONIONHEN_THIRD_PARTY_DIR}/keystone/lib"
  "${ONION_CURL_ROOT}/lib"
  "${PS5_PAYLOAD_SDK}/target/lib"
)
target_link_libraries(util PRIVATE
  onion_patch
  onion_ipc
  onion_settings
  onion_proc
  onion_platform
  onion_payload
  onion_ready
  onion_elfldr_remote
  keystone
  SceSystemService
  SceUserService
  SceNotification
  SceNetCtl
  SceNet
  kernel_sys
  curl
  psl
  ssl
  crypto
  zstd
  z
)

set_source_files_properties(
  ${_util_cheat_support_sources}
  "${CMAKE_CURRENT_SOURCE_DIR}/source/cheats/sync/zip_archive.cpp"
  PROPERTIES COMPILE_OPTIONS "-Wno-error;-Wno-unused-function;-Wno-sign-compare;-Wno-unused-parameter"
)
file(GLOB _util_cheat_c_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/source/cheats/*.c")
set_source_files_properties(${_util_cheat_c_sources} PROPERTIES
  COMPILE_OPTIONS "-Wno-error;-Wno-unused-parameter;-Wno-sign-compare"
)
