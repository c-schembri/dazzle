#include "controllers.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <mutex>

namespace dazzle {

namespace detail {

namespace {

/// What SDL calls each part. The sticks and triggers come first.
constexpr std::string_view targets[] = {
  "leftx",
  "lefty",
  "rightx",
  "righty",
  "lefttrigger",
  "righttrigger",
  "dpup",
  "dpdown",
  "dpleft",
  "dpright",
  "a",
  "b",
  "x",
  "y",
  "start",
  "back",
  "leftshoulder",
  "rightshoulder",
  "leftstick",
  "rightstick",
};
constexpr u32 stick_targets = 4;
constexpr u32 axis_targets = 6;

bool Gamepad::*const buttons[] = {
  &Gamepad::up,
  &Gamepad::down,
  &Gamepad::left,
  &Gamepad::right,
  &Gamepad::a,
  &Gamepad::b,
  &Gamepad::x,
  &Gamepad::y,
  &Gamepad::start,
  &Gamepad::back,
  &Gamepad::left_shoulder,
  &Gamepad::right_shoulder,
  &Gamepad::left_stick,
  &Gamepad::right_stick,
};

static_assert(std::size(targets) == axis_targets + std::size(buttons));

std::mutex mutex;
std::vector<Mapping> added;

template <class T>
bool read_number(std::string_view text, T &out, int base = 10)
{
  auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), out, base);
  return error == std::errc{} && end == text.data() + text.size();
}

/// A number of a GUID, whose lower byte comes first.
bool read_id(std::string_view guid, std::size_t place, u16 &out)
{
  u16 low = 0;
  u16 high = 0;
  if (!read_number(guid.substr(place, 2), low, 16) || !read_number(guid.substr(place + 2, 2), high, 16)) {
    return false;
  }
  out = static_cast<u16>(low | high << 8);
  return true;
}

/// Take a sign off the front.
i8 take_side(std::string_view &text)
{
  if (!text.starts_with('+') && !text.starts_with('-')) {
    return 0;
  }
  i8 side = text[0] == '+' ? 1 : -1;
  text.remove_prefix(1);
  return side;
}

/// As in b3, a2, -a1, a5~ or h0.4.
bool read_source(std::string_view text, Binding &out)
{
  out.source_side = take_side(text);
  if (text.ends_with('~')) {
    out.inverted = true;
    text.remove_suffix(1);
  }
  if (text.empty()) {
    return false;
  }
  auto kind = text[0];
  text.remove_prefix(1);
  if (kind == 'h') {
    out.source = Binding::Source::hat;
    auto dot = text.find('.');
    bool complete = dot != text.npos && read_number(text.substr(0, dot), out.index) &&
      read_number(text.substr(dot + 1), out.hat_mask);
    return complete && out.index < std::tuple_size_v<decltype(HidState::hats)>;
  }
  if (kind == 'a') {
    out.source = Binding::Source::axis;
    return read_number(text, out.index) && out.index < std::tuple_size_v<decltype(HidState::axes)>;
  }
  out.source = Binding::Source::button;
  return kind == 'b' && read_number(text, out.index) && out.index < HidState{}.buttons.size();
}

/// From 0 to 1, and from -1 for whole axes.
f32 value_of(const Binding &binding, const HidState &state)
{
  switch (binding.source) {
  case Binding::Source::button:
    return state.buttons[binding.index];
  case Binding::Source::hat:
    return (state.hats[binding.index] & binding.hat_mask) != 0;
  default:
    break;
  }
  auto value = state.axes[binding.index];
  if (binding.source_side) {
    value = std::max(0.0f, value * binding.source_side);
    return binding.inverted ? 1 - value : value;
  }
  return binding.inverted ? -value : value;
}

/// How well a mapping fits a controller. Zero means not at all.
u32 fit(u16 vendor, u16 product, u16 version, const Mapping &mapping)
{
  if (mapping.vendor != vendor || mapping.product != product) {
    return 0;
  }
  return mapping.version == version ? 3 : mapping.version == 0 ? 2 : 1;
}

} // namespace

