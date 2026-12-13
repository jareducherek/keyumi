# Builds a copy of the game to hand to someone: the client with its assets,
# config, and bots beside it, zipped. Run by the package_game target:
#
#   cmake --build build --target package_game
#
# macOS gets Keyumi.app (the files in Contents/Resources); Windows and Linux
# get a Keyumi folder. Either way the zip lands in build/dist/.
#
# Expects EXE (the built client), SOURCE (the source tree), OUT (where to
# build the package), and VERSION (the project's, such as 0.2.0). VERSION_FILE,
# when given, is version.cmake's version.txt, whose version names the commit
# too; the zip is named with it.

foreach(required EXE SOURCE OUT VERSION)
  if(NOT DEFINED ${required})
    message(FATAL_ERROR "package.cmake needs -D${required}=...")
  endif()
endforeach()

set(full_version "${VERSION}")
set(file_version "${VERSION}")
if(DEFINED VERSION_FILE AND EXISTS "${VERSION_FILE}")
  file(STRINGS "${VERSION_FILE}" stamped)
  list(LENGTH stamped stamped_lines)
  if(stamped_lines EQUAL 2)
    list(GET stamped 0 full_version)
    list(GET stamped 1 file_version)
  endif()
endif()

file(REMOVE_RECURSE "${OUT}")
file(MAKE_DIRECTORY "${OUT}")

