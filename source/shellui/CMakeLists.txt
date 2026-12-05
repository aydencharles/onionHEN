file(GLOB _shellui_sources CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/src/*.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/*.s"
  "${CMAKE_CURRENT_SOURCE_DIR}/include/*.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/include/*.hpp"
)

add_executable(shellui ${_shellui_sources})
onion_configure_executable(shellui C_STANDARD 11 CXX_STANDARD 20)
onion_add_i18n_catalog(
  TARGET shellui
  CATALOG toolbox
  OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/toolbox_i18n_catalog.inc"
)

# A/B: disable HomeUI top-nav Hermes patch without editing sources.
#   cmake -DONIONHEN_SHELLUI_HOMEUI_TOP_NAV_PATCH=OFF ...
option(ONIONHEN_SHELLUI_HOMEUI_TOP_NAV_PATCH
  "Patch HomeUI top-nav Fps slot into OnionHEN entry" ON)
if(NOT ONIONHEN_SHELLUI_HOMEUI_TOP_NAV_PATCH)
  target_compile_definitions(shellui PRIVATE SHELLUI_HOMEUI_TOP_NAV_PATCH=0)
  message(STATUS "shellui: HomeUI top-nav patch DISABLED")
endif()

target_compile_options(shellui PRIVATE
  -Wno-nested-anon-types
  -Wno-gnu-anonymous-struct
  -Wno-zero-length-array
)
target_include_directories(shellui PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  "${CMAKE_CURRENT_BINARY_DIR}/generated"
  "${ONIONHEN_SOURCE_DIR}/libonion_fps/include"
  "${ONIONHEN_THIRD_PARTY_DIR}/sha1"
)
add_dependencies(shellui onion_version)
target_link_libraries(shellui PRIVATE
  onion_payload
  onion_detour
  onion_proc
  onion_platform
  onion_ipc
  onion_settings
  onion_ready
  onion_plugin_ui
  onion_plugin_bridge
  onion_plugin_manager
  SceRegMgr
  SceSystemService
  SceUserService
  SceAudioOut
  SceNetCtl
)
