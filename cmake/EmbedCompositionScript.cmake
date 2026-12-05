file(READ "${INPUT}" script_hex HEX)
string(APPEND script_hex "00")

# Use 16 bytes per line and preserve the script's original UTF-8 bytes.
string(REPEAT "." 32 row_pattern)
string(REGEX REPLACE "(${row_pattern})" "\\1;" rows "${script_hex}")
set(array_data "")
foreach(row IN LISTS rows)
    string(REGEX REPLACE "(..)" "0x\\1, " byte_values "${row}")
    string(STRIP "${byte_values}" byte_values)
    string(APPEND array_data "    ${byte_values}\n")
endforeach()

file(WRITE "${OUTPUT}" "#pragma once

namespace stroke {

inline constexpr unsigned char kCompositionPixelsScriptBytes[] = {
${array_data}};

inline const char* CompositionPixelsScript() noexcept
{
    return reinterpret_cast<const char*>(kCompositionPixelsScriptBytes);
}

}  // namespace stroke
")
