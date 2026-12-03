if(NOT DEFINED REPO_ROOT OR NOT DEFINED OUTPUT_FILE)
  message(FATAL_ERROR "REPO_ROOT and OUTPUT_FILE are required")
endif()

find_program(GIT_EXECUTABLE git)

set(_git_clean FALSE)
set(_git_tag "")
set(_git_base_tag "")
set(_git_branch "")
set(_git_sha "unknown")

function(_onion_pick_first_git_tag _out_var)
  set(_selected "")
  if(GIT_EXECUTABLE)
    execute_process(
      COMMAND "${GIT_EXECUTABLE}" -C "${REPO_ROOT}"
              -c versionsort.suffix=-
              tag --points-at HEAD --sort=-v:refname ${ARGN}
      RESULT_VARIABLE _cmd_res
      OUTPUT_VARIABLE _cmd_out
      ERROR_QUIET
      OUTPUT_STRIP_TRAILING_WHITESPACE
    )
    if(_cmd_res EQUAL 0 AND NOT _cmd_out STREQUAL "")
      string(REGEX MATCH "^[^\r\n]+" _selected "${_cmd_out}")
    endif()
  endif()
  set(${_out_var} "${_selected}" PARENT_SCOPE)
endfunction()

if(GIT_EXECUTABLE)
  execute_process(
    COMMAND "${GIT_EXECUTABLE}" -C "${REPO_ROOT}" status --porcelain
            --untracked-files=normal
    RESULT_VARIABLE _status_result
    OUTPUT_VARIABLE _status_output
    ERROR_QUIET
    OUTPUT_STRIP_TRAILING_WHITESPACE
  )
  if(_status_result EQUAL 0 AND _status_output STREQUAL "")
    set(_git_clean TRUE)
  endif()

  if(_git_clean)
    # Prefer semantic version tags over nightly/other tags when multiple tags
    # point at HEAD (e.g. v1.0.0-beta1 and nightly-2026-12-02 on the same commit).
    _onion_pick_first_git_tag(_git_tag "v[0-9]*" "V[0-9]*" "[0-9]*")
    if(_git_tag STREQUAL "")
      _onion_pick_first_git_tag(_git_tag "nightly-*")
    endif()
    if(_git_tag STREQUAL "")
      _onion_pick_first_git_tag(_git_tag "nightly")
    endif()
    if(_git_tag STREQUAL "")
      _onion_pick_first_git_tag(_git_tag)
    endif()
  endif()

  execute_process(
    COMMAND "${GIT_EXECUTABLE}" -C "${REPO_ROOT}" describe --tags
            --abbrev=0 --match "v[0-9]*" --match "V[0-9]*" --match "[0-9]*"
    RESULT_VARIABLE _base_tag_result
    OUTPUT_VARIABLE _git_base_tag
    ERROR_QUIET
    OUTPUT_STRIP_TRAILING_WHITESPACE
  )
  if(NOT _base_tag_result EQUAL 0)
    set(_git_base_tag "")
  endif()

  execute_process(
    COMMAND "${GIT_EXECUTABLE}" -C "${REPO_ROOT}" branch --show-current
    RESULT_VARIABLE _branch_result
    OUTPUT_VARIABLE _git_branch
    ERROR_QUIET
    OUTPUT_STRIP_TRAILING_WHITESPACE
  )
  if(NOT _branch_result EQUAL 0 OR _git_branch STREQUAL "")
    if(DEFINED ENV{GITHUB_REF_NAME} AND NOT "$ENV{GITHUB_REF_NAME}" STREQUAL "")
      set(_git_branch "$ENV{GITHUB_REF_NAME}")
    else()
      set(_git_branch "detached")
    endif()
  endif()

  execute_process(
    COMMAND "${GIT_EXECUTABLE}" -C "${REPO_ROOT}" rev-parse --short=4 HEAD
    RESULT_VARIABLE _sha_result
    OUTPUT_VARIABLE _git_sha
    ERROR_QUIET
    OUTPUT_STRIP_TRAILING_WHITESPACE
  )
  if(NOT _sha_result EQUAL 0 OR _git_sha STREQUAL "")
    set(_git_sha "unknown")
  endif()
endif()

if(_git_clean AND NOT _git_tag STREQUAL "")
  if(_git_tag MATCHES "^([vV]|nightly($|-))")
    set(_version "${_git_tag}")
  else()
    set(_version "v${_git_tag}")
  endif()
else()
  if(NOT _git_base_tag STREQUAL "")
    set(_version "${_git_base_tag}-${_git_branch}+${_git_sha}")
  else()
    set(_version "${_git_branch}+${_git_sha}")
  endif()
endif()

# Keep the generated value safe inside both a C string and notification JSON.
string(REGEX REPLACE "[^A-Za-z0-9._+-]" "-" _version "${_version}")

string(CONCAT _contents
    "#pragma once\n\n"
    "/* Generated at build time. Do not edit. */\n"
    "#define ONIONHEN_VERSION \"${_version}\"\n"
    "#define ONIONHEN_AUTHOR \"麒麟/0xp0co\"\n")

get_filename_component(_output_dir "${OUTPUT_FILE}" DIRECTORY)
file(MAKE_DIRECTORY "${_output_dir}")

set(_write_header TRUE)
if(EXISTS "${OUTPUT_FILE}")
  file(READ "${OUTPUT_FILE}" _existing_contents)
  if(_existing_contents STREQUAL _contents)
    set(_write_header FALSE)
  endif()
endif()

if(_write_header)
  file(WRITE "${OUTPUT_FILE}" "${_contents}")
endif()

message(STATUS "OnionHEN version: ${_version}")
