#include "PerformanceController.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <thread>

namespace ogx::graphics::performance {
namespace {

constexpr uint32_t kDecisionWindowFrames = 45;
constexpr uint32_t kCooldownFrames = 75;
constexpr float kScaleStep = 0.05f;
constexpr size_t kBytesPerPixelRgba8 = 4U;

int RoundDownToEight(int value) {
    return std::max(8, (value / 8) * 8);
}

size_t SafeImageBytes(int width, int height) {
    if (width <= 0 || height <= 0) return 0;
    const size_t w = static_cast<size_t>(width);
    const size_t h = static_cast<size_t>(height);
    if (w > std::numeric_limits<size_t>::max() / h / kBytesPerPixelRgba8) {
        return std::numeric_limits<size_t>::max();
    }
    return w * h * kBytesPerPixelRgba8;
}

}  // namespace

FramePacer::FramePacer(int fpsLimit, bool enabled) : enabled_(enabled) {
    const int safeFps = std::clamp(fpsLimit, 15, 120);
    period_ = std::chrono::nanoseconds(1'000'000'000LL / safeFps);
    Reset();
}

void FramePacer::Reset() {
    deadline_ = Clock::now();
}

void FramePacer::Pace() {
    if (!enabled_) return;
    deadline_ += period_;
    const auto now = Clock::now();
    if (deadline_ > now) {
        std::this_thread::sleep_until(deadline_);
        return;
    }

    // Recover from long stalls without accumulating an ever-growing schedule lag.
    if (now - deadline_ > period_ * 3) deadline_ = now;
}

double FramePacer::TargetFrameMilliseconds() const {
    return std::chrono::duration<double, std::milli>(period_).count();
}

AdaptiveResolutionController::AdaptiveResolutionController(
        int baseWidth, int baseHeight, int fpsLimit, bool enabled,
        size_t gpuBudgetBytes, float minimumScale)
        : baseWidth_(std::clamp(baseWidth, 320, 3840)),
          baseHeight_(std::clamp(baseHeight, 180, 2160)),
          fpsLimit_(std::clamp(fpsLimit, 15, 120)),
          enabled_(enabled),
          gpuBudgetBytes_(std::max<size_t>(gpuBudgetBytes, 8U * 1024U * 1024U)),
          minimumScale_(std::clamp(minimumScale, 0.25f, 1.0f)) {
    ApplyBudgetFloor();
    UpdateDimensions();
}

void AdaptiveResolutionController::ApplyBudgetFloor() {
    const size_t baseBytes = SafeImageBytes(baseWidth_, baseHeight_);
    if (baseBytes == 0 || baseBytes <= gpuBudgetBytes_) return;
    const double ratio = static_cast<double>(gpuBudgetBytes_) / static_cast<double>(baseBytes);
    const float budgetScale = static_cast<float>(std::sqrt(std::max(0.0, ratio)));
    scale_ = std::clamp(budgetScale, minimumScale_, 1.0f);
}

void AdaptiveResolutionController::UpdateDimensions() {
    currentWidth_ = std::min(baseWidth_, RoundDownToEight(
            static_cast<int>(std::lround(static_cast<double>(baseWidth_) * scale_))));
    currentHeight_ = std::min(baseHeight_, RoundDownToEight(
            static_cast<int>(std::lround(static_cast<double>(baseHeight_) * scale_))));
}

ResolutionDecision AdaptiveResolutionController::ObserveFrame(double frameMilliseconds) {
    ResolutionDecision result{};
    result.width = currentWidth_;
    result.height = currentHeight_;
    result.scale = scale_;

    if (!std::isfinite(frameMilliseconds) || frameMilliseconds <= 0.0) {
        result.averageFrameMilliseconds = averageFrameMs_;
        return result;
    }

    // Exponential moving average dampens single-frame spikes.
    averageFrameMs_ = sampleCount_ == 0
            ? frameMilliseconds
            : (averageFrameMs_ * 0.88) + (frameMilliseconds * 0.12);
    ++sampleCount_;
    if (!enabled_) {
        result.averageFrameMilliseconds = averageFrameMs_;
        return result;
    }

    if (decisionCooldown_ > 0) {
        --decisionCooldown_;
        result.averageFrameMilliseconds = averageFrameMs_;
        return result;
    }
    if (sampleCount_ < kDecisionWindowFrames) {
        result.averageFrameMilliseconds = averageFrameMs_;
        return result;
    }
    sampleCount_ = 0;

    const double targetMs = 1000.0 / static_cast<double>(fpsLimit_);
    const float oldScale = scale_;
    if (averageFrameMs_ > targetMs * 1.08) {
        scale_ = std::max(minimumScale_, scale_ - kScaleStep);
    } else if (averageFrameMs_ < targetMs * 0.78) {
        scale_ = std::min(1.0f, scale_ + kScaleStep);
    }

    if (std::abs(scale_ - oldScale) >= 0.001f) {
        UpdateDimensions();
        decisionCooldown_ = kCooldownFrames;
        result.changed = true;
    }
    result.width = currentWidth_;
    result.height = currentHeight_;
    result.scale = scale_;
    result.averageFrameMilliseconds = averageFrameMs_;
    return result;
}

int AdaptiveResolutionController::Width() const { return currentWidth_; }
int AdaptiveResolutionController::Height() const { return currentHeight_; }
float AdaptiveResolutionController::Scale() const { return scale_; }
double AdaptiveResolutionController::AverageFrameMilliseconds() const { return averageFrameMs_; }
bool AdaptiveResolutionController::Enabled() const { return enabled_; }
void AdaptiveResolutionController::Disable() { enabled_ = false; }
size_t AdaptiveResolutionController::EstimatedTargetBytes() const {
    return SafeImageBytes(currentWidth_, currentHeight_);
}

GpuMemoryBudget::GpuMemoryBudget(size_t budgetBytes)
        : budgetBytes_(std::max<size_t>(budgetBytes, 8U * 1024U * 1024U)) {}

bool GpuMemoryBudget::Reserve(const std::string& name, size_t bytes) {
    if (name.empty()) return false;
    const auto existing = allocations_.find(name);
    const size_t previousBytes = existing == allocations_.end() ? 0U : existing->second;
    const size_t baseUsed = usedBytes_ - std::min(usedBytes_, previousBytes);
    if (bytes > budgetBytes_ || baseUsed > budgetBytes_ - bytes) return false;
    usedBytes_ = baseUsed + bytes;
    allocations_[name] = bytes;
    return true;
}

void GpuMemoryBudget::Release(const std::string& name) {
    const auto found = allocations_.find(name);
    if (found == allocations_.end()) return;
    usedBytes_ -= std::min(usedBytes_, found->second);
    allocations_.erase(found);
}

void GpuMemoryBudget::Clear() {
    allocations_.clear();
    usedBytes_ = 0;
}

size_t GpuMemoryBudget::BudgetBytes() const { return budgetBytes_; }
size_t GpuMemoryBudget::UsedBytes() const { return usedBytes_; }
size_t GpuMemoryBudget::AvailableBytes() const {
    return usedBytes_ >= budgetBytes_ ? 0U : budgetBytes_ - usedBytes_;
}
size_t GpuMemoryBudget::AllocationCount() const { return allocations_.size(); }

}  // namespace ogx::graphics::performance
