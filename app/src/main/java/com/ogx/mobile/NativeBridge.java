package com.ogx.mobile;

import android.content.res.AssetManager;
import android.view.Surface;

/** JNI entry points for the OGX native runtime and diagnostic renderers. */
public final class NativeBridge {
    private static boolean loaded;

    static {
        try {
            System.loadLibrary("ogx_native");
            loaded = true;
        } catch (UnsatisfiedLinkError error) {
            loaded = false;
        }
    }

    private NativeBridge() { }

    public static boolean isLoaded() {
        return loaded;
    }

    public static String getBuildInfo() {
        if (!loaded) return "Native library is not loaded. Check the ARM64 build and APK packaging.";
        try {
            return nativeGetBuildInfo();
        } catch (UnsatisfiedLinkError error) {
            return "Native build information is unavailable: " + error.getMessage();
        }
    }

    public static String getCpuCoreInfo() {
        if (!loaded) return "CPU core information unavailable because the native library did not load.";
        try {
            return nativeGetCpuCoreInfo();
        } catch (UnsatisfiedLinkError error) {
            return "CPU core information is unavailable: " + error.getMessage();
        }
    }

    public static String runCpuCoreSelfTest() {
        if (!loaded) return "FAIL | Native library is not loaded.";
        try {
            return nativeRunCpuCoreSelfTest();
        } catch (UnsatisfiedLinkError error) {
            return "FAIL | CPU self-test entry point is unavailable: " + error.getMessage();
        }
    }

    public static String runCpuExtendedSelfTest() {
        if (!loaded) return "FAIL | Native library is not loaded.";
        try {
            return nativeRunCpuExtendedSelfTest();
        } catch (UnsatisfiedLinkError error) {
            return "FAIL | Extended CPU self-test entry point is unavailable: " + error.getMessage();
        }
    }

    public static String runCpuStringSelfTest() {
        if (!loaded) return "FAIL | Native library is not loaded.";
        try {
            return nativeRunCpuStringSelfTest();
        } catch (UnsatisfiedLinkError error) {
            return "FAIL | String CPU self-test entry point is unavailable: " + error.getMessage();
        }
    }

    public static String runCpuBitOpsSelfTest() {
        if (!loaded) return "FAIL | Native library is not loaded.";
        try {
            return nativeRunCpuBitOpsSelfTest();
        } catch (UnsatisfiedLinkError error) {
            return "FAIL | Stage 3D CPU self-test entry point is unavailable: " + error.getMessage();
        }
    }

    public static String runCpuX87SelfTest() {
        if (!loaded) return "FAIL | Native library is not loaded.";
        try {
            return nativeRunCpuX87SelfTest();
        } catch (UnsatisfiedLinkError error) {
            return "FAIL | x87 self-test entry point is unavailable: " + error.getMessage();
        }
    }

    public static String runCpuX87PrecisionSelfTest() {
        if (!loaded) return "FAIL | Native library is not loaded.";
        try {
            return nativeRunCpuX87PrecisionSelfTest();
        } catch (UnsatisfiedLinkError error) {
            return "FAIL | x87 precision self-test entry point is unavailable: " + error.getMessage();
        }
    }


    public static String runStage3JSelfTest() {
        if (!loaded) return "FAIL | Native library is not loaded.";
        try {
            return nativeRunStage3JSelfTest();
        } catch (UnsatisfiedLinkError error) {
            return "FAIL | Stage 3J self-test entry point is unavailable: " + error.getMessage();
        }
    }

    public static String runStage3KSelfTest() {
        if (!loaded) return "FAIL | Native library is not loaded.";
        try {
            return nativeRunStage3KSelfTest();
        } catch (UnsatisfiedLinkError error) {
            return "FAIL | Stage 3K self-test entry point is unavailable: " + error.getMessage();
        }
    }

