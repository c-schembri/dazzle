#pragma once

#include <dazzle/gpu/device.hpp>

namespace dazzle {

/// Keeps evictable textures in video memory while there is room, and moves out those that were not used for longest.
/// One thread uses it.
class Residency {
public:
  /// The device must outlive it. A limit in bytes covers only the textures in here. Zero keeps the whole program within
  /// the budget that Windows gives it, which changes all the time.
  explicit Residency(Device &device, u64 limit = 0) noexcept;

  /// Watch over a texture that is in video memory. It must be evictable.
  void add(Texture texture);
  /// Stop watching it, and bring it back if it was moved out. Call this before destroying it.
  Result<void> remove(Texture texture);

  /// Say that the next frame uses a texture, and bring it back if it was moved out, which blocks. Without this, a frame
  /// must not use it.
  Result<void> use(Texture texture);
  /// Call once for each frame, after the last use() and before submitting. Moves out what does not fit any more, and
  /// returns how many textures that were. What this frame uses always stays.
  u32 update();

  bool resident(Texture texture) const;

private:
  struct Entry {
    Texture texture;
    u64 size = 0;
    u64 used = 0;
    bool resident = true;
  };

  Entry &find(Texture texture);

  Device *device_;
  u64 limit_;
  u64 frame_ = 1;
  std::vector<Entry> entries_;
};

} // namespace dazzle
