# Builds a project that takes Dazzle as a folder, and looks at what came along.
function(run)
  execute_process(COMMAND ${ARGN} RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE output)
  if(NOT result EQUAL 0)
    message(FATAL_ERROR "${ARGN}\n${output}")
  endif()
endfunction()

file(REMOVE_RECURSE "${DAZZLE_WORK}")
# Everything was downloaded before. Whatever else Dazzle wants then shows up in the folder of the build.
run("${CMAKE_COMMAND}" -S "${DAZZLE_PROJECT}" -B "${DAZZLE_WORK}" -G "${DAZZLE_GENERATOR}" -A "${DAZZLE_PLATFORM}"
  "-DCMAKE_CONFIGURATION_TYPES=${DAZZLE_CONFIG}" "-DDAZZLE_SOURCE=${DAZZLE_SOURCE}"
  "-DOWN_IMGUI=${DAZZLE_DOWNLOADS}/dazzle_imgui_source-src"
  "-DFETCHCONTENT_SOURCE_DIR_DAZZLE_AGILITY=${DAZZLE_DOWNLOADS}/dazzle_agility-src"
  "-DFETCHCONTENT_SOURCE_DIR_DAZZLE_DXC=${DAZZLE_DOWNLOADS}/dazzle_dxc-src"
  "-DFETCHCONTENT_SOURCE_DIR_DAZZLE_MEMORY=${DAZZLE_DOWNLOADS}/dazzle_memory-src")
file(GLOB downloads RELATIVE "${DAZZLE_WORK}/_deps" "${DAZZLE_WORK}/_deps/*")
list(FILTER downloads EXCLUDE REGEX "^dazzle_(agility|dxc|memory)-build$")
if(downloads)
  message(FATAL_ERROR "Dazzle downloaded more than it needs: ${downloads}")
endif()

run("${CMAKE_COMMAND}" --build "${DAZZLE_WORK}" --config ${DAZZLE_CONFIG} --target embedded --parallel)
set(folder "${DAZZLE_WORK}/${DAZZLE_CONFIG}")
file(GLOB_RECURSE libraries RELATIVE "${folder}" "${folder}/*.dll")
if(NOT libraries STREQUAL "D3D12/D3D12Core.dll")
  message(FATAL_ERROR "These lie beside the program: ${libraries}")
endif()
run("${folder}/embedded.exe")
file(REMOVE_RECURSE "${DAZZLE_WORK}")
