#include "turismo/disc_reader.h"
#include "disc_internal.hpp"

#include <algorithm>
#include <cstring>

namespace turismo {

bool decompressLz77Stream(std::span<const uint8_t> stream,
                          uint32_t uncompressedSize,
                          std::vector<uint8_t>& output) {
    output.clear();
    if (uncompressedSize == 0) {
        return true;
    }

    output.reserve(uncompressedSize);
    size_t src = 0;
    const size_t srcLen = stream.size();

    // Forward LZ77 matching src/BOOT/gtzip_decompress.c and src/GTMENU/cd_read_lz_stream.c.
    while (output.size() < uncompressedSize) {
        if (src >= srcLen) {
            return false;
        }
        uint8_t flags = stream[src++];

        for (int bit = 0; bit < 8 && output.size() < uncompressedSize; ++bit, flags >>= 1) {
            if ((flags & 1u) == 0u) {
                if (src >= srcLen) {
                    return false;
                }
                output.push_back(stream[src++]);
            } else {
                if (src + 1 >= srcLen) {
                    return false;
                }
                const uint32_t lenByte = stream[src++];
                uint32_t dist = stream[src++];
                if ((dist & 0x80u) != 0u) {
                    if (src >= srcLen) {
                        return false;
                    }
                    dist = ((dist & 0x7Fu) << 8) | stream[src++];
                } else {
                    dist &= 0x7Fu;
                }

                const uint32_t matchLen = std::min<uint32_t>(
                    lenByte + 3u,
                    uncompressedSize - static_cast<uint32_t>(output.size()));
                const uint32_t backDist = dist + 1u;

                if (backDist > output.size()) {
                    return false;
                }
                for (uint32_t k = 0; k < matchLen; ++k) {
                    const uint8_t b = output[output.size() - backDist];
                    output.push_back(b);
                }
            }
        }
    }
    return output.size() == uncompressedSize;
}

bool decompressGtZip(std::span<const uint8_t> input, std::vector<uint8_t>& output) {
    output.clear();
    if (input.size() < 16) {
        return false;
    }
    if (std::memcmp(input.data(), "@(#)GT-ZIP\0\0", 12) != 0) {
        return false;
    }
    const uint32_t unpackedSize = disc_internal::readU32Le(input.data() + 12);
    return decompressLz77Stream(input.subspan(16), unpackedSize, output);
}

}  // namespace turismo
