#pragma once

#include "format.hpp"
#include <dazzle/core/detail/pool.hpp>
#include <dazzle/gpu/device.hpp>
#include <dazzle/log.hpp>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <format>
#include <mutex>
#include <unordered_map>

// Internals of the GPU module.
//
// A Frame places each pass in a batch. A batch is a run of passes on one queue that reaches the GPU in one
// ExecuteCommandLists call and then signals its number on the fence of that queue. Batch numbers count up for the
// whole life of a Device, so the number of the batch that last used something is also the fence value to wait for.

namespace dazzle::detail {

enum QueueKind : u32 {
  graphics_queue,
  compute_queue,
  queue_count,
};

/// The last view stays empty, for no_index.
constexpr u32 view_limit = no_index + 1;
constexpr u32 sampler_limit = 2048;
constexpr u32 target_limit = 4096;
constexpr u32 timing_limit = 1024;
constexpr u32 constant_limit = 32;
constexpr u32 clear_view_limit = 1024;
/// Shader tables start at a multiple of this, so that one record each keeps every table simple.
constexpr u32 ray_record = D3D12_RAYTRACING_SHADER_TABLE_BYTE_ALIGNMENT;
constexpr u64 upload_chunk = 16ull << 20;
constexpr u64 upload_batch = 32ull << 20;

/// Order of the root parameters.
enum RootParameter : u32 {
  root_constants,
  root_uniforms,
  root_draw = root_uniforms + 2,
  root_parameter_count,
};

template <class... Args>
void log_format(LogLevel level, std::format_string<Args...> text, Args &&...args)
{
  log(level, std::format(text, std::forward<Args>(args)...));
}

inline Result<void> check(HRESULT result)
{
  if (FAILED(result)) {
    return fail(native_error(result));
  }
  return {};
}

std::wstring wide(std::string_view text);

struct Queue {
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12Fence> fence;
  /// Newest value that was or will be signalled.
  u64 last = 0;

