# Idempotent patch helper invoked by FetchContent PATCH_COMMAND.
# Required variables:
#   -DPATCH_FILE=<abs path to .patch>
#   -DSOURCE_DIR=<abs path to source tree>

if(NOT DEFINED PATCH_FILE OR NOT DEFINED SOURCE_DIR)
  message(FATAL_ERROR "ApplyPatch.cmake requires -DPATCH_FILE=... and -DSOURCE_DIR=...")
endif()

find_program(GIT_EXECUTABLE git REQUIRED)

# 1. Check if this exact patch is already applied (reverse check succeeds -> no-op)
execute_process(
  COMMAND "${GIT_EXECUTABLE}" apply --reverse --check "${PATCH_FILE}"
  WORKING_DIRECTORY "${SOURCE_DIR}"
  RESULT_VARIABLE _already_applied
  OUTPUT_QUIET
  ERROR_QUIET
)

if(_already_applied EQUAL 0)
  message(STATUS "[ApplyPatch] Patch already applied: ${PATCH_FILE}")
  return()
endif()

# 2. If working tree has an older version of the patch, restore clean upstream files first
if(EXISTS "${SOURCE_DIR}/.git")
  execute_process(
    COMMAND "${GIT_EXECUTABLE}" checkout -- .
    WORKING_DIRECTORY "${SOURCE_DIR}"
    OUTPUT_QUIET
    ERROR_QUIET
  )
endif()

# 3. Apply patch cleanly
execute_process(
  COMMAND "${GIT_EXECUTABLE}" apply --whitespace=nowarn "${PATCH_FILE}"
  WORKING_DIRECTORY "${SOURCE_DIR}"
  RESULT_VARIABLE _apply_rc
  OUTPUT_VARIABLE _apply_out
  ERROR_VARIABLE _apply_err
)

if(NOT _apply_rc EQUAL 0)
  message(FATAL_ERROR
    "[ApplyPatch] Failed to apply ${PATCH_FILE} in ${SOURCE_DIR} (rc=${_apply_rc}):\n"
    "${_apply_out}\n${_apply_err}")
endif()

message(STATUS "[ApplyPatch] Successfully applied: ${PATCH_FILE}")
