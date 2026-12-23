cmake_minimum_required(VERSION 3.20)
project(CTR-Native C)
include(CheckCCompilerFlag)

set(CTR_NATIVE_VERSION "0.1.0-beta.7.1")

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR
        "CTR Native currently requires a 32-bit target. "
        "Select Win32 for MSVC, an i686 MinGW compiler on Windows, or pass -m32 "
        "in the initial compiler and linker flags on Linux."
    )
endif()

set(CTR_NATIVE_MSVC_FRONTEND OFF)
if(CMAKE_C_COMPILER_ID STREQUAL "MSVC" OR CMAKE_C_SIMULATE_ID STREQUAL "MSVC")
    set(CTR_NATIVE_MSVC_FRONTEND ON)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

if(NOT EMSCRIPTEN)
    set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE NEVER)
    set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY NEVER)
    set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE NEVER)
endif()

execute_process(
    COMMAND git rev-parse --short=12 HEAD
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    OUTPUT_VARIABLE CTR_NATIVE_GIT_HASH
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
)
if(NOT CTR_NATIVE_GIT_HASH)
    set(CTR_NATIVE_GIT_HASH "unknown")
endif()

execute_process(
    COMMAND git diff --quiet --exit-code
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    RESULT_VARIABLE CTR_NATIVE_GIT_DIRTY
    ERROR_QUIET
)
if(CTR_NATIVE_GIT_DIRTY EQUAL 0)
    set(CTR_NATIVE_BUILD_ID "${CTR_NATIVE_GIT_HASH}")
else()
    set(CTR_NATIVE_BUILD_ID "${CTR_NATIVE_GIT_HASH}-dirty")
endif()

function(ctr_native_add_label_warning_if_supported target warning flag_check)
    set(saved_required_flags "${CMAKE_REQUIRED_FLAGS}")
    if(CMAKE_C_COMPILER_ID MATCHES "Clang")
        set(CMAKE_REQUIRED_FLAGS "${CMAKE_REQUIRED_FLAGS} -Werror=unknown-warning-option")
    endif()

    check_c_compiler_flag("${warning}" "${flag_check}")
    set(CMAKE_REQUIRED_FLAGS "${saved_required_flags}")

    if(${flag_check})
        target_compile_options(${target} PRIVATE "${warning}")
    endif()
endfunction()

# SDL3
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
set(SDL_GPU OFF CACHE BOOL "" FORCE)
set(SDL_RENDER OFF CACHE BOOL "" FORCE)
set(SDL_CAMERA OFF CACHE BOOL "" FORCE)
set(SDL_SENSOR OFF CACHE BOOL "" FORCE)
set(SDL_DIALOG OFF CACHE BOOL "" FORCE)
set(SDL_TRAY OFF CACHE BOOL "" FORCE)
set(SDL_POWER OFF CACHE BOOL "" FORCE)
set(SDL_VULKAN OFF CACHE BOOL "" FORCE)
if(EMSCRIPTEN)
    set(SDL_OPENGLES ON CACHE BOOL "" FORCE)
else()
    set(SDL_OPENGLES OFF CACHE BOOL "" FORCE)
endif()
set(SDL_OFFSCREEN OFF CACHE BOOL "" FORCE)
set(SDL_SNDIO OFF CACHE BOOL "" FORCE)
set(SDL_SNDIO_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_X11_XSCRNSAVER OFF CACHE BOOL "" FORCE)
set(SDL_X11_XTEST OFF CACHE BOOL "" FORCE)
add_subdirectory(externals/SDL)

# CTR Native
add_executable(ctr_native main.c)
if(WIN32)
    target_sources(ctr_native PRIVATE platform/windows/ctr_native.rc)
    set_target_properties(ctr_native PROPERTIES OUTPUT_NAME "Crash Team Racing - High Octane")
