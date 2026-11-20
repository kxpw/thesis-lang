# Standalone mature TLS provider; no Perl/NASM or separate user installation.
include(FetchContent)
if(POLICY CMP0135)
  cmake_policy(SET CMP0135 NEW)
endif()
enable_language(C)
if(NOT DEFINED THESIS_SERVICE_ARCHIVE_DIR)
  set(THESIS_SERVICE_ARCHIVE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../.scratch/service-deps/archives"
    CACHE PATH "Optional verified service-provider archive cache")
endif()
set(_thesis_mbed_url https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.8/mbedtls-3.6.8.tar.bz2)
if(EXISTS "${THESIS_SERVICE_ARCHIVE_DIR}/mbedtls-3.6.8.tar.bz2")
  set(_thesis_mbed_url "${THESIS_SERVICE_ARCHIVE_DIR}/mbedtls-3.6.8.tar.bz2")
endif()
FetchContent_Declare(thesis_mbed_source
  URL ${_thesis_mbed_url}
  URL_HASH SHA256=bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b
  SOURCE_SUBDIR thesis-no-upstream-cmake)
FetchContent_MakeAvailable(thesis_mbed_source)
file(GLOB _thesis_mbed_sources CONFIGURE_DEPENDS ${thesis_mbed_source_SOURCE_DIR}/library/*.c)
add_library(thesis_tls_provider OBJECT ${_thesis_mbed_sources})
target_include_directories(thesis_tls_provider PRIVATE
  ${thesis_mbed_source_SOURCE_DIR}/include ${thesis_mbed_source_SOURCE_DIR}/library
  ${CMAKE_CURRENT_SOURCE_DIR}/runtime/tls_provider
  ${CMAKE_CURRENT_SOURCE_DIR}/runtime/tls_provider/mbedtls)
target_compile_definitions(thesis_tls_provider PRIVATE
  MBEDTLS_USER_CONFIG_FILE="thesis_mbedtls_config.h")
set_target_properties(thesis_tls_provider PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_sources(thesis_collections PRIVATE $<TARGET_OBJECTS:thesis_tls_provider>
  runtime/tls_engine.cpp runtime/tls_client_portable.cpp)
target_include_directories(thesis_collections PRIVATE
  ${thesis_mbed_source_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/runtime/tls_provider
  ${CMAKE_CURRENT_SOURCE_DIR}/runtime/tls_provider/mbedtls)
target_compile_definitions(thesis_collections PRIVATE
  MBEDTLS_USER_CONFIG_FILE="thesis_mbedtls_config.h")
if(WIN32)
  target_link_libraries(thesis_collections PUBLIC bcrypt)
endif()
if(APPLE)
  find_library(THESIS_TLS_SECURITY Security REQUIRED)
  find_library(THESIS_TLS_COREFOUNDATION CoreFoundation REQUIRED)
  target_link_libraries(thesis_collections PUBLIC ${THESIS_TLS_SECURITY} ${THESIS_TLS_COREFOUNDATION})
endif()
file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/service-codecs/licenses)
configure_file(${thesis_mbed_source_SOURCE_DIR}/LICENSE
  ${CMAKE_CURRENT_BINARY_DIR}/service-codecs/licenses/mbedtls.txt COPYONLY)
