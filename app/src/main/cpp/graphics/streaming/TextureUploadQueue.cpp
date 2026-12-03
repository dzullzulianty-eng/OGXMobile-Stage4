#include "TextureUploadQueue.h"

#include <limits>
#include <utility>

namespace ogx::graphics::streaming {

TextureUploadQueue::TextureUploadQueue(size_t maxQueuedBytes)
        : maxQueuedBytes_(maxQueuedBytes) {}

bool TextureUploadQueue::Enqueue(TextureUploadRequest request) {
    if (request.width == 0 || request.height == 0) return false;
    const size_t width = static_cast<size_t>(request.width);
    const size_t height = static_cast<size_t>(request.height);
    if (width > std::numeric_limits<size_t>::max() / height / 4U) return false;
    const size_t expectedBytes = width * height * 4U;
    if (expectedBytes != request.rgba8.size() || expectedBytes > maxQueuedBytes_) return false;

    std::lock_guard<std::mutex> lock(mutex_);
    if (queuedBytes_ > maxQueuedBytes_ - expectedBytes) return false;
    queuedBytes_ += expectedBytes;
    queue_.push_back(std::move(request));
    return true;
}

bool TextureUploadQueue::TryPop(TextureUploadRequest* request) {
    if (request == nullptr) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (queue_.empty()) return false;
    *request = std::move(queue_.front());
    queuedBytes_ -= request->rgba8.size();
    queue_.pop_front();
    return true;
}

size_t TextureUploadQueue::QueuedBytes() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return queuedBytes_;
}

size_t TextureUploadQueue::PendingCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return queue_.size();
}

void TextureUploadQueue::Clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    queue_.clear();
    queuedBytes_ = 0;
}

}  // namespace ogx::graphics::streaming
