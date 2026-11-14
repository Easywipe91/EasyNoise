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
