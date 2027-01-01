# dazzle_add_shaders(target SOURCE file.hlsl ENTRIES MeshVS MeshPS ... [DEFINES A=1 ...] [SUFFIX name]
#   [INCLUDES directory ...] [EMBED])
#
# Compile entry points for Shader Model 6.6. The end of each name gives its stage: VS, PS, CS, MS or AS, and RT for a
# library of ray tracing shaders. Results are <entry><suffix>.cso in the shaders folder beside the program. Call again
# with other DEFINES and a SUFFIX for a variant. EMBED makes headers with an array named <entry><suffix> instead.
function(dazzle_add_shaders target)
  cmake_parse_arguments(ARG "EMBED" "SOURCE;SUFFIX;MODEL" "ENTRIES;DEFINES;INCLUDES;DEPENDS" ${ARGN})
  if(NOT ARG_SOURCE OR NOT ARG_ENTRIES)
    message(FATAL_ERROR "dazzle_add_shaders needs SOURCE and ENTRIES")
  endif()
  if(NOT ARG_MODEL)
    set(ARG_MODEL 6_6)
  endif()
  get_filename_component(source "${ARG_SOURCE}" ABSOLUTE)
  set(dxc "${DAZZLE_dxc_DIR}/bin/x64/dxc.exe")
  set(options -nologo -HV 2021 -WX -O3 -I "${DAZZLE_SHADER_INCLUDE_DIR}")
  file(GLOB shared CONFIGURE_DEPENDS "${DAZZLE_SHADER_INCLUDE_DIR}/dazzle/*.hlsli")
  if(DAZZLE_RENDER_SHADER_INCLUDE_DIR)
    list(APPEND options -I "${DAZZLE_RENDER_SHADER_INCLUDE_DIR}")
    file(GLOB render CONFIGURE_DEPENDS "${DAZZLE_RENDER_SHADER_INCLUDE_DIR}/dazzle/render/*.hlsli")
    list(APPEND shared ${render})
  endif()
  foreach(define IN LISTS ARG_DEFINES)
    list(APPEND options -D "${define}")
  endforeach()
  foreach(directory IN LISTS ARG_INCLUDES)
    list(APPEND options -I "${directory}")
  endforeach()
  foreach(entry IN LISTS ARG_ENTRIES)
    string(REGEX MATCH "(VS|PS|CS|MS|AS|RT)$" stage "${entry}")
    if(NOT stage)
      message(FATAL_ERROR "${entry}: end the name with VS, PS, CS, MS, AS or RT")
    endif()
    string(TOLOWER "${stage}" profile)
    set(entry_options -E ${entry})
    if(stage STREQUAL "RT")
      set(profile lib)
      set(entry_options)
    endif()
    set(name "${entry}${ARG_SUFFIX}")
    if(ARG_EMBED)
      set(output "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/shaders/${name}.h")
      set(result -Fh "${output}" -Vn ${name})
    else()
      set(output "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/shaders/${name}.cso")
      set(result -Fo "${output}" $<$<CONFIG:Debug>:-Zi> $<$<CONFIG:Debug>:-Qembed_debug>)
    endif()
    get_filename_component(folder "${output}" DIRECTORY)
    add_custom_command(OUTPUT "${output}"
      COMMAND "${CMAKE_COMMAND}" -E make_directory "${folder}"
      COMMAND "${dxc}" ${options} -T ${profile}_${ARG_MODEL} ${entry_options} ${result} "${source}"
      DEPENDS "${source}" ${shared} ${ARG_DEPENDS}
      COMMENT "Shader ${name}" COMMAND_EXPAND_LISTS VERBATIM)
    list(APPEND outputs "${output}")
  endforeach()
  set_source_files_properties("${source}" PROPERTIES HEADER_FILE_ONLY TRUE)
  string(SHA1 id "${source}${ARG_SUFFIX}${ARG_ENTRIES}")
  string(SUBSTRING "${id}" 0 8 id)
  add_custom_target(${target}_shaders_${id} DEPENDS ${outputs})
  add_dependencies(${target} ${target}_shaders_${id})
  target_sources(${target} PRIVATE "${source}")
  if(NOT ARG_EMBED)
    add_custom_command(TARGET ${target} POST_BUILD
      COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:${target}>/shaders"
      COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${outputs} "$<TARGET_FILE_DIR:${target}>/shaders"
      COMMAND_EXPAND_LISTS VERBATIM)
  endif()
  if(ARG_EMBED)
    target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/shaders")
  endif()
endfunction()

# dazzle_add_surface(target NAME Leaves SOURCE leaves.hlsl [DEFINES A=1 ...] [INCLUDES directory ...] [DEPENDS file ...])
#
# Compile a surface shader, which includes <dazzle/render/surface.hlsli>. SurfaceCode::load("Leaves") reads the result.
function(dazzle_add_surface target)
  cmake_parse_arguments(ARG "" "SOURCE;NAME" "DEFINES;INCLUDES;DEPENDS" ${ARGN})
  if(NOT ARG_SOURCE OR NOT ARG_NAME)
    message(FATAL_ERROR "dazzle_add_surface needs SOURCE and NAME")
  endif()
  set(common SOURCE "${ARG_SOURCE}" INCLUDES ${ARG_INCLUDES} DEPENDS ${ARG_DEPENDS})
  dazzle_add_shaders(${target} ${common} ENTRIES SurfaceVS CutoutPS SurfacePS SUFFIX "${ARG_NAME}"
    DEFINES ${ARG_DEFINES})
  dazzle_add_shaders(${target} ${common} ENTRIES SurfacePS SUFFIX "${ARG_NAME}Traced" DEFINES TRACED=1 ${ARG_DEFINES})
endfunction()

# dazzle_add_sky(target NAME Evening SOURCE evening.hlsl [DEFINES A=1 ...] [INCLUDES directory ...] [DEPENDS file ...])
#
# The same for a function of the sky, which includes <dazzle/render/sky.hlsli>, and SkyCode::load("Evening").
function(dazzle_add_sky target)
  cmake_parse_arguments(ARG "" "SOURCE;NAME" "DEFINES;INCLUDES;DEPENDS" ${ARGN})
  if(NOT ARG_SOURCE OR NOT ARG_NAME)
    message(FATAL_ERROR "dazzle_add_sky needs SOURCE and NAME")
  endif()
  dazzle_add_shaders(${target} SOURCE "${ARG_SOURCE}" ENTRIES SkyPS SkyCS SUFFIX "${ARG_NAME}"
    DEFINES ${ARG_DEFINES} INCLUDES ${ARG_INCLUDES} DEPENDS ${ARG_DEPENDS})
endfunction()
