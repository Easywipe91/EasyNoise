cmake_minimum_required(VERSION 3.28...3.30)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/bootstrap.cmake" NO_POLICY_SCOPE)

project(${_name} VERSION ${_version})

include(compilerconfig)
include(defaults)
include(helpers)

add_library(${CMAKE_PROJECT_NAME} MODULE)

find_package(libobs REQUIRED)
target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::libobs)

target_sources(
  ${CMAKE_PROJECT_NAME}
  PRIVATE
    src/plugin-main.c
    src/easynoise-filter.c
    src/easynoise-eq.c
    src/easynoise-eq.h
    src/easynoise-df.h
)

# ------------------------------------------------------------------------------
# DeepFilterNet engine: a Rust static library built with cargo and linked into
# the plugin, so the plugin stays a single self-contained module.
# ------------------------------------------------------------------------------
find_program(CARGO_EXECUTABLE cargo REQUIRED)

set(_df_source_dir "${CMAKE_CURRENT_SOURCE_DIR}/deepfilter")
set(_df_target_dir "${CMAKE_CURRENT_BINARY_DIR}/cargo")

if(MSVC)
  set(_df_library "${_df_target_dir}/release/easynoise_df.lib")
else()
  set(_df_library "${_df_target_dir}/release/libeasynoise_df.a")
endif()

add_custom_command(
  OUTPUT "${_df_library}"
  COMMAND
    "${CMAKE_COMMAND}" -E env "CARGO_TARGET_DIR=${_df_target_dir}" "${CARGO_EXECUTABLE}" build --release
    --manifest-path "${_df_source_dir}/Cargo.toml"
  DEPENDS "${_df_source_dir}/Cargo.toml" "${_df_source_dir}/src/lib.rs"
  COMMENT "Building DeepFilterNet engine (cargo, release)"
  VERBATIM
)

add_custom_target(easynoise-df DEPENDS "${_df_library}")
add_dependencies(${CMAKE_PROJECT_NAME} easynoise-df)

target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE "${_df_library}")

if(WIN32)
  # System libraries required by the Rust standard library and its dependencies.
  set(
    _df_system_libraries
    ws2_32
    userenv
    bcrypt
    ntdll
    advapi32
    dbghelp
    synchronization
    ole32
    oleaut32
    shell32
  )
elseif(UNIX AND NOT APPLE)
  set(_df_system_libraries pthread dl m)
else()
  set(_df_system_libraries "")
endif()

target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE ${_df_system_libraries})

set_target_properties_plugin(${CMAKE_PROJECT_NAME} PROPERTIES OUTPUT_NAME ${_name})

