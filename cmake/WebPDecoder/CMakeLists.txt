# Shared by the engine's CMake build and the standalone dependency build used by xrGame.vcxproj.
cmake_minimum_required(VERSION 3.23)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(GWWebPDecoder LANGUAGES C)
endif()

include(FetchContent)
set(BUILD_SHARED_LIBS OFF)
set(CMAKE_UNITY_BUILD OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(WEBP_BUILD_ANIM_UTILS OFF)
set(WEBP_BUILD_CWEBP OFF)
set(WEBP_BUILD_DWEBP OFF)
set(WEBP_BUILD_GIF2WEBP OFF)
set(WEBP_BUILD_IMG2WEBP OFF)
set(WEBP_BUILD_VWEBP OFF)
set(WEBP_BUILD_WEBPINFO OFF)
set(WEBP_BUILD_LIBWEBPMUX OFF)
set(WEBP_BUILD_WEBPMUX OFF)
set(WEBP_BUILD_EXTRAS OFF)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
FetchContent_Declare(gw_webp
    URL https://codeload.github.com/webmproject/libwebp/tar.gz/refs/tags/v1.6.0
    URL_HASH SHA256=93a852c2b3efafee3723efd4636de855b46f9fe1efddd607e1f42f60fc8f2136
)
FetchContent_MakeAvailable(gw_webp)
# Older NetBSD toolchains support AVX2 but lack the low-lane extraction intrinsic used by libwebp 1.6.
if(CMAKE_SYSTEM_NAME STREQUAL "NetBSD" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(amd64|x86_64|i.86)$")
    include(CheckCSourceCompiles)
    include(CMakePushCheckState)
    cmake_push_check_state(RESET)
    set(CMAKE_REQUIRED_FLAGS "-mavx2 -Werror=implicit-function-declaration")
    check_c_source_compiles([=[
        #include <immintrin.h>
        int main(void) { return _mm256_cvtsi256_si32(_mm256_setzero_si256()); }
    ]=] GW_WEBP_HAS_CVTSI256)
    cmake_pop_check_state()
    if(NOT GW_WEBP_HAS_CVTSI256)
        set_property(SOURCE "${gw_webp_SOURCE_DIR}/src/dsp/lossless_avx2.c"
            DIRECTORY "${gw_webp_SOURCE_DIR}" APPEND PROPERTY COMPILE_OPTIONS
            "-D_mm256_cvtsi256_si32(v)=_mm_cvtsi128_si32(_mm256_castsi256_si128(v))")
    endif()
endif()
target_include_directories(webpdecoder INTERFACE "$<BUILD_INTERFACE:${gw_webp_SOURCE_DIR}/src>")
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set_target_properties(webpdecoder PROPERTIES
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
        PREFIX "" OUTPUT_NAME "gw_webpdecoder")
    file(COPY "${gw_webp_SOURCE_DIR}/src/webp" DESTINATION "${CMAKE_BINARY_DIR}/include"
        FILES_MATCHING PATTERN "*.h")
endif()