    public static String runStage3LSimdSelfTest() {
        if (!loaded) return "FAIL | Native library is not loaded.";
        try {
            return nativeRunStage3LSimdSelfTest();
        } catch (UnsatisfiedLinkError error) {
            return "FAIL | Stage 3L SIMD self-test entry point is unavailable: " + error.getMessage();
        }
    }

    public static String runStage3MSseFloatSelfTest() {
        if (!loaded) return "FAIL | Native library is not loaded.";
        try {
            return nativeRunStage3MSseFloatSelfTest();
        } catch (UnsatisfiedLinkError error) {
            return "FAIL | Stage 3M SSE self-test entry point is unavailable: " + error.getMessage();
        }
    }

    public static String runStage3NSimdStateSelfTest() {
        if (!loaded) return "FAIL | Native library is not loaded.";
        try {
            return nativeRunStage3NSimdStateSelfTest();
        } catch (UnsatisfiedLinkError error) {
            return "FAIL | Stage 3N self-test entry point is unavailable: " + error.getMessage();
        }
    }

    public static String inspectXbe(byte[] contents) {
        if (!loaded) return "FAIL | Native library is not loaded.";
        if (contents == null || contents.length == 0) return "FAIL | XBE file is empty.";
        try {
            return nativeInspectXbe(contents);
        } catch (UnsatisfiedLinkError error) {
            return "FAIL | XBE inspection entry point is unavailable: " + error.getMessage();
        }
    }

    /** Mounts a seekable Android document descriptor as a read-only XDVDFS image. */
    public static String inspectDiscImage(int fileDescriptor) {
        if (!loaded) return "FAIL | Native library is not loaded.";
        if (fileDescriptor < 0) return "FAIL | Invalid document file descriptor.";
        try {
            return nativeInspectDiscImage(fileDescriptor);
        } catch (UnsatisfiedLinkError error) {
            return "FAIL | ISO/XISO mount entry point is unavailable: " + error.getMessage();
        }
    }

    /** Runs a bounded interpreter bootstrap of root default.xbe. This is not gameplay. */
    public static String tryDiscXbeBootstrap(int fileDescriptor) {
        if (!loaded) return "FAIL | Native library is not loaded.";
        if (fileDescriptor < 0) return "FAIL | Invalid document file descriptor.";
        try {
            return nativeTryDiscXbeBootstrap(fileDescriptor);
        } catch (UnsatisfiedLinkError error) {
            return "FAIL | XBE bootstrap entry point is unavailable: " + error.getMessage();
        }
    }

    public static String runStage4AXbeSelfTest() {
        if (!loaded) return "FAIL | Native library is not loaded.";
        try {
            return nativeRunStage4AXbeSelfTest();
        } catch (UnsatisfiedLinkError error) {
            return "FAIL | Stage 4A XBE self-test entry point is unavailable: " + error.getMessage();
        }
    }

    public static String runStage4BKernelHleSelfTest() {
        if (!loaded) return "FAIL | Native library is not loaded.";
        try {
            return nativeRunStage4BKernelHleSelfTest();
        } catch (UnsatisfiedLinkError error) {
            return "FAIL | Stage 4B kernel HLE self-test entry point is unavailable: " + error.getMessage();
        }
    }

    public static String runStage4BXbeSessionSelfTest() {
        if (!loaded) return "FAIL | Native library is not loaded.";
        try {
            return nativeRunStage4BXbeSessionSelfTest();
        } catch (UnsatisfiedLinkError error) {
            return "FAIL | Stage 4B XBE session self-test entry point is unavailable: " + error.getMessage();
        }
    }

    public static String runStage4DGuestMemorySchedulerSelfTest() {
        if (!loaded) return "FAIL | Native library is not loaded.";
        try {
            return nativeRunStage4DGuestMemorySchedulerSelfTest();
        } catch (UnsatisfiedLinkError error) {
            return "FAIL | Stage 4D guest-memory/scheduler self-test entry point is unavailable: " + error.getMessage();
        }
    }

