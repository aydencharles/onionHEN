# SVG menu icons are the source of truth. Rasterize them into the build tree so
# editing an icon cannot leave a stale checked-in PNG embedded in bootstrapper.
set(_icon_source_dir "${CMAKE_CURRENT_SOURCE_DIR}/assets/icons")
set(_icon_output_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/assets")
file(GLOB _icon_svg_files CONFIGURE_DEPENDS "${_icon_source_dir}/icon_xml_*.svg")

find_program(RSVG_CONVERT_EXECUTABLE NAMES rsvg-convert)
if(NOT RSVG_CONVERT_EXECUTABLE)
  find_program(IMAGEMAGICK_EXECUTABLE NAMES magick convert)
endif()
set(_apple_svg2png_bin "")
if(NOT RSVG_CONVERT_EXECUTABLE AND NOT IMAGEMAGICK_EXECUTABLE AND CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
  find_program(HOST_APPLE_CLANG NAMES clang PATHS /usr/bin NO_DEFAULT_PATH)
  if(HOST_APPLE_CLANG)
    set(_apple_svg2png_src "${CMAKE_CURRENT_BINARY_DIR}/generated/svg2png.m")
    set(_apple_svg2png_bin "${CMAKE_CURRENT_BINARY_DIR}/generated/svg2png")
    file(WRITE "${_apple_svg2png_src}"
"#import <AppKit/AppKit.h>\n"
"int main(int argc, char **argv) {\n"
"  if (argc != 3) return 1;\n"
"  @autoreleasepool {\n"
"    NSImage *img = [[NSImage alloc] initWithContentsOfFile:[NSString stringWithUTF8String:argv[1]]];\n"
"    if (!img || !img.valid) return 2;\n"
"    NSBitmapImageRep *rep = [[NSBitmapImageRep alloc]\n"
"        initWithBitmapDataPlanes:NULL pixelsWide:64 pixelsHigh:64\n"
"        bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO\n"
"        colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:0 bitsPerPixel:0];\n"
"    [NSGraphicsContext saveGraphicsState];\n"
"    [NSGraphicsContext setCurrentContext:[NSGraphicsContext graphicsContextWithBitmapImageRep:rep]];\n"
"    [img drawInRect:NSMakeRect(0, 0, 64, 64) fromRect:NSZeroRect\n"
"          operation:NSCompositingOperationSourceOver fraction:1.0];\n"
"    [NSGraphicsContext restoreGraphicsState];\n"
"    NSData *png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];\n"
"    if (![png writeToFile:[NSString stringWithUTF8String:argv[2]] atomically:YES]) return 3;\n"
"  }\n"
"  return 0;\n"
"}\n")
    add_custom_command(
      OUTPUT "${_apple_svg2png_bin}"
      COMMAND "${HOST_APPLE_CLANG}" -O2 -framework AppKit "${_apple_svg2png_src}" -o "${_apple_svg2png_bin}"
      DEPENDS "${_apple_svg2png_src}"
      COMMENT "Building host macOS AppKit SVG rasterizer"
      VERBATIM
    )
  endif()
endif()
if(NOT RSVG_CONVERT_EXECUTABLE AND NOT IMAGEMAGICK_EXECUTABLE AND NOT _apple_svg2png_bin)
  message(FATAL_ERROR
    "SVG icon conversion requires rsvg-convert (preferred), ImageMagick, or macOS AppKit")
endif()

set(_generated_icon_files)
foreach(_svg_file IN LISTS _icon_svg_files)
  get_filename_component(_icon_name "${_svg_file}" NAME_WE)
  set(_png_file "${_icon_output_dir}/${_icon_name}.png")
  if(RSVG_CONVERT_EXECUTABLE)
    add_custom_command(
      OUTPUT "${_png_file}"
      COMMAND ${CMAKE_COMMAND} -E make_directory "${_icon_output_dir}"
      COMMAND "${RSVG_CONVERT_EXECUTABLE}" --width 64 --height 64
        --output "${_png_file}" "${_svg_file}"
      DEPENDS "${_svg_file}"
      COMMENT "Rasterizing ${_icon_name}.svg"
      VERBATIM
    )
  elseif(IMAGEMAGICK_EXECUTABLE)
    add_custom_command(
      OUTPUT "${_png_file}"
      COMMAND ${CMAKE_COMMAND} -E make_directory "${_icon_output_dir}"
      COMMAND "${IMAGEMAGICK_EXECUTABLE}" -background none "${_svg_file}"
        -resize 64x64 "${_png_file}"
      DEPENDS "${_svg_file}"
      COMMENT "Rasterizing ${_icon_name}.svg"
      VERBATIM
    )
  else()
    add_custom_command(
      OUTPUT "${_png_file}"
      COMMAND ${CMAKE_COMMAND} -E make_directory "${_icon_output_dir}"
      COMMAND "${_apple_svg2png_bin}" "${_svg_file}" "${_png_file}"
      DEPENDS "${_svg_file}" "${_apple_svg2png_bin}"
      COMMENT "Rasterizing ${_icon_name}.svg (AppKit)"
      VERBATIM
    )
  endif()
  list(APPEND _generated_icon_files "${_png_file}")
endforeach()

# These raster-only icons do not have SVG sources. Copy them into the same
# generated directory so daemon.c has one stable asset location.
foreach(_raster_icon IN ITEMS
    icon_xml_monitor.png
    icon_xml_network.png
    icon_xml_author_avatar.png
    icon_xml_donator_ljf.png
    icon_xml_donator_szx.png
    icon_xml_donator_aglx.png
    icon_xml_donator_xiaomao.png
    icon_xml_donator_xie.png)
  set(_raster_source "${CMAKE_CURRENT_SOURCE_DIR}/assets/${_raster_icon}")
  set(_raster_output "${_icon_output_dir}/${_raster_icon}")
  add_custom_command(
    OUTPUT "${_raster_output}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${_icon_output_dir}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_raster_source}" "${_raster_output}"
    DEPENDS "${_raster_source}"
    COMMENT "Copying ${_raster_icon}"
    VERBATIM
  )
  list(APPEND _generated_icon_files "${_raster_output}")
endforeach()

# Generate the icon embedding blocks and the runtime manifest from the icon list.
set(_icon_asm "${_icon_output_dir}/icon_assets.inc")
set(_icon_manifest "${_icon_output_dir}/icon_manifest.inc")
set(_asm_body "/* Generated by CMake from bootstrapper/assets — do not edit. */\n")
set(_manifest_body "/* Generated by CMake from bootstrapper/assets — do not edit. */\n")
foreach(_icon_file IN LISTS _generated_icon_files)
  get_filename_component(_icon_name "${_icon_file}" NAME_WE)
  string(APPEND _asm_body
    "\".global ${_icon_name}_start\\n\"\n"
    "\".type   ${_icon_name}_start, @object\\n\"\n"
    "\".align  16\\n\"\n"
    "\"${_icon_name}_start:\\n\"\n"
    "\".incbin \\\"\" ONIONHEN_ICON_ASSET_DIR \"/${_icon_name}.png\\\"\\n\"\n"
    "\"${_icon_name}_end:\\n\"\n"
    "\".global ${_icon_name}_size\\n\"\n"
    "\".type   ${_icon_name}_size, @object\\n\"\n"
    "\".align  4\\n\"\n"
    "\"${_icon_name}_size:\\n\"\n"
    "\".int    ${_icon_name}_end - ${_icon_name}_start\\n\"\n")
  string(APPEND _manifest_body "ONION_ICON(${_icon_name})\n")
endforeach()
file(GENERATE OUTPUT "${_icon_asm}" CONTENT "${_asm_body}")
file(GENERATE OUTPUT "${_icon_manifest}" CONTENT "${_manifest_body}")

file(GLOB _bootstrapper_sources CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/source/*.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/source/*.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/source/*.s"
  "${CMAKE_CURRENT_SOURCE_DIR}/include/*.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/include/*.hpp"
)
# pt.c / elfldr.c live in libonion_elfldr (raise_privileges + inject primitives).
list(FILTER _bootstrapper_sources EXCLUDE REGEX ".*/(pt|elfldr)\\.c$")

add_executable(bootstrapper ${_bootstrapper_sources})
onion_configure_executable(bootstrapper C_STANDARD 11 CXX_STANDARD 20 NO_STRIP)

set(_onion_daemon_elf "${ONIONHEN_OUT_BIN}/daemon.elf")
set(_onion_util_elf "${ONIONHEN_OUT_BIN}/util.elf")
set(_onion_elfldr_elf "${ONIONHEN_OUT_BIN}/onion_elfldr.elf")
set(_onion_shellui_elf "${ONIONHEN_OUT_BIN}/shellui.elf")
set_source_files_properties(
  "${CMAKE_CURRENT_SOURCE_DIR}/source/daemon.c"
  PROPERTIES OBJECT_DEPENDS
    "${_onion_daemon_elf};${_onion_util_elf};${_onion_elfldr_elf};${_onion_shellui_elf};${CMAKE_CURRENT_SOURCE_DIR}/assets/onionhen_sicon.png;${_generated_icon_files}"
)
target_compile_definitions(bootstrapper PRIVATE
  ONIONHEN_DAEMON_ELF="${_onion_daemon_elf}"
  ONIONHEN_UTIL_ELF="${_onion_util_elf}"
  ONIONHEN_ELFLDR_ELF="${_onion_elfldr_elf}"
  ONIONHEN_SHELLUI_ELF="${_onion_shellui_elf}"
  ONIONHEN_ICON_ASSET_DIR="${_icon_output_dir}"
)
target_include_directories(bootstrapper PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  "${_icon_output_dir}"
)
target_link_libraries(bootstrapper PRIVATE
  onion_proc
  onion_platform
  onion_settings
  onion_payload
  onion_conflict
  onion_ready
  onion_elfldr
  onion_elfldr_remote
  kernel_sys
  SceNotification
  SceSystemService
)
add_custom_target(bootstrapper_assets
  DEPENDS ${_generated_icon_files} "${_icon_asm}" "${_icon_manifest}")
add_dependencies(bootstrapper bootstrapper_assets daemon util shellui onion_elfldr_server)

# Copy unstripped bootstrapper.elf as test.elf before stripping debug info.
add_custom_command(TARGET bootstrapper POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:bootstrapper> "${ONIONHEN_OUT_BIN}/test.elf"
  COMMENT "Copying bootstrapper.elf to test.elf"
)
onion_strip_debug(bootstrapper)

find_package(Python3 REQUIRED COMPONENTS Interpreter)

# Declare the compressed payload as a real build output for unpacker.
set(_bootstrapper_lzma "${ONIONHEN_OUT_BIN}/bootstrapper.elf.lzma")
set(_bootstrapper_lzma_size "${ONIONHEN_OUT_BIN}/bootstrapper.elf.lzma.size")
set(_bootstrapper_sha1 "${ONIONHEN_OUT_BIN}/bootstrapper.elf.sha1")
add_custom_command(
  OUTPUT "${_bootstrapper_lzma}" "${_bootstrapper_lzma_size}" "${_bootstrapper_sha1}"
  COMMAND "${Python3_EXECUTABLE}" "${ONIONHEN_ROOT}/scripts/pack_bootstrapper.py"
    --input "$<TARGET_FILE:bootstrapper>"
  DEPENDS bootstrapper "${ONIONHEN_ROOT}/scripts/pack_bootstrapper.py"
  COMMENT "Packing bootstrapper (lzma + size + sha1 of uncompressed ELF)"
  VERBATIM
)
add_custom_target(bootstrapper_packed
  DEPENDS "${_bootstrapper_lzma}" "${_bootstrapper_lzma_size}" "${_bootstrapper_sha1}")
add_dependencies(bootstrapper_packed bootstrapper)
