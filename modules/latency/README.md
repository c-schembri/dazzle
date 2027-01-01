# Less delay between input and picture

`LatencyReducer` uses AMD Radeon Anti-Lag 2 or NVIDIA Reflex, whichever the card has. The driver then lets each frame
start just early enough, so that none waits in a queue. Other cards draw as before.

```cpp
LatencyReducer latency(*device);
auto swapchain = Swapchain::create(*device, window->native_handle(), {.hooks = {latency.hook()}});

// For each frame:
swapchain->wait();
latency.wait();
// Read input, move the world, and draw.
```

- `method()` says what the card has, for a menu of options.
- `LatencyOptions::maximum_fps` lets the driver limit the frames too. Anti-Lag 2 does so only while the window is in
  front, and begins after a few hundred frames. Use `FrameLimiter` where a limit must always hold.
- With pictures in between from a [frame generator](../fsr/README.md), put its hook before this one.

Anti-Lag 2 was tried on an RX 9070 XT, where its limit held. Nobody measured the delay itself. Reflex has never run,
because no Nvidia card was at hand.
