# Reviewed upstream release archives; never use a moving branch in a release.
include(FetchContent)
if(POLICY CMP0135)
  # Provider updates must invalidate objects even if archive timestamps are old.
  cmake_policy(SET CMP0135 NEW)
endif()
enable_language(C)
set(THESIS_SERVICE_ARCHIVE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../.scratch/service-deps/archives"
  CACHE PATH "Optional cache of SHA-256-verified upstream service archives")
function(thesis_service_archive output url)
  get_filename_component(_filename "${url}" NAME)
  if(EXISTS "${THESIS_SERVICE_ARCHIVE_DIR}/${_filename}")
    set(${output} "${THESIS_SERVICE_ARCHIVE_DIR}/${_filename}" PARENT_SCOPE)
  else()
    set(${output} "${url}" PARENT_SCOPE)
  endif()
endfunction()
thesis_service_archive(_zlib_url https://github.com/madler/zlib/releases/download/v1.4/zlib-1.4.tar.gz)
thesis_service_archive(_zstd_url https://github.com/meta/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz)
thesis_service_archive(_sodium_url https://github.com/jedisct1/libsodium/releases/download/1.0.22-RELEASE/libsodium-1.0.22.tar.gz)
FetchContent_Declare(thesis_zlib_source
  URL ${_zlib_url}
  URL_HASH SHA256=02dd159783677a749c04adbdd02b55b8a2bcc7e054f51b76b549199a916ad584
  SOURCE_SUBDIR thesis-no-upstream-cmake)
FetchContent_Declare(thesis_zstd_source
  URL ${_zstd_url}
  URL_HASH SHA256=eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3
  SOURCE_SUBDIR thesis-no-upstream-cmake)
FetchContent_Declare(thesis_sodium_source
  URL ${_sodium_url}
  URL_HASH SHA256=adbdd8f16149e81ac6078a03aca6fc03b592b89ef7b5ed83841c086191be3349
  SOURCE_SUBDIR thesis-no-upstream-cmake)
FetchContent_MakeAvailable(thesis_zlib_source thesis_zstd_source thesis_sodium_source)

set(_zlib ${thesis_zlib_source_SOURCE_DIR})
add_library(thesis_codec_zlib OBJECT
  ${_zlib}/adler32.c ${_zlib}/compress.c ${_zlib}/crc32.c ${_zlib}/deflate.c
  ${_zlib}/gzclose.c ${_zlib}/gzlib.c ${_zlib}/gzread.c ${_zlib}/gzwrite.c
  ${_zlib}/inflate.c ${_zlib}/infback.c ${_zlib}/inftrees.c ${_zlib}/inffast.c
  ${_zlib}/trees.c ${_zlib}/uncompr.c ${_zlib}/zutil.c)
target_include_directories(thesis_codec_zlib PUBLIC ${_zlib})
if(NOT WIN32)
  target_compile_definitions(thesis_codec_zlib PRIVATE HAVE_UNISTD_H)
endif()

set(_zstd ${thesis_zstd_source_SOURCE_DIR}/lib)
file(GLOB _zstd_sources CONFIGURE_DEPENDS
  ${_zstd}/common/*.c ${_zstd}/compress/*.c ${_zstd}/decompress/*.c
  ${_zstd}/dictBuilder/*.c)
add_library(thesis_codec_zstd OBJECT ${_zstd_sources})
target_include_directories(thesis_codec_zstd PUBLIC ${_zstd})
target_compile_definitions(thesis_codec_zstd PRIVATE ZSTD_DISABLE_ASM=1)

# Match upstream MSVC's C source list and portable reference implementations.
# Intrinsic implementations retain their upstream feature guards.
set(_sodium ${thesis_sodium_source_SOURCE_DIR}/src/libsodium)
file(GLOB_RECURSE _sodium_sources CONFIGURE_DEPENDS ${_sodium}/*.c)
file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/service-codecs/include/sodium)
configure_file(${thesis_sodium_source_SOURCE_DIR}/builds/msvc/version.h
  ${CMAKE_CURRENT_BINARY_DIR}/service-codecs/include/sodium/version.h COPYONLY)
add_library(thesis_codec_sodium OBJECT ${_sodium_sources})
target_include_directories(thesis_codec_sodium PUBLIC
  ${_sodium}/include ${_sodium}/include/sodium
  ${CMAKE_CURRENT_BINARY_DIR}/service-codecs/include
  ${CMAKE_CURRENT_BINARY_DIR}/service-codecs/include/sodium)
target_compile_definitions(thesis_codec_sodium PUBLIC SODIUM_STATIC)
if(MSVC)
  target_compile_definitions(thesis_codec_sodium PRIVATE
    inline=__inline NATIVE_LITTLE_ENDIAN _CRT_SECURE_NO_WARNINGS)
  target_compile_options(thesis_codec_sodium PRIVATE /wd4146 /wd4244)
endif()

foreach(_target thesis_codec_zlib thesis_codec_zstd thesis_codec_sodium)
  set_target_properties(${_target} PROPERTIES POSITION_INDEPENDENT_CODE ON)
endforeach()
# Embed provider objects in the existing AOT archive. Generated applications
# therefore need neither provider-library paths nor extra runtime installations.
target_sources(thesis_collections PRIVATE
  $<TARGET_OBJECTS:thesis_codec_zlib>
  $<TARGET_OBJECTS:thesis_codec_zstd>
  $<TARGET_OBJECTS:thesis_codec_sodium>
  runtime/compression.cpp runtime/crypto.cpp)
target_include_directories(thesis_collections PRIVATE
  ${_zlib} ${_zstd} ${_sodium}/include ${_sodium}/include/sodium
  ${CMAKE_CURRENT_BINARY_DIR}/service-codecs/include)
target_compile_definitions(thesis_collections PRIVATE SODIUM_STATIC)
if(WIN32)
  target_link_libraries(thesis_collections PUBLIC advapi32)
endif()

file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/service-codecs/licenses)
configure_file(${_zlib}/LICENSE ${CMAKE_CURRENT_BINARY_DIR}/service-codecs/licenses/zlib.txt COPYONLY)
configure_file(${thesis_zstd_source_SOURCE_DIR}/LICENSE
  ${CMAKE_CURRENT_BINARY_DIR}/service-codecs/licenses/zstd.txt COPYONLY)
configure_file(${thesis_sodium_source_SOURCE_DIR}/LICENSE
  ${CMAKE_CURRENT_BINARY_DIR}/service-codecs/licenses/libsodium.txt COPYONLY)
