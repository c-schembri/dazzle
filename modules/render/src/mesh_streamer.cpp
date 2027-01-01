#include <dazzle/render/mesh_streamer.hpp>
#include <dazzle/log.hpp>
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <format>
#include <limits>
#include <mutex>

namespace dazzle {

using detail::require;

namespace {

/// Updates for which scenes may still name a mesh that was dropped.
constexpr u64 farewell = 4;

enum class State : u8 {
  absent,
  loading,
  present,
  failed,
};

struct Version {
  f32 error = 0;
  State state = State::absent;
  Mesh mesh;
  /// Zero before it was loaded once.
  u64 size = 0;
  /// The update that last wanted it or showed it.
  u64 used_at = 0;
};

struct Entry {
  u64 name = 0;
  /// From fine to coarse. Empty for a place that is free.
  std::vector<Version> versions;
  u32 generation = 0;
  f32 wanted_error = std::numeric_limits<f32>::max();
  u32 goal = 0;
  u64 wanted_at = 0;
  u32 loading = 0;
  bool removed = false;
};

} // namespace

struct MeshStreamer::Impl {
  struct Job {
    Impl *impl;
    u32 entry;
    u32 version;
    u64 name;
    /// Room that was made for it.
    u64 size;
  };

  struct Old {
    Mesh mesh;
    u64 step;
  };

  Renderer &renderer;
  MeshLoader loader;
  MeshStreamerOptions options;
  mutable std::mutex mutex;
  std::condition_variable idle;
  std::deque<Entry> entries;
  std::vector<u32> free;
  std::vector<Old> old;
  u64 step = farewell;
  u64 used = 0;
  /// Room for everything that is loading.
  u64 reserved = 0;
  u32 loading = 0;
  u32 failed = 0;

  Impl(Renderer &renderer, const MeshLoader &loader, const MeshStreamerOptions &options)
      : renderer(renderer), loader(loader), options(options)
  {
  }

