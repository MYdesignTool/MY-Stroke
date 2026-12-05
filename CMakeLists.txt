cmake_minimum_required(VERSION 3.21)

project(MYStroke VERSION 1.3.0 LANGUAGES CXX)

option(CONTOUR_BUILD_PLUGIN "Build the After Effects plug-in" ON)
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
    if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
        message(FATAL_ERROR "MY Stroke.aex requires a Windows x64 MSVC build. For tests alone, configure with -DCONTOUR_BUILD_PLUGIN=OFF.")
    endif()

    enable_language(RC)
    set(ae_examples "${AE_SDK_ROOT}/Examples")
    set(pipl_tool "${ae_examples}/Resources/PiPLtool.exe")

    if(NOT EXISTS "${ae_examples}/Headers/AE_Effect.h" OR NOT EXISTS "${pipl_tool}")
        message(FATAL_ERROR "Adobe After Effects SDK not found. Set AE_SDK_ROOT to the directory containing Examples.")
    endif()

    set(pipl_source "${CMAKE_CURRENT_SOURCE_DIR}/resources/MYStrokePiPL.r")
    set(pipl_resource "${CMAKE_CURRENT_BINARY_DIR}/MYStrokePiPL.rc")
    add_custom_command(
        OUTPUT "${pipl_resource}"
        BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/MYStrokePiPL.rr"
                   "${CMAKE_CURRENT_BINARY_DIR}/MYStrokePiPL.rrc"
        COMMAND "${CMAKE_COMMAND}"
            "-DCOMPILER=${CMAKE_CXX_COMPILER}"
            "-DSDK_HEADERS=${ae_examples}/Headers"
            "-DPROJECT_HEADERS=${CMAKE_CURRENT_SOURCE_DIR}/src"
            "-DPIPL_TOOL=${pipl_tool}"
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
    set(script_embedder "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedCompositionScript.cmake")
    add_custom_command(
        OUTPUT "${composition_script_header}"
        COMMAND "${CMAKE_COMMAND}"
            "-DINPUT=${composition_script}"
            "-DOUTPUT=${composition_script_header}"
            -P "${script_embedder}"
        DEPENDS "${composition_script}" "${script_embedder}"
        COMMENT "Embedding the Composition Pixels script"
        VERBATIM)

    add_library(MYStroke MODULE src/StrokeEffect.cpp "${pipl_resource}" "${composition_script_header}")
    target_link_libraries(MYStroke PRIVATE StrokeRender)
    target_include_directories(MYStroke PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_include_directories(MYStroke SYSTEM PRIVATE
        "${ae_examples}/Headers" "${ae_examples}/Headers/SP"
        "${ae_examples}/Headers/Win" "${ae_examples}/Util")
    target_compile_definitions(MYStroke PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
        MSWindows _CRT_SECURE_NO_WARNINGS)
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
endif()