std::optional<Mapping> parse_mapping(std::string_view line)
{
  while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
    line.remove_suffix(1);
  }
  std::vector<std::string_view> fields;
  while (!line.empty()) {
    auto end = std::min(line.find(','), line.size());
    fields.push_back(line.substr(0, end));
    line.remove_prefix(std::min(end + 1, line.size()));
  }
  Mapping out;
  // The first is a GUID of 16 bytes: how it is connected, a checksum, and then the vendor, product and version, each
  // with two empty bytes behind it. The second is a name.
  constexpr std::size_t guid_size = 32;
  bool named = fields.size() > 2 && fields[0].size() == guid_size && fields[0].starts_with("03") &&
    read_id(fields[0], 8, out.vendor) && read_id(fields[0], 16, out.product) && read_id(fields[0], 24, out.version);
  if (!named || !out.vendor) {
    return std::nullopt;
  }
  for (auto field : std::span(fields).subspan(2)) {
    auto colon = field.find(':');
    if (colon == field.npos) {
      continue;
    }
    auto name = field.substr(0, colon);
    auto value = field.substr(colon + 1);
    if (name == "platform" && value != "Windows") {
      return std::nullopt;
    }
    if (name == "hint" && value.starts_with("SDL_GAMECONTROLLER_USE_BUTTON_LABELS:=1")) {
      // This one goes by what is printed on the buttons. Another line goes by their places.
      return std::nullopt;
    }
    Binding binding;
    binding.target_side = take_side(name);
    auto found = std::ranges::find(targets, name);
    if (found == std::end(targets)) {
      // Such as the button with the logo.
      continue;
    }
    binding.target = static_cast<u8>(found - std::begin(targets));
    if (!read_source(value, binding)) {
      return std::nullopt;
    }
    out.bindings.push_back(binding);
  }
  return out.bindings.empty() ? std::nullopt : std::optional(std::move(out));
}

std::optional<Mapping> find_mapping(u16 vendor, u16 product, u16 version)
{
  std::optional<Mapping> best;
  u32 best_fit = 0;
  auto consider = [&](const Mapping &mapping) {
    auto how = fit(vendor, product, version, mapping);
    if (how > best_fit) {
      best = mapping;
      best_fit = how;
    }
  };
  {
    std::scoped_lock lock(mutex);
    for (auto &mapping : added) {
      consider(mapping);
    }
  }
  if (best) {
    return best;
  }
  for (auto line : known_mappings()) {
    // Most are of other controllers, which shows long before the end of the line.
    u16 line_vendor = 0;
    u16 line_product = 0;
    bool same = line.size() > 20 && read_id(line, 8, line_vendor) && read_id(line, 16, line_product) &&
      line_vendor == vendor && line_product == product;
    if (!same) {
      continue;
    }
    if (auto mapping = parse_mapping(line)) {
      consider(*mapping);
    }
  }
  return best;
}

void remove_dead_zone(f32 &x, f32 &y, f32 dead_zone) noexcept
{
  auto length = std::sqrt(x * x + y * y);
  auto strength = length <= dead_zone ? 0 : std::min(1.0f, (length - dead_zone) / (1 - dead_zone)) / length;
  x *= strength;
  y *= strength;
}

Gamepad apply(const Mapping &mapping, const HidState &state) noexcept
{
  Gamepad out;
  f32 sticks[stick_targets]{};
  f32 triggers[axis_targets - stick_targets]{};
  for (auto &binding : mapping.bindings) {
    auto value = value_of(binding, state);
    bool whole = binding.source == Binding::Source::axis && !binding.source_side;
    if (binding.target < stick_targets) {
      // One side of a stick, from something that only knows how far it is pressed.
      auto part = whole && binding.target_side ? (value + 1) / 2 : value;
      sticks[binding.target] += binding.target_side ? part * binding.target_side : value;
      continue;
    }
    auto pressed = whole ? (value + 1) / 2 : value;
    if (binding.target < axis_targets) {
      auto &trigger = triggers[binding.target - stick_targets];
      trigger = std::max(trigger, pressed);
    } else {
      out.*buttons[binding.target - axis_targets] |= pressed > 0.5f;
    }
  }
  out.left_x = std::clamp(sticks[0], -1.0f, 1.0f);
  out.left_y = -std::clamp(sticks[1], -1.0f, 1.0f);
  out.right_x = std::clamp(sticks[2], -1.0f, 1.0f);
  out.right_y = -std::clamp(sticks[3], -1.0f, 1.0f);
  remove_dead_zone(out.left_x, out.left_y, 0.15f);
  remove_dead_zone(out.right_x, out.right_y, 0.15f);
  auto trigger = [](f32 value) {
    constexpr f32 dead_zone = 0.05f;
    return std::clamp((value - dead_zone) / (1 - dead_zone), 0.0f, 1.0f);
  };
  out.left_trigger = trigger(triggers[0]);
  out.right_trigger = trigger(triggers[1]);
  return out;
}

} // namespace detail

u32 add_gamepad_mappings(std::string_view lines)
{
  u32 count = 0;
  while (!lines.empty()) {
    auto end = std::min(lines.find('\n'), lines.size());
    if (auto mapping = detail::parse_mapping(lines.substr(0, end))) {
      std::scoped_lock lock(detail::mutex);
      // The newest one counts.
      detail::added.insert(detail::added.begin(), std::move(*mapping));
      ++count;
    }
    lines.remove_prefix(std::min(end + 1, lines.size()));
  }
  return count;
}

} // namespace dazzle
