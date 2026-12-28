cmake_minimum_required(VERSION 3.21)

project(MYStroke VERSION 1.9.1 LANGUAGES CXX)

option(CONTOUR_BUILD_PLUGIN "Build the After Effects plug-in" ON)
option(MY_STROKE_ENABLE_CUDA "Compile and embed the NVIDIA CUDA kernels" OFF)
set(MY_STROKE_UI_LANGUAGE "en" CACHE STRING "Plug-in interface language (en or zh-CN)")
set_property(CACHE MY_STROKE_UI_LANGUAGE PROPERTY STRINGS en zh-CN)
set(MY_STROKE_NVRTC_ROOT "" CACHE PATH "Root of an extracted NVIDIA NVRTC package or CUDA Toolkit")
set(MY_STROKE_NVRTC_DLL "" CACHE FILEPATH "Path to nvrtc64_*.dll, with matching builtins in the same directory")
set(MY_STROKE_CUDA_ARCHITECTURE "52" CACHE STRING "Virtual CUDA architecture for the embedded PTX")
set(AE_SDK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/May2023_AfterEffectsSDK"
    CACHE PATH "Directory containing the Adobe After Effects SDK Examples folder")

add_library(StrokeRender STATIC src/StrokeRender.cpp)
target_include_directories(StrokeRender PUBLIC src)
target_compile_features(StrokeRender PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(StrokeRender PRIVATE /W4 /utf-8)
    set_property(TARGET StrokeRender PROPERTY
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

if(CONTOUR_BUILD_PLUGIN)
    if(MY_STROKE_UI_LANGUAGE STREQUAL "zh-CN")
        set(stroke_chinese_ui 1)
    elseif(MY_STROKE_UI_LANGUAGE STREQUAL "en")
        set(stroke_chinese_ui 0)
    else()
        message(FATAL_ERROR "MY_STROKE_UI_LANGUAGE must be en or zh-CN.")
    endif()

    if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
        message(FATAL_ERROR "MY Stroke.aex requires a Windows x64 MSVC build. For tests alone, configure with -DCONTOUR_BUILD_PLUGIN=OFF.")
    endif()

    enable_language(RC)
    set(ae_examples "${AE_SDK_ROOT}/Examples")
    set(pipl_tool "${ae_examples}/Resources/PiPLtool.exe")

    if(NOT EXISTS "${ae_examples}/Headers/AE_Effect.h" OR NOT EXISTS "${pipl_tool}")
        message(FATAL_ERROR "Adobe After Effects SDK not found. Set AE_SDK_ROOT to the directory containing Examples.")
    endif()

    set(stroke_cuda_enabled 0)
    if(MY_STROKE_ENABLE_CUDA)
        set(stroke_cuda_enabled 1)
        set(nvrtc_dll "${MY_STROKE_NVRTC_DLL}")
        if(NOT nvrtc_dll)
            file(GLOB nvrtc_candidates "${MY_STROKE_NVRTC_ROOT}/bin/nvrtc64_*_0.dll")
            list(SORT nvrtc_candidates COMPARE NATURAL ORDER DESCENDING)
            if(nvrtc_candidates)
                list(GET nvrtc_candidates 0 nvrtc_dll)
            endif()
        endif()
        if(NOT EXISTS "${nvrtc_dll}")
            message(FATAL_ERROR "CUDA was requested. Set MY_STROKE_NVRTC_ROOT or MY_STROKE_NVRTC_DLL to an NVIDIA NVRTC installation.")
        endif()
        if(NOT MY_STROKE_CUDA_ARCHITECTURE MATCHES "^[1-9][0-9]+$")
            message(FATAL_ERROR "Set MY_STROKE_CUDA_ARCHITECTURE to a CUDA architecture number such as 52 or 75.")
        endif()

        add_executable(MYStrokeCompileCuda cmake/CompileCudaPtx.cpp)
        target_compile_features(MYStrokeCompileCuda PRIVATE cxx_std_17)
        target_compile_options(MYStrokeCompileCuda PRIVATE /W4 /utf-8)

        set(cuda_source "${CMAKE_CURRENT_SOURCE_DIR}/src/StrokeCudaKernels.cu")
        set(cuda_types "${CMAKE_CURRENT_SOURCE_DIR}/src/StrokeCudaTypes.h")
        set(cuda_coverage "${CMAKE_CURRENT_SOURCE_DIR}/src/StrokeCoverage.h")
        set(cuda_texture "${CMAKE_CURRENT_SOURCE_DIR}/src/StrokeTexture.h")
        set(cuda_joins "${CMAKE_CURRENT_SOURCE_DIR}/src/StrokeJoinCoverage.h")
        set(cuda_ptx "${CMAKE_CURRENT_BINARY_DIR}/StrokeCudaKernels.ptx")
        set(cuda_ptx_header "${CMAKE_CURRENT_BINARY_DIR}/StrokeCudaPtx.h")
        set(cuda_compile_options "${CMAKE_CURRENT_BINARY_DIR}/CudaCompilerOptions.txt")
        file(CONFIGURE OUTPUT "${cuda_compile_options}"
            CONTENT "${nvrtc_dll}\n${MY_STROKE_CUDA_ARCHITECTURE}\n" @ONLY)
        add_custom_command(
            OUTPUT "${cuda_ptx_header}"
            BYPRODUCTS "${cuda_ptx}"
            COMMAND MYStrokeCompileCuda "${nvrtc_dll}" "${cuda_source}" "${cuda_types}" "${cuda_coverage}"
                "${cuda_texture}" "${cuda_joins}" "${cuda_ptx}"
                "${MY_STROKE_CUDA_ARCHITECTURE}"
            COMMAND "${CMAKE_COMMAND}" "-DINPUT=${cuda_ptx}" "-DOUTPUT=${cuda_ptx_header}"
                -DACCESSOR=StrokeCudaPtx -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedBytes.cmake"
            DEPENDS MYStrokeCompileCuda "${nvrtc_dll}" "${cuda_source}" "${cuda_types}" "${cuda_coverage}"
                "${cuda_texture}" "${cuda_joins}" "${cuda_compile_options}"
                "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedBytes.cmake"
            COMMENT "Compiling and embedding the NVIDIA CUDA kernels"
            VERBATIM)
        set(cuda_sources src/StrokeCuda.cpp "${cuda_ptx_header}")
    endif()

    set(pipl_source "${CMAKE_CURRENT_SOURCE_DIR}/resources/MYStrokePiPL.r")
    set(pipl_basename "MYStrokePiPL-${stroke_cuda_enabled}")
    set(pipl_resource "${CMAKE_CURRENT_BINARY_DIR}/${pipl_basename}.rc")
    add_custom_command(
        OUTPUT "${pipl_resource}"
        BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/${pipl_basename}.rr"
                   "${CMAKE_CURRENT_BINARY_DIR}/${pipl_basename}.rrc"
        COMMAND "${CMAKE_COMMAND}"
            "-DCOMPILER=${CMAKE_CXX_COMPILER}"
            "-DSDK_HEADERS=${ae_examples}/Headers"
            "-DPROJECT_HEADERS=${CMAKE_CURRENT_SOURCE_DIR}/src"
            "-DPIPL_TOOL=${pipl_tool}"
            "-DSTROKE_CUDA_ENABLED=${stroke_cuda_enabled}"
            "-DINPUT=${pipl_source}"
            "-DOUTPUT=${pipl_resource}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/BuildPiPL.cmake"
        DEPENDS "${pipl_source}" "${pipl_tool}"
                "${ae_examples}/Headers/AEConfig.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/StrokeConfig.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/cmake/BuildPiPL.cmake"
        COMMENT "Generating the Adobe PiPL resource"
        VERBATIM)

    set(composition_script "${CMAKE_CURRENT_SOURCE_DIR}/scripts/MY Stroke - Composition Pixels.jsx")
    set(composition_script_header "${CMAKE_CURRENT_BINARY_DIR}/CompositionPixelsScript.h")
    set(script_embedder "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedBytes.cmake")
    add_custom_command(
        OUTPUT "${composition_script_header}"
        COMMAND "${CMAKE_COMMAND}"
            "-DINPUT=${composition_script}"
            "-DOUTPUT=${composition_script_header}"
            -DACCESSOR=CompositionPixelsScript
            -P "${script_embedder}"
        DEPENDS "${composition_script}" "${script_embedder}"
        COMMENT "Embedding the Composition Pixels script"
        VERBATIM)

    add_library(MYStroke MODULE src/StrokeEffect.cpp "${pipl_resource}" "${composition_script_header}" ${cuda_sources})
    target_link_libraries(MYStroke PRIVATE StrokeRender)
    target_include_directories(MYStroke PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_include_directories(MYStroke SYSTEM PRIVATE
        "${ae_examples}/Headers" "${ae_examples}/Headers/SP"
        "${ae_examples}/Headers/Win" "${ae_examples}/Util")
    target_compile_definitions(MYStroke PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
        MSWindows _CRT_SECURE_NO_WARNINGS "STROKE_CUDA_ENABLED=${stroke_cuda_enabled}"
        "STROKE_CHINESE_UI=${stroke_chinese_ui}")
    target_compile_options(MYStroke PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:/W4;/utf-8>")
    set_target_properties(MYStroke PROPERTIES
        OUTPUT_NAME "MY Stroke" PREFIX "" SUFFIX ".aex"
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(StrokeRenderTests tests/StrokeRenderTests.cpp)
    target_link_libraries(StrokeRenderTests PRIVATE StrokeRender)
    if(MSVC)
        target_compile_options(StrokeRenderTests PRIVATE /W4 /utf-8)
        set_property(TARGET StrokeRenderTests PROPERTY
            MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    endif()
    add_test(NAME StrokeRenderTests COMMAND StrokeRenderTests)

    if(CONTOUR_BUILD_PLUGIN)
        add_executable(StrokePreRenderTests tests/StrokePreRenderTests.cpp)
        target_compile_features(StrokePreRenderTests PRIVATE cxx_std_17)
        target_include_directories(StrokePreRenderTests SYSTEM PRIVATE
            "${ae_examples}/Headers" "${ae_examples}/Headers/SP" "${ae_examples}/Headers/Win")
        target_compile_definitions(StrokePreRenderTests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN MSWindows)
        add_dependencies(StrokePreRenderTests MYStroke)
        add_test(NAME StrokePreRenderTests COMMAND StrokePreRenderTests "$<TARGET_FILE:MYStroke>")
    endif()
endif()
