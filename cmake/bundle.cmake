# Deliver a single archive including the selected C dependencies.
set(bundle_targets litewebrtc_tls)
if(LITEWEBRTC_WS)
  list(APPEND bundle_targets litewebrtc_ws)
endif()
if(LITEWEBRTC_P2P)
  list(APPEND bundle_targets litewebrtc_p2p litewebrtc_juice)
endif()
if(TARGET litewebrtc_sctp)
  list(APPEND bundle_targets litewebrtc_sctp)
endif()
if(TARGET srtp2)
  list(APPEND bundle_targets srtp2)
endif()
set(mri "CREATE liblitewebrtc.a\n")
foreach(target IN LISTS bundle_targets)
  string(APPEND mri "ADDLIB \"$<TARGET_FILE:${target}>\"\n")
endforeach()
string(APPEND mri "SAVE\nEND\n")
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/bundle.mri" CONTENT "${mri}")
add_custom_target(bundle ALL COMMAND "${CMAKE_COMMAND}" -DAR=${CMAKE_AR}
  -DRANLIB=${CMAKE_RANLIB} -DBUNDLE_DIR=${CMAKE_CURRENT_BINARY_DIR}
  -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_bundle.cmake"
  DEPENDS ${bundle_targets} BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/liblitewebrtc.a" VERBATIM)
