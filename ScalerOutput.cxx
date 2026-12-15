#include "ScalerOutput.h"
#include <stdexcept>

namespace Scaler {
void Output::Start(std::size_t maxBytes, Send send) {
    Stop();
    if (!maxBytes || !send) throw std::invalid_argument("Invalid scaler sender settings");
    {
        std::lock_guard<std::mutex> lock(mutex_);
        limit_ = maxBytes; send_ = std::move(send); stopping_ = false;
        queued_ = sent_ = dropped_ = failed_ = errors_ = 0;
    }
    thread_ = std::thread(&Output::Run, this);
}
bool Output::TryEnqueue(std::vector<uint8_t>&& data) {
    // Never wait behind the sender, even for the short queue mutex.
    std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
    if (!lock || stopping_ || data.size() > limit_ - bytes_) {
        ++dropped_; return false;
    }
    const auto size = data.size();
    queue_.push_back(std::move(data)); bytes_ += size; ++queued_;
    lock.unlock(); ready_.notify_one(); return true;
}
void Output::Run() {
    while (true) {
        std::vector<uint8_t> data;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            ready_.wait(lock, [&] { return stopping_ || !queue_.empty(); });
            if (stopping_) break;
            data = std::move(queue_.front()); queue_.pop_front(); bytes_ -= data.size();
            inFlight_ = true;
        }
        try {
            if (send_(data)) ++sent_; else ++failed_;
        } catch (...) {
            ++failed_; ++errors_;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            inFlight_ = false;
        }
        ready_.notify_all();
    }
}
void Output::Stop(std::chrono::milliseconds grace) {
    {
        std::unique_lock<std::mutex> lock(mutex_);
        ready_.wait_for(lock, grace, [&] { return queue_.empty() && !inFlight_; });
        stopping_ = true;
        dropped_ += queue_.size(); queue_.clear(); bytes_ = 0;
    }
    ready_.notify_all();
    if (thread_.joinable()) thread_.join();
}
Output::Stats Output::GetStats() const {
    return {queued_.load(), sent_.load(), dropped_.load(), failed_.load(), errors_.load()};
}
}
