file(GLOB _daemon_sources CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/source/*.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/source/*.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/source/*.s"
  "${CMAKE_CURRENT_SOURCE_DIR}/include/*.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/include/*.hpp"
)

set(_miniz_c "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/cheat_support/miniz.c")
set_source_files_properties("${_miniz_c}" PROPERTIES COMPILE_FLAGS "-w")

add_executable(daemon ${_daemon_sources} "${_miniz_c}")
onion_configure_executable(daemon C_STANDARD 11 CXX_STANDARD 20)
target_include_directories(daemon PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/cheat_support"
)
add_dependencies(daemon onion_version)
# Supervises private :9020 via external :9021 (raw ELF bytes), then restarts
# staged /data/OnionHEN/bin/util.elf via private :9020 file: URI.
target_link_libraries(daemon PRIVATE
  onion_ipc
  onion_settings
  onion_proc
  onion_rtld
  onion_fps
  onion_x64_reloc
  onion_platform
  onion_ready
  onion_lifecycle
  onion_patch
  onion_plugin_session
  onion_plugin_bridge
  onion_plugin_manager
  onion_elfldr
  onion_sprx
  onion_elfldr_remote
  NineS
  SceSystemService
  SceNotification
  SceUserService
  SceAudioOut
  SceNetCtl
  SceSysCore
  kernel_sys
)
