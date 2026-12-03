# OGX Mobile — Stage 2B: Offscreen Render Targets and Internal Resolution

Stage 2B replaces the previous direct-to-surface diagnostic draw path with an offscreen rendering path in both native backends. This is still a graphics-foundation milestone, not Xbox GPU emulation.

## What changed

### Shared configuration

- `RendererConfig` now carries `internalWidth` and `internalHeight` in addition to the frame cap.
- The Java settings screen passes the selected resolution through `RenderTestActivity`, `NativeBridge`, JNI and the native renderer.
- Presets: 924×520, 960×540, 1280×720, 1600×900, 1920×1080, 2560×1440 and 3840×2160.
- Requested dimensions are validated and limited to GPU-reported capabilities. The renderer reports the actual target dimensions it created.

### OpenGL ES 3.x

1. Query `GL_MAX_TEXTURE_SIZE`.
2. Allocate an `GL_RGBA8` texture at the selected internal dimensions.
3. Attach it to a framebuffer and check `glCheckFramebufferStatus`.
4. Draw the diagnostic scene into that framebuffer.
5. Clear the Android default framebuffer, then use `glBlitFramebuffer` with linear filtering to scale into a centered 16:9 viewport.
6. Present using EGL.

### Vulkan

1. Query surface capabilities and require `VK_IMAGE_USAGE_TRANSFER_DST_BIT` for swapchain images.
2. Select the swapchain surface format and validate color-attachment/blit format features.
3. Allocate a device-local offscreen `VkImage` with color-attachment and transfer-source usage.
4. Create a view, framebuffer and render pass whose final image layout is `VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL`.
5. Render the scene at the internal dimensions.
6. Transition the acquired swapchain image to transfer-destination layout, clear it, blit the offscreen image into a centered 16:9 rectangle and transition the swapchain image to present layout.
7. Present using the existing acquire/submit/present synchronization path.

If the surface does not support transfer-destination swapchain images, or the format does not support the required blit operations, Vulkan reports a real initialization failure. Auto Detect then attempts OpenGL ES. An explicit Vulkan selection reports the failure to the test screen.

## Aspect ratio

All current presets are 16:9. On a phone whose landscape display is wider than 16:9, the renderer centers the image and leaves dark side bars. This avoids distorting geometry.

## What this does not do

- It does not implement Xbox NV2A or Direct3D command translation.
- It does not add FSR, temporal upscaling, anti-aliasing, texture filtering for Xbox games, or dynamic-resolution automation.
- It does not make the diagnostic triangle representative of game performance.
- It does not guarantee that 1440p or 4K targets can be allocated on entry-level GPUs. A GPU may impose dimension limits or reject an allocation due to memory pressure.
- Linear blitting is a basic spatial scale operation, not FSR.

## Android validation procedure

1. Build and install the debug APK.
2. Open Settings and run Native Graphics Test.
3. Select OpenGL ES and 520p; confirm the status displays the actual internal target and a visible triangle.
4. Repeat with 720p and 1080p; confirm the displayed target dimensions change.
5. On a capable GPU, test 1440p and 4K. If allocation is rejected, capture the native error; do not mark that resolution as supported on that device.
6. Repeat the same tests with Vulkan. Confirm Vulkan reports a successful internal target and surface dimensions.
7. Rotate/recreate the Surface and leave/re-enter the Activity several times to test resource cleanup.
8. Compare 520p and 1080p GPU load and frame pacing on the same device; record measured results rather than assuming one resolution is faster by a fixed amount.

## Build status

The source changes are packaged in this milestone. The current execution environment does not expose a configured Android SDK/NDK compiler or a physical Android device, so a successful APK build and runtime validation cannot be claimed here. Validate using the Android build prerequisites in the project README before proceeding to the next rendering milestone.
