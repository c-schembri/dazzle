#include "controllers.hpp"
#include <windows.h>
// These need the header above.
#include <hidsdi.h>
#include <algorithm>
#include <mutex>

namespace dazzle::detail {

namespace {

constexpr i64 second = 1'000'000'000;
constexpr USAGE desktop_page = 1;
constexpr USAGE simulation_page = 2;
constexpr USAGE button_page = 9;
constexpr USAGE hat_usage = 0x39;

/// A number in the reports of a controller.
struct HidValue {
  USAGE page = 0;
  USAGE usage = 0;
  u32 bits = 0;
  i32 low = 0;
  i32 high = 0;
  /// Where DirectInput puts it among the axes.
  u32 order = 0;
};

/// What the reports of a controller hold.
struct HidLayout {
  /// What Windows needs to take them apart.
  std::vector<u64> description;
  std::vector<USAGE> buttons;
  std::vector<HidValue> axes;
  std::vector<HidValue> hats;

  PHIDP_PREPARSED_DATA native() const
  {
    return reinterpret_cast<PHIDP_PREPARSED_DATA>(const_cast<u64 *>(description.data()));
  }
};

struct Place {
  HANDLE device = nullptr;
  /// Of a PlayStation controller, or zero for one with a mapping.
  u16 product = 0;
  Mapping mapping;
  HidLayout layout;
  /// Not every report holds everything, so this keeps what the others said.
  HidState hid;
  Gamepad state;
  /// When to ask again whether it is still there.
  i64 check = 0;
};

/// One that nobody has a mapping for, and when to look for one again.
struct Unknown {
  HANDLE device = nullptr;
  i64 until = 0;
};

std::mutex mutex;
Place places[other_limit];
std::vector<Unknown> unknown;

/// The order of axes in DirectInput, or nothing if this is none.
std::optional<u32> axis_order(USAGE page, USAGE usage)
{
  if (page == desktop_page && usage >= 0x30 && usage <= 0x37) {
    // X, Y, Z, turns around each of them, a slider and a dial.
    return std::min<u32>(usage - 0x30, 6);
  }
  if (page != simulation_page) {
    return std::nullopt;
  }
  switch (usage) {
  case 0xc5: // Brake, which is the left trigger of controllers made for Android.
    return 3;
  case 0xc4: // Accelerator, the right one.
    return 4;
  case 0xba: // Rudder.
    return 5;
  case 0xbb: // Throttle.
    return 6;
  default:
    return std::nullopt;
  }
}

bool read_layout(HANDLE device, HidLayout &out)
{
  UINT size = 0;
  GetRawInputDeviceInfoW(device, RIDI_PREPARSEDDATA, nullptr, &size);
  out.description.resize((size + sizeof(u64) - 1) / sizeof(u64));
  auto read = GetRawInputDeviceInfoW(device, RIDI_PREPARSEDDATA, out.description.data(), &size);
  HIDP_CAPS caps{};
  if (!size || read == static_cast<UINT>(-1) || HidP_GetCaps(out.native(), &caps) != HIDP_STATUS_SUCCESS) {
    return false;
  }
  std::vector<HIDP_BUTTON_CAPS> buttons(caps.NumberInputButtonCaps);
  auto count = caps.NumberInputButtonCaps;
  if (count && HidP_GetButtonCaps(HidP_Input, buttons.data(), &count, out.native()) != HIDP_STATUS_SUCCESS) {
    return false;
  }
  for (auto &button : buttons) {
    if (button.UsagePage != button_page) {
      continue;
    }
    u32 first = button.IsRange ? button.Range.UsageMin : button.NotRange.Usage;
    u32 last = button.IsRange ? button.Range.UsageMax : button.NotRange.Usage;
    for (auto usage = first; usage <= last && out.buttons.size() < HidState{}.buttons.size(); ++usage) {
      out.buttons.push_back(static_cast<USAGE>(usage));
    }
  }
  std::ranges::sort(out.buttons);
  auto repeated = std::ranges::unique(out.buttons);
  out.buttons.erase(repeated.begin(), repeated.end());

  std::vector<HIDP_VALUE_CAPS> values(caps.NumberInputValueCaps);
  count = caps.NumberInputValueCaps;
  if (count && HidP_GetValueCaps(HidP_Input, values.data(), &count, out.native()) != HIDP_STATUS_SUCCESS) {
    return false;
  }
  for (auto &value : values) {
    u32 first = value.IsRange ? value.Range.UsageMin : value.NotRange.Usage;
    u32 last = value.IsRange ? value.Range.UsageMax : value.NotRange.Usage;
    for (auto usage = first; usage <= last; ++usage) {
      HidValue part{
        value.UsagePage,
        static_cast<USAGE>(usage),
        value.BitSize,
        static_cast<i32>(value.LogicalMin),
        static_cast<i32>(value.LogicalMax),
      };
      if (part.page == desktop_page && part.usage == hat_usage) {
        out.hats.push_back(part);
      } else if (auto order = axis_order(part.page, part.usage)) {
        part.order = *order;
        out.axes.push_back(part);
      }
    }
  }
  std::ranges::stable_sort(out.axes, {}, &HidValue::order);
  out.axes.resize(std::min(out.axes.size(), HidState{}.axes.size()));
  out.hats.resize(std::min(out.hats.size(), HidState{}.hats.size()));
  return true;
}

/// Take a report apart. What it does not hold stays as it was.
void read_report(const HidLayout &layout, std::span<const u8> report, HidState &state)
{
  // Windows changes nothing in there, but does not say so.
  auto *bytes = reinterpret_cast<PCHAR>(const_cast<u8 *>(report.data()));
  auto size = static_cast<ULONG>(report.size());
  std::array<USAGE, 128> held;
  ULONG count = static_cast<ULONG>(held.size());
  auto read = HidP_GetUsages(HidP_Input, button_page, 0, held.data(), &count, layout.native(), bytes, size);
  if (read == HIDP_STATUS_SUCCESS) {
    state.buttons.reset();
    for (auto usage : std::span(held).first(count)) {
      auto place = std::ranges::lower_bound(layout.buttons, usage);
      if (place != layout.buttons.end() && *place == usage) {
        state.buttons.set(static_cast<std::size_t>(place - layout.buttons.begin()));
      }
    }
  }
  auto value_of = [&](const HidValue &value) -> std::optional<u32> {
    ULONG raw = 0;
    auto found = HidP_GetUsageValue(HidP_Input, value.page, 0, value.usage, &raw, layout.native(), bytes, size);
    return found == HIDP_STATUS_SUCCESS ? std::optional<u32>(raw) : std::nullopt;
  };
  for (std::size_t i = 0; i < layout.axes.size(); ++i) {
    auto &axis = layout.axes[i];
    if (auto raw = value_of(axis)) {
      state.axes[i] = axis_value(*raw, axis.bits, axis.low, axis.high);
    }
  }
  for (std::size_t i = 0; i < layout.hats.size(); ++i) {
    auto &hat = layout.hats[i];
    if (auto raw = value_of(hat)) {
      state.hats[i] = hat_value(*raw, hat.low, hat.high);
    }
  }
}

/// Windows names such controllers in a way that only those have. They come through XInput already.
bool speaks_xinput(HANDLE device)
{
  UINT size = 0;
  GetRawInputDeviceInfoW(device, RIDI_DEVICENAME, nullptr, &size);
  std::wstring name(size, L'\0');
  auto length = GetRawInputDeviceInfoW(device, RIDI_DEVICENAME, name.data(), &size);
  return length != static_cast<UINT>(-1) && name.find(L"IG_") != name.npos;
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
  auto now = time_ns();
  std::erase_if(unknown, [&](const Unknown &entry) {
    return entry.until < now;
  });
  if (!free || std::ranges::contains(unknown, device, &Unknown::device)) {
    return nullptr;
  }
  RID_DEVICE_INFO info{.cbSize = sizeof(info)};
  UINT size = sizeof(info);
  auto read = GetRawInputDeviceInfoW(device, RIDI_DEVICEINFO, &info, &size);
  Place next{.device = device};
  auto know = [&] {
    if (read == static_cast<UINT>(-1) || info.dwType != RIM_TYPEHID || speaks_xinput(device)) {
      return false;
    }
    auto vendor = static_cast<u16>(info.hid.dwVendorId);
    auto product = static_cast<u16>(info.hid.dwProductId);
    if (is_playstation(vendor, product)) {
      next.product = product;
      return true;
    }
    auto mapping = find_mapping(vendor, product, static_cast<u16>(info.hid.dwVersionNumber));
    if (!mapping) {
      return false;
    }
    next.mapping = std::move(*mapping);
    return read_layout(device, next.layout);
  };
  if (!know()) {
    unknown.push_back({device, now + 5 * second});
    return nullptr;
  }
  *free = std::move(next);
  return free;
}

} // namespace

f32 axis_value(u32 raw, u32 bits, i32 low, i32 high) noexcept
{
  auto span = bits < 32 ? i64{1} << bits : i64{1} << 32;
  i64 value = raw;
  i64 first = low;
  i64 last = high;
  if (first < 0) {
    // The highest bit is a sign.
    value = value >= span / 2 ? value - span : value;
  } else if (last < first) {
    // Many descriptions mean 65535 and write -1.
    last += span;
  }
  if (last <= first) {
    return 0;
  }
  auto part = static_cast<f32>(value - first) / static_cast<f32>(last - first);
  return std::clamp(part * 2 - 1, -1.0f, 1.0f);
}

u8 hat_value(u32 raw, i32 low, i32 high) noexcept
{
  auto count = i64{high} - low + 1;
  auto direction = i64{raw} - low;
  if (direction < 0 || direction >= count || (count != 4 && count != 8)) {
    return 0;
  }
  constexpr u8 sides[] = {1, 1 | 2, 2, 2 | 4, 4, 4 | 8, 8, 8 | 1};
  return sides[direction * (8 / count)];
}

void listen_to_controllers() noexcept
{
  // Joysticks and gamepads among the generic desktop devices. Many controllers call themselves the former.
  RAWINPUTDEVICE devices[] = {{desktop_page, 4, 0, nullptr}, {desktop_page, 5, 0, nullptr}};
  RegisterRawInputDevices(devices, static_cast<UINT>(std::size(devices)), sizeof(devices[0]));
}

void add_controller_input(void *input) noexcept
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
  auto &hid = raw.data.hid;
  std::scoped_lock lock(mutex);
  auto *place = find_place(raw.header.hDevice);
  if (!place) {
    return;
  }
  // The newest report comes last.
  for (DWORD i = 0; i < hid.dwCount; ++i) {
    std::span<const u8> report(hid.bRawData + std::size_t{i} * hid.dwSizeHid, hid.dwSizeHid);
    if (!place->product) {
      read_report(place->layout, report, place->hid);
    } else if (auto state = decode_playstation(place->product, report)) {
      place->state = *state;
    }
  }
  if (!place->product) {
    place->state = apply(place->mapping, place->hid);
  }
}

void rest_controllers() noexcept
{
  std::scoped_lock lock(mutex);
  for (auto &place : places) {
    place.state = {};
  }
}

std::optional<Gamepad> read_controller(u32 index) noexcept
{
  std::scoped_lock lock(mutex);
  auto &place = places[index];
  if (!place.device) {
    return std::nullopt;
  }
  auto now = time_ns();
  if (now >= place.check) {
    place.check = now + second;
    if (!connected(place.device)) {
      place = {};
      return std::nullopt;
    }
  }
  return place.state;
}

} // namespace dazzle::detail
