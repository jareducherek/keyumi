# Writes the build's version into OUT_DIR, run by the keyumi_version_stamp
# target on every build:
#
#   version.cpp   defines keyumi::kGameVersion, such as "0.2.0+1a2b3c4" or
#                 "0.2.0+1a2b3c4-dirty"
#   version.txt   that version on its first line, and a form fit for a file
#                 name ("0.2.0-1a2b3c4") on its second, for package.cmake
#
# The commit is the one SOURCE is checked out at, from git describe; outside a
# git checkout, or without git, the version is VERSION alone. A file is only
# rewritten when its text changes, so a build at the same commit compiles
# nothing again, and a new commit compiles this one file.
#
# Expects SOURCE (the source tree), VERSION (the project's), and OUT_DIR.

foreach(required SOURCE VERSION OUT_DIR)
  if(NOT DEFINED ${required})
    message(FATAL_ERROR "version.cmake needs -D${required}=...")
  endif()
endforeach()

set(full "${VERSION}")
if(EXISTS "${SOURCE}/.git")
  find_program(git_command NAMES git)
  if(git_command)
    # --exclude=* leaves tags out, so this is always the commit: the version
    # itself comes from VERSION.
    execute_process(COMMAND "${git_command}" describe --always --dirty --abbrev=7 --exclude=*
                    WORKING_DIRECTORY "${SOURCE}" OUTPUT_VARIABLE described RESULT_VARIABLE failed
                    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(NOT failed AND described MATCHES "^[0-9a-f]+(-dirty)?$")
      set(full "${VERSION}+${described}")
    endif()
  endif()
endif()
string(REPLACE "+" "-" file_safe "${full}")

file(CONFIGURE OUTPUT "${OUT_DIR}/version.cpp" @ONLY CONTENT
"// Written by cmake/version.cmake when building; edits are lost.
#include \"keyumi/version.hpp\"

namespace keyumi {

const char kGameVersion[] = \"@full@\";

}  // namespace keyumi
")
file(CONFIGURE OUTPUT "${OUT_DIR}/version.txt" @ONLY CONTENT "@full@\n@file_safe@\n")
