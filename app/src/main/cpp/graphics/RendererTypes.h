#pragma once

#include <android/native_window.h>
#include <cstdint>
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace ogx::graphics {

using StopPredicate = std::function<bool()>;
using StatusCallback = std::function<void(const std::string&)>;

struct RendererConfig {
    int fpsLimit = 30;
    int internalWidth = 924;
    int internalHeight = 520;
    bool enableFramePacing = true;
    bool dynamicResolutionEnabled = false;
    size_t gpuMemoryBudgetBytes = 64U * 1024U * 1024U;
    std::string cacheDirectory;
};

class IRenderer {
public:
    virtual ~IRenderer() = default;
    virtual bool Run(ANativeWindow* window,
                     const RendererConfig& config,
                     const std::vector<uint32_t>& vertexSpirv,
                     const std::vector<uint32_t>& fragmentSpirv,
                     const StopPredicate& shouldStop,
                     const StatusCallback& status) = 0;
};

class VulkanRenderer final : public IRenderer {
public:
    bool Run(ANativeWindow* window,
             const RendererConfig& config,
             const std::vector<uint32_t>& vertexSpirv,
             const std::vector<uint32_t>& fragmentSpirv,
             const StopPredicate& shouldStop,
             const StatusCallback& status) override;
};

class OpenGLESRenderer final : public IRenderer {
public:
    bool Run(ANativeWindow* window,
             const RendererConfig& config,
             const std::vector<uint32_t>& vertexSpirv,
             const std::vector<uint32_t>& fragmentSpirv,
             const StopPredicate& shouldStop,
             const StatusCallback& status) override;
};

}  // namespace ogx::graphics
