#include "controllers.hpp"
#include <algorithm>

namespace dazzle::detail {

namespace {

/// By cable every report has this size, and over Bluetooth another one.
constexpr std::size_t cable_size = 64;

bool is_dualshock(u16 product)
{
  return product == 0x05c4 || product == 0x09cc;
}

bool is_dualsense(u16 product)
{
  return product == 0x0ce6 || product == 0x0df2;
}

/// Y runs down in reports.
void stick(u8 x, u8 y, f32 &out_x, f32 &out_y)
{
  out_x = (static_cast<f32>(x) - 127.5f) / 127.5f;
  out_y = (127.5f - static_cast<f32>(y)) / 127.5f;
  remove_dead_zone(out_x, out_y, 0.1f);
}

f32 trigger(u8 value)
{
  constexpr f32 dead_zone = 8;
  return std::max(0.0f, (static_cast<f32>(value) - dead_zone) / (255 - dead_zone));
}

} // namespace

bool is_playstation(u16 vendor, u16 product) noexcept
{
  constexpr u16 sony = 0x054c;
  return vendor == sony && (is_dualshock(product) || is_dualsense(product));
}

std::optional<Gamepad> decode_playstation(u16 product, std::span<const u8> report) noexcept
{
  bool dualsense = is_dualsense(product);
  if (report.empty() || (!dualsense && !is_dualshock(product))) {
    return std::nullopt;
  }
  // The DualSense puts its triggers before the buttons, except in the short reports that both send over Bluetooth until
  // some program asks for more.
  std::size_t first = 1;
  bool triggers_first = false;
  if (report[0] == 0x01) {
    triggers_first = dualsense && report.size() == cable_size;
  } else if (report[0] == 0x11 && !dualsense) {
    first = 3;
  } else if (report[0] == 0x31 && dualsense) {
    first = 2;
    triggers_first = true;
  } else {
    return std::nullopt;
  }
  if (report.size() < first + 9) {
    return std::nullopt;
  }
  auto data = report.subspan(first);
  auto triggers = data.subspan(triggers_first ? 4 : 7);
  auto buttons = data.subspan(triggers_first ? 7 : 4);
  Gamepad out;
  stick(data[0], data[1], out.left_x, out.left_y);
  stick(data[2], data[3], out.right_x, out.right_y);
  out.left_trigger = trigger(triggers[0]);
  out.right_trigger = trigger(triggers[1]);
  // Eight directions clockwise from the top, and more than that for none.
  auto direction = buttons[0] & 15;
  out.up = direction == 7 || direction <= 1;
  out.right = direction >= 1 && direction <= 3;
  out.down = direction >= 3 && direction <= 5;
  out.left = direction >= 5 && direction <= 7;
  out.x = buttons[0] & 0x10;
  out.a = buttons[0] & 0x20;
  out.b = buttons[0] & 0x40;
  out.y = buttons[0] & 0x80;
  out.left_shoulder = buttons[1] & 0x01;
  out.right_shoulder = buttons[1] & 0x02;
  out.back = buttons[1] & 0x10;
  out.start = buttons[1] & 0x20;
  out.left_stick = buttons[1] & 0x40;
  out.right_stick = buttons[1] & 0x80;
  return out;
}

} // namespace dazzle::detail
