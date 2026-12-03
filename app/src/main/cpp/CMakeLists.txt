cmake_minimum_required(VERSION 3.22.1)
project(ogx_native LANGUAGES CXX)

# Portable host tests validate Stage 2D policy modules and Stage 3A-4E CPU/XBE/XDVDFS/kernel/virtual-memory subsets
# without Android headers, NDK or GPU drivers.
option(OGX_BUILD_HOST_TESTS "Build portable OGX Stage 2D and Stage 3A-4E tests" OFF)
if(OGX_BUILD_HOST_TESTS)
    enable_testing()
    option(OGX_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer for host tests" OFF)
    if(OGX_ENABLE_SANITIZERS)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
            add_link_options(-fsanitize=address,undefined)
        else()
            message(FATAL_ERROR "OGX_ENABLE_SANITIZERS requires GCC or Clang")
        endif()
    endif()

    # Compile the shared interpreter once. The earlier per-suite source lists recompiled
    # the same large CPU core for every test target, causing long builds and memory spikes.
    add_library(ogx_host_cpu_core STATIC
        emulator/cpu/x86/GuestMemory.cpp
        emulator/cpu/x86/X87Fpu.cpp
        emulator/cpu/x86/Binary80.cpp
        emulator/cpu/x86/Binary32.cpp
        emulator/cpu/x86/FxState.cpp
        emulator/cpu/x86/X86Interpreter.cpp
        emulator/cpu/x86/Arm64Jit.cpp
    )
    target_include_directories(ogx_host_cpu_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_features(ogx_host_cpu_core PUBLIC cxx_std_20)
    target_compile_options(ogx_host_cpu_core PRIVATE -Wall -Wextra -Wpedantic -Werror)

    # Xbox loader/runtime modules are shared by the Stage 4A-4E test executables.
    add_library(ogx_host_xbox_core STATIC
        emulator/xbox/XbeLoader.cpp
        emulator/xbox/KernelHle.cpp
        emulator/xbox/GuestMemoryAllocator.cpp
        emulator/xbox/GuestThreadScheduler.cpp
        emulator/xbox/KernelDispatcher.cpp
        emulator/xbox/GuestPaging.cpp
        emulator/xbox/GuestExceptionDispatcher.cpp
        emulator/xbox/XbeExecutionSession.cpp
        emulator/xbox/DiscImage.cpp
    )
    target_include_directories(ogx_host_xbox_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_features(ogx_host_xbox_core PUBLIC cxx_std_20)
    target_compile_options(ogx_host_xbox_core PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_link_libraries(ogx_host_xbox_core PUBLIC ogx_host_cpu_core)

    function(ogx_add_cpu_test target_name test_name test_source)
        add_executable(${target_name} ${test_source})
        target_include_directories(${target_name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
        target_compile_features(${target_name} PRIVATE cxx_std_20)
        target_compile_options(${target_name} PRIVATE -Wall -Wextra -Wpedantic -Werror)
        target_link_libraries(${target_name} PRIVATE ogx_host_cpu_core)
        add_test(NAME ${test_name} COMMAND ${target_name})
    endfunction()

    function(ogx_add_xbox_test target_name test_name test_source)
        add_executable(${target_name} ${test_source})
        target_include_directories(${target_name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
        target_compile_features(${target_name} PRIVATE cxx_std_20)
        target_compile_options(${target_name} PRIVATE -Wall -Wextra -Wpedantic -Werror)
        target_link_libraries(${target_name} PRIVATE ogx_host_xbox_core)
        add_test(NAME ${test_name} COMMAND ${target_name})
    endfunction()

    add_executable(ogx_stage2d_tests
        graphics/performance/PerformanceController.cpp
        graphics/streaming/TextureUploadQueue.cpp
        tests/stage2d_performance_test.cpp
    )
    target_compile_features(ogx_stage2d_tests PRIVATE cxx_std_20)
    target_compile_options(ogx_stage2d_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME ogx_stage2d_performance COMMAND ogx_stage2d_tests)

    ogx_add_cpu_test(ogx_stage3a_cpu_tests ogx_stage3a_x86_cpu tests/stage3a_cpu_test.cpp)
    ogx_add_cpu_test(ogx_stage3b_cpu_tests ogx_stage3b_x86_extended_integer tests/stage3b_cpu_test.cpp)
    ogx_add_cpu_test(ogx_stage3c_cpu_tests ogx_stage3c_x86_strings_rep tests/stage3c_cpu_test.cpp)
    ogx_add_cpu_test(ogx_stage3d_cpu_tests ogx_stage3d_x86_bit_conditional tests/stage3d_cpu_test.cpp)
    ogx_add_cpu_test(ogx_stage3e_x87_tests ogx_stage3e_x87_fpu tests/stage3e_x87_test.cpp)
    ogx_add_cpu_test(ogx_stage3f_x87_precision_tests ogx_stage3f_x87_precision_exceptions tests/stage3f_x87_precision_test.cpp)
    ogx_add_cpu_test(ogx_stage3g_binary80_state_tests ogx_stage3g_binary80_state tests/stage3g_binary80_state_test.cpp)
    ogx_add_cpu_test(ogx_stage3h_binary80_arithmetic_tests ogx_stage3h_binary80_arithmetic tests/stage3h_binary80_arithmetic_test.cpp)
    ogx_add_cpu_test(ogx_stage3i_binary80_mul_div_tests ogx_stage3i_binary80_mul_div tests/stage3i_binary80_mul_div_test.cpp)
    ogx_add_cpu_test(ogx_stage3j_arm64_jit_tests ogx_stage3j_arm64_jit tests/stage3j_arm64_jit_test.cpp)
    ogx_add_cpu_test(ogx_stage3k_arm64_jit_expansion_tests ogx_stage3k_arm64_jit_expansion tests/stage3k_arm64_jit_expansion_test.cpp)
    ogx_add_cpu_test(ogx_stage3l_simd_tests ogx_stage3l_simd tests/stage3l_simd_test.cpp)
    ogx_add_cpu_test(ogx_stage3m_sse_float_tests ogx_stage3m_sse_float tests/stage3m_sse_float_test.cpp)
    ogx_add_cpu_test(ogx_stage3n_fxsave_tests ogx_stage3n_fxsave_context tests/stage3n_fxsave_test.cpp)

    ogx_add_xbox_test(ogx_stage4a_xbe_loader_tests ogx_stage4a_xbe_loader tests/stage4a_xbe_loader_test.cpp)
    ogx_add_xbox_test(ogx_stage4b_kernel_hle_tests ogx_stage4b_kernel_hle tests/stage4b_kernel_hle_test.cpp)
    ogx_add_xbox_test(ogx_stage4c_xdvdfs_tests ogx_stage4c_xdvdfs tests/stage4c_xdvdfs_test.cpp)
    ogx_add_xbox_test(ogx_stage4d_guest_memory_scheduler_tests ogx_stage4d_guest_memory_scheduler tests/stage4d_guest_memory_scheduler_test.cpp)
    ogx_add_xbox_test(ogx_stage4e_kernel_dispatcher_paging_tests ogx_stage4e_kernel_dispatcher_paging tests/stage4e_dispatcher_paging_thread_test.cpp)
    set_tests_properties(ogx_stage4e_kernel_dispatcher_paging PROPERTIES TIMEOUT 20)
    return()
endif()

add_library(ogx_native SHARED
    native_bridge.cpp
    graphics/common/DiskCache.cpp
    graphics/performance/PerformanceController.cpp
    graphics/streaming/TextureUploadQueue.cpp
    graphics/opengl/OpenGLESRenderer.cpp
    graphics/opengl/OpenGLTextureManager.cpp
    graphics/vulkan/VulkanRenderer.cpp
    emulator/cpu/x86/GuestMemory.cpp
    emulator/cpu/x86/X87Fpu.cpp
    emulator/cpu/x86/Binary80.cpp
    emulator/cpu/x86/Binary32.cpp
    emulator/cpu/x86/FxState.cpp
    emulator/cpu/x86/X86Interpreter.cpp
    emulator/cpu/x86/Arm64Jit.cpp
    emulator/xbox/XbeLoader.cpp
    emulator/xbox/KernelHle.cpp
    emulator/xbox/GuestMemoryAllocator.cpp
    emulator/xbox/GuestThreadScheduler.cpp
    emulator/xbox/KernelDispatcher.cpp
    emulator/xbox/GuestPaging.cpp
    emulator/xbox/GuestExceptionDispatcher.cpp
    emulator/xbox/XbeExecutionSession.cpp
    emulator/xbox/DiscImage.cpp
)

target_compile_features(ogx_native PRIVATE cxx_std_20)
target_compile_definitions(ogx_native PRIVATE VK_USE_PLATFORM_ANDROID_KHR)
target_compile_options(ogx_native PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Werror=return-type
)

find_library(log-lib log REQUIRED)
find_library(android-lib android REQUIRED)
find_library(egl-lib EGL REQUIRED)
find_library(gles3-lib GLESv3 REQUIRED)
find_library(vulkan-lib vulkan REQUIRED)

target_link_libraries(ogx_native
    ${log-lib}
    ${android-lib}
    ${egl-lib}
    ${gles3-lib}
    ${vulkan-lib}
)
