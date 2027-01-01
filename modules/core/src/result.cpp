#include <dazzle/log.hpp>
#include <dazzle/result.hpp>
#include <windows.h>
#include <dxgi.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace dazzle {

namespace {

class Category final : public std::error_category {
public:
  const char *name() const noexcept override
  {
    return "dazzle";
  }

  std::string message(int value) const override
  {
    switch (static_cast<Errc>(value)) {
    case Errc::unsupported_gpu:
      return "No graphics card supports Direct3D 12 with Shader Model 6.6 and resource binding tier 3";
    case Errc::unsupported_feature:
      return "The graphics card does not support this feature";
    case Errc::outdated_driver:
      return "The graphics driver is too old. Install the latest one";
    case Errc::device_lost:
      return "The graphics card stopped responding or was removed";
    case Errc::out_of_memory:
      return "Out of memory";
    case Errc::invalid_argument:
      return "An argument has a value that is not allowed";
    case Errc::invalid_shader:
      return "The shader is damaged or does not follow Dazzle's binding rules";
    case Errc::not_found:
      return "Not found";
    case Errc::window_closed:
      return "The window no longer exists";
    case Errc::io_error:
      return "A file could not be read or written";
    }
    return "Unknown error";
  }
};

struct LogTarget {
  std::atomic<LogHandler> handler = nullptr;
  std::atomic<void *> context = nullptr;
};

LogTarget target;

} // namespace

const std::error_category &error_category() noexcept
{
  static const Category category;
  return category;
}

void set_log_handler(LogHandler handler, void *context) noexcept
{
  target.context = context;
  target.handler = handler;
}

void log(LogLevel level, std::string_view text) noexcept
{
  if (auto handler = target.handler.load()) {
    handler(target.context, level, text);
    return;
  }
  const char *names[] = {"INFO", "WARN", "ERROR"};
  (void)std::fprintf(
    stderr,
    "[%s] dazzle: %.*s\n",
    names[static_cast<u32>(level)],
    static_cast<int>(text.size()),
    text.data());
}

namespace detail {

void contract_failed(const char *reason) noexcept
{
  log(LogLevel::error, reason);
  std::abort();
}

Error native_error(long result) noexcept
{
  switch (result) {
  case DXGI_ERROR_DEVICE_REMOVED:
  case DXGI_ERROR_DEVICE_HUNG:
  case DXGI_ERROR_DEVICE_RESET:
  case DXGI_ERROR_DRIVER_INTERNAL_ERROR:
    return Errc::device_lost;
  case E_OUTOFMEMORY:
    return Errc::out_of_memory;
  case E_INVALIDARG:
    return Errc::invalid_argument;
  default:
    return {static_cast<int>(result), std::system_category()};
  }
}

} // namespace detail

} // namespace dazzle
