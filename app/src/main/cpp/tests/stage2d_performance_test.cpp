#include "../graphics/performance/PerformanceController.h"
#include "../graphics/streaming/TextureUploadQueue.h"

#include <cstdlib>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <vector>

#define CHECK(condition) do { \
    if (!(condition)) { \
        std::cerr << "CHECK failed at line " << __LINE__ << ": " #condition << std::endl; \
        return EXIT_FAILURE; \
    } \
} while (false)

int main() {
    using ogx::graphics::performance::AdaptiveResolutionController;
    using ogx::graphics::performance::GpuMemoryBudget;
    using ogx::graphics::streaming::TextureUploadQueue;
    using ogx::graphics::streaming::TextureUploadRequest;

    GpuMemoryBudget budget(64U * 1024U * 1024U);
    CHECK(budget.Reserve("render-target", 24U * 1024U * 1024U));
    CHECK(budget.Reserve("render-target", 16U * 1024U * 1024U));
    CHECK(budget.UsedBytes() == 16U * 1024U * 1024U);
    CHECK(!budget.Reserve("oversized", 65U * 1024U * 1024U));
    CHECK(budget.AllocationCount() == 1U);
    budget.Release("render-target");
    CHECK(budget.UsedBytes() == 0U);

    AdaptiveResolutionController drs(1920, 1080, 30, true, 96U * 1024U * 1024U);
    CHECK(drs.Width() == 1920 && drs.Height() == 1080);
    for (int i = 0; i < 50; ++i) drs.ObserveFrame(50.0);
    CHECK(drs.Scale() < 1.0f);
    CHECK(drs.Width() < 1920 && drs.Height() < 1080);
    const float lowerScale = drs.Scale();
    for (int i = 0; i < 160; ++i) drs.ObserveFrame(8.0);
    CHECK(drs.Scale() > lowerScale);
    CHECK(drs.Width() <= 1920 && drs.Height() <= 1080);

    AdaptiveResolutionController budgetLimited(3840, 2160, 30, false,
            16U * 1024U * 1024U);
    CHECK(budgetLimited.EstimatedTargetBytes() <= 16U * 1024U * 1024U);

    TextureUploadQueue queue(128U);
    TextureUploadRequest request;
    request.key = 17U;
    request.width = 4U;
    request.height = 4U;
    request.rgba8.resize(64U, 255U);
    CHECK(queue.Enqueue(std::move(request)));
    CHECK(queue.PendingCount() == 1U && queue.QueuedBytes() == 64U);
    TextureUploadRequest tooLarge;
    tooLarge.width = 8U;
    tooLarge.height = 8U;
    tooLarge.rgba8.resize(256U);
    CHECK(!queue.Enqueue(std::move(tooLarge)));
    TextureUploadRequest popped;
    CHECK(queue.TryPop(&popped));
    CHECK(popped.key == 17U && popped.rgba8.size() == 64U);
    CHECK(queue.PendingCount() == 0U && queue.QueuedBytes() == 0U);

    std::cout << "Stage 2D tests passed: allocation accounting, adaptive scale, budget floor, upload back-pressure.\n";
    return 0;
}
