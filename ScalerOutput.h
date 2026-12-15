#ifndef NESTDAQ_SCALER_OUTPUT_H
#define NESTDAQ_SCALER_OUTPUT_H
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>
#include <cstdint>
#include <chrono>

namespace Scaler {
// One sender owns the scaler socket during a run. It never uses main/DQM sockets.
class Output {
public:
    using Send = std::function<bool(const std::vector<uint8_t>&)>;
    struct Stats { uint64_t queued, sent, dropped, failed, errors; };
    Output() = default;
    ~Output() { Stop(); }
    Output(const Output&) = delete;
    Output& operator=(const Output&) = delete;
    void Start(std::size_t maxBytes, Send send);
    bool TryEnqueue(std::vector<uint8_t>&& bytes);
    // Drain for a bounded period, then abandon remaining queued records.
    void Stop(std::chrono::milliseconds grace = std::chrono::milliseconds(1000));
    Stats GetStats() const;
private:
    void Run();
    mutable std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<std::vector<uint8_t>> queue_;
    std::size_t bytes_ = 0, limit_ = 0;
    bool stopping_ = true;
    bool inFlight_ = false;
    Send send_;
    std::thread thread_;
    std::atomic<uint64_t> queued_{0}, sent_{0}, dropped_{0}, failed_{0}, errors_{0};
};
}
#endif
