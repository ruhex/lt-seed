# Generates a C++ header embedding an arbitrary file as a byte array + std::string_view.
# Required variables:
#   -DINPUT_FILE=<path to source asset>
#   -DOUTPUT_FILE=<path to generated header>
#   -DSYMBOL_NAME=<C++ identifier prefix, e.g. kIndexHtml>

if(NOT DEFINED INPUT_FILE OR NOT DEFINED OUTPUT_FILE OR NOT DEFINED SYMBOL_NAME)
  message(FATAL_ERROR "EmbedFile.cmake requires INPUT_FILE, OUTPUT_FILE, SYMBOL_NAME")
endif()

file(READ "${INPUT_FILE}" _hex HEX)
string(LENGTH "${_hex}" _hex_len)
math(EXPR _byte_len "${_hex_len} / 2")

# Convert hex string to comma-separated 0xNN tokens, wrapped at 16 bytes per line
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _bytes "${_hex}")
string(REGEX REPLACE
  "(0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,)"
  "  \\1\n"
  _formatted
  "${_bytes}"
)

get_filename_component(_out_dir "${OUTPUT_FILE}" DIRECTORY)
file(MAKE_DIRECTORY "${_out_dir}")

set(_template [=[
// Auto-generated from @INPUT_FILE@ — do not edit manually.
#pragma once

#include <cstddef>
#include <string_view>

namespace ltseed::assets {

inline constexpr unsigned char @SYMBOL_NAME@Data[@_byte_len@] = {
@_formatted@
};

inline std::string_view @SYMBOL_NAME@() noexcept {
  return std::string_view(
      reinterpret_cast<const char*>(@SYMBOL_NAME@Data),
      sizeof(@SYMBOL_NAME@Data));
}

} // namespace ltseed::assets
]=])

string(CONFIGURE "${_template}" _final_content @ONLY)
file(WRITE "${OUTPUT_FILE}" "${_final_content}")
