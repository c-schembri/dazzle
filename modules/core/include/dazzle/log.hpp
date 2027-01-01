#pragma once

#include <dazzle/types.hpp>
#include <string_view>

namespace dazzle {

enum class LogLevel : u8 {
  info,
  warning,
  error,
};

/// Receives each message. May be called from any thread, several at once. The text is borrowed for the call.
using LogHandler = void (*)(void *context, LogLevel level, std::string_view text);

/// Send messages of this process to a handler, or to stderr again with a null one. Set it before creating
/// windows and devices.
void set_log_handler(LogHandler handler, void *context = nullptr) noexcept;

/// Log one message. Thread-safe.
void log(LogLevel level, std::string_view text) noexcept;

} // namespace dazzle