if(APPLE)
  set(root "${OUT}/Keyumi.app")
  set(binary_dir "${root}/Contents/MacOS")
  set(data_dir "${root}/Contents/Resources")
  file(MAKE_DIRECTORY "${binary_dir}" "${data_dir}")
  file(COPY "${EXE}" DESTINATION "${binary_dir}")
  get_filename_component(exe_name "${EXE}" NAME)
  # A raylib (or anything else) linked from Homebrew goes inside the app,
  # so it runs on a Mac without it; the system's own libraries stay put.
  set(binary "${binary_dir}/${exe_name}")
  execute_process(COMMAND otool -L "${binary}" OUTPUT_VARIABLE linked)
  string(REGEX MATCHALL "(/opt/homebrew|/usr/local)[^ \t\n]+\\.dylib" bundled "${linked}")

  # The oldest macOS the app runs on is the newest that the game or any
  # library inside it was built for, so the plist says that rather than a
  # hope. A raylib from Homebrew is built for the machine it came to.
  set(minimum_macos "11.0")
  foreach(checked "${EXE}" ${bundled})
    execute_process(COMMAND otool -l "${checked}" OUTPUT_VARIABLE load_commands)
    string(REGEX MATCH "minos ([0-9.]+)" found "${load_commands}")
    if(NOT found)
      string(REGEX MATCH "LC_VERSION_MIN_MACOSX[^\n]*\n[^\n]*\n *version ([0-9.]+)" found "${load_commands}")
    endif()
    if(found AND CMAKE_MATCH_1 VERSION_GREATER minimum_macos)
      set(minimum_macos "${CMAKE_MATCH_1}")
    endif()
  endforeach()
  if(minimum_macos VERSION_GREATER "11.0")
    message(WARNING "This package needs macOS ${minimum_macos} or later, the macOS its game or raylib was built "
                    "for. For one that runs on macOS 11, configure a separate build with "
                    "-DKEYUMI_SYSTEM_RAYLIB=OFF -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0 and package from there.")
  endif()

  file(WRITE "${root}/Contents/Info.plist" "<?xml version=\"1.0\" encoding=\"UTF-8\"?>
<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">
<plist version=\"1.0\">
<dict>
  <key>CFBundleName</key><string>Keyumi</string>
  <key>CFBundleDisplayName</key><string>Keyumi</string>
  <key>CFBundleIdentifier</key><string>com.keyumi.game</string>
  <key>CFBundleVersion</key><string>${VERSION}</string>
  <key>CFBundleShortVersionString</key><string>${VERSION}</string>
  <key>CFBundleExecutable</key><string>${exe_name}</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>NSHighResolutionCapable</key><true/>
  <key>LSMinimumSystemVersion</key><string>${minimum_macos}</string>
  <key>NSLocalNetworkUsageDescription</key>
  <string>Keyumi finds and joins games hosted on your local network.</string>
</dict>
</plist>
")
  if(bundled)
    file(MAKE_DIRECTORY "${root}/Contents/Frameworks")
    foreach(library ${bundled})
      get_filename_component(library_name "${library}" NAME)
      file(COPY "${library}" DESTINATION "${root}/Contents/Frameworks" FOLLOW_SYMLINK_CHAIN)
      execute_process(COMMAND install_name_tool -change "${library}"
                              "@executable_path/../Frameworks/${library_name}" "${binary}")
      execute_process(COMMAND install_name_tool -id "@executable_path/../Frameworks/${library_name}"
                              "${root}/Contents/Frameworks/${library_name}")
    endforeach()
  endif()
  # Changed binaries need signing again to run on Apple silicon; an ad hoc
  # signature is enough for that.
  execute_process(COMMAND codesign --force --deep -s - "${root}" RESULT_VARIABLE signed OUTPUT_QUIET ERROR_QUIET)
  set(archive "Keyumi-${file_version}-macOS.zip")
  set(top "Keyumi.app")
else()
  set(root "${OUT}/Keyumi")
  set(binary_dir "${root}")
  set(data_dir "${root}")
  file(MAKE_DIRECTORY "${root}")
  file(COPY "${EXE}" DESTINATION "${binary_dir}")
  if(WIN32)
    set(archive "Keyumi-${file_version}-Windows.zip")
  else()
    set(archive "Keyumi-${file_version}-Linux.zip")
  endif()
  set(top "Keyumi")
endif()

# The game's files: what git tracks under these folders, so nothing that
# happens to lie in the working tree goes out with it. Outside a git checkout
# (a source archive, say), the folders as they are. Either way, never local
# tuning or the moments and playlists the training tools write.
set(folders assets config bots)
set(never "(^|/)(tuning\\.toml|moments\\.toml|playlist\\.toml|watch-[^/]*\\.toml|\\.DS_Store)$")
set(tracked "")
if(EXISTS "${SOURCE}/.git")
  find_program(git_command NAMES git)
  if(git_command)
    execute_process(COMMAND "${git_command}" -c core.quotepath=off ls-files -- ${folders}
                    WORKING_DIRECTORY "${SOURCE}" OUTPUT_VARIABLE listed RESULT_VARIABLE failed ERROR_QUIET)
    if(NOT failed)
      string(REPLACE "\n" ";" tracked "${listed}")
    endif()
  endif()
endif()
if(tracked)
  set(copied 0)
  foreach(file IN LISTS tracked)
    # A tracked file deleted from the working tree is left out.
    if(file STREQUAL "" OR file MATCHES "${never}" OR NOT EXISTS "${SOURCE}/${file}")
      continue()
    endif()
    get_filename_component(folder "${data_dir}/${file}" DIRECTORY)
    file(COPY "${SOURCE}/${file}" DESTINATION "${folder}")
    math(EXPR copied "${copied} + 1")
  endforeach()
  string(JOIN ", " listed_folders ${folders})
  message(STATUS "packaging the ${copied} files git tracks under ${listed_folders}")
else()
  string(JOIN ", " listed_folders ${folders})
  message(STATUS "not a git checkout: packaging ${listed_folders} as they are")
  foreach(folder IN LISTS folders)
    file(COPY "${SOURCE}/${folder}" DESTINATION "${data_dir}"
         REGEX "${never}" EXCLUDE)
  endforeach()
endif()
file(COPY "${SOURCE}/LICENSE" DESTINATION "${data_dir}")
file(WRITE "${data_dir}/README.txt" "Keyumi ${full_version}

Run Keyumi (Keyumi.app on a Mac, keyumi_client.exe on Windows). The menu has
the campaign, matches against bots, local play for everyone at one machine,
and online play on the local network. Settings, campaign progress, and
replays are kept in your user folder, not here.

On a Mac the first time: right-click Keyumi.app and choose Open, since the
build is not signed.
")

execute_process(COMMAND "${CMAKE_COMMAND}" -E tar cf "${archive}" --format=zip "${top}"
                WORKING_DIRECTORY "${OUT}" RESULT_VARIABLE zipped)
if(NOT zipped EQUAL 0)
  message(FATAL_ERROR "could not zip ${top}")
endif()
message(STATUS "packaged ${OUT}/${archive}")
