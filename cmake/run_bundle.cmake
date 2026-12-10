execute_process(COMMAND "${AR}" -M INPUT_FILE "${BUNDLE_DIR}/bundle.mri" WORKING_DIRECTORY "${BUNDLE_DIR}"
  RESULT_VARIABLE result)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "Archive merge failed: ${result}")
endif()
execute_process(COMMAND "${RANLIB}" "${BUNDLE_DIR}/liblitewebrtc.a"
  COMMAND_ERROR_IS_FATAL ANY)