  u64 completed() const
  {
    return fence->GetCompletedValue();
  }
};

/// Newest batch of each queue that did something.
struct Batches {
  u64 on[queue_count]{};
};

constexpr auto no_state = static_cast<D3D12_RESOURCE_STATES>(~0);

struct RangeView {
  TextureRange range;
  bool stencil = false;
  u32 index = no_index;
};

/// Where a temporary texture lives.
struct TemporaryMemory {
  u32 heap = no_place;
  u64 offset = 0;
  u64 size = 0;
};

/// 64 KB somewhere in the tile heaps.
struct Tile {
  u32 heap = 0;
  u32 index = 0;
};

struct TileHeap {
  ComPtr<ID3D12Heap> heap;
  bool targets = false;
  std::vector<u32> free;
};

/// Which memory the tiles of a sparse texture have.
struct SparseState {
  SparseLayout layout;
  std::unordered_map<u64, Tile> tiles;
  std::vector<Tile> packed;
};

struct TextureObject {
  TextureDesc desc;
  ComPtr<ID3D12Resource> resource;
  ComPtr<D3D12MA::Allocation> allocation;
  u32 sampled = no_index;
  /// What Device::sampled() returns instead, if anything. One of the views below.
  u32 shown = no_index;
  /// One for each mip level.
  std::vector<u32> storage;
  std::vector<RangeView> views;
  /// For each mip level of each layer: the state now, and the one that the newest pass needs.
  std::vector<D3D12_RESOURCE_STATES> states;
  std::vector<D3D12_RESOURCE_STATES> needed;
  u64 pass = 0;
  Batches used;
  Batches written;
  std::unique_ptr<SparseState> sparse;
  /// Returns to the common state after every pass, which lets uploads and frames use it at once.
  bool simultaneous = false;
  /// Records what shaders sample.
  bool feedback = false;
  ComPtr<ID3D12Resource> paired;
  TemporaryMemory temporary;
  /// Took over memory from another temporary and was not used since.
  bool aliased = false;
};

struct BufferObject {
  BufferDesc desc;
  ComPtr<ID3D12Resource> resource;
  ComPtr<D3D12MA::Allocation> allocation;
  std::byte *mapped = nullptr;
  u64 address = 0;
  u32 sampled = no_index;
  u32 storage = no_index;
  /// Holds an acceleration structure, whose state never changes.
  bool acceleration = false;
  /// Buffers return to the common state after every batch, so a state only counts within its own.
  D3D12_RESOURCE_STATES states[queue_count]{};
  u64 state_batch[queue_count]{};
  D3D12_RESOURCE_STATES needed = no_state;
  u64 pass = 0;
  Batches used;
  Batches written;
};

/// One attempt at compiling a pipeline.
struct PipelineBuild {
  GraphicsPipelineDesc graphics;
  ComputePipelineDesc compute;
  bool is_graphics = false;
  D3D_PRIMITIVE_TOPOLOGY topology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
  ComPtr<ID3D12PipelineState> state;
  Error error;
  std::atomic<PipelineStatus> status = PipelineStatus::compiling;
};

struct PipelineObject {
  std::shared_ptr<PipelineBuild> build;
};

/// How large the meshes of one build would be without gaps, once the GPU has told.
struct CompactSizes {
  Readback readback;
  std::vector<u64> values;
};

struct RayMeshObject {
  RayMeshDesc desc;
  Buffer storage;
  u64 build_scratch = 0;
  u64 update_scratch = 0;
  /// For a build, before any compacting.
  u64 full_size = 0;
  bool built = false;
  /// Empty if there is nothing to gain any more.
  std::shared_ptr<CompactSizes> sizes;
  u32 size_index = 0;
};

struct RaySceneObject {
  Buffer storage;
  u32 limit = 0;
  u64 scratch = 0;
};

struct RayPipelineObject {
  ComPtr<ID3D12StateObject> state;
  ComPtr<D3D12MA::Allocation> tables;
  u32 generations = 0;
  /// Of whole tables, each with records of ray_record bytes.
  u64 address = 0;
  u32 misses = 0;
  u32 hits = 0;
};

struct WorkGraphObject {
  ComPtr<ID3D12StateObject> state;
  D3D12_PROGRAM_IDENTIFIER program{};
  Buffer memory;
  bool initialized = false;
};

struct CommandList {
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList6> list;
  /// What it was last called.
  std::string name;
};

/// Mapped memory in an upload heap.
struct UploadChunk {
  ComPtr<D3D12MA::Allocation> allocation;
  std::byte *data = nullptr;
  u64 address = 0;
  u64 size = 0;
  u64 used = 0;
};

struct PendingRead {
  u64 id = 0;
  ComPtr<D3D12MA::Allocation> allocation;
  /// What fits in there.
  u64 room = 0;
  std::byte *data = nullptr;
  u64 row_size = 0;
  u64 row_pitch = 0;
  u64 rows = 1;
};

struct TimedPass {
  std::string name;
  u32 queue = 0;
  /// Two queries from here on.
  u32 query = 0;
  f64 cpu_ms = 0;
};

struct FrameState;

/// Everything that is reused once the GPU has finished a frame.
struct FrameSlot {
  u64 number = 0;
  bool pending = false;
  Batches finished_by;
  std::vector<CommandList> lists[queue_count];
  u32 lists_used[queue_count]{};
  ComPtr<ID3D12DescriptorHeap> color_targets;
  ComPtr<ID3D12DescriptorHeap> depth_targets;
  u32 color_count = 0;
  u32 depth_count = 0;
  std::mutex memory_mutex;
  std::vector<UploadChunk> chunks;
  /// Views that only this frame needs.
  std::vector<u32> descriptors;
  ComPtr<ID3D12QueryHeap> queries;
  ComPtr<D3D12MA::Allocation> query_results;
  const u64 *query_data = nullptr;
  /// As in FrameState, more than there are now.
  std::vector<TimedPass> passes;
  std::size_t pass_count = 0;
  u64 gpu_clock[queue_count]{};
  u64 cpu_clock[queue_count]{};
  std::vector<PendingRead> reads;
  std::unique_ptr<FrameState> frame;
};

/// Something to let go of once the GPU has finished with it.
struct Retired {
  u64 frame = 0;
  u64 copy = 0;
  ComPtr<IUnknown> object;
  ComPtr<D3D12MA::Allocation> allocation;
  std::vector<u32> descriptors;
  std::vector<Tile> tiles;
  /// Move out of video memory instead of letting go.
  ComPtr<ID3D12Pageable> evicted;
};

/// Copies to the GPU in the background.
struct Uploader {
  struct Batch {
    CommandList commands;
    std::vector<std::shared_ptr<UploadChunk>> chunks;
    u64 value = 0;
  };

