cmake_minimum_required(VERSION 3.20)
# One version for everything: the VERSION file, which the Python package's
# metadata reads too (pyproject.toml).
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" keyumi_version LIMIT_COUNT 1
     REGEX "^[0-9]+\\.[0-9]+\\.[0-9]+$")
if(NOT keyumi_version)
  message(FATAL_ERROR "VERSION should hold a version such as 0.2.0")
endif()
project(keyumi VERSION ${keyumi_version} LANGUAGES CXX)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS VERSION)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

if(DEFINED SKBUILD)
  set(keyumi_python_default ON)
  set(keyumi_native_default OFF)
else()
  set(keyumi_python_default OFF)
  set(keyumi_native_default ON)
endif()

option(KEYUMI_BUILD_PYTHON "Build the pybind11 extension module" ${keyumi_python_default})
option(KEYUMI_BUILD_CLIENT "Build the raylib client" ${keyumi_native_default})
option(KEYUMI_BUILD_TESTS "Build the C++ test suite" ${keyumi_native_default})
# Address and undefined-behaviour sanitizers on everything built, for a
# separate checking build: cmake -B build-asan -DKEYUMI_SANITIZE=ON
option(KEYUMI_SANITIZE "Build with address and undefined behaviour sanitizers" OFF)
# The thread sanitizer, which cannot share a build with the address one:
# cmake -B build-tsan -DKEYUMI_SANITIZE_THREAD=ON
option(KEYUMI_SANITIZE_THREAD "Build with the thread sanitizer" OFF)
# Warnings as errors, for CI; a build on a newer compiler than the code has
# met should still finish, so it is off by default.
option(KEYUMI_WERROR "Treat compiler warnings as errors" OFF)
if(KEYUMI_SANITIZE AND KEYUMI_SANITIZE_THREAD)
  message(FATAL_ERROR "KEYUMI_SANITIZE and KEYUMI_SANITIZE_THREAD need separate builds")
endif()
if(KEYUMI_SANITIZE)
  if(MSVC)
    add_compile_options(/fsanitize=address)
  else()
    add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=address,undefined)
  endif()
endif()
if(KEYUMI_SANITIZE_THREAD)
  if(MSVC)
    message(FATAL_ERROR "MSVC has no thread sanitizer")
  endif()
  add_compile_options(-fsanitize=thread -fno-omit-frame-pointer -g)
  add_link_options(-fsanitize=thread)
endif()

# ---------------------------------------------------------------------------
# Simulation core
# ---------------------------------------------------------------------------

# Applied to Keyumi's own targets only, never to fetched dependencies.
set(KEYUMI_WARNINGS
  $<$<COMPILE_LANG_AND_ID:CXX,Clang,AppleClang,GNU>:-Wall;-Wextra;-Wpedantic;-Wshadow;-Wconversion>
  $<$<COMPILE_LANG_AND_ID:CXX,MSVC>:/W4>)
if(KEYUMI_WERROR)
  list(APPEND KEYUMI_WARNINGS
    $<$<COMPILE_LANG_AND_ID:CXX,Clang,AppleClang,GNU>:-Werror>
    $<$<COMPILE_LANG_AND_ID:CXX,MSVC>:/WX>)
endif()

add_library(keyumi_core STATIC
  core/src/config.cpp
  core/src/file_io.cpp
  core/src/game_state.cpp
  core/src/simulation.cpp
  core/src/level.cpp
  core/src/movement.cpp
  core/src/combat.cpp
  core/src/monsters.cpp
  core/src/stages.cpp
  core/src/brains.cpp
  core/src/shape.cpp
  core/src/replay.cpp
  core/src/replay_scan.cpp
  core/src/scripted_policy.cpp
  core/src/observation.cpp
  core/src/batch_sim.cpp
  core/src/mlp_policy.cpp
  core/src/worker_pool.cpp
  core/src/map.cpp
  core/src/map_check.cpp
  core/src/match.cpp
  core/src/rollback.cpp
  core/src/netplay.cpp
  core/src/lobby.cpp
)
find_package(Threads REQUIRED)

