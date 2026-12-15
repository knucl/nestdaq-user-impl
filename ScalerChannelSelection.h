#ifndef NESTDAQ_SCALER_CHANNEL_SELECTION_H
#define NESTDAQ_SCALER_CHANNEL_SELECTION_H

#include "SubTimeFrameHeader.h"
#include <cstdint>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>

namespace Scaler {
// Discover once per run. Missing FEs never change the frozen layout.
struct ChannelSelection {
    std::string mode = "off";
    std::set<uint32_t> selected;
    std::map<uint32_t, uint32_t> overrides, counts, types;
    bool frozen = false;

    static uint32_t DefaultChannels(uint32_t type) {
        switch (type) {
        case SubTimeFrame::TDC64H:
        case SubTimeFrame::TDC64H_V3: return 64;
        case SubTimeFrame::TDC64L:
        case SubTimeFrame::TDC64L_V3: return 128;
        default: throw std::invalid_argument("No default scaler channel count for FEM type " + std::to_string(type));
        }
    }
    void Validate() const {
        if (mode != "off" && mode != "selected" && mode != "all")
            throw std::invalid_argument("scaler-channel-mode must be off/selected/all");
        if (mode == "selected" && selected.empty())
            throw std::invalid_argument("selected mode requires scaler-fe-ids");
        for (const auto& [id, n] : overrides) {
            if (!n || n > 256) throw std::invalid_argument("Scaler channel count must be 1..256");
            if (mode == "selected" && !selected.count(id))
                throw std::invalid_argument("Channel override FE is not in scaler-fe-ids");
        }
    }
    void Reset() { frozen = false; counts.clear(); types.clear(); }
    // Returns true only when the layout was first established.
    bool Observe(const std::map<uint32_t, uint32_t>& received, bool incomplete) {
        if (mode == "off") return false;
        if (!frozen) {
            if (mode == "all" && incomplete)
                throw std::runtime_error("Cannot discover all scaler FEs from an incomplete first TF");
            std::map<uint32_t, uint32_t> nextCounts, nextTypes;
            for (const auto& [id, type] : received) {
                if (mode == "selected" && !selected.count(id)) continue;
                const auto override = overrides.find(id);
                nextCounts[id] = override == overrides.end() ? DefaultChannels(type) : override->second;
                nextTypes[id] = type;
            }
            if (nextCounts.empty() || (mode == "selected" && nextCounts.size() != selected.size()))
                throw std::runtime_error("First TF is missing selected scaler FEs");
            counts = std::move(nextCounts); types = std::move(nextTypes); frozen = true;
            return true;
        }
        for (const auto& [id, type] : received) {
            if (mode == "selected" && !selected.count(id)) continue;
            const auto it = types.find(id);
            if (it == types.end() || it->second != type)
                throw std::runtime_error("Scaler FE configuration changed during run: " + std::to_string(id));
        }
        return false;
    }
    bool Missing(const std::map<uint32_t, uint32_t>& received) const {
        for (const auto& [id, n] : counts) if (!received.count(id)) return true;
        return false;
    }
};
}
#endif
