#include "FuzzEntries.h"

#include <cstddef>
#include <cstdint>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    livesp16_fuzz::fuzzCborAndModel(data, size);
    return 0;
}