  ~Impl();
  Entry &find(StreamedMesh mesh);
  const Entry &find(StreamedMesh mesh) const;
  u32 best(const Entry &entry) const;
  u64 guess(const Entry &entry, u32 version) const;
  void drop(Version &version);
  void forget(u32 index);
  bool make_room(u64 size);
  void arrive(const Job &job, Result<Mesh> mesh);
  static void run(void *data);
};

MeshStreamer::Impl::~Impl()
{
  std::unique_lock lock(mutex);
  idle.wait(lock, [&] {
    return loading == 0;
  });
  for (auto &entry : entries) {
    for (auto &version : entry.versions) {
      if (version.state == State::present) {
        renderer.destroy(version.mesh);
      }
    }
  }
  for (auto &mesh : old) {
    renderer.destroy(mesh.mesh);
  }
}

const Entry &MeshStreamer::Impl::find(StreamedMesh mesh) const
{
  bool exists = mesh && mesh.index < entries.size() && entries[mesh.index].generation == mesh.generation &&
    !entries[mesh.index].removed;
  require(exists, "This mesh was removed from the MeshStreamer or never belonged to it");
  return entries[mesh.index];
}

Entry &MeshStreamer::Impl::find(StreamedMesh mesh)
{
  return const_cast<Entry &>(std::as_const(*this).find(mesh));
}

/// The version to show: the coarsest that is good enough, or else the finest that there is.
u32 MeshStreamer::Impl::best(const Entry &entry) const
{
  auto present = [&](u32 i) {
    return entry.versions[i].state == State::present;
  };
  for (auto i = entry.goal + 1; i-- > 0;) {
    if (present(i)) {
      return i;
    }
  }
  auto i = entry.goal;
  while (!present(i)) {
    ++i;
  }
  return i;
}

/// Bytes of a version. Until it was loaded once, each version is taken for four times the size of the next.
u64 MeshStreamer::Impl::guess(const Entry &entry, u32 version) const
{
  u64 times = 1;
  for (auto i = version; i < entry.versions.size(); ++i, times *= 4) {
    if (entry.versions[i].size) {
      return entry.versions[i].size * times;
    }
  }
  return 0;
}

void MeshStreamer::Impl::drop(Version &version)
{
  old.push_back({version.mesh, step});
  used -= version.size;
  version.mesh = {};
  version.state = State::absent;
}

void MeshStreamer::Impl::forget(u32 index)
{
  auto &entry = entries[index];
  for (auto &version : entry.versions) {
    if (version.state == State::present) {
      drop(version);
    }
  }
  entry.versions.clear();
  free.push_back(index);
}

bool MeshStreamer::Impl::make_room(u64 size)
{
  while (used + reserved + size > options.budget) {
    Version *oldest = nullptr;
    for (auto &entry : entries) {
      if (entry.versions.empty() || entry.removed) {
        continue;
      }
      auto shown = best(entry);
      for (u32 i = 0; i + 1 < entry.versions.size(); ++i) {
        auto &version = entry.versions[i];
        // What is finer than needed goes too, if a good enough version is there.
        bool spare = version.state == State::present && i != shown && version.used_at + options.patience < step;
        if (spare && (!oldest || version.used_at < oldest->used_at)) {
          oldest = &version;
        }
      }
    }
    if (!oldest) {
      return false;
    }
    drop(*oldest);
  }
  return true;
}

void MeshStreamer::Impl::arrive(const Job &job, Result<Mesh> mesh)
{
  auto size = mesh ? renderer.memory(*mesh) : 0;
  std::scoped_lock lock(mutex);
  reserved -= job.size;
  auto &entry = entries[job.entry];
  auto &version = entry.versions[job.version];
  if (mesh) {
    version = {version.error, State::present, *mesh, size, step};
    used += size;
  } else {
    log(
      LogLevel::error,
      std::format("Loading version {} of mesh {} failed: {}", job.version, entry.name, mesh.error().message()));
    version.state = State::failed;
    ++failed;
  }
  --entry.loading;
  if (--loading == 0) {
    // The destructor may go on as soon as the lock is free, so nothing here may touch this object after that.
    idle.notify_all();
  }
}

void MeshStreamer::Impl::run(void *data)
{
  std::unique_ptr<Job> job(static_cast<Job *>(data));
  auto &impl = *job->impl;
  impl.arrive(*job, impl.loader.load(impl.loader.context, impl.renderer, job->name, job->version));
}

MeshStreamer::MeshStreamer(Renderer &renderer, const MeshLoader &loader, const MeshStreamerOptions &options)
    : impl_(std::make_unique<Impl>(renderer, loader, options))
{
  require(loader.load, "A MeshStreamer needs a loader");
}

MeshStreamer::~MeshStreamer() = default;
MeshStreamer::MeshStreamer(MeshStreamer &&) noexcept = default;
MeshStreamer &MeshStreamer::operator=(MeshStreamer &&) noexcept = default;

Result<StreamedMesh> MeshStreamer::add(const StreamedMeshDesc &desc)
{
  auto &impl = *impl_;
  if (desc.errors.empty() || !std::ranges::is_sorted(desc.errors)) {
    return fail(Errc::invalid_argument);
  }
  auto coarsest = static_cast<u32>(desc.errors.size()) - 1;
  auto mesh = impl.loader.load(impl.loader.context, impl.renderer, desc.name, coarsest);
  if (!mesh) {
    return fail(mesh.error());
  }
  Entry entry{.name = desc.name, .goal = coarsest};
  for (auto error : desc.errors) {
    entry.versions.push_back({.error = error});
  }
  auto size = impl.renderer.memory(*mesh);
  std::scoped_lock lock(impl.mutex);
  entry.versions.back() = {desc.errors.back(), State::present, *mesh, size, impl.step};
  impl.used += size;
  u32 index = 0;
  if (impl.free.empty()) {
    index = static_cast<u32>(impl.entries.size());
    impl.entries.emplace_back();
  } else {
    index = impl.free.back();
    impl.free.pop_back();
  }
  // Odd numbers stand for something that exists.
  entry.generation = impl.entries[index].generation + (impl.entries[index].generation % 2 ? 2 : 1);
  impl.entries[index] = std::move(entry);
  return StreamedMesh{index, impl.entries[index].generation};
}

void MeshStreamer::remove(StreamedMesh mesh)
{
  std::scoped_lock lock(impl_->mutex);
  impl_->find(mesh).removed = true;
}

void MeshStreamer::want(StreamedMesh mesh, f32 error)
{
  std::scoped_lock lock(impl_->mutex);
  auto &entry = impl_->find(mesh);
  entry.wanted_error = std::min(entry.wanted_error, error);
}

Mesh MeshStreamer::mesh(StreamedMesh mesh) const
{
  std::scoped_lock lock(impl_->mutex);
  auto &entry = impl_->find(mesh);
  return entry.versions[impl_->best(entry)].mesh;
}

void MeshStreamer::update()
{
  auto &impl = *impl_;
  std::vector<Impl::Job> jobs;
  {
    std::scoped_lock lock(impl.mutex);
    ++impl.step;
    std::erase_if(impl.old, [&](const Impl::Old &mesh) {
      bool gone = mesh.step + farewell <= impl.step;
      if (gone) {
        impl.renderer.destroy(mesh.mesh);
      }
      return gone;
    });

    struct Wish {
      u32 entry;
      u32 steps;
    };

    std::vector<Wish> wishes;
    for (u32 i = 0; i < impl.entries.size(); ++i) {
      auto &entry = impl.entries[i];
      if (entry.versions.empty()) {
        continue;
      }
      if (entry.removed) {
        if (!entry.loading) {
          impl.forget(i);
        }
        continue;
      }
      auto coarsest = static_cast<u32>(entry.versions.size()) - 1;
      if (entry.wanted_error < std::numeric_limits<f32>::max()) {
        entry.goal = coarsest;
        while (entry.goal && entry.versions[entry.goal].error > entry.wanted_error) {
          --entry.goal;
        }
        entry.wanted_at = impl.step;
        entry.wanted_error = std::numeric_limits<f32>::max();
      } else if (entry.wanted_at + impl.options.patience < impl.step) {
        entry.goal = coarsest;
      }
      auto shown = impl.best(entry);
      entry.versions[shown].used_at = impl.step;
      entry.versions[entry.goal].used_at = impl.step;
      if (shown > entry.goal && !entry.loading) {
        wishes.push_back({i, shown - entry.goal});
      }
    }
    // Those that are furthest from their goal come first.
    std::ranges::stable_sort(wishes, std::ranges::greater{}, &Wish::steps);
    auto limit = impl.options.workers ? impl.options.in_flight : 1;
    // The sizes of versions that arrived for the first time may have been guessed too low.
    impl.make_room(0);
    for (auto &wish : wishes) {
      if (impl.loading + jobs.size() >= limit) {
        break;
      }
      auto &entry = impl.entries[wish.entry];
      auto shown = impl.best(entry);
      // The best version that there is room for.
      for (auto i = entry.goal; i < shown; ++i) {
        auto size = impl.guess(entry, i);
        if (entry.versions[i].state != State::absent || !impl.make_room(size)) {
          continue;
        }
        impl.reserved += size;
        entry.versions[i].state = State::loading;
        ++entry.loading;
        jobs.push_back({&impl, wish.entry, i, entry.name, size});
        break;
      }
    }
    impl.loading += static_cast<u32>(jobs.size());
  }
  for (auto &job : jobs) {
    auto *data = new Impl::Job(job);
    if (impl.options.workers) {
      impl.options.workers.post(impl.options.workers.context, Impl::run, data);
    } else {
      Impl::run(data);
    }
  }
}

MeshStreamerStats MeshStreamer::stats() const
{
  std::scoped_lock lock(impl_->mutex);
  MeshStreamerStats out{.loading = impl_->loading, .failed = impl_->failed, .used = impl_->used};
  for (auto &entry : impl_->entries) {
    if (!entry.versions.empty() && !entry.removed) {
      ++out.meshes;
      out.waiting += impl_->best(entry) > entry.goal;
    }
  }
  return out;
}

f32 pixel_size(const Camera &camera, f32 distance, u32 height) noexcept
{
  return 2 * std::tan(camera.field_of_view / 2) * distance / static_cast<f32>(height);
}

} // namespace dazzle
