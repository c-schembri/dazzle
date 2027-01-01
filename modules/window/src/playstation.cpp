#include "playstation.hpp"
#include <windows.h>
#include <cmath>
#include <mutex>
#include <vector>

namespace dazzle::detail {

namespace {

constexpr DWORD sony = 0x054c;
/// By cable every report has this size, and over Bluetooth another one.
constexpr std::size_t cable_size = 64;

struct Place {
  HANDLE device = nullptr;
  u16 product = 0;
  Gamepad state;
  /// When to ask again whether it is still there.
  i64 check = 0;
};

std::mutex mutex;
Place places[playstation_limit];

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
  constexpr f32 dead_zone = 0.1f;
  auto across = (static_cast<f32>(x) - 127.5f) / 127.5f;
  auto up = (127.5f - static_cast<f32>(y)) / 127.5f;
  auto length = std::sqrt(across * across + up * up);
  if (length <= dead_zone) {
    return;
  }
  auto strength = std::min(1.0f, (length - dead_zone) / (1 - dead_zone));
  out_x = across / length * strength;
  out_y = up / length * strength;
}

f32 trigger(u8 value)
{
  constexpr f32 dead_zone = 8;
  return std::max(0.0f, (static_cast<f32>(value) - dead_zone) / (255 - dead_zone));
}

bool connected(HANDLE device)
{
  RID_DEVICE_INFO info{.cbSize = sizeof(info)};
  UINT size = sizeof(info);
  return GetRawInputDeviceInfoW(device, RIDI_DEVICEINFO, &info, &size) != static_cast<UINT>(-1);
}

/// The place of a controller, or a new one if it is of a kind that we know and there is room.
Place *find_place(HANDLE device)
{
  Place *free = nullptr;
  for (auto &place : places) {
    if (place.device == device) {
      return &place;
    }
    if (!free && !place.device) {
      free = &place;
    }
  }
  RID_DEVICE_INFO info{.cbSize = sizeof(info)};
  UINT size = sizeof(info);
  auto read = GetRawInputDeviceInfoW(device, RIDI_DEVICEINFO, &info, &size);
  if (!free || read == static_cast<UINT>(-1) || info.dwType != RIM_TYPEHID || info.hid.dwVendorId != sony) {
    return nullptr;
  }
  auto product = static_cast<u16>(info.hid.dwProductId);
  if (!is_dualshock(product) && !is_dualsense(product)) {
    return nullptr;
  }
  *free = {.device = device, .product = product};
  return free;
}

} // namespace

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

void listen_to_playstation() noexcept
{
  // Gamepads among the generic desktop devices.
  RAWINPUTDEVICE device{1, 5, 0, nullptr};
  RegisterRawInputDevices(&device, 1, sizeof(device));
}

void add_playstation(void *input) noexcept
{
  auto handle = static_cast<HRAWINPUT>(input);
  UINT size = 0;
  GetRawInputData(handle, RID_INPUT, nullptr, &size, sizeof(RAWINPUTHEADER));
  if (size < sizeof(RAWINPUTHEADER)) {
    return;
  }
  // RAWINPUT has to be aligned like a pointer.
  std::vector<u64> memory((size + sizeof(u64) - 1) / sizeof(u64));
  if (GetRawInputData(handle, RID_INPUT, memory.data(), &size, sizeof(RAWINPUTHEADER)) == static_cast<UINT>(-1)) {
    return;
  }
  auto &raw = *reinterpret_cast<const RAWINPUT *>(memory.data());
  if (raw.header.dwType != RIM_TYPEHID || !raw.data.hid.dwCount) {
    return;
  }
  // The newest report comes last.
  auto &hid = raw.data.hid;
  std::span<const u8> report(hid.bRawData + std::size_t{hid.dwCount - 1} * hid.dwSizeHid, hid.dwSizeHid);
  std::scoped_lock lock(mutex);
  if (auto *place = find_place(raw.header.hDevice)) {
    if (auto state = decode_playstation(place->product, report)) {
      place->state = *state;
    }
  }
}

void rest_playstation() noexcept
{
  std::scoped_lock lock(mutex);
  for (auto &place : places) {
    place.state = {};
  }
}

std::optional<Gamepad> read_playstation(u32 index) noexcept
{
  std::scoped_lock lock(mutex);
  auto &place = places[index];
  if (!place.device) {
    return std::nullopt;
  }
  auto now = time_ns();
  if (now >= place.check) {
    place.check = now + 1'000'000'000;
    if (!connected(place.device)) {
      place = {};
      return std::nullopt;
    }
  }
  return place.state;
}

} // namespace dazzle::detail
