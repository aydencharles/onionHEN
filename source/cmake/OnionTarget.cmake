# OnionHEN shared CMake helpers and base PS5 interface targets.
#
# All first-party modules share target-based defaults via:
#   onion_define_base_targets()
#   onion_configure_library(<target> ...)
#   onion_configure_executable(<target> ...)
#   onion_add_i18n_catalog(TARGET <t> CATALOG <name> OUTPUT <inc>)
#   onion_strip_debug(<target>)

include_guard(GLOBAL)

# Define shared PS5 interface targets and verify the Clang toolchain once.
function(onion_define_base_targets)
	if(TARGET onion_ps5_base)
		return()
	endif()

	get_property(_onion_langs GLOBAL PROPERTY ENABLED_LANGUAGES)
	if("CXX" IN_LIST _onion_langs)
		set(_onion_compiler_id "${CMAKE_CXX_COMPILER_ID}")
	else()
		set(_onion_compiler_id "${CMAKE_C_COMPILER_ID}")
	endif()
	if(NOT "${_onion_compiler_id}" MATCHES "[Cc]lang")
		message(FATAL_ERROR
			"OnionHEN must be built with Clang (got: ${_onion_compiler_id})")
	endif()

	add_library(onion_ps5_base INTERFACE)
	target_compile_options(onion_ps5_base INTERFACE
		--target=x86_64-sie-ps5
	)
	target_compile_definitions(onion_ps5_base INTERFACE
		PPR
		PS5
		$<$<NOT:$<CONFIG:Release>>:DEBUG>
	)
	if(DEFINED ONIONHEN_GENERATED_INCLUDE_DIR)
		target_include_directories(onion_ps5_base BEFORE INTERFACE
			"${ONIONHEN_GENERATED_INCLUDE_DIR}"
		)
	endif()
	target_include_directories(onion_ps5_base INTERFACE
		"${ONIONHEN_SOURCE_DIR}/include"
	)
	target_include_directories(onion_ps5_base SYSTEM INTERFACE
		"${PS5_PAYLOAD_SDK}"
		"${PS5_PAYLOAD_SDK}/include"
	)
	target_link_directories(onion_ps5_base INTERFACE
		"${ONIONHEN_OUT_LIB}"
		"${ONIONHEN_PS5_STUB_DIR}"
	)

	add_library(onion_ps5_gc_sections INTERFACE)
	target_compile_options(onion_ps5_gc_sections INTERFACE
		-ffunction-sections
		-fdata-sections
	)
	target_link_options(onion_ps5_gc_sections INTERFACE
		"-Wl,--gc-sections"
		"-Wl,--icf=safe"
	)
endfunction()

function(_onion_apply_standards target)
	cmake_parse_arguments(_std "" "C_STANDARD;CXX_STANDARD" "" ${ARGN})
	if(DEFINED _std_C_STANDARD)
		set_target_properties(${target} PROPERTIES
			C_STANDARD ${_std_C_STANDARD}
			C_STANDARD_REQUIRED ON
		)
	endif()
	if(DEFINED _std_CXX_STANDARD)
		set_target_properties(${target} PROPERTIES
			CXX_STANDARD ${_std_CXX_STANDARD}
			CXX_STANDARD_REQUIRED ON
			CXX_EXTENSIONS ON
		)
	endif()
endfunction()

# Drop DWARF sections from a linked ELF. Keeps the on-device payload small;
# the unstripped object files stay in the build tree for symbolication.
function(onion_strip_debug target)
	add_custom_command(TARGET ${target} POST_BUILD
		COMMAND ${CMAKE_OBJCOPY}
			--remove-section .debug_info --remove-section .debug_abbrev
			--remove-section .debug_line --remove-section .debug_str
			--remove-section .debug_loc --remove-section .debug_aranges
			--remove-section .debug_ranges --remove-section .debug_pubnames
			--remove-section .debug_pubtypes --remove-section .debug_frame
			--strip-unneeded $<TARGET_FILE:${target}>
		COMMENT "Stripping debugging information from ${target}"
	)
endfunction()