  std::mutex mutex;
  Queue queue;
  std::shared_ptr<UploadChunk> chunk;
  std::vector<std::shared_ptr<UploadChunk>> spare;
  Batch open;
  std::deque<Batch> running;
  std::vector<CommandList> free;
  u64 open_bytes = 0;
};

/// Memory that temporary textures take turns in.
struct TemporaryHeap {
  struct Hole {
    u64 offset = 0;
    u64 size = 0;
    /// Who used this memory last.
    Batches used;
  };

  ComPtr<ID3D12Heap> heap;
  /// Older cards cannot mix render targets with other textures.
  bool targets = false;
  u64 size = 0;
  /// By offset, and never touching.
  std::vector<Hole> holes;
  /// For trim_temporaries().
  bool needed = false;
};

/// A temporary texture that is kept, because most frames ask for the same ones.
struct CachedTemporary {
  Texture texture;
  u64 last_frame = 0;
};

struct DeviceState {
  DeviceOptions options;
  Capabilities capabilities;
  ComPtr<IDXGIFactory6> factory;
  ComPtr<IDXGIAdapter4> adapter;
  ComPtr<ID3D12Device5> device;
  ComPtr<D3D12MA::Allocator> allocator;
  Queue queues[queue_count];
  ComPtr<ID3D12RootSignature> root;
  ComPtr<ID3D12CommandSignature> draw_arguments;
  ComPtr<ID3D12CommandSignature> draw_indexed_arguments;
  ComPtr<ID3D12CommandSignature> batched_arguments;
  ComPtr<ID3D12CommandSignature> mesh_arguments;
  ComPtr<ID3D12CommandSignature> dispatch_arguments;

  ComPtr<ID3D12DescriptorHeap> views;
  ComPtr<ID3D12DescriptorHeap> samplers;
  u32 view_size = 0;
  u32 sampler_size = 0;
  u32 color_size = 0;
  u32 depth_size = 0;
  std::mutex view_mutex;
  std::vector<u32> free_views;
  u32 view_count = 0;
  std::vector<SamplerDesc> sampler_descs;

  Pool<TextureObject, TextureTag> textures;
  Pool<BufferObject, BufferTag> buffers;
  Pool<PipelineObject, PipelineTag> pipelines;
  Pool<RayMeshObject, RayMeshTag> ray_meshes;
  Pool<RaySceneObject, RaySceneTag> ray_scenes;
  Pool<RayPipelineObject, RayPipelineTag> ray_pipelines;
  Pool<WorkGraphObject, WorkGraphTag> work_graphs;

  std::mutex tile_mutex;
  std::vector<TileHeap> tile_heaps;
  /// Signalled by the graphics queue after tiles were mapped, for uploads to wait on.
  ComPtr<ID3D12Fence> tile_fence;
  u64 tile_value = 0;
  /// Views that only the CPU sees, which clearing needs.
  ComPtr<ID3D12DescriptorHeap> clear_views;
  std::atomic<u32> clear_view = 0;
  Uploader uploader;

  std::mutex pipeline_mutex;
  ComPtr<ID3D12PipelineLibrary1> library;
  std::vector<std::byte> library_data;
  bool library_changed = false;
  std::atomic<u32> compiling = 0;
  std::mutex compile_mutex;
  std::condition_variable compiled;
  Pipeline mip_pipelines[2];

  std::unique_ptr<FrameSlot[]> slots;
  /// Number of the newest frame.
  std::atomic<u64> frame = 0;
  bool frame_open = false;
  u64 pass = 0;

  mutable std::mutex retire_mutex;
  u64 completed_frame = 0;
  std::vector<Retired> retired;
  std::vector<PendingRead> reads;
  /// Memory of reads that the program has taken, for the next ones.
  std::vector<PendingRead> spare_reads;
  std::vector<PassTiming> timings;
  std::atomic<u64> next_read = 1;

