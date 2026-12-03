# OGX Mobile — Stage 2C: Texture Resources and Shader/Pipeline Cache

Stage 2C extends the Stage 2B offscreen renderer with a real sampled RGBA8 diagnostic texture, bounded OpenGL texture residency, Vulkan texture upload/descriptors, and driver-specific persistent shader/pipeline caches.

This is still a graphics-foundation milestone. It does **not** implement the Xbox NV2A GPU, Direct3D 8 translation, XBE execution, or Xbox game compatibility.

## Implemented in this stage

### Shared infrastructure

- `graphics/common/DiskCache.*`: bounded file reading, FNV-1a 64-bit key generation, app-private cache directory creation, and atomic file replacement.
- `graphics/common/TestTexture.h`: deterministic RGBA8 checker texture used by the renderer diagnostic.
- The cache base path is provided from Java using `Context.getCacheDir()` and passed to native code through JNI.

### OpenGL ES backend

- A driver-keyed program binary cache is used when the driver reports at least one program binary format.
- Cache keys include vertex/fragment shader source and GL vendor/renderer/version identity.
- A cached program is accepted only after `glProgramBinary` and `GL_LINK_STATUS` succeed; otherwise it is discarded and GLSL is compiled again.
- The RGBA8 texture manager validates dimensions/byte count, tracks estimated resident bytes, reuses matching entries, and evicts least-recently-used textures when its 8 MiB budget is exceeded.
- The diagnostic triangle samples the uploaded checker texture.

### Vulkan backend

- `VkPipelineCache` is loaded/saved in the application cache directory.
- Cache blobs are accepted only when vendor ID, device ID, driver version, and `pipelineCacheUUID` match. If the Vulkan driver still rejects the cache data, a clean cache is created.
- The diagnostic texture is uploaded through a host-visible staging buffer to an optimal-tiled `VK_FORMAT_R8G8B8A8_UNORM` image.
- The upload records explicit image layout/access transitions, creates an image view and sampler, and binds it using a combined-image-sampler descriptor set.
- The fragment shader samples that descriptor. Linear filtering is selected only when the format advertises support; otherwise nearest filtering is used.
- The diagnostic texture is limited by an 8 MiB asset-payload budget. Current Vulkan implementation manages the single diagnostic asset; a general multi-texture LRU allocator is future work.

## Cache safety

- Cache files live in the application's private cache directory and can be deleted by Android at any time.
- Cache files are optimization data only. Cache read/validation failure must not be treated as a fatal emulator error; GL falls back to source compilation and Vulkan creates an empty pipeline cache.
- Cache writes use temporary files followed by atomic rename.
- GL program binaries are device/driver specific. Vulkan cache blobs are validated against the physical-device identifiers and cache UUID.

## Current validation and limitations

Host-side `DiskCache.cpp` compilation and a write/read smoke test are part of the Stage 2C checks. Android C++ renderer compilation, GLSL/SPIR-V compilation, Vulkan validation-layer execution, GLES device execution, and APK installation still require an Android SDK/NDK build environment and real devices.

No FPS claim is made from this diagnostic. The renderer draws one diagnostic triangle and one small texture; it does not yet model the resource pressure of a full Xbox game.

## Build

From the `OGXMobile` project root:

```bash
./gradlew assembleDebug
```

Required toolchain settings are retained from the previous stage in `app/build.gradle`. The renderer targets `arm64-v8a` and Android API 29+.
