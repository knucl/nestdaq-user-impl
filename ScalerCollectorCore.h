#ifndef NESTDAQ_SCALER_COLLECTOR_CORE_H
#define NESTDAQ_SCALER_COLLECTOR_CORE_H

#include "ScalerCodec.h"
#include <optional>

namespace Scaler {
// Transport-independent validation and arrival-order output. Only the first
// worker's configuration is written; every worker must register its own.
class Collector {
public:
    explicit Collector(uint64_t run) : run_(run) {}

    template <typename Write>
    void Accept(const void* bytes, std::size_t size, Write write) {
        const auto* p = static_cast<const uint8_t*>(bytes);
        if (IsConfig(bytes, size)) {
            const auto c = ReadConfig(bytes, size);
            if (c.run != run_) throw std::invalid_argument("wrong scaler configuration run");
            if (config_.empty()) {
                config_.assign(p, p + size);
                dataBytes_ = c.dataBytes;
                write(bytes, size);
            } else if (config_.size() != size ||
                       !std::equal(config_.begin() + 28, config_.end(), p + 28)) {
                if (auto it = workers_.find(c.worker); it != workers_.end()) it->second.valid = false;
                throw std::invalid_argument("scaler configuration differs across workers");
            }
            auto [it, inserted] = workers_.try_emplace(c.worker);
            if (!it->second.valid) throw std::invalid_argument("worker has conflicting scaler configurations");
            return;
        }
        const auto d = ReadData(bytes, size);
        if (d.run != run_) throw std::invalid_argument("wrong scaler data run");
        auto it = workers_.find(d.worker);
        if (it == workers_.end() || !it->second.valid)
            throw std::invalid_argument("missing or conflicting worker configuration");
        if (size != dataBytes_) throw std::invalid_argument("SCLDATA count does not match configuration");
        auto& last = it->second.last;
        if (last && d.sequence <= *last) throw std::invalid_argument("duplicate/backwards worker sequence");
        const auto missing = last ? d.sequence - *last - 1 : d.sequence;
        write(bytes, size);
        last = d.sequence;
        gaps_ += missing;
        ++records_;
    }

    uint64_t Records() const { return records_; }
    uint64_t Gaps() const { return gaps_; }
    std::size_t Workers() const { return workers_.size(); }

private:
    struct Worker { bool valid = true; std::optional<uint64_t> last; };
    const uint64_t run_;
    std::vector<uint8_t> config_;
    uint32_t dataBytes_ = 0;
    std::map<uint32_t, Worker> workers_;
    uint64_t records_ = 0, gaps_ = 0;
};
}
#endif
