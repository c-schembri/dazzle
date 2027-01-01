# Installs Dazzle into an empty folder, then builds and runs a project that knows nothing but that folder.
function(run)
  execute_process(COMMAND ${ARGN} RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE output)
  if(NOT result EQUAL 0)
    message(FATAL_ERROR "${ARGN}\n${output}")
  endif()
endfunction()

file(REMOVE_RECURSE "${DAZZLE_WORK}")
run("${CMAKE_COMMAND}" --install "${DAZZLE_BINARY_DIR}" --config ${DAZZLE_CONFIG} --prefix "${DAZZLE_WORK}/install")

# Installed files must not point back at the folders they were built in.
file(GLOB configs "${DAZZLE_WORK}/install/lib/cmake/dazzle/*.cmake")
foreach(config IN LISTS configs)
  file(READ "${config}" text)
  string(FIND "${text}" "${DAZZLE_BINARY_DIR}" place)
  if(NOT place EQUAL -1)
    message(FATAL_ERROR "${config} mentions ${DAZZLE_BINARY_DIR}")
  endif()
endforeach()

run("${CMAKE_COMMAND}" -S "${DAZZLE_CONSUMER}" -B "${DAZZLE_WORK}/build" -G "${DAZZLE_GENERATOR}"
  -A "${DAZZLE_PLATFORM}" "-DCMAKE_PREFIX_PATH=${DAZZLE_WORK}/install" "-DCMAKE_CONFIGURATION_TYPES=${DAZZLE_CONFIG}")
run("${CMAKE_COMMAND}" --build "${DAZZLE_WORK}/build" --config ${DAZZLE_CONFIG})
run("${DAZZLE_WORK}/build/${DAZZLE_CONFIG}/consumer.exe")
file(REMOVE_RECURSE "${DAZZLE_WORK}")