  std::vector<TemporaryHeap> heaps;
  std::vector<CachedTemporary> temporaries;

  ComPtr<ID3D12InfoQueue1> messages;
  DWORD message_cookie = 0;
  std::atomic<u32> errors = 0;
  std::atomic<bool> lost = false;
  std::atomic<bool> reported = false;

  ~DeviceState();

  Result<void> open();
  Result<void> choose_adapter();
  Result<void> read_capabilities();
  Result<void> create_heaps();
  Result<void> create_root();
  Result<void> create_slots();
  Result<Queue> create_queue(D3D12_COMMAND_LIST_TYPE type, const wchar_t *name);
  /// Pass an HRESULT on, and find out why if it means that the device is gone.
  Result<void> checked(HRESULT result);
  void report_lost();

  // Descriptors. Thread-safe.
  u32 allocate_view();
  void free_views_now(std::span<const u32> indices);
  D3D12_CPU_DESCRIPTOR_HANDLE view_handle(u32 index) const;
  u32 make_sampled(
    ID3D12Resource *resource,
    const TextureDesc &desc,
    const TextureRange &range,
    bool stencil,
    bool as_array = false);
  u32 make_storage(ID3D12Resource *resource, const TextureDesc &desc, u32 mip, bool as_array);
  void write_storage_view(
    ID3D12Resource *resource,
    const TextureDesc &desc,
    u32 mip,
    bool as_array,
    D3D12_CPU_DESCRIPTOR_HANDLE place);
  u32 make_buffer_view(ID3D12Resource *resource, u64 offset, u64 size, u32 stride, bool storage);

  Result<Texture> add_texture(TextureObject object);
  Result<UploadChunk> create_chunk(u64 size, D3D12_HEAP_TYPE type = D3D12_HEAP_TYPE_UPLOAD);

  /// Memory for acceleration structures, or for what building them needs in between.
  Result<Buffer> create_ray_buffer(u64 size, bool acceleration, std::string name);

  Result<Tile> allocate_tile(bool targets);
  void free_tiles(std::span<const Tile> tiles);
  Result<void> set_up_sparse(TextureObject &object);

  void discard(Texture texture);
  void discard(Buffer buffer);

  // Uploads.
  Result<void> start_upload();
  std::shared_ptr<UploadChunk> reserve_upload(u64 size, u64 &offset);

  template <class F>
  Result<void> record_upload(std::shared_ptr<UploadChunk> chunk, u64 size, F &&record)
  {
    std::scoped_lock lock(uploader.mutex);
    if (auto started = start_upload(); !started) {
      return started;
    }
    record(uploader.open.commands.list.Get());
    uploader.open.chunks.push_back(std::move(chunk));
    uploader.open_bytes += size;
    return uploader.open_bytes >= upload_batch ? flush_uploads_locked() : Result<void>{};
  }

  Result<u64> flush_uploads();
  Result<void> flush_uploads_locked();

  // Lifetime.
  Result<void> wait_for(const Queue &queue, u64 value);
  void retire(Retired object);
  /// Let go of what the GPU has finished with.
  void collect();
  /// See Device::read().
  bool read(Readback readback, std::vector<std::byte> &out);
  /// Memory for this many bytes from the GPU, or none.
  PendingRead start_read(u64 size);
  Result<void> wait_idle();
  /// Forget temporaries that recent frames did not need.
  void trim_temporaries();

  // Pipelines.
  void open_library();
  Result<void> save_library();
  void compile(PipelineBuild &build);
  Result<Pipeline> add_pipeline(std::shared_ptr<PipelineBuild> build);
  Result<void> replace_pipeline(Pipeline pipeline, std::shared_ptr<PipelineBuild> build);
  std::shared_ptr<PipelineBuild> pipeline(Pipeline pipeline);

  TextureObject &texture(Texture handle) const
  {
    auto *object = textures.find(handle);
    require(object, "This texture was destroyed or never existed");
    return *object;
  }

