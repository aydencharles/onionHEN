# OnionHEN shared settings (single INI schema for daemon / util / shellui)

add_library(onion_settings STATIC source/settings.cpp)
onion_configure_library(onion_settings C_STANDARD 11 CXX_STANDARD 20 NO_EXCEPTIONS C_G0)
target_include_directories(onion_settings PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