    public static String runStage4ESystemSelfTest() {
        if (!loaded) return "FAIL | Native library is not loaded.";
        try {
            return nativeRunStage4ESystemSelfTest();
        } catch (UnsatisfiedLinkError error) {
            return "FAIL | Stage 4E dispatcher/thread/paging self-test entry point is unavailable: " + error.getMessage();
        }
    }

    public static String getVulkanDeviceInfo() {
        if (!loaded) return "Vulkan query unavailable because the native library did not load.";
        try {
            return nativeGetVulkanDeviceInfo();
        } catch (UnsatisfiedLinkError error) {
            return "Vulkan query failed: " + error.getMessage();
        }
    }

    public static boolean runSelfTest() {
        if (!loaded) return false;
        try {
            return nativeSelfTest() == 1;
        } catch (UnsatisfiedLinkError error) {
            return false;
        }
    }

    public static String startRenderer(Surface surface, AssetManager assets,
                                       String backend, int fpsLimit,
                                       int internalWidth, int internalHeight, String cacheDirectory,
                                       boolean dynamicResolutionEnabled, long gpuMemoryBudgetBytes) {
        if (!loaded) return "ERROR | Native library is not loaded.";
        try {
            return nativeStartRenderer(surface, assets, backend, fpsLimit,
                    internalWidth, internalHeight, cacheDirectory,
                    dynamicResolutionEnabled, gpuMemoryBudgetBytes);
        } catch (UnsatisfiedLinkError error) {
            return "ERROR | Native renderer entry point is unavailable: " + error.getMessage();
        }
    }

    public static void stopRenderer() {
        if (!loaded) return;
        try {
            nativeStopRenderer();
        } catch (UnsatisfiedLinkError ignored) {
            // The app can still return to the dashboard if the native library is incomplete.
        }
    }

    public static String getRendererStatus() {
        if (!loaded) return "ERROR | Native library is not loaded.";
        try {
            return nativeGetRendererStatus();
        } catch (UnsatisfiedLinkError error) {
            return "ERROR | Renderer status is unavailable: " + error.getMessage();
        }
    }

    private static native String nativeGetBuildInfo();
    private static native String nativeGetVulkanDeviceInfo();
    private static native String nativeGetCpuCoreInfo();
    private static native String nativeRunCpuCoreSelfTest();
    private static native String nativeRunCpuExtendedSelfTest();
    private static native String nativeRunCpuStringSelfTest();
    private static native String nativeRunCpuBitOpsSelfTest();
    private static native String nativeRunCpuX87SelfTest();
    private static native String nativeRunCpuX87PrecisionSelfTest();
    private static native String nativeRunStage3JSelfTest();
    private static native String nativeRunStage3KSelfTest();
    private static native String nativeRunStage3LSimdSelfTest();
    private static native String nativeRunStage3MSseFloatSelfTest();
    private static native String nativeRunStage3NSimdStateSelfTest();
    private static native String nativeRunStage4AXbeSelfTest();
    private static native String nativeRunStage4BKernelHleSelfTest();
    private static native String nativeRunStage4BXbeSessionSelfTest();
    private static native String nativeRunStage4DGuestMemorySchedulerSelfTest();
    private static native String nativeRunStage4ESystemSelfTest();
    private static native String nativeInspectXbe(byte[] contents);
    private static native String nativeInspectDiscImage(int fileDescriptor);
    private static native String nativeTryDiscXbeBootstrap(int fileDescriptor);
    private static native int nativeSelfTest();
    private static native String nativeStartRenderer(
            Surface surface, AssetManager assets, String backend, int fpsLimit,
            int internalWidth, int internalHeight, String cacheDirectory,
            boolean dynamicResolutionEnabled, long gpuMemoryBudgetBytes);
    private static native void nativeStopRenderer();
    private static native String nativeGetRendererStatus();
}