# Rulesets, maps, and the client's own files are TOML, read with toml++: one
# pinned single-header release. Only config.cpp, map.cpp, and the client's
# files that read TOML include it, so nothing else pays its compile time.
include(FetchContent)
FetchContent_Declare(tomlplusplus
  URL https://raw.githubusercontent.com/marzer/tomlplusplus/v3.4.0/toml.hpp
  URL_HASH SHA256=6b5172ad4dd6519aec67b919181fa7a38a2234131e5b2afa232dfe444819783e
  DOWNLOAD_NO_EXTRACT TRUE)
FetchContent_MakeAvailable(tomlplusplus)

target_link_libraries(keyumi_core PUBLIC Threads::Threads)

# The version every part reports (keyumi/version.hpp): the project's, and the
# commit when this is a git checkout. The commit is read on every build, not
# when CMake configures, into one generated source that only keyumi_version
# compiles: a new commit rebuilds that file and relinks, nothing more.
set(KEYUMI_VERSION_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
add_custom_target(keyumi_version_stamp
  COMMAND ${CMAKE_COMMAND} -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR} -DVERSION=${PROJECT_VERSION}
          -DOUT_DIR=${KEYUMI_VERSION_DIR} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/version.cmake
  BYPRODUCTS ${KEYUMI_VERSION_DIR}/version.cpp ${KEYUMI_VERSION_DIR}/version.txt
  COMMENT "Reading the version"
  VERBATIM)
add_library(keyumi_version STATIC ${KEYUMI_VERSION_DIR}/version.cpp)
add_dependencies(keyumi_version keyumi_version_stamp)
target_include_directories(keyumi_version PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/core/include)
target_compile_options(keyumi_version PRIVATE ${KEYUMI_WARNINGS})
target_link_libraries(keyumi_core PUBLIC keyumi_version)
target_include_directories(keyumi_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/core/include)
target_include_directories(keyumi_core SYSTEM PRIVATE ${tomlplusplus_SOURCE_DIR})
target_compile_features(keyumi_core PUBLIC cxx_std_20)
target_compile_options(keyumi_core PRIVATE ${KEYUMI_WARNINGS})

# The simulation is integer-only, but observation encoding and the policy
# forward pass are not. Disabling FP contraction keeps those reproducible too,
# since contraction into FMA is otherwise left to the compiler's discretion.
target_compile_options(keyumi_core PUBLIC
  $<$<COMPILE_LANG_AND_ID:CXX,Clang,AppleClang,GNU>:-ffp-contract=off>)

add_library(keyumi::core ALIAS keyumi_core)

# ---------------------------------------------------------------------------
# Networking: the UDP transport netplay runs over. Kept out of the core,
# which does no network I/O.
# ---------------------------------------------------------------------------

if(KEYUMI_BUILD_CLIENT OR KEYUMI_BUILD_TESTS)
  add_library(keyumi_net STATIC net/src/udp.cpp)
  target_include_directories(keyumi_net PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/net/include)
  target_link_libraries(keyumi_net PUBLIC keyumi::core)
  target_compile_options(keyumi_net PRIVATE ${KEYUMI_WARNINGS})
  if(WIN32)
    target_link_libraries(keyumi_net PUBLIC ws2_32)
  endif()
endif()

# ---------------------------------------------------------------------------
# Python extension
# ---------------------------------------------------------------------------

if(KEYUMI_BUILD_PYTHON)
  find_package(Python 3.11 REQUIRED COMPONENTS Interpreter Development.Module)
  find_package(pybind11 CONFIG REQUIRED)

  pybind11_add_module(_core bindings/pybind_module.cpp bindings/rollout_nets.cpp)
  target_link_libraries(_core PRIVATE keyumi::core)
  target_compile_options(_core PRIVATE ${KEYUMI_WARNINGS})
  # Rollout inference has no bit-for-bit promise to keep, so it may fuse
  # multiply-adds, which is most of its speed.
  set_source_files_properties(bindings/rollout_nets.cpp PROPERTIES COMPILE_OPTIONS
    "$<$<COMPILE_LANG_AND_ID:CXX,Clang,AppleClang,GNU>:-ffp-contract=fast>")
  install(TARGETS _core DESTINATION keyumi)
endif()

# ---------------------------------------------------------------------------
# Client
# ---------------------------------------------------------------------------

