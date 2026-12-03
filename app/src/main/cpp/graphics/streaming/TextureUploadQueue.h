#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <vector>

namespace ogx::graphics::streaming {

struct TextureUploadRequest {
    uint64_t key = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> rgba8;
};

// Bounded CPU-side staging queue. It applies back-pressure rather than allowing
// decoded textures to accumulate without limit while a future GPU uploader lags.
class TextureUploadQueue {
public:
    explicit TextureUploadQueue(size_t maxQueuedBytes);
    bool Enqueue(TextureUploadRequest request);
    bool TryPop(TextureUploadRequest* request);
    size_t QueuedBytes() const;
    size_t PendingCount() const;
    void Clear();

private:
    const size_t maxQueuedBytes_;
    mutable std::mutex mutex_;
    std::deque<TextureUploadRequest> queue_;
    size_t queuedBytes_ = 0;
};

}  // namespace ogx::graphics::streaming
