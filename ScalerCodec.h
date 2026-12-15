#ifndef NESTDAQ_SCALER_CODEC_H
#define NESTDAQ_SCALER_CODEC_H
#include "ScalerData.h"
namespace Scaler {
std::vector<uint8_t> Encode(const TfRecord& record);
using ConfigText = std::array<std::string, 5>;
struct ConfigInfo {
    uint64_t run;
    uint32_t worker;
    uint32_t dataBytes;
};
struct DataInfo {
    uint64_t run, sequence;
    uint32_t worker;
};
std::vector<uint8_t> EncodeConfig(uint64_t run, uint32_t worker, const Layout& layout,
                                  const Options& options, const ConfigText& text);
bool IsConfig(const void* bytes, std::size_t size);
ConfigInfo ReadConfig(const void* bytes, std::size_t size);
DataInfo ReadData(const void* bytes, std::size_t size);
}
#endif
