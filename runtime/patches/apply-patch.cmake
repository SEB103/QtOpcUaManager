# Applies PATCH_FILE to the current working directory (the fetched source tree)
# exactly once: a tree that already carries the patch is left as it is, so the
# FetchContent patch step can run again after a reconfigure.
#
# Usage: cmake -DGIT_EXECUTABLE=<git> -DPATCH_FILE=<file.patch> -P apply-patch.cmake

if(NOT GIT_EXECUTABLE OR NOT PATCH_FILE)
    message(FATAL_ERROR "apply-patch.cmake needs GIT_EXECUTABLE and PATCH_FILE")
endif()

execute_process(
    COMMAND "${GIT_EXECUTABLE}" apply --reverse --check --ignore-whitespace "${PATCH_FILE}"
    RESULT_VARIABLE already_applied
    OUTPUT_QUIET ERROR_QUIET)
if(already_applied EQUAL 0)
    message(STATUS "Patch already applied: ${PATCH_FILE}")
    return()
endif()

execute_process(
    COMMAND "${GIT_EXECUTABLE}" apply --ignore-whitespace "${PATCH_FILE}"
    RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not apply ${PATCH_FILE}")
endif()
message(STATUS "Applied patch: ${PATCH_FILE}")