if(KEYUMI_BUILD_CLIENT)
  # Prefer an installed raylib. FetchContent is the fallback for machines
  # without one, but it needs network access at configure time. A copy to
  # hand to someone should build its own (KEYUMI_SYSTEM_RAYLIB=OFF): an
  # installed one is built for this machine's macOS, and the package needs
  # whatever it was built for.
  option(KEYUMI_SYSTEM_RAYLIB "Use an installed raylib when there is one" ON)
  if(KEYUMI_SYSTEM_RAYLIB)
    find_package(raylib 5.0 QUIET)
  endif()
  if(NOT raylib_FOUND)
    message(STATUS "raylib not found locally, fetching it")
    include(FetchContent)
    # The same raylib a Homebrew install gives, pinned by its hash, so every
    # build compiles against the one version the game is played with.
    FetchContent_Declare(raylib
      URL https://github.com/raysan5/raylib/archive/refs/tags/6.2.tar.gz
      URL_HASH SHA256=df7a13129b1bec9e73a6962efff170beba310ee6eab8f94cd000b7316b4db5ee)
    set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(raylib)
  else()
    message(STATUS "using raylib ${raylib_VERSION}")
  endif()

  add_executable(keyumi_client
    client/src/main.cpp
    client/src/app.cpp
    client/src/app_browse.cpp
    client/src/app_match.cpp
    client/src/app_menu.cpp
    client/src/app_online.cpp
    client/src/app_panels.cpp
    client/src/app_runs.cpp
    client/src/local_match.cpp
    client/src/menu.cpp
    client/src/options.cpp
    client/src/renderer.cpp
    client/src/controls.cpp
    client/src/crash.cpp
    client/src/help.cpp
    client/src/join.cpp
    client/src/input_script.cpp
    client/src/keep_awake.cpp
    client/src/list_view.cpp
    client/src/assets.cpp
    client/src/campaign.cpp
    client/src/campaign_screen.cpp
    client/src/kv_file.cpp
    client/src/sprites.cpp
    client/src/animation.cpp
    client/src/viewer.cpp
    client/src/vfx.cpp
    client/src/audio.cpp
    client/src/ladder.cpp
    client/src/looks.cpp
    client/src/map_browser.cpp
    client/src/match_setup.cpp
    client/src/online.cpp
    client/src/panel.cpp
    client/src/paths.cpp
    client/src/playback.cpp
    client/src/replay_seek.cpp
    client/src/playlist.cpp
    client/src/replay_browser.cpp
    client/src/run_log.cpp
    client/src/run_card.cpp
    client/src/replay_store.cpp
    client/src/scene.cpp
    client/src/score_service.cpp
    client/src/hiscore_screen.cpp
    client/src/settings.cpp
    client/src/showcase.cpp
    client/src/sound_map.cpp
    client/src/theme.cpp
    client/src/toml_file.cpp
    client/src/tuning.cpp
    client/src/ui.cpp
    client/src/wrap.cpp
  )
  target_link_libraries(keyumi_client PRIVATE keyumi_net raylib)
  # The client's settings, progress, run log, and themes are TOML too.
  target_include_directories(keyumi_client SYSTEM PRIVATE ${tomlplusplus_SOURCE_DIR})
  target_compile_options(keyumi_client PRIVATE ${KEYUMI_WARNINGS})
  # A build in a checkout finds files it is missing in the source tree; a
  # packaged copy never looks there (paths.cpp).
  target_compile_definitions(keyumi_client PRIVATE KEYUMI_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

  if(APPLE)
    target_link_libraries(keyumi_client PRIVATE
      "-framework Cocoa" "-framework IOKit" "-framework CoreVideo" "-framework OpenGL")
  endif()
  # On Windows the game is a windowed program, so no console opens beside
  # it; main() stays the entry point. Untested on Windows so far.
  if(WIN32)
    set_target_properties(keyumi_client PROPERTIES WIN32_EXECUTABLE TRUE)
    if(MSVC)
      target_link_options(keyumi_client PRIVATE /ENTRY:mainCRTStartup)
    endif()
  endif()

  # A copy of the game to hand to someone, zipped, in build/dist, named with
  # the version and commit it was built from.
  add_custom_target(package_game
    COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:keyumi_client> -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}
            -DOUT=${CMAKE_CURRENT_BINARY_DIR}/dist -DVERSION=${PROJECT_VERSION}
            -DVERSION_FILE=${KEYUMI_VERSION_DIR}/version.txt
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/package.cmake
    DEPENDS keyumi_client keyumi_version_stamp
    COMMENT "Packaging the game"
    VERBATIM)
