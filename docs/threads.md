# Threads

Dazzle is made for programs where simulation, drawing, input and networking never wait for each other.

| Thread | Does | Dazzle's part |
| --- | --- | --- |
| Window | Handles messages, collects events with their time | Started by `Window::create()` |
| Simulation | Fixed steps, publishes a snapshot of each | None |
| Rendering | Takes events, blends the newest two snapshots, makes a `Frame` | `Device`, `Frame`, `Swapchain` |
| Workers | Record passes, compile pipelines, load files | `Workers`, which the program supplies |

A snapshot is an immutable copy of what there is to draw. The renderer may skip some, and may show one twice. Things
that happen only once, such as an explosion, must not travel in snapshots: give them a queue of their own.

Read the mouse on the rendering thread for looking around, right after `Swapchain::wait()`. It then reaches the screen
without waiting for a simulation step.

## Who may call what

- `Window`: everything from any thread.
- `Device`: everything from any thread, except `begin_frame()` and `submit()`, which belong to the thread of the frame.
- `Frame`: one thread. `allocate()`, `uniforms()` and `structured()` may be called from any.
- A pass: one thread at a time. Different passes at once from different threads.
- `Swapchain`: the thread of the frame.

Do not destroy an object while another thread passes it to a function. Destroying one that the GPU still uses is fine.

## Sharing workers

```cpp
dazzle::ThreadPool threads;
auto device = dazzle::Device::create({.workers = threads.workers()});
```

A program with a job system fills in `Workers` instead: one function that runs a job soon. Jobs of Dazzle never wait for
other jobs.
