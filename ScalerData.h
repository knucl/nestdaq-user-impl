#ifndef NESTDAQ_SCALER_DATA_H
#define NESTDAQ_SCALER_DATA_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace Scaler {
struct Options {
    bool enabled = false;
    bool channels = false;
    bool subgroups = false, groups = false, triggers = true;
};
enum Status : uint16_t {
    BlockCountMismatch = 1u << 0,
    GateConflict = 1u << 1,
    HbfLayoutInvalid = 1u << 2,
    UnsupportedType = 1u << 3,
    ChannelOutsideLayout = 1u << 4,
    InputIncomplete = 1u << 5,
    SelectedFeMissing = 1u << 6
};
inline void AddSaturating(uint32_t& dst, uint64_t value) {
    const auto room = uint64_t{UINT32_MAX} - dst;
    dst += static_cast<uint32_t>(std::min(value, room));
}
struct TfRecord {
    uint64_t runNumber = 0, workerSequence = 0;
    uint32_t workerId = 0, tfId = 0, nAcceptedTriggers = 0;
    uint16_t statusFlags = 0;
    uint8_t gateMask = 0, gateValidMask = 0;
    std::vector<uint32_t> channels, subgroups, groups, before, after;
};
using ChannelKey = std::pair<uint32_t, uint32_t>;
struct Layout {
    std::vector<ChannelKey> channels, subgroups;
    std::vector<uint32_t> groups, triggers;
    // Dense per-FE lookup, built once; no map lookup inside the hit loop.
    std::map<uint32_t, std::array<int, 256>> channelIndex;
    void BuildIndex() {
        channelIndex.clear();
        for (std::size_t i = 0; i < channels.size(); ++i) {
            const auto [fem, ch] = channels[i];
            if (ch >= 256) throw std::invalid_argument("Scaler ch must be 0..255");
            auto it = channelIndex.find(fem);
            if (it == channelIndex.end()) {
                std::array<int, 256> a; a.fill(-1);
                it = channelIndex.emplace(fem, a).first;
            }
            it->second[ch] = static_cast<int>(i);
        }
    }
    void Reset(TfRecord& r, const Options& o) const {
        r.nAcceptedTriggers = 0; r.statusFlags = 0;
        r.gateMask = r.gateValidMask = 0;
        r.channels.assign(o.channels ? channels.size() : 0, 0);
        r.subgroups.assign(o.subgroups ? subgroups.size() : 0, 0);
        r.groups.assign(o.groups ? groups.size() : 0, 0);
        r.before.assign(o.triggers ? triggers.size() : 0, 0);
        r.after.assign(o.triggers ? triggers.size() : 0, 0);
    }
};
}
#endif
