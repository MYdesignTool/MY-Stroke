get_filename_component(resource_dir "${OUTPUT}" DIRECTORY)
get_filename_component(resource_name "${OUTPUT}" NAME_WE)
set(preprocessed "${resource_dir}/${resource_name}.rr")
set(pipl_script "${resource_dir}/${resource_name}.rrc")

if(NOT DEFINED STROKE_CUDA_ENABLED)
    set(STROKE_CUDA_ENABLED 0)
endif()

execute_process(
    COMMAND "${COMPILER}" /nologo /TC /EP "/I${SDK_HEADERS}" "/I${PROJECT_HEADERS}"
        "/DSTROKE_CUDA_ENABLED=${STROKE_CUDA_ENABLED}" "${INPUT}"
    OUTPUT_FILE "${preprocessed}"
    COMMAND_ERROR_IS_FATAL ANY)

execute_process(
    COMMAND "${PIPL_TOOL}" "${preprocessed}" "${pipl_script}"
    COMMAND_ERROR_IS_FATAL ANY)

execute_process(
    COMMAND "${COMPILER}" /nologo /TC /EP /DMSWindows "${pipl_script}"
    OUTPUT_VARIABLE resource_content
    COMMAND_ERROR_IS_FATAL ANY)

file(WRITE "${OUTPUT}" "${resource_content}")
