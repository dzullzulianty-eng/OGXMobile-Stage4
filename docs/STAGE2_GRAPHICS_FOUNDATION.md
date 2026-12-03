# OGX Mobile — Stage 2: Graphics Foundation

Stage 2 originally added native diagnostic renderers to the Stage 1 Android shell. Stage 2B supersedes its direct-to-surface rendering path with offscreen render targets. It is a graphics API/lifecycle milestone, **not an Xbox emulator milestone**.

## Implemented

- `IRenderer` contract shared by Vulkan and OpenGL ES renderers.
- Vulkan instance creation with Android surface extensions.
- Physical-device selection requiring `VK_KHR_swapchain` and one queue family supporting both graphics and presentation.
- Logical device, Android surface, swapchain, image views, render pass, framebuffers, shader modules and a graphics pipeline.
- A Vulkan diagnostic triangle generated with packaged SPIR-V shaders.
- OpenGL ES 3.x context and EGL window surface.
- A matching GLSL diagnostic triangle using `gl_VertexID`.
- Native render worker thread with explicit stop/join handling.
- Activity/Surface lifecycle integration, status reporting and a selectable 15–60 FPS test cap.
- Auto mode: try Vulkan first; if Vulkan initialization/presentation fails, attempt OpenGL ES.

## Not implemented in Stage 2

- Xbox NV2A GPU emulation.
- Xbox Direct3D 8 command translation.
- Xbox x86 CPU interpreter or JIT.
- Xbox kernel, XBE execution, MCPX audio emulation.
- Game render targets, game resolution scaling, 520p–4K internal resolution, FSR/upscaling, texture cache, anisotropic filtering or anti-aliasing for Xbox games.

The triangle is a diagnostic pattern proving that the native backend can create a presentation surface, compile/load shaders, submit GPU work, and present frames. It does not prove Xbox game compatibility or a particular game's 30 FPS performance.

## Test on Android

1. Build and install the debug APK.
2. Open **Settings** in OGX Mobile.
3. Choose **Auto Detect** and **30 FPS**.
4. Tap **Run Native Graphics Test**.
5. Confirm that a colored triangle is visible over a dark background.
6. Repeat with **Vulkan** and **OpenGL ES** explicitly selected.
7. Check the status line for the active backend, GPU/driver string and measured frame rate.
8. Use Android Back to return. Reopen the test and repeat to check that Surface creation/destruction does not crash.

If Vulkan is unsupported or the driver cannot present to the Android Surface, Auto Detect should attempt OpenGL ES. An explicit Vulkan selection reports the failure instead of silently changing backends.

## Build prerequisites

- JDK 17 or newer supported by the selected Android Gradle Plugin.
- Android SDK Platform 37 and Build-Tools 36.0.0.
- Android NDK `30.0.16248370`.
- CMake 3.22.1 or newer.
- A 64-bit ARM build target (`arm64-v8a`).

The Gradle Android shader integration compiles `app/src/main/shaders/triangle.vert` and `triangle.frag` to SPIR-V and packages the outputs under `assets/shaders/`. The native Vulkan renderer validates the SPIR-V magic word before shader-module creation.

```sh
./gradlew assembleDebug
```

Expected APK: `app/build/outputs/apk/debug/app-debug.apk`.

## Engineering caveats

- OpenGL ES 3.x and Vulkan are queried/created at runtime; an Android device can expose a Vulkan loader but fail instance, device, extension, surface, or swapchain creation.
- The initial Vulkan path intentionally selects a single queue family that supports both graphics and present operations. Devices that do not expose such a family use the OpenGL ES path in Auto mode. A multi-queue Vulkan implementation can be added after the single-queue path is validated.
- The Vulkan renderer uses one frame in flight at this stage. This is intentionally conservative for synchronization correctness, not a final high-throughput renderer design.
- Surface recreation triggers swapchain recreation when the driver reports `OUT_OF_DATE` or `SUBOPTIMAL`.
- The render FPS cap is a pacing target. It is not a guarantee of emulator game speed.
- This source package has not been built on a physical Android device in the current environment. Build and device verification are still required before calling this milestone release-tested.