# Configure a first-party static (or object) library target.
#
# Usage:
#   onion_configure_library(<target>
#     [C_STANDARD <n>] [CXX_STANDARD <n>]
#     [PROFILE <standard|nostdlib_c|sprx>]
#     [NO_EXCEPTIONS] [C_G0])
function(onion_configure_library target)
	cmake_parse_arguments(_lib
		"NO_EXCEPTIONS;C_G0"
		"C_STANDARD;CXX_STANDARD;PROFILE"
		""
		${ARGN}
	)
	if(NOT DEFINED _lib_PROFILE)
		set(_lib_PROFILE "standard")
	endif()

	_onion_apply_standards(${target} ${ARGN})

	get_target_property(_type ${target} TYPE)
	if(NOT _type STREQUAL "OBJECT_LIBRARY")
		set_target_properties(${target} PROPERTIES OUTPUT_NAME "${target}")
	endif()

	target_link_libraries(${target} PUBLIC onion_ps5_base)

	if(_lib_PROFILE STREQUAL "standard")
		target_compile_options(${target} PRIVATE
			-march=znver2
			-fPIC
			-fstack-protector-all
			$<$<NOT:$<CONFIG:Release>>:-O2>
			-Wall
			-Wextra
			-Werror
		)
		if(_lib_NO_EXCEPTIONS)
			target_compile_options(${target} PRIVATE
				$<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>
			)
		endif()
		if(_lib_C_G0)
			target_compile_options(${target} PRIVATE
				$<$<COMPILE_LANGUAGE:C>:-g0>
			)
		endif()
	elseif(_lib_PROFILE STREQUAL "nostdlib_c")
		target_compile_definitions(${target} PRIVATE
			_POSIX_SOURCE
			_POSIX_C_SOURCE=200112
			__BSD_VISIBLE=1
			__XSI_VISIBLE=500
		)
		target_compile_options(${target} PRIVATE
			-march=znver2
			-fno-builtin
			-nostdlib
			-fPIC
			-gfull
			-O3
			-Wall
		)
	elseif(_lib_PROFILE STREQUAL "sprx")
		target_link_libraries(${target} PRIVATE onion_ps5_gc_sections)
		target_compile_options(${target} PRIVATE
			-gfull
			-gdwarf-2
			-pedantic
			-pedantic-errors
			-Wall
			-Werror
			-fPIC
			$<$<CONFIG:Release>:-Os -DNDEBUG>
		)
	else()
		message(FATAL_ERROR "Unknown library profile '${_lib_PROFILE}' for ${target}")
	endif()
endfunction()

# Configure a first-party PS5 ELF executable target.
#
# Usage:
#   onion_configure_executable(<target>
#     [C_STANDARD <n>] [CXX_STANDARD <n>] [OUTPUT_NAME <name>]
#     [NO_GC_SECTIONS] [NO_CXX_PEDANTIC] [RELEASE_O3] [NO_STRIP])
function(onion_configure_executable target)
	cmake_parse_arguments(_exe
		"NO_GC_SECTIONS;NO_CXX_PEDANTIC;RELEASE_O3;NO_STRIP"
		"C_STANDARD;CXX_STANDARD;OUTPUT_NAME"
		""
		${ARGN}
	)
	if(NOT DEFINED _exe_OUTPUT_NAME)
		set(_exe_OUTPUT_NAME "${target}.elf")
	endif()

	_onion_apply_standards(${target} ${ARGN})
	set_target_properties(${target} PROPERTIES OUTPUT_NAME "${_exe_OUTPUT_NAME}")

	target_link_libraries(${target} PRIVATE onion_ps5_base)
	if(NOT _exe_NO_GC_SECTIONS)
		target_link_libraries(${target} PRIVATE onion_ps5_gc_sections)
	endif()

	target_compile_options(${target} PRIVATE
		-march=znver2
		-fPIC
		-fPIE
		-fstack-protector-all
		-Wall
		-Werror
		-Wno-keyword-macro
	)
	if(NOT _exe_NO_CXX_PEDANTIC)
		target_compile_options(${target} PRIVATE
			$<$<COMPILE_LANGUAGE:CXX>:-gfull -gdwarf-2 -pedantic -pedantic-errors>
		)
	endif()
	if(NOT _exe_RELEASE_O3)
		target_compile_options(${target} PRIVATE
			$<$<CONFIG:Release>:-Os -DNDEBUG>
		)
	endif()

	if(NOT _exe_NO_STRIP)
		onion_strip_debug(${target})
	endif()
endfunction()

# Generate an i18n catalog include file from source/i18n/*.json and attach it to target.
function(onion_add_i18n_catalog)
	cmake_parse_arguments(_i18n "" "TARGET;CATALOG;OUTPUT" "" ${ARGN})
	if(NOT DEFINED _i18n_TARGET OR NOT DEFINED _i18n_CATALOG OR NOT DEFINED _i18n_OUTPUT)
		message(FATAL_ERROR "onion_add_i18n_catalog requires TARGET, CATALOG, and OUTPUT")
	endif()

	find_package(Python3 REQUIRED COMPONENTS Interpreter)

	set(_i18n_dir "${ONIONHEN_SOURCE_DIR}/i18n")
	file(GLOB _locale_json CONFIGURE_DEPENDS "${_i18n_dir}/*.json")
	get_filename_component(_out_dir "${_i18n_OUTPUT}" DIRECTORY)

	add_custom_command(
		OUTPUT "${_i18n_OUTPUT}"
		COMMAND ${CMAKE_COMMAND} -E make_directory "${_out_dir}"
		COMMAND "${Python3_EXECUTABLE}" "${_i18n_dir}/generate_catalog.py"
			--locales-dir "${_i18n_dir}"
			--catalog "${_i18n_CATALOG}"
			--output "${_i18n_OUTPUT}"
		DEPENDS
			"${_i18n_dir}/generate_catalog.py"
			${_locale_json}
		COMMENT "Generating ${_i18n_CATALOG} i18n catalog"
		VERBATIM
	)
	set(_gen_target "${_i18n_TARGET}_i18n_catalog")
	add_custom_target(${_gen_target} DEPENDS "${_i18n_OUTPUT}")
	add_dependencies(${_i18n_TARGET} ${_gen_target})
endfunction()
