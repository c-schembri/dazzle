#pragma once

#include <dazzle/types.hpp>
#include <string>
#include <string_view>

namespace dazzle::detail {

std::wstring widen(std::string_view text);
std::string narrow(std::wstring_view text);

} // namespace dazzle::detail
