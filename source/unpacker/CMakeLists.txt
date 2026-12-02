set(_lzma_root "${ONIONHEN_THIRD_PARTY_DIR}/7zip_sdk/C")
set(_lzma_sources
  "${_lzma_root}/LzmaLib.c"
  "${_lzma_root}/Alloc.c"
  "${_lzma_root}/LzmaEnc.c"
  "${_lzma_root}/LzFind.c"
  "${_lzma_root}/LzFindMt.c"
  "${_lzma_root}/CpuArch.c"
  "${_lzma_root}/LzmaDec.c"
  "${_lzma_root}/Threads.c"
  "${_lzma_root}/LzFindOpt.c"
)

add_executable(OnionHEN
  source/main.c
  source/bootstrap_acquire.c
  source/bootstrap_payload.c
  source/bootstrap_cache.c
  ${_lzma_sources}
)
onion_configure_executable(OnionHEN
  C_STANDARD 11
  CXX_STANDARD 20
  NO_GC_SECTIONS
  NO_CXX_PEDANTIC
  RELEASE_O3
)
set_target_properties(OnionHEN PROPERTIES LINKER_LANGUAGE CXX)

set_source_files_properties(
  "${CMAKE_CURRENT_SOURCE_DIR}/source/bootstrap_payload.c"
  PROPERTIES OBJECT_DEPENDS
    "${ONIONHEN_OUT_BIN}/bootstrapper.elf.lzma;${ONIONHEN_OUT_BIN}/bootstrapper.elf.lzma.size;${ONIONHEN_OUT_BIN}/bootstrapper.elf.sha1"
)
target_include_directories(OnionHEN PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  "${_lzma_root}"
)
target_compile_definitions(OnionHEN PRIVATE
  ONIONHEN_BOOTSTRAPPER_LZMA="${ONIONHEN_OUT_BIN}/bootstrapper.elf.lzma"
  ONIONHEN_BOOTSTRAPPER_SIZE="${ONIONHEN_OUT_BIN}/bootstrapper.elf.lzma.size"
  ONIONHEN_BOOTSTRAPPER_SHA1="${ONIONHEN_OUT_BIN}/bootstrapper.elf.sha1"
)
target_link_libraries(OnionHEN PRIVATE
  onion_platform
  onion_conflict
  onion_elfldr_remote
)
add_dependencies(OnionHEN bootstrapper_packed)
