# Runs after a Windows build and writes the release zip next to the program.
# Only for Release builds. A failure here is a warning, so it never fails the build:
# Visual Studio fails a build step that prints an error, so those lines are hidden.

if(NOT CONFIG STREQUAL "Release")
    return()
endif()

set(ZIP_NAME "ctr-high-octane-x64.win.zip")

# Listed one by one on purpose: the assets folder can hold a disc image, which must never be packed.
set(ZIP_FILES
    "${PROGRAM_NAME}"
    "assets/dualshock.png"
    "licenses/LICENSE.txt"
    "licenses/PostFX-NOTICE.txt"
    "licenses/THIRD_PARTY_NOTICES.md"
    "recomplauncher.json"
)

file(REMOVE "${PROGRAM_DIR}/${ZIP_NAME}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E copy "${SOURCE_DIR}/LICENSE" "${PROGRAM_DIR}/licenses/LICENSE.txt" ERROR_QUIET)
execute_process(COMMAND "${CMAKE_COMMAND}" -E copy "${SOURCE_DIR}/recomplauncher.json" "${PROGRAM_DIR}/recomplauncher.json" ERROR_QUIET)
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E tar cf "${ZIP_NAME}" --format=zip -- ${ZIP_FILES}
    WORKING_DIRECTORY "${PROGRAM_DIR}"
    RESULT_VARIABLE ZIP_RESULT
    ERROR_QUIET
)

if(ZIP_RESULT EQUAL 0)
    message(STATUS "Release zip: ${PROGRAM_DIR}/${ZIP_NAME}")
else()
    file(REMOVE "${PROGRAM_DIR}/${ZIP_NAME}")
    message(WARNING "The release zip was not written. The program itself was built.")
endif()