# ------------------------------------------------------------------------------
# EasyNoise.exe: the standalone Windows program (tray app) that cleans up a
# microphone for any other program. It has its own copy of the engine built
# with the static C runtime, so the exe runs on a PC without any redistributable
# packages installed.
# ------------------------------------------------------------------------------
if(WIN32)
  set(_df_static_target_dir "${CMAKE_CURRENT_BINARY_DIR}/cargo-static")
  set(_df_static_library "${_df_static_target_dir}/release/easynoise_df.lib")

  add_custom_command(
    OUTPUT "${_df_static_library}"
    COMMAND
      "${CMAKE_COMMAND}" -E env "CARGO_TARGET_DIR=${_df_static_target_dir}" "RUSTFLAGS=-C target-feature=+crt-static"
      "${CARGO_EXECUTABLE}" build --release --manifest-path "${_df_source_dir}/Cargo.toml"
    DEPENDS "${_df_source_dir}/Cargo.toml" "${_df_source_dir}/src/lib.rs"
    COMMENT "Building DeepFilterNet engine for the app (cargo, release, static runtime)"
    VERBATIM
  )
  add_custom_target(easynoise-df-static DEPENDS "${_df_static_library}")

  # Stream Deck plugin: a small separate exe that remote-controls EasyNoise.
  add_executable(easynoise-deck WIN32 streamdeck/deck_main.c streamdeck/deck_proto.c streamdeck/deck_proto.h
                 streamdeck/deck.rc streamdeck/deck.manifest)
  # Who made it and what it is, visible in the file's properties.
  configure_file(app/version.h.in "${CMAKE_CURRENT_BINARY_DIR}/app/version.h" @ONLY)
  target_include_directories(easynoise-deck PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/app")
  target_link_libraries(easynoise-deck PRIVATE winhttp shell32 advapi32 user32)
  set_target_properties(
    easynoise-deck
    PROPERTIES
      OUTPUT_NAME EasyNoiseDeck
      MSVC_RUNTIME_LIBRARY "MultiThreaded"
      C_STANDARD 17
      COMPILE_WARNING_AS_ERROR OFF
  )

  # The plugin's manifest and pictures are built into EasyNoise.exe, which
  # installs them into Stream Deck itself (and keeps them up to date after its
  # own updates). EasyNoiseDeck.exe is NOT built in (a program inside a
  # program looks suspicious to virus scanners): it ships next to
  # EasyNoise.exe, and EasyNoise.exe only knows its checksum.
  set(_deck_dir "${CMAKE_CURRENT_SOURCE_DIR}/streamdeck/com.easywipe91.easynoise.sdPlugin")
  configure_file(streamdeck/manifest.json.in "${CMAKE_CURRENT_BINARY_DIR}/deck/manifest.json" @ONLY)
  file(GLOB _deck_images RELATIVE "${_deck_dir}/images" "${_deck_dir}/images/*.png")
  list(SORT _deck_images)
  set(_deck_rc "")
  set(_deck_table "")
  set(_deck_id 2001)
  string(APPEND _deck_rc "${_deck_id} RCDATA \"${CMAKE_CURRENT_BINARY_DIR}/deck/manifest.json\"\n")
  string(APPEND _deck_table "  {${_deck_id}, L\"manifest.json\"},\n")
  math(EXPR _deck_id "${_deck_id} + 1") # 2002 was the plugin exe
  foreach(_img IN LISTS _deck_images)
    math(EXPR _deck_id "${_deck_id} + 1")
    string(APPEND _deck_rc "${_deck_id} RCDATA \"${_deck_dir}/images/${_img}\"\n")
    string(APPEND _deck_table "  {${_deck_id}, L\"images\\\\${_img}\"},\n")
  endforeach()
  # Pictures of the app itself (voice tiles), in the same table under "app\".
  file(GLOB _app_images RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}/app/images" "${CMAKE_CURRENT_SOURCE_DIR}/app/images/*.png")
  list(SORT _app_images)
  foreach(_img IN LISTS _app_images)
    math(EXPR _deck_id "${_deck_id} + 1")
    string(APPEND _deck_rc "${_deck_id} RCDATA \"${CMAKE_CURRENT_SOURCE_DIR}/app/images/${_img}\"\n")
    string(APPEND _deck_table "  {${_deck_id}, L\"app\\\\${_img}\"},\n")
  endforeach()
  file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/app/$<CONFIG>/deck_files.rc" CONTENT "${_deck_rc}")
  file(
    WRITE "${CMAKE_CURRENT_BINARY_DIR}/app/deck_files.h"
    "/* Generated by CMake: Stream Deck plugin files built into the exe. */\n#pragma once\nstatic const struct {\n  int id;\n  const wchar_t *name;\n} en_deck_files[] = {\n${_deck_table}};\n"
  )

  # Checksum of EasyNoiseDeck.exe, per build configuration.
  set(_deck_hash_h "${CMAKE_CURRENT_BINARY_DIR}/app/$<CONFIG>/deck_hash.h")
  add_custom_command(
    OUTPUT "${_deck_hash_h}"
    COMMAND "${CMAKE_COMMAND}" "-DIN=$<TARGET_FILE:easynoise-deck>" "-DOUT=${_deck_hash_h}" -P
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/deck_hash.cmake"
    DEPENDS easynoise-deck "${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/deck_hash.cmake"
    COMMENT "Checksum of EasyNoiseDeck.exe"
    VERBATIM
  )

  # Version number for the exe (shown in the window, used by the updater).
  configure_file(app/version.h.in "${CMAKE_CURRENT_BINARY_DIR}/app/version.h" @ONLY)

  add_executable(
    easynoise-app
    WIN32
    app/main_win.c
    app/audio_win.c
    app/audio_win.h
    app/en_core.c
    app/en_dynamics.c
    app/en_dynamics.h
    app/en_voicefx.c
    app/en_voicefx.h
    app/en_core.h
    app/log.c
    app/log.h
    app/selftest.c
    app/selftest.h
    app/release_parse.c
    app/release_parse.h
    app/update_win.c
    app/update_win.h
    app/deck_install.c
    app/deck_install.h
    "${CMAKE_CURRENT_BINARY_DIR}/app/$<CONFIG>/deck_files.rc"
    "${_deck_hash_h}"
    src/easynoise-eq.c
    src/easynoise-eq.h
    src/easynoise-df.h
    app/easynoise.rc
    app/easynoise.manifest
  )
  add_dependencies(easynoise-app easynoise-df-static easynoise-deck)

  target_link_libraries(
    easynoise-app
    PRIVATE
      "${_df_static_library}"
      ${_df_system_libraries}
      user32
      gdi32
      comctl32
      shell32
      advapi32
      ole32
      oleaut32
      avrt
      uuid
      winhttp
      bcrypt
      dwmapi
      uxtheme
      msimg32
  )
  target_include_directories(easynoise-app PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/app" "${CMAKE_CURRENT_BINARY_DIR}/app/$<CONFIG>")

  set_target_properties(
    easynoise-app
    PROPERTIES
      OUTPUT_NAME EasyNoise
      MSVC_RUNTIME_LIBRARY "MultiThreaded"
      C_STANDARD 17
      COMPILE_WARNING_AS_ERROR OFF
  )

endif()


# ------------------------------------------------------------------------------
# Test programs (used by the GitHub Actions workflow)
# ------------------------------------------------------------------------------
option(ENABLE_TESTS "Build the engine and OBS integration test programs" OFF)

if(ENABLE_TESTS)
  # Runs the real DeepFilterNet engine through its C interface.
  add_executable(easynoise-engine-test tests/engine_test.c)
  add_dependencies(easynoise-engine-test easynoise-df)
  target_link_libraries(easynoise-engine-test PRIVATE "${_df_library}" ${_df_system_libraries})

  # Checks the equalizer's frequency response.
  add_executable(easynoise-eq-test tests/test_eq.c src/easynoise-eq.c)

  # Loads the built plugin into a real (audio only) libobs instance.
  add_executable(easynoise-obs-test tests/obs_host_test.c)
  target_link_libraries(easynoise-obs-test PRIVATE OBS::libobs)
  add_dependencies(easynoise-obs-test ${CMAKE_PROJECT_NAME})
endif()
