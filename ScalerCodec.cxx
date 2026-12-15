#include "ScalerCodec.h"
#include <cstring>
#include <limits>

namespace Scaler {
namespace {
constexpr std::size_t HeaderBytes = 48;
constexpr std::size_t MaxRecord = 64 * 1024 * 1024;
constexpr char ConfigMagic[] = "SCLCONF";
constexpr char DataMagic[] = "SCLDATA";
void Put(std::vector<uint8_t>& out, uint64_t value, unsigned bytes) {
    for (unsigned i = 0; i < bytes; ++i) out.push_back(static_cast<uint8_t>(value >> (8 * i)));
}
uint64_t Get(const uint8_t* p, unsigned n) {
    uint64_t value = 0;
    for (unsigned i = 0; i < n; ++i) value |= uint64_t{p[i]} << (8 * i);
    return value;
}
const uint8_t* Check(const void* bytes, std::size_t size, const char* magic) {
    const auto* p = static_cast<const uint8_t*>(bytes);
    if (size < HeaderBytes || size > MaxRecord || std::memcmp(p, magic, 8) != 0 ||
        Get(p + 8, 2) != 1 || Get(p + 10, 2) != HeaderBytes || Get(p + 12, 4) != size)
        throw std::invalid_argument("invalid scaler magic, version or record length");
    return p;
}
}
std::vector<uint8_t> Encode(const TfRecord& r) {
    const uint64_t n = uint64_t{r.channels.size()} + r.subgroups.size() + r.groups.size()
        + r.before.size() + r.after.size();
    const uint64_t bytes = 48 + n * 4;
    if (bytes > UINT32_MAX) throw std::length_error("Scaler record exceeds uint32 length");
    if (r.before.size() != r.after.size()) throw std::invalid_argument("Scaler trigger sizes differ");
    std::vector<uint8_t> out;
    out.reserve(static_cast<std::size_t>(bytes));
    const char magic[8] = {'S','C','L','D','A','T','A','\0'};
    out.insert(out.end(), magic, magic + 8);
    Put(out, 1, 2); Put(out, 48, 2); Put(out, bytes, 4);
    Put(out, r.runNumber, 8); Put(out, r.workerSequence, 8);
    Put(out, r.workerId, 4); Put(out, r.tfId, 4);
    Put(out, r.nAcceptedTriggers, 4); Put(out, r.statusFlags, 2);
    Put(out, r.gateMask, 1); Put(out, r.gateValidMask, 1);
    for (const auto* a : {&r.channels, &r.subgroups, &r.groups, &r.before, &r.after})
        for (auto value : *a) Put(out, value, 4);
    return out;
}

bool IsConfig(const void* bytes, std::size_t size) {
    return size >= 8 && std::memcmp(bytes, ConfigMagic, 8) == 0;
}

std::vector<uint8_t> EncodeConfig(uint64_t run, uint32_t worker, const Layout& l,
                                  const Options& o, const ConfigText& text) {
    const auto nc = o.channels ? l.channels.size() : 0;
    const auto ns = o.subgroups ? l.subgroups.size() : 0;
    const auto ng = o.groups ? l.groups.size() : 0;
    const auto nt = o.triggers ? l.triggers.size() : 0;
    uint64_t size = HeaderBytes + 8 * (nc + ns) + 4 * (ng + nt);
    for (const auto& s : text) size += 4 + s.size();
    if (size > MaxRecord) throw std::length_error("scaler configuration too large");
    std::vector<uint8_t> out;
    out.reserve(size);
    out.insert(out.end(), ConfigMagic, ConfigMagic + 8);
    Put(out, 1, 2); Put(out, HeaderBytes, 2); Put(out, size, 4);
    Put(out, run, 8); Put(out, worker, 4);
    for (auto n : {nc, ns, ng, nt}) Put(out, n, 4);
    Put(out, 0, 4);
    for (std::size_t i = 0; i < nc; ++i) {
        Put(out, l.channels[i].first, 4); Put(out, l.channels[i].second, 4);
    }
    for (std::size_t i = 0; i < ns; ++i) {
        Put(out, l.subgroups[i].first, 4); Put(out, l.subgroups[i].second, 4);
    }
    for (std::size_t i = 0; i < ng; ++i) Put(out, l.groups[i], 4);
    for (std::size_t i = 0; i < nt; ++i) Put(out, l.triggers[i], 4);
    for (const auto& s : text) {
        Put(out, s.size(), 4);
        out.insert(out.end(), s.begin(), s.end());
    }
    return out;
}

ConfigInfo ReadConfig(const void* bytes, std::size_t size) {
    const auto* p = Check(bytes, size, ConfigMagic);
    const auto nc = Get(p + 28, 4), ns = Get(p + 32, 4);
    const auto ng = Get(p + 36, 4), nt = Get(p + 40, 4);
    const auto mappingBytes = 8 * (nc + ns) + 4 * (ng + nt);
    const auto dataBytes = HeaderBytes + 4 * (nc + ns + ng + 2 * nt);
    if (Get(p + 44, 4) || mappingBytes > size - HeaderBytes || dataBytes > MaxRecord)
        throw std::invalid_argument("invalid scaler configuration array lengths");
    auto pos = HeaderBytes;
    unsigned kind = 0;
    for (auto n : {nc, ns, ng, nt}) {
        uint64_t prev = 0;
        for (uint64_t i = 0; i < n; ++i) {
            uint64_t key = Get(p + pos, 4); pos += 4;
            if (kind < 2) {
                auto id = Get(p + pos, 4); pos += 4;
                if (kind == 0 && id >= 256)
                    throw std::invalid_argument("invalid scaler channel number");
                key = (key << 32) | id;
            }
            if (i && key <= prev) throw std::invalid_argument("unordered/duplicate scaler mapping");
            prev = key;
        }
        ++kind;
    }
    for (std::size_t i = 0; i < ConfigText{}.size(); ++i) {
        if (size - pos < 4) throw std::invalid_argument("truncated scaler configuration text length");
        const auto n = Get(p + pos, 4); pos += 4;
        if (n > size - pos) throw std::invalid_argument("truncated scaler configuration text");
        pos += n;
    }
    if (pos != size) throw std::invalid_argument("extra bytes in scaler configuration");
    return {Get(p + 16, 8), static_cast<uint32_t>(Get(p + 24, 4)), static_cast<uint32_t>(dataBytes)};
}

DataInfo ReadData(const void* bytes, std::size_t size) {
    const auto* p = Check(bytes, size, DataMagic);
    if ((size - HeaderBytes) % 4 || ((p[46] | p[47]) & 0xf0))
        throw std::invalid_argument("invalid scaler counter payload or gate bits");
    return {Get(p + 16, 8), Get(p + 24, 8), static_cast<uint32_t>(Get(p + 32, 4))};
}
}
