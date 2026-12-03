# Stage 1 scope and engineering boundaries

## Current native entry points

`NativeBridge.nativeGetBuildInfo()` confirms that the C++ library was loaded.

`NativeBridge.nativeGetVulkanDeviceInfo()` creates a Vulkan instance and enumerates physical devices if the Android Vulkan loader/driver permits it. It does not create a window surface or render frames.

`NativeBridge.nativeSelfTest()` checks that the native library was built for a 64-bit pointer width. It is not an emulator correctness test.

## Current Android behavior

The game picker obtains a persistent read URI when the document provider supports it. The app saves the URI, display name, size and import timestamp in private SharedPreferences. The `Rescan` action tests whether saved URI references can still be opened. It does not parse the XISO/XBE format.

## Required before a game can be called playable

- Xbox executable loader and image mapping.
- Correct x86 instruction semantics and CPU state.
- Xbox kernel exports/services expected by the title.
- NV2A command processor and Direct3D Xbox state translation.
- Xbox sound hardware/API behavior.
- Accurate timing, synchronization and per-title compatibility tests.

A file appearing in the library is not a compatibility result.
