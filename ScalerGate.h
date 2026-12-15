#ifndef NESTDAQ_SCALER_GATE_H
#define NESTDAQ_SCALER_GATE_H
#include "ScalerData.h"
#include <cstring>
#include <set>

namespace Scaler {
// Frame positions are derived from real HBD1 counters, never block indices.
// This format expects a TF starting at tfId with four consecutive HBF counters.
class GateSummary {
    struct Fe { uint8_t seen = 0, on = 0, conflict = 0; };
    std::map<uint32_t, Fe> fes_;
    bool invalid_ = false;
public:
    void AddWord(uint32_t fem, uint64_t word, uint32_t type, uint32_t tfId,
                 int gateBit, bool activeHigh) {
        if ((type != 5 && type != 6) || (word >> 58) != 0x1c) return;
        const uint32_t delta = ((word & 0xffffffu) - (tfId & 0xffffffu)) & 0xffffffu;
        if (delta >= 4) { invalid_ = true; return; }
        if (gateBit < 0 || gateBit > 15) return;
        const uint8_t mask = uint8_t{1} << delta;
        const bool on = bool((word >> (40 + gateBit)) & 1) == activeHigh;
        auto& f = fes_[fem];
        if ((f.seen & mask) && bool(f.on & mask) != on) f.conflict |= mask;
        f.seen |= mask;
        if (on) f.on |= mask;
    }
    void AddPart(uint32_t fem, const void* data, std::size_t bytes, uint32_t type,
                 uint32_t tfId, int gateBit, bool activeHigh) {
        if (bytes < 8 || bytes % 8) return;
        const auto n = bytes / 8;
        const std::size_t positions[] = {0, n >= 2 ? n - 2 : 0, n - 1};
        for (unsigned j = 0; j < 3; ++j) {
            bool duplicate = false;
            for (unsigned k = 0; k < j; ++k) duplicate |= positions[j] == positions[k];
            if (duplicate) continue;
            uint64_t word;
            std::memcpy(&word, static_cast<const char*>(data) + positions[j] * 8, 8);
            AddWord(fem, word, type, tfId, gateBit, activeHigh);
        }
    }
    void Finish(TfRecord& r, const std::set<uint32_t>& expected) const {
        r.gateMask = 0x0f; r.gateValidMask = 0;
        if (invalid_) r.statusFlags |= HbfLayoutInvalid;
        for (unsigned i = 0; i < 4; ++i) {
            const uint8_t mask = uint8_t{1} << i;
            bool known = !expected.empty(), haveState = false, state = false, conflict = false;
            for (auto fem : expected) {
                const auto it = fes_.find(fem);
                if (it == fes_.end() || !(it->second.seen & mask)) { known = false; continue; }
                const bool on = (it->second.on & mask) != 0;
                conflict |= (it->second.conflict & mask) != 0;
                if (haveState && state != on) conflict = true;
                state = on; haveState = true;
            }
            if (conflict) r.statusFlags |= GateConflict;
            if (known && !conflict && !invalid_) {
                r.gateValidMask |= mask;
                if (!state) r.gateMask &= ~mask;
            }
        }
    }
};
}
#endif
