#pragma once

#include <dazzle/input.hpp>
#include <span>

namespace dazzle::detail {

/// Controllers that speak XInput come first, and those of PlayStations after them.
inline constexpr u32 xinput_limit = 4;
inline constexpr u32 playstation_limit = gamepad_limit - xinput_limit;

/// What a report of a DualShock 4 or DualSense says, by cable or Bluetooth. Nothing if it is of another kind.
std::optional<Gamepad> decode_playstation(u16 product, std::span<const u8> report) noexcept;

/// Have raw input of such controllers sent to whichever window has the focus.
void listen_to_playstation() noexcept;
/// Handle a WM_INPUT message, given its handle.
void add_playstation(void *input) noexcept;
/// Nobody holds anything any more, because the reports go to another program now.
void rest_playstation() noexcept;
std::optional<Gamepad> read_playstation(u32 index) noexcept;

} // namespace dazzle::detail
