# Registers each case of one test binary with ctest on its own, as
# BINARY.CASE. Run after the binary links (see keyumi_add_test in
# CMakeLists.txt): it asks the binary for its cases with --list and writes
# the ctest entries to OUT, which ctest reads when it runs.
#
#   -D BINARY=path   the test binary
#   -D NAME=name     its target name, which prefixes and labels every case
#   -D OUT=path      the ctest file to write
#   -D LOCK=name     optional: a resource the cases must not share at once
#   -D TIMEOUT=s     optional: seconds a case may take

execute_process(COMMAND "${BINARY}" --list
                OUTPUT_VARIABLE listed
                ERROR_VARIABLE problems
                RESULT_VARIABLE status)
if(NOT status EQUAL 0)
  message(FATAL_ERROR "${NAME} --list failed (${status}): ${problems}")
endif()

string(REPLACE "\r" "" listed "${listed}")
string(REPLACE "\n" ";" cases "${listed}")
set(entries "")
set(count 0)
foreach(case IN LISTS cases)
  if(case STREQUAL "")
    continue()
  endif()
  set(test "${NAME}.${case}")
  string(APPEND entries "add_test([=[${test}]=] [=[${BINARY}]=] --exact [=[${case}]=])\n")
  set(properties "LABELS [=[${NAME}]=]")
  if(LOCK)
    string(APPEND properties " RESOURCE_LOCK [=[${LOCK}]=]")
  endif()
  if(TIMEOUT)
    string(APPEND properties " TIMEOUT ${TIMEOUT}")
  endif()
  # The training floor is a single-thread timing. Sharing the machine with
  # the rest of ctest makes a fast enough tick look slow.
  if(case STREQUAL "throughput_is_fast_enough_to_train_on")
    string(APPEND properties " RUN_SERIAL TRUE")
  endif()
  string(APPEND entries "set_tests_properties([=[${test}]=] PROPERTIES ${properties})\n")
  math(EXPR count "${count} + 1")
endforeach()
if(count EQUAL 0)
  message(FATAL_ERROR "${NAME} --list named no cases")
endif()

# Written only when it changes, so a relink that adds no case leaves ctest's
# view alone.
set(old "")
if(EXISTS "${OUT}")
  file(READ "${OUT}" old)
endif()
if(NOT old STREQUAL entries)
  file(WRITE "${OUT}" "${entries}")
endif()
