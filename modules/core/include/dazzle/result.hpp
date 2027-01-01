#pragma once

#include <dazzle/types.hpp>
#include <expected>
#include <system_error>
#include <utility>

namespace dazzle {

/// What went wrong. Windows and Direct3D failures without an entry here keep their own code and message.
enum class Errc : i32 {
  unsupported_gpu = 1,
  unsupported_feature,
  outdated_driver,
  device_lost,
  out_of_memory,
  invalid_argument,
  invalid_shader,
  not_found,
  window_closed,
  io_error,
};

/// The category of Errc.
const std::error_category &error_category() noexcept;

inline std::error_code make_error_code(Errc error) noexcept
{
  return {static_cast<int>(error), error_category()};
}

/// Reason for a failure. Compare it with an Errc, or call message() for people.
using Error = std::error_code;

/// A value, or the reason there is none. Check it before use; Dazzle never throws.
template <class T>
using Result = std::expected<T, Error>;

/// Return this from a function with a Result to report a failure.
inline std::unexpected<Error> fail(Error error) noexcept
{
  return std::unexpected(error);
}

/// Report one of Dazzle's own failures.
inline std::unexpected<Error> fail(Errc error) noexcept
{
  return std::unexpected(make_error_code(error));
}

namespace detail {

[[noreturn]] void contract_failed(const char *reason) noexcept;

/// Stop the program when a caller breaks a documented rule. Active in every build.
inline void require(bool condition, const char *reason) noexcept
{
  if (!condition) [[unlikely]] {
    contract_failed(reason);
  }
}

/// Turn a failed HRESULT into an Error. Every way to lose the device becomes Errc::device_lost.
Error native_error(long result) noexcept;

} // namespace detail

} // namespace dazzle

template <>
struct std::is_error_code_enum<dazzle::Errc> : std::true_type {};
