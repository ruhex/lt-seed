cmake_minimum_required(VERSION 3.22)

project(lt-seed
  VERSION 0.1.0
  DESCRIPTION "Minimal high-performance BitTorrent seeding daemon (libtorrent 2.1.3 + Boost.Beast)"
  LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(LT_SEED_MARCH_NATIVE "Enable -march=native optimizations in Release builds" ON)
option(LT_SEED_ENABLE_LTO "Enable Interprocedural Optimization (-flto) in Release builds" ON)
option(LT_SEED_GC_SECTIONS "Enable -ffunction-sections -fdata-sections and linker GC" ON)
set(LT_SEED_LIBTORRENT_TAG "v2.1.3" CACHE STRING "libtorrent Git tag to fetch and patch")

include(FetchContent)
include(CheckIPOSupported)

find_package(Threads REQUIRED)
find_package(Boost 1.74 REQUIRED)
find_package(OpenSSL REQUIRED)

# ---------------------------------------------------------------------------
# 1. libtorrent (v2.1.3) built statically from source with Upload Multiplier patch
# ---------------------------------------------------------------------------
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(build_tests OFF CACHE BOOL "" FORCE)
set(build_examples OFF CACHE BOOL "" FORCE)
set(build_tools OFF CACHE BOOL "" FORCE)
set(python-bindings OFF CACHE BOOL "" FORCE)
set(deprecated-functions OFF CACHE BOOL "" FORCE)
set(webtorrent OFF CACHE BOOL "" FORCE)
set(i2p OFF CACHE BOOL "" FORCE)
set(mmap-disk-io ON CACHE BOOL "" FORCE)
set(encryption ON CACHE BOOL "" FORCE)
set(dht ON CACHE BOOL "" FORCE)
set(logging OFF CACHE BOOL "" FORCE)

set(LT_UPLOAD_MULTIPLIER_PATCH
  "${CMAKE_CURRENT_SOURCE_DIR}/patches/libtorrent-2.1.3-upload-multiplier.patch"
)

FetchContent_Declare(
  libtorrent
  GIT_REPOSITORY https://github.com/arvidn/libtorrent.git
  GIT_TAG        ${LT_SEED_LIBTORRENT_TAG}
  GIT_SHALLOW    TRUE
  GIT_SUBMODULES "deps/try_signal"
  PATCH_COMMAND
    "${CMAKE_COMMAND}"
      "-DPATCH_FILE=${LT_UPLOAD_MULTIPLIER_PATCH}"
      "-DSOURCE_DIR=<SOURCE_DIR>"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/ApplyPatch.cmake"
)

# ---------------------------------------------------------------------------
# 2. nlohmann/json (uses system package if installed, otherwise FetchContent)
# ---------------------------------------------------------------------------
FetchContent_Declare(
  nlohmann_json
  GIT_REPOSITORY https://github.com/nlohmann/json.git
  GIT_TAG        v3.11.3
  GIT_SHALLOW    TRUE
  FIND_PACKAGE_ARGS 3.11 CONFIG
)

# Ensure updated patch is applied even when reusing a cached FetchContent source dir
if(EXISTS "${CMAKE_BINARY_DIR}/_deps/libtorrent-src")
  execute_process(
    COMMAND "${CMAKE_COMMAND}"
      "-DPATCH_FILE=${LT_UPLOAD_MULTIPLIER_PATCH}"
      "-DSOURCE_DIR=${CMAKE_BINARY_DIR}/_deps/libtorrent-src"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/ApplyPatch.cmake"
    RESULT_VARIABLE _repatch_rc
  )
  if(NOT _repatch_rc EQUAL 0)
    message(FATAL_ERROR "Failed to apply updated libtorrent patch")
  endif()
endif()

FetchContent_MakeAvailable(libtorrent nlohmann_json)

# ---------------------------------------------------------------------------
# 3. Bundle modular ui/ sources and embed index.html directly into the binary
# ---------------------------------------------------------------------------
set(UI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/ui")
file(GLOB UI_STYLE_FILES CONFIGURE_DEPENDS "${UI_DIR}/styles/*.css")
file(GLOB UI_LOCALE_FILES CONFIGURE_DEPENDS "${UI_DIR}/locales/*.json")
file(GLOB UI_JS_FILES CONFIGURE_DEPENDS "${UI_DIR}/js/*.js")
set(UI_SOURCE_FILES
  "${UI_DIR}/index.template.html"
  ${UI_STYLE_FILES}
  ${UI_LOCALE_FILES}
  ${UI_JS_FILES}
)
set(GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(BUNDLED_INDEX_HTML "${GENERATED_DIR}/index.html")
set(EMBEDDED_INDEX_HPP "${GENERATED_DIR}/embedded_index_html.hpp")

add_custom_command(
  OUTPUT "${BUNDLED_INDEX_HTML}"
  COMMAND "${CMAKE_COMMAND}"
    "-DUI_DIR=${UI_DIR}"
    "-DOUTPUT_HTML=${BUNDLED_INDEX_HTML}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/BundleUI.cmake"
  DEPENDS ${UI_SOURCE_FILES} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/BundleUI.cmake"
  COMMENT "Bundling modular ui/ -> generated/index.html"
  VERBATIM
)

add_custom_command(
  OUTPUT "${EMBEDDED_INDEX_HPP}"
  COMMAND "${CMAKE_COMMAND}"
    "-DINPUT_FILE=${BUNDLED_INDEX_HTML}"
    "-DOUTPUT_FILE=${EMBEDDED_INDEX_HPP}"
    "-DSYMBOL_NAME=kIndexHtml"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedFile.cmake"
  DEPENDS "${BUNDLED_INDEX_HTML}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedFile.cmake"
  COMMENT "Embedding generated/index.html -> generated/embedded_index_html.hpp"
  VERBATIM
)

# ---------------------------------------------------------------------------
# 4. lt-seed daemon executable
# ---------------------------------------------------------------------------
add_executable(lt-seed
  src/main.cpp
  src/auth.cpp
  src/engine.cpp
  src/http_router.cpp
  src/idle_cache_evictor.cpp
  src/port_check.cpp
  src/settings_store.cpp
  src/smart_queue.cpp
  src/telemetry.cpp
  src/server.cpp
  "${EMBEDDED_INDEX_HPP}"
)

target_include_directories(lt-seed PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${GENERATED_DIR}"
)

target_link_libraries(lt-seed PRIVATE
  torrent-rasterbar
  Boost::headers
  OpenSSL::SSL
  OpenSSL::Crypto
  nlohmann_json::nlohmann_json
  Threads::Threads
)

target_compile_definitions(lt-seed PRIVATE
  BOOST_BEAST_USE_STD_STRING_VIEW
  BOOST_ASIO_NO_DEPRECATED
)

# Work around missing <utility> in Boost 1.74-1.77 asio/awaitable.hpp under GCC 12+ C++20
if(Boost_VERSION VERSION_LESS 1.78)
  target_compile_definitions(torrent-rasterbar PRIVATE BOOST_ASIO_DISABLE_CO_AWAIT)
  target_compile_definitions(lt-seed PRIVATE BOOST_ASIO_DISABLE_CO_AWAIT)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(lt-seed PRIVATE
    -Wall
    -Wextra
    -Wpedantic
  )

  if(LT_SEED_GC_SECTIONS)
    target_compile_options(lt-seed PRIVATE -ffunction-sections -fdata-sections)
    target_compile_options(torrent-rasterbar PRIVATE -ffunction-sections -fdata-sections)
    if(APPLE)
      target_link_options(lt-seed PRIVATE -Wl,-dead_strip)
    else()
      target_link_options(lt-seed PRIVATE -Wl,--gc-sections)
    endif()
  endif()

  if(LT_SEED_MARCH_NATIVE AND CMAKE_BUILD_TYPE STREQUAL "Release")
    target_compile_options(lt-seed PRIVATE -march=native)
    target_compile_options(torrent-rasterbar PRIVATE -march=native)
  endif()
endif()

if(LT_SEED_ENABLE_LTO AND CMAKE_BUILD_TYPE STREQUAL "Release")
  check_ipo_supported(RESULT _ipo_ok OUTPUT _ipo_err LANGUAGES CXX)
  if(_ipo_ok)
    set_property(TARGET lt-seed PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
    set_property(TARGET torrent-rasterbar PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
  else()
    message(WARNING "LTO/IPO requested but not supported: ${_ipo_err}")
  endif()
endif()

install(TARGETS lt-seed RUNTIME DESTINATION bin)