endif()
set_target_properties(ctr_native PROPERTIES
    C_STANDARD 17
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
)
target_include_directories(ctr_native PRIVATE ${CMAKE_SOURCE_DIR}/include)
if(NOT EMSCRIPTEN)
    set(CTR_POSTFX_GLSL_HEADER "${CMAKE_CURRENT_BINARY_DIR}/native_postfx_pc_shaders.h")
    set(shader_header_text "#ifndef CTR_NATIVE_POSTFX_PC_SHADERS_H\n#define CTR_NATIVE_POSTFX_PC_SHADERS_H\n")
    foreach(stage IN ITEMS vert frag)
        set(shader_path "${CMAKE_SOURCE_DIR}/platform/shaders/native_postfx_pc.${stage}")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${shader_path}")
        file(READ "${shader_path}" shader_source)
        string(REPLACE "\\" "\\\\" shader_source "${shader_source}")
        string(REPLACE "\"" "\\\"" shader_source "${shader_source}")
        string(REPLACE "\r" "" shader_source "${shader_source}")
        string(REPLACE "\n" "\\n\"\n\"" shader_source "${shader_source}")
        string(APPEND shader_header_text "static const char native_postfx_pc_${stage}[] =\n\"${shader_source}\";\n")
    endforeach()
    string(APPEND shader_header_text "#endif\n")
    set(previous_shader_header "")
    if(EXISTS "${CTR_POSTFX_GLSL_HEADER}")
        file(READ "${CTR_POSTFX_GLSL_HEADER}" previous_shader_header)
    endif()
    if(NOT previous_shader_header STREQUAL shader_header_text)
        file(WRITE "${CTR_POSTFX_GLSL_HEADER}" "${shader_header_text}")
    endif()
    target_include_directories(ctr_native PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
endif()
target_compile_definitions(ctr_native PRIVATE
    CTR_NATIVE
    BUILD=926
    CTR_NATIVE_VERSION=\"${CTR_NATIVE_VERSION}\"
    CTR_NATIVE_BUILD_ID=\"${CTR_NATIVE_BUILD_ID}\"
)
if(NOT EMSCRIPTEN)
    target_compile_definitions(ctr_native PRIVATE CTR_INTERNAL)
endif()
if(CTR_NATIVE_MSVC_FRONTEND)
    target_compile_options(ctr_native PRIVATE
        /W4 #TODO(aalhendi): fix warnings
        /bigobj
        /arch:SSE2
        /wd4152
        /wd4244
        /wd4245
        /wd4310
        /wd5287
    )
else()
    target_compile_options(ctr_native PRIVATE
        -Wenum-conversion
        -Wenum-compare
        -Wswitch-enum
        -Wformat
        -Wparentheses
        $<$<CONFIG:Release>:-O2>
        $<$<CONFIG:Release>:-g>
    )

    if(NOT EMSCRIPTEN)
        target_compile_options(ctr_native PRIVATE -msse)
    endif()

    if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
        target_compile_options(ctr_native PRIVATE -Wall -Wextra -Wstrict-aliasing=2)
        ctr_native_add_label_warning_if_supported(ctr_native -Wfree-labels CTR_HAS_WFREE_LABELS)
    elseif(CMAKE_C_COMPILER_ID MATCHES "Clang")
        ctr_native_add_label_warning_if_supported(ctr_native -Wc23-extensions CTR_HAS_WC23_EXTENSIONS)
    endif()
endif()
target_link_libraries(ctr_native SDL3::SDL3)
if(EMSCRIPTEN)
    set_target_properties(ctr_native PROPERTIES
        OUTPUT_NAME "ctr-native"
        SUFFIX ".html"
        LINK_DEPENDS "${CMAKE_SOURCE_DIR}/web/shell.html"
    )
    target_link_options(ctr_native PRIVATE
        "--shell-file"
        "${CMAKE_SOURCE_DIR}/web/shell.html"
        "--preload-file"
        "${CMAKE_SOURCE_DIR}/assets/dualshock.png@/assets/dualshock.png"
        "-sUSE_WEBGL2=1"
        "-sMIN_WEBGL_VERSION=2"
        "-sMAX_WEBGL_VERSION=2"
        "-sFULL_ES3=1"
        "-sALLOW_MEMORY_GROWTH=1"
        "-sINITIAL_MEMORY=134217728"
        "-sSTACK_SIZE=4194304"
        "-sASYNCIFY=1"
        "-sEMULATE_FUNCTION_POINTER_CASTS=1"
        "-sFORCE_FILESYSTEM=1"
        "-sINVOKE_RUN=0"
        "-sEXIT_RUNTIME=0"
        "-sEXPORTED_RUNTIME_METHODS=['FS','callMain']"
        "-lidbfs.js"
    )
else()
    add_custom_command(TARGET ctr_native POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:ctr_native>/assets"
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:ctr_native>/licenses"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/assets/dualshock.png"
            "$<TARGET_FILE_DIR:ctr_native>/assets/dualshock.png"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/assets/postfx/NOTICE.txt"
            "$<TARGET_FILE_DIR:ctr_native>/licenses/PostFX-NOTICE.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/THIRD_PARTY_NOTICES.md"
            "$<TARGET_FILE_DIR:ctr_native>/licenses/THIRD_PARTY_NOTICES.md"
        VERBATIM
    )
endif()
if(WIN32)
    target_sources(ctr_native PRIVATE platform/native_http_win32.c)
    target_link_libraries(ctr_native winhttp bcrypt)
    add_custom_command(TARGET ctr_native POST_BUILD
        COMMAND ${CMAKE_COMMAND}
            "-DCONFIG=$<CONFIG>"
            "-DPROGRAM_DIR=$<TARGET_FILE_DIR:ctr_native>"
            "-DPROGRAM_NAME=$<TARGET_FILE_NAME:ctr_native>"
            "-DSOURCE_DIR=${CMAKE_SOURCE_DIR}"
            -P "${CMAKE_SOURCE_DIR}/platform/windows/package_release.cmake"
        VERBATIM
    )
endif()
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    target_link_options(ctr_native PRIVATE -static-libgcc)
endif()
if(MINGW)
    target_link_options(ctr_native PRIVATE -static)
endif()

include(CTest)
if(BUILD_TESTING AND NOT EMSCRIPTEN)
    add_test(NAME ctr_native_version COMMAND $<TARGET_FILE:ctr_native> --version)
    set_tests_properties(ctr_native_version PROPERTIES PASS_REGULAR_EXPRESSION "^CTR Native ")
    add_executable(native_postfx_test tests/native_postfx_test.c platform/native_postfx.c platform/native_postfx_params.c)
    target_include_directories(native_postfx_test PRIVATE include)
    set_target_properties(native_postfx_test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
    add_test(NAME native_postfx_state_and_crop COMMAND $<TARGET_FILE:native_postfx_test>)
    add_executable(native_postfx_pc_gl_test
        tests/native_postfx_pc_gl_test.c
        platform/native_postfx.c
        platform/native_postfx_params.c
        platform/native_postfx_pc.c
        platform/native_glad.c)
    target_include_directories(native_postfx_pc_gl_test PRIVATE include "${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(native_postfx_pc_gl_test PRIVATE SDL3::SDL3)
    set_target_properties(native_postfx_pc_gl_test PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
    add_test(NAME native_postfx_opengl_shaders COMMAND $<TARGET_FILE:native_postfx_pc_gl_test>)
    set_tests_properties(native_postfx_opengl_shaders PROPERTIES SKIP_RETURN_CODE 77)
endif()