endif()

# ---------------------------------------------------------------------------
# Tools: one source each, on the core. SOURCE_DIR ones read the source tree's
# config and bots by default.
# ---------------------------------------------------------------------------

function(keyumi_add_tool name source)
  cmake_parse_arguments(PARSE_ARGV 2 tool "SOURCE_DIR" "" "")
  add_executable(${name} ${source})
  target_link_libraries(${name} PRIVATE keyumi::core)
  target_compile_options(${name} PRIVATE ${KEYUMI_WARNINGS})
  if(tool_SOURCE_DIR)
    target_compile_definitions(${name} PRIVATE KEYUMI_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
  endif()
endfunction()

if(KEYUMI_BUILD_TESTS OR KEYUMI_BUILD_CLIENT)
  keyumi_add_tool(keyumi_dump_config tools/dump_config.cpp)
  keyumi_add_tool(keyumi_replay tools/replay.cpp)
  keyumi_add_tool(keyumi_verify tools/verify.cpp)
  keyumi_add_tool(keyumi_balance tools/balance.cpp SOURCE_DIR)
  keyumi_add_tool(keyumi_soak tools/soak.cpp SOURCE_DIR)
  keyumi_add_tool(keyumi_check_maps tools/check_maps.cpp SOURCE_DIR)
endif()

if(KEYUMI_BUILD_TESTS)
  enable_testing()

  # Each case is its own ctest entry, BINARY.CASE, so a failure names the
  # case and ctest -R or --rerun-failed picks cases out. The list comes from
  # the built binary itself, which prints it for --list after every link (the
  # way gtest_discover_tests works), and ctest reads it when it runs. Every
  # entry is labeled with its binary: ctest -L test_simulation runs one
  # binary's cases. With KEYUMI_TEST_PER_CASE off there is one entry per
  # binary instead. A binary run by hand runs every case, or the ones named
  # (see test_harness.hpp).
  option(KEYUMI_TEST_PER_CASE "Register each C++ test case with ctest on its own" ON)

  # The harness's one compiled part, shared by every test binary.
  add_library(keyumi_test_harness STATIC tests/cpp/test_harness.cpp)
  target_link_libraries(keyumi_test_harness PUBLIC keyumi::core)
  target_include_directories(keyumi_test_harness PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/tests/cpp)
  target_compile_options(keyumi_test_harness PRIVATE ${KEYUMI_WARNINGS})

  # keyumi_add_test(name sources... [LINK library] [LOCK resource])
  #   LINK   links this instead of the core library, which it must bring along
  #   LOCK   a resource no two of the binary's cases may use at once
  function(keyumi_add_test name)
    cmake_parse_arguments(PARSE_ARGV 1 test "" "LINK;LOCK" "")
    if(NOT test_LINK)
      set(test_LINK keyumi::core)
    endif()
    add_executable(${name} ${test_UNPARSED_ARGUMENTS})
    target_link_libraries(${name} PRIVATE keyumi_test_harness ${test_LINK})
    target_compile_options(${name} PRIVATE ${KEYUMI_WARNINGS})
    target_compile_definitions(${name} PRIVATE KEYUMI_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    if(NOT KEYUMI_TEST_PER_CASE)
      add_test(NAME ${name} COMMAND ${name})
      return()
    endif()
    set(cases ${CMAKE_CURRENT_BINARY_DIR}/cases/${name}.cmake)
    add_custom_command(TARGET ${name} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -D BINARY=$<TARGET_FILE:${name}> -D NAME=${name} -D OUT=${cases}
              -D LOCK=${test_LOCK} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/test_cases.cmake
      BYPRODUCTS ${cases}
      VERBATIM)
    # Until the binary is built there are no cases to list, and the one entry
    # standing in for them fails, saying so.
    set(include ${CMAKE_CURRENT_BINARY_DIR}/cases/${name}_include.cmake)
    file(WRITE ${include}
      "if(EXISTS [=[${cases}]=])\n"
      "  include([=[${cases}]=])\n"
      "else()\n"
      "  add_test([=[${name}_NOT_BUILT]=] [=[${name}_NOT_BUILT]=])\n"
      "endif()\n")
    set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES ${include})
  endfunction()

  keyumi_add_test(test_fixed tests/cpp/test_fixed.cpp)
  keyumi_add_test(test_config tests/cpp/test_config.cpp)
  keyumi_add_test(test_simulation tests/cpp/test_simulation.cpp tests/cpp/test_simulation_level.cpp
                  tests/cpp/test_simulation_arrows.cpp tests/cpp/test_simulation_pickups.cpp)
  keyumi_add_test(test_movement tests/cpp/test_movement.cpp)
  keyumi_add_test(test_world tests/cpp/test_world.cpp)
  keyumi_add_test(test_maps tests/cpp/test_maps.cpp)
  keyumi_add_test(test_netplay tests/cpp/test_netplay.cpp)
  # Real sockets on this machine: one case at a time. keyumi_net brings the
  # core with it, and linking both names the core twice.
  keyumi_add_test(test_udp tests/cpp/test_udp.cpp LINK keyumi_net LOCK sockets)
  keyumi_add_test(test_modes tests/cpp/test_modes.cpp)
  keyumi_add_test(test_monsters tests/cpp/test_monsters.cpp)
  keyumi_add_test(test_shapes tests/cpp/test_shapes.cpp)
  keyumi_add_test(test_policy tests/cpp/test_policy.cpp)
  keyumi_add_test(test_observation tests/cpp/test_observation.cpp)
  keyumi_add_test(test_mlp tests/cpp/test_mlp.cpp)
  keyumi_add_test(test_determinism tests/cpp/test_determinism.cpp)
  keyumi_add_test(test_replay tests/cpp/test_replay.cpp)
  keyumi_add_test(test_file_io tests/cpp/test_file_io.cpp)
  # The client's animation rules, which need no window.
  keyumi_add_test(test_sprites tests/cpp/test_sprites.cpp client/src/animation.cpp client/src/kv_file.cpp client/src/looks.cpp)
  target_include_directories(test_sprites PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/client/src)
  # Every mode through the lobby over a lossy, jittery simulated network.
  add_test(NAME soak COMMAND keyumi_soak)
  # Generated files are exactly what their generators write: the default
  # ruleset, the trig table, and the sprites. The sprites need Pillow, so
  # that check is only registered when the Python found here has it.
  add_test(NAME generated_ruleset
           COMMAND keyumi_dump_config --check ${CMAKE_CURRENT_SOURCE_DIR}/config/ruleset.toml)
  if(NOT Python_Interpreter_FOUND)
    find_package(Python 3 QUIET COMPONENTS Interpreter)
  endif()
  if(Python_Interpreter_FOUND)
    add_test(NAME generated_trig_table
             COMMAND ${Python_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_trig_table.py --check)
    execute_process(COMMAND ${Python_EXECUTABLE} -B -c "import PIL"
                    RESULT_VARIABLE keyumi_pillow OUTPUT_QUIET ERROR_QUIET)
    if(keyumi_pillow EQUAL 0)
      add_test(NAME generated_sprites
               COMMAND ${Python_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_sprites.py --check)
    else()
      message(STATUS "${Python_EXECUTABLE} has no Pillow: generated_sprites is left out")
    endif()
  else()
    message(STATUS "No Python: generated_trig_table and generated_sprites are left out")
  endif()
  # The shipped best runs, played again: any change to how the game plays
  # shows up here as a round that no longer ends where it was recorded.
  file(GLOB_RECURSE keyumi_golden_replays CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/bots/*.kreplay)
  if(keyumi_golden_replays)
    add_test(NAME golden_replays COMMAND keyumi_replay ${keyumi_golden_replays})
  endif()
  keyumi_add_test(test_campaign tests/cpp/test_campaign.cpp client/src/campaign.cpp client/src/toml_file.cpp)
  target_include_directories(test_campaign PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/client/src)
  target_include_directories(test_campaign SYSTEM PRIVATE ${tomlplusplus_SOURCE_DIR})
  keyumi_add_test(test_run_log tests/cpp/test_run_log.cpp client/src/run_log.cpp client/src/score_service.cpp client/src/toml_file.cpp)
  target_include_directories(test_run_log PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/client/src)
  target_include_directories(test_run_log SYSTEM PRIVATE ${tomlplusplus_SOURCE_DIR})
  keyumi_add_test(test_replay_seek tests/cpp/test_replay_seek.cpp client/src/replay_seek.cpp)
  target_include_directories(test_replay_seek PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/client/src)
  keyumi_add_test(test_replay_store tests/cpp/test_replay_store.cpp client/src/replay_store.cpp)
  target_include_directories(test_replay_store PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/client/src)
  keyumi_add_test(test_setup tests/cpp/test_setup.cpp client/src/match_setup.cpp)
  target_include_directories(test_setup PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/client/src)
  keyumi_add_test(test_playlist tests/cpp/test_playlist.cpp client/src/playlist.cpp client/src/toml_file.cpp)
  target_include_directories(test_playlist PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/client/src)
  target_include_directories(test_playlist SYSTEM PRIVATE ${tomlplusplus_SOURCE_DIR})
  # The client's sound map and every file it names. With the client's raylib
  # at hand, each file is also decoded the way the game decodes it.
  keyumi_add_test(test_sounds tests/cpp/test_sounds.cpp client/src/sound_map.cpp client/src/toml_file.cpp)
  target_include_directories(test_sounds PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/client/src)
  target_include_directories(test_sounds SYSTEM PRIVATE ${tomlplusplus_SOURCE_DIR})
  if(TARGET raylib)
    target_link_libraries(test_sounds PRIVATE raylib)
    target_compile_definitions(test_sounds PRIVATE KEYUMI_TEST_DECODE)
  endif()
endif()

# ---------------------------------------------------------------------------
# Tests of client logic that needs no window: the command line, the settings
# file, and the ladder Python writes. Their headers reach raylib's (through
# controls.hpp and view.hpp), so they build beside the client, with its raylib.
# ---------------------------------------------------------------------------

if(KEYUMI_BUILD_TESTS AND TARGET raylib)
  keyumi_add_test(test_options tests/cpp/test_options.cpp client/src/options.cpp client/src/settings.cpp
                  client/src/controls.cpp client/src/replay_store.cpp client/src/toml_file.cpp)
  keyumi_add_test(test_settings tests/cpp/test_settings.cpp client/src/settings.cpp client/src/controls.cpp
                  client/src/replay_store.cpp client/src/toml_file.cpp)
  keyumi_add_test(test_ladder tests/cpp/test_ladder.cpp client/src/ladder.cpp client/src/kv_file.cpp
                  client/src/paths.cpp)
  foreach(client_test test_options test_settings test_ladder)
    target_include_directories(${client_test} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/client/src)
    target_include_directories(${client_test} SYSTEM PRIVATE ${tomlplusplus_SOURCE_DIR})
    target_link_libraries(${client_test} PRIVATE raylib)
  endforeach()
endif()

# ---------------------------------------------------------------------------
# The client's structure, which needs neither a window nor raylib: what the
# menu works out again after a change, in what order, the one list and the
# one wrap every screen uses, the stack of scenes, and the online screens and
# the words for a match's failure.
# ---------------------------------------------------------------------------

if(KEYUMI_BUILD_TESTS)
  keyumi_add_test(test_refresh tests/cpp/test_refresh.cpp)
  keyumi_add_test(test_list_view tests/cpp/test_list_view.cpp client/src/list_view.cpp client/src/wrap.cpp)
  keyumi_add_test(test_scene_stack tests/cpp/test_scene_stack.cpp client/src/scene.cpp)
  keyumi_add_test(test_online_screens tests/cpp/test_online_screens.cpp client/src/online.cpp LINK keyumi_net)
  foreach(structure_test test_refresh test_list_view test_scene_stack test_online_screens)
    target_include_directories(${structure_test} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/client/src)
  endforeach()
endif()
