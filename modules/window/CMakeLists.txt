# The lines of the list for Windows, as strings.
file(READ "${DAZZLE_controllers_DIR}/gamecontrollerdb.txt" mappings)
string(REGEX MATCHALL "0300[0-9a-f]+,[^\n\"\\]*platform:Windows," mappings "${mappings}")
list(JOIN mappings "\",\n  \"" mappings)
set(mappings_source "${CMAKE_CURRENT_BINARY_DIR}/known_mappings.cpp")
file(CONFIGURE OUTPUT "${mappings_source}" @ONLY CONTENT [[
#include "controllers.hpp"

namespace dazzle::detail {

static constexpr std::string_view lines[] = {
  "@mappings@",
};

std::span<const std::string_view> known_mappings() noexcept
{
  return lines;
}

} // namespace dazzle::detail
]])
add_library(dazzle_window STATIC src/window.cpp src/input.cpp src/limiter.cpp src/controllers.cpp src/mappings.cpp
  src/playstation.cpp "${mappings_source}")
target_include_directories(dazzle_window PRIVATE src)
dazzle_module(window)
target_link_libraries(dazzle_window PUBLIC dazzle::core PRIVATE imm32 shcore shell32 xinput user32 gdi32 hid)
if(DAZZLE_INSTALL)
  install(FILES "${DAZZLE_controllers_DIR}/LICENSE" DESTINATION share/dazzle/licenses
    RENAME SDL_GameControllerDB-LICENSE)
endif()
if(DAZZLE_BUILD_TESTS)
  dazzle_add_test(dazzle_window_tests tests/window.cpp)
  target_link_libraries(dazzle_window_tests PRIVATE dazzle::window)
  target_include_directories(dazzle_window_tests PRIVATE src)
endif()
