file(READ "${INPUT}" content_hex HEX)
string(APPEND content_hex "00")

# Use 16 bytes per line, preserving the input verbatim.
string(REPEAT "." 32 row_pattern)
string(REGEX REPLACE "(${row_pattern})" "\\1;" rows "${content_hex}")
set(array_data "")
foreach(row IN LISTS rows)
    string(REGEX REPLACE "(..)" "0x\\1, " byte_values "${row}")
    string(STRIP "${byte_values}" byte_values)
    string(APPEND array_data "    ${byte_values}\n")
endforeach()

file(WRITE "${OUTPUT}" "#pragma once

namespace stroke {

inline constexpr unsigned char k${ACCESSOR}Bytes[] = {
${array_data}};

inline const char* ${ACCESSOR}() noexcept
{
    return reinterpret_cast<const char*>(k${ACCESSOR}Bytes);
}

}  // namespace stroke
")
