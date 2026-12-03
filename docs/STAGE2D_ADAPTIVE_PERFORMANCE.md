# OGX Mobile — Stage 2D: Adaptive Performance Foundation

Stage 2D continues the Stage 2C project and adds bounded performance policies around both diagnostic renderers. It is still a graphics test, not an Xbox emulator.

## Added components

### Adaptive internal resolution

- `AdaptiveResolutionController` uses an exponential moving average of render-loop work time.
- The target is derived from the selected frame cap (for example, 33.3 ms at 30 FPS).
- If the rolling average is above 108% of target, scale steps down by 5 percentage points.
- If it stays below 78% of target, scale steps up by 5 percentage points.
- A 45-frame observation window and 75-frame cooldown prevent rapid oscillation.
- Scale is constrained to 50–100% of the selected base target; the effective dimensions are aligned down to eight pixels.
- OpenGL ES resizes its existing RGBA8 offscreen texture and checks framebuffer completeness.
- Vulkan waits for device idle, replaces only its offscreen image/memory/view/framebuffer, and leaves the swapchain, render pass and dynamic-viewport pipeline intact. If a resize fails, the previous target is restored and DRS is disabled.

The measured duration covers the render iteration through the backend's present/swap call. It is not a hardware GPU timestamp query and should not be interpreted as a precise GPU-only duration. Android presentation and driver scheduling can affect this measurement.

### Frame pacing

- Both renderers use a common steady-clock `FramePacer`.
- Supported limits remain 15, 20, 25, 30, 60 and 120 FPS internally; the current UI exposes the configured options already present in the graphics test.
- Long stalls reset the deadline rather than accumulating scheduling drift.
- Vulkan FIFO presentation can add display synchronization; frame cap and display refresh are not assumed to be identical.

### OGX-owned GPU allocation budget

- `GpuMemoryBudget` tracks named allocations made by OGX and prevents its tracked allocation total from exceeding the configured ceiling.
- OpenGL ES tracks its diagnostic sampled texture and offscreen RGBA8 target.
- Vulkan tracks the diagnostic texture allocation and the offscreen image allocation using `VkMemoryRequirements::size` when available.
- Initial internal resolution is reduced to fit the conservative budget estimate when possible.
- The Android UI derives a conservative application allocation ceiling from the app memory class, with an additional cap on low-RAM devices.

This is an OGX allocation policy, **not physical VRAM telemetry**. Integrated Mali/Adreno devices commonly share system memory, and this implementation does not claim to read all driver allocations or available GPU heap memory.

### Texture upload queue groundwork

- `TextureUploadQueue` is a thread-safe, byte-bounded CPU staging queue.
- It validates RGBA8 dimensions and byte counts.
- It rejects oversized requests and applies back-pressure when queued bytes exceed its configured limit.
- Both diagnostic texture setup paths route the sample texture through this queue before creating backend resources.

This is queue/back-pressure infrastructure only. It is not yet a background image decoder, asynchronous GPU uploader, mip streaming system, or Xbox game texture streaming implementation. Those require an asset source and lifetime policy that will be added with the game loader and GPU command translation stages.

### Device health monitor

The Java graphics test overlay reports Android available RAM and OS thermal status when the Android API exposes it. It does not report CPU temperature, exact GPU temperature, GPU utilization or exact VRAM use.

## Portable tests

Build and run the policy tests on a desktop host without Android or GPU headers:

```sh
cmake -S app/src/main/cpp -B build-stage2d -DOGX_BUILD_HOST_TESTS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-stage2d --parallel
ctest --test-dir build-stage2d --output-on-failure
```

Covered checks:

- Allocation reservation, replacement, rejection and release.
- Adaptive-resolution reduction under slow frame samples and recovery under fast samples.
- Initial render-target downscaling under a constrained allocation budget.
- Texture-upload queue byte validation and back-pressure.

The portable tests do not compile the Android JNI bridge, EGL/OpenGL renderer or Vulkan renderer.

## Android build and device validation

The APK still needs a separate Android build using the project's configured JDK, Android SDK, Android NDK and CMake versions. Vulkan and OpenGL ES need physical-device tests. Recommended test matrix:

1. OpenGL ES, DRS Off, 520p at 30 FPS.
2. OpenGL ES, DRS On, 1080p base at 30 FPS; observe resolution movement and framebuffer stability.
3. Vulkan, DRS Off, 520p at 30 FPS.
4. Vulkan, DRS On, 1080p base at 30 FPS; observe target replacement and restoration after a forced allocation failure if available.
5. Repeat with app pause/resume and surface recreation.
6. Run on a Mali device and an Adreno device; record driver/build identity with the logs.

No Android SDK/NDK or physical Android device is available in this build environment. Therefore the Stage 2D Android native library and APK have **not** been compiled or device-tested here. Only the portable Stage 2D CMake test target has been built and passed.

## Still not implemented

- Xbox CPU x86 interpreter/JIT.
- Xbox kernel compatibility and XBE execution.
- NV2A GPU emulation and Direct3D command translation.
- MCPX audio emulation.
- Xbox guest RAM map and game execution.

The project remains a native graphics/performance diagnostic foundation at Stage 2D.
