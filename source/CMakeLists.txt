cmake_minimum_required(VERSION 3.20)

project(OnionHEN C CXX ASM)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(ONIONHEN_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
set(PROJECT_ROOT "${ONIONHEN_SOURCE_DIR}")
get_filename_component(ONIONHEN_ROOT "${ONIONHEN_SOURCE_DIR}/.." ABSOLUTE)

set(ONIONHEN_THIRD_PARTY_DIR "${ONIONHEN_ROOT}/third_party" CACHE PATH
	"Third-party dependency source directory")
set(ONIONHEN_COMMON_DIR "${ONIONHEN_SOURCE_DIR}/common")
set(ONIONHEN_PS5_STUB_DIR "${ONIONHEN_SOURCE_DIR}/platform/ps5/stubs")
set(ONIONHEN_GENERATED_INCLUDE_DIR "${CMAKE_BINARY_DIR}/generated/include")
set(ONIONHEN_VERSION_HEADER
	"${ONIONHEN_GENERATED_INCLUDE_DIR}/onion/version.h")

list(APPEND CMAKE_MODULE_PATH "${ONIONHEN_SOURCE_DIR}/cmake")
include(OnionTarget)

# ---------------------------------------------------------------------------
# Artifact layout
#   ${CMAKE_BINARY_DIR}/bin  — ELFs (daemon, util, bootstrapper, OnionHEN, …)
#   ${CMAKE_BINARY_DIR}/lib  — built static libs (libonion_*, …)
# PS5 system-library stubs stay under source/platform/ps5/stubs.
# ---------------------------------------------------------------------------
set(ONIONHEN_OUT_BIN "${CMAKE_BINARY_DIR}/bin" CACHE PATH "ELF output directory")
set(ONIONHEN_OUT_LIB "${CMAKE_BINARY_DIR}/lib" CACHE PATH "Built static-lib output directory")

file(MAKE_DIRECTORY "${ONIONHEN_OUT_BIN}" "${ONIONHEN_OUT_LIB}")

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${ONIONHEN_OUT_BIN}")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${ONIONHEN_OUT_LIB}")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${ONIONHEN_OUT_LIB}")

onion_define_base_targets()

# Re-evaluate Git state on every build. The script preserves the header mtime
# when the version is unchanged, so incremental compilation remains cheap.
add_custom_target(onion_version
	COMMAND "${CMAKE_COMMAND}"
		"-DREPO_ROOT=${ONIONHEN_ROOT}"
		"-DOUTPUT_FILE=${ONIONHEN_VERSION_HEADER}"
		-P "${ONIONHEN_SOURCE_DIR}/cmake/GenerateVersionHeader.cmake"
	BYPRODUCTS "${ONIONHEN_VERSION_HEADER}"
	COMMENT "Generating OnionHEN build version"
	VERBATIM
)

# Shared vendored C/common helpers compiled once instead of per-consumer.
set(_onion_cjson_src "${ONIONHEN_THIRD_PARTY_DIR}/cjson/cJSON.cpp")
set_source_files_properties("${_onion_cjson_src}" PROPERTIES
	LANGUAGE C
	COMPILE_OPTIONS "-Wno-unreachable-code-generic-assoc"
)
add_library(onion_cjson STATIC "${_onion_cjson_src}")
onion_configure_library(onion_cjson C_STANDARD 11)
target_include_directories(onion_cjson PUBLIC
	"${ONIONHEN_THIRD_PARTY_DIR}/cjson"
)

add_library(onion_elfldr_remote STATIC
	"${ONIONHEN_COMMON_DIR}/elfldr_remote.c"
)
onion_configure_library(onion_elfldr_remote C_STANDARD 11)
target_compile_options(onion_elfldr_remote PRIVATE
	$<$<CONFIG:Release>:-Os -DNDEBUG>
)

add_library(onion_x64_reloc STATIC
	"${ONIONHEN_SOURCE_DIR}/libonion_detour/source/hde64.cpp"
	"${ONIONHEN_SOURCE_DIR}/libonion_detour/source/x64_relocator.cpp"
)
onion_configure_library(onion_x64_reloc C_STANDARD 11 CXX_STANDARD 20 NO_EXCEPTIONS)
target_include_directories(onion_x64_reloc PUBLIC
	"${ONIONHEN_SOURCE_DIR}/libonion_detour/include"
)

# Core libraries
add_subdirectory(libonion_platform)
add_subdirectory(libonion_proc)
add_subdirectory(libonion_ready)
add_subdirectory(libonion_settings)
add_subdirectory(libonion_ipc)
add_subdirectory(libonion_conflict)
add_subdirectory(libonion_payload)
add_subdirectory(libonion_rtld)
add_subdirectory(libonion_detour)
add_subdirectory(libonion_fps)
add_subdirectory(libonion_lifecycle)
add_subdirectory(libonion_patch)
add_subdirectory(libonion_plugin_ui)
add_subdirectory(libonion_plugin_bridge)
add_subdirectory(libonion_plugin_session)
add_subdirectory(libonion_plugin_manager)
add_subdirectory(libonion_elfldr)
add_subdirectory(libonion_sprx)
add_subdirectory(libNineS)

# Executables & payloads
add_subdirectory(onion_elfldr_server)
add_subdirectory(shellui)
add_subdirectory(util)
add_subdirectory(daemon)
add_subdirectory(bootstrapper)
add_subdirectory(unpacker)
