if(NOT DEFINED INPUT_FILE OR NOT DEFINED OUTPUT_FILE OR NOT DEFINED VARIABLE_NAME)
  message(FATAL_ERROR "EmbedBinary.cmake requires INPUT_FILE, OUTPUT_FILE, and VARIABLE_NAME")
endif()

file(READ "${INPUT_FILE}" _binary_hex HEX)
string(LENGTH "${_binary_hex}" _binary_hex_length)
math(EXPR _binary_size "${_binary_hex_length} / 2")

set(_header "#pragma once\n\n#include <cstddef>\n#include <cstdint>\n\n")
string(APPEND _header "inline constexpr uint8_t ${VARIABLE_NAME}[] = {\n")
if(_binary_hex_length GREATER 0)
  # Format whole rows. Taking a substring and growing the header once per
  # byte makes embedding large ray tracing kernels quadratic.
  string(REPEAT "." 32 _row)
  string(REGEX REPLACE "(${_row})" "\\1\n" _rows "${_binary_hex}")
  string(REGEX REPLACE "([0-9a-fA-F][0-9a-fA-F])" "0x\\1u, " _bytes "${_rows}")
  string(REGEX REPLACE "\n$" "" _bytes "${_bytes}")
  string(REPLACE "\n" "\n  " _bytes "${_bytes}")
  string(APPEND _header "  ${_bytes}\n")
endif()
string(APPEND _header "};\n")
string(APPEND _header
  "inline constexpr size_t ${VARIABLE_NAME}_sizeInBytes = ${_binary_size}u;\n")
file(WRITE "${OUTPUT_FILE}" "${_header}")