  BufferObject &buffer(Buffer handle) const
  {
    auto *object = buffers.find(handle);
    require(object, "This buffer was destroyed or never existed");
    return *object;
  }
};

/// A swap chain as the Frame sees it.
struct Presenter {
  virtual ~Presenter() = default;
  virtual Result<void> present() = 0;
  virtual Texture current() const = 0;
  /// What else is read while presenting.
  virtual std::span<const Texture> overlays() = 0;
};

struct PassState {
  FrameState *frame = nullptr;
  std::string name;
  QueueKind queue = graphics_queue;
  ID3D12GraphicsCommandList6 *list = nullptr;
  u64 batch = 0;
  bool ended = false;
  /// The bound pipeline works, so draws and dispatches may go ahead.
  bool ready = false;
  RayPipelineObject *rays = nullptr;
  WorkGraphObject *graph = nullptr;
  bool timed = false;
  u32 timing = 0;
  i64 started = 0;
  f64 cpu_ms = 0;
  /// Recorded when the pass ends.
  std::vector<D3D12_RESOURCE_BARRIER> after;

  struct Resolve {
    ID3D12Resource *source;
    u32 source_index;
    ID3D12Resource *destination;
    DXGI_FORMAT format;
  };

  std::vector<Resolve> resolves;
  /// Memory of the frame set aside for this pass, so that threads rarely meet.
  FrameMemory local;

  bool recording() const
  {
    return list && !ended;
  }

  /// Become the next pass.
  void begin(FrameState &owner, std::string_view text, QueueKind where);
  void finish();
};

struct Batch {
  QueueKind queue = graphics_queue;
  u64 number = 0;
  /// Value of the other queue to wait for.
  u64 wait = 0;
  std::vector<PassState *> passes;
};

/// A frame that is being made. Each slot keeps its own, with all lists at the sizes that they once grew to, so that
/// frames like those before them need nothing from the heap.
struct FrameState {
  DeviceState &device;
  FrameSlot &slot;
  /// The first ones belong to this frame, and the others wait for a longer one.
  std::vector<std::unique_ptr<PassState>> passes;
  std::size_t pass_count = 0;
  std::vector<Batch> batches;
  std::size_t batch_count = 0;
  /// The batch of each queue that still takes passes.
  u32 open[queue_count]{no_place, no_place};
  /// What each queue has already waited for on the other one.
  u64 waited[queue_count]{};
  std::vector<Presenter *> presents;
  std::vector<Texture> temporaries;
  /// What the pass that is being made uses.
  std::vector<TextureObject *> used_textures;
  std::vector<BufferObject *> used_buffers;
  /// Only for the length of a call.
  std::vector<D3D12_RESOURCE_BARRIER> barriers;
  std::vector<TextureObject *> fixes;
  std::vector<ID3D12CommandList *> submitted;

  /// Forget the last frame, but not the memory.
  void begin();

  std::span<const std::unique_ptr<PassState>> made() const
  {
    return {passes.data(), pass_count};
  }

  PassState &create_pass(std::string_view name, QueueKind queue);
  void need(TextureObject &texture, const TextureRange &range, D3D12_RESOURCE_STATES state);
  void need(BufferObject &buffer, D3D12_RESOURCE_STATES state);
  void need(std::span<const Use> uses, QueueKind queue);
  /// Start over when a pass cannot be made after all.
  void forget_uses();
  /// Work out the order and the barriers for everything that was needed, put the pass in a batch and start recording.
  PassState &place(std::string_view name, QueueKind queue, bool timed = true);
  void put_in_batch(PassState &pass, u64 wait);
  /// Begin a render pass in as many pieces as there is room for.
  void render(const RenderPassDesc &desc, std::span<PassState *> out);
  Result<Texture> temporary(const TextureDesc &desc);
  void release(Texture texture);
  FrameMemory allocate(std::size_t size, std::size_t alignment);
  /// The resource behind memory of this frame, and where in it.
  std::pair<ID3D12Resource *, u64> locate(const FrameMemory &memory);
  Result<void> submit();
};

bool is_writing(D3D12_RESOURCE_STATES state);

inline i64 time_ticks()
{
  LARGE_INTEGER now;
  QueryPerformanceCounter(&now);
  return now.QuadPart;
}

/// Block until a pipeline is ready or has failed.
PipelineStatus wait_for_build(const PipelineBuild &build);
Result<void> create_mip_pipelines(Device &device);

} // namespace dazzle::detail
