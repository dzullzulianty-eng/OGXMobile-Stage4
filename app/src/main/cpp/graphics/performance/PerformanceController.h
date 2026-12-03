#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>

namespace ogx::graphics::performance {

class FramePacer {
public:
    FramePacer(int fpsLimit, bool enabled);
    void Reset();
    void Pace();
    double TargetFrameMilliseconds() const;

private:
    using Clock = std::chrono::steady_clock;
    Clock::duration period_{};
    Clock::time_point deadline_{};
    bool enabled_ = true;
};

struct ResolutionDecision {
    bool changed = false;
    int width = 0;
    int height = 0;
    float scale = 1.0f;
    double averageFrameMilliseconds = 0.0;
};

class AdaptiveResolutionController {
public:
    AdaptiveResolutionController(int baseWidth, int baseHeight, int fpsLimit,
                                 bool enabled, size_t gpuBudgetBytes,
                                 float minimumScale = 0.50f);

    ResolutionDecision ObserveFrame(double frameMilliseconds);
    int Width() const;
    int Height() const;
    float Scale() const;
    double AverageFrameMilliseconds() const;
    bool Enabled() const;
    void Disable();
    size_t EstimatedTargetBytes() const;

private:
    void UpdateDimensions();
    void ApplyBudgetFloor();

    int baseWidth_ = 924;
    int baseHeight_ = 520;
    int currentWidth_ = 924;
    int currentHeight_ = 520;
    int fpsLimit_ = 30;
    bool enabled_ = false;
    size_t gpuBudgetBytes_ = 64U * 1024U * 1024U;
    float minimumScale_ = 0.50f;
    float scale_ = 1.0f;
    double averageFrameMs_ = 0.0;
    uint32_t sampleCount_ = 0;
    uint32_t decisionCooldown_ = 0;
};

// Tracks allocations owned by OGX. This is an application-side budget, not a
// claim about total physical VRAM or the Android driver's available heap.
class GpuMemoryBudget {
public:
    explicit GpuMemoryBudget(size_t budgetBytes = 64U * 1024U * 1024U);

    bool Reserve(const std::string& name, size_t bytes);
    void Release(const std::string& name);
    void Clear();
    size_t BudgetBytes() const;
    size_t UsedBytes() const;
    size_t AvailableBytes() const;
    size_t AllocationCount() const;

private:
    size_t budgetBytes_;
    size_t usedBytes_ = 0;
    std::unordered_map<std::string, size_t> allocations_;
};

}  // namespace ogx::graphics::performance
