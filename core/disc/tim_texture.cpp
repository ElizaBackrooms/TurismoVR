#include "turismo/disc_reader.h"
#include "disc_internal.hpp"

#include <algorithm>
#include <fstream>
#include <vector>

namespace turismo {

bool decodeTimToRgba(std::span<const uint8_t> timData,
                     RgbaTexture& outTex,
                     int clutIndex) {
    outTex = RgbaTexture{};
    if (timData.size() < 20) {
        return false;
    }

    const uint32_t magic = disc_internal::readU32Le(timData.data());
    if ((magic & 0xFFu) != 0x10u) {
        return false;
    }
    const uint32_t flags = disc_internal::readU32Le(timData.data() + 4);
    const uint32_t bppMode = flags & 0x07u;
    const bool hasClut = (flags & 0x08u) != 0u;

    size_t pos = 8;
    std::vector<uint16_t> clutWords;
    uint16_t clutW = 0;
    uint16_t clutH = 0;

    if (hasClut) {
        if (pos + 12 > timData.size()) {
            return false;
        }
        const uint32_t clutSize = disc_internal::readU32Le(timData.data() + pos);
        clutW = disc_internal::readU16Le(timData.data() + pos + 8);
        clutH = disc_internal::readU16Le(timData.data() + pos + 10);
        if (clutSize < 12 || pos + clutSize > timData.size()) {
            return false;
        }
        const size_t dataBytes = clutSize - 12;
        const size_t wordCount = dataBytes / 2;
        clutWords.resize(wordCount);
        for (size_t i = 0; i < wordCount; ++i) {
            clutWords[i] = disc_internal::readU16Le(timData.data() + pos + 12 + i * 2);
        }
        pos += clutSize;
    }

    if (pos + 12 > timData.size()) {
        return false;
    }
    const uint32_t pixSize = disc_internal::readU32Le(timData.data() + pos);
    const uint16_t pixW = disc_internal::readU16Le(timData.data() + pos + 8);
    const uint16_t pixH = disc_internal::readU16Le(timData.data() + pos + 10);
    if (pixSize < 12 || pos + pixSize > timData.size() || pixW == 0 || pixH == 0) {
        return false;
    }

    const uint8_t* pixPtr = timData.data() + pos + 12;
    const size_t pixBytes = pixSize - 12;

    int width = 0;
    switch (bppMode) {
        case 0: width = static_cast<int>(pixW) * 4; break;  // 4bpp
        case 1: width = static_cast<int>(pixW) * 2; break;  // 8bpp
        case 2: width = static_cast<int>(pixW); break;      // 16bpp
        case 3: width = (static_cast<int>(pixW) * 2) / 3; break;  // 24bpp
        default: return false;
    }
    const int height = static_cast<int>(pixH);
    if (width <= 0 || height <= 0) {
        return false;
    }

    outTex.width = width;
    outTex.height = height;
    outTex.rgba.resize(static_cast<size_t>(width) * static_cast<size_t>(height) * 4);

    auto writePixel = [&](int x, int y, ColorRgba8 c) {
        const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(width) +
                            static_cast<size_t>(x)) * 4;
        outTex.rgba[idx + 0] = c.r;
        outTex.rgba[idx + 1] = c.g;
        outTex.rgba[idx + 2] = c.b;
        outTex.rgba[idx + 3] = c.a;
    };

    const int paletteStride = (bppMode == 0) ? 16 : 256;
    const size_t palBase = (!clutWords.empty() && clutIndex >= 0)
        ? (static_cast<size_t>(clutIndex) * static_cast<size_t>(paletteStride)) % clutWords.size()
        : 0;

    if (bppMode == 0) {
        for (int y = 0; y < height; ++y) {
            for (int wx = 0; wx < pixW; ++wx) {
                const size_t byteOff = (static_cast<size_t>(y) * pixW + static_cast<size_t>(wx)) * 2;
                if (byteOff + 1 >= pixBytes) {
                    break;
                }
                const uint16_t w = disc_internal::readU16Le(pixPtr + byteOff);
                for (int sub = 0; sub < 4; ++sub) {
                    const uint8_t ci = static_cast<uint8_t>((w >> (sub * 4)) & 0x0Fu);
                    ColorRgba8 rgba{};
                    if (!clutWords.empty()) {
                        const size_t cIdx = (palBase + ci) % clutWords.size();
                        rgba = disc_internal::ps1Bgr555ToRgba(clutWords[cIdx]);
                    } else {
                        const uint8_t g = static_cast<uint8_t>(ci * 17u);
                        rgba = {g, g, g, 255};
                    }
                    writePixel(wx * 4 + sub, y, rgba);
                }
            }
        }
    } else if (bppMode == 1) {
        for (int y = 0; y < height; ++y) {
            for (int wx = 0; wx < pixW; ++wx) {
                const size_t byteOff = (static_cast<size_t>(y) * pixW + static_cast<size_t>(wx)) * 2;
                if (byteOff + 1 >= pixBytes) {
                    break;
                }
                const uint16_t w = disc_internal::readU16Le(pixPtr + byteOff);
                for (int sub = 0; sub < 2; ++sub) {
                    const uint8_t ci = static_cast<uint8_t>((w >> (sub * 8)) & 0xFFu);
                    ColorRgba8 rgba{};
                    if (!clutWords.empty()) {
                        const size_t cIdx = (palBase + ci) % clutWords.size();
                        rgba = disc_internal::ps1Bgr555ToRgba(clutWords[cIdx]);
                    } else {
                        rgba = {ci, ci, ci, 255};
                    }
                    writePixel(wx * 2 + sub, y, rgba);
                }
            }
        }
    } else if (bppMode == 2) {
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                const size_t byteOff = (static_cast<size_t>(y) * pixW + static_cast<size_t>(x)) * 2;
                if (byteOff + 1 >= pixBytes) {
                    break;
                }
                const uint16_t c = disc_internal::readU16Le(pixPtr + byteOff);
                writePixel(x, y, disc_internal::ps1Bgr555ToRgba(c));
            }
        }
    } else {
        // 24bpp: 3 bytes per pixel
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                const size_t byteOff = (static_cast<size_t>(y) * static_cast<size_t>(width) +
                                        static_cast<size_t>(x)) * 3;
                if (byteOff + 2 >= pixBytes) {
                    break;
                }
                writePixel(x, y, {pixPtr[byteOff], pixPtr[byteOff + 1], pixPtr[byteOff + 2], 255});
            }
        }
    }

    (void)clutW;
    (void)clutH;
    return outTex.valid();
}

bool decodeCarTexToRgba(std::span<const uint8_t> carTexFile,
                        int clutIndex,
                        RgbaTexture& outTex) {
    outTex = RgbaTexture{};
    constexpr size_t kPixOffset = 0x60;
    constexpr size_t kPixBytes = 0x8000;
    constexpr size_t kClutOffset = 0x8060;
    constexpr size_t kClutStride = 0x200;

    if (carTexFile.size() < kClutOffset + kClutStride) {
        return false;
    }

    const size_t clutCount = (carTexFile.size() - kClutOffset) / kClutStride;
    if (clutCount == 0) {
        return false;
    }
    const size_t safeClutIdx =
        (clutIndex >= 0) ? (static_cast<size_t>(clutIndex) % clutCount) : 0u;
    const uint8_t* clutPtr = carTexFile.data() + kClutOffset + safeClutIdx * kClutStride;
    const uint8_t* pixPtr = carTexFile.data() + kPixOffset;
    (void)kPixBytes;

    // 64 halfwords wide x 256 rows = 256x256 4bpp using sub-palette 0 (first 16 colors).
    outTex.width = 256;
    outTex.height = 256;
    outTex.rgba.resize(256u * 256u * 4u);

    for (int y = 0; y < 256; ++y) {
        for (int wx = 0; wx < 64; ++wx) {
            const uint16_t word = disc_internal::readU16Le(pixPtr + (y * 64 + wx) * 2);
            for (int sub = 0; sub < 4; ++sub) {
                const uint8_t ci = static_cast<uint8_t>((word >> (sub * 4)) & 0x0Fu);
                const uint16_t bgr = disc_internal::readU16Le(clutPtr + ci * 2);
                const ColorRgba8 c = disc_internal::ps1Bgr555ToRgba(bgr);
                const size_t dst = (static_cast<size_t>(y) * 256u +
                                    static_cast<size_t>(wx * 4 + sub)) * 4u;
                outTex.rgba[dst + 0] = c.r;
                outTex.rgba[dst + 1] = c.g;
                outTex.rgba[dst + 2] = c.b;
                outTex.rgba[dst + 3] = c.a;
            }
        }
    }
    return true;
}

namespace disc_internal {

bool decodeCarTexAtlasRgba(std::span<const uint8_t> carTexFile,
                           int clutIndex,
                           RgbaTexture& outAtlas) {
    outAtlas = RgbaTexture{};
    constexpr size_t kPixOffset = 0x60;
    constexpr size_t kClutOffset = 0x8060;
    constexpr size_t kClutStride = 0x200;

    if (carTexFile.size() < kClutOffset + kClutStride) {
        return false;
    }

    const size_t clutCount = (carTexFile.size() - kClutOffset) / kClutStride;
    if (clutCount == 0) {
        return false;
    }
    const size_t safeClutIdx =
        (clutIndex >= 0) ? (static_cast<size_t>(clutIndex) % clutCount) : 0u;
    const uint8_t* clutPtr = carTexFile.data() + kClutOffset + safeClutIdx * kClutStride;
    const uint8_t* pixPtr = carTexFile.data() + kPixOffset;

    // 4x4 grid of 256x256 tiles = 1024x1024 atlas covering all 16 sub-palettes in the 0x200 CLUT.
    outAtlas.width = 1024;
    outAtlas.height = 1024;
    outAtlas.rgba.resize(1024u * 1024u * 4u);

    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            const uint8_t* subPal = clutPtr + (row * 64 + col * 16) * 2;
            const int baseX = col * 256;
            const int baseY = row * 256;
            for (int y = 0; y < 256; ++y) {
                for (int wx = 0; wx < 64; ++wx) {
                    const uint16_t word = readU16Le(pixPtr + (y * 64 + wx) * 2);
                    for (int sub = 0; sub < 4; ++sub) {
                        const uint8_t ci = static_cast<uint8_t>((word >> (sub * 4)) & 0x0Fu);
                        const uint16_t bgr = readU16Le(subPal + ci * 2);
                        const ColorRgba8 c = ps1Bgr555ToRgba(bgr);
                        const int px = baseX + wx * 4 + sub;
                        const int py = baseY + y;
                        const size_t dst = (static_cast<size_t>(py) * 1024u +
                                            static_cast<size_t>(px)) * 4u;
                        outAtlas.rgba[dst + 0] = c.r;
                        outAtlas.rgba[dst + 1] = c.g;
                        outAtlas.rgba[dst + 2] = c.b;
                        outAtlas.rgba[dst + 3] = c.a;
                    }
                }
            }
        }
    }
    return true;
}

bool Ps1Vram::uploadTim(std::span<const uint8_t> timData) {
    if (timData.size() < 20) {
        return false;
    }
    const uint32_t magic = readU32Le(timData.data());
    if ((magic & 0xFFu) != 0x10u) {
        return false;
    }
    const uint32_t flags = readU32Le(timData.data() + 4);
    const bool hasClut = (flags & 0x08u) != 0u;
    size_t pos = 8;

    auto uploadRect = [&](uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint8_t* src, size_t maxBytes) {
        for (uint16_t row = 0; row < h; ++row) {
            const int vy = static_cast<int>(y + row) % kHeight;
            for (uint16_t col = 0; col < w; ++col) {
                const size_t off = (static_cast<size_t>(row) * w + col) * 2;
                if (off + 1 >= maxBytes) {
                    return;
                }
                const int vx = static_cast<int>(x + col) % kWidth;
                words[static_cast<size_t>(vy) * kWidth + static_cast<size_t>(vx)] =
                    readU16Le(src + off);
            }
        }
    };

    if (hasClut) {
        if (pos + 12 > timData.size()) {
            return false;
        }
        const uint32_t clutSize = readU32Le(timData.data() + pos);
        if (clutSize < 12 || pos + clutSize > timData.size()) {
            return false;
        }
        const uint16_t cx = readU16Le(timData.data() + pos + 4);
        const uint16_t cy = readU16Le(timData.data() + pos + 6);
        const uint16_t cw = readU16Le(timData.data() + pos + 8);
        const uint16_t ch = readU16Le(timData.data() + pos + 10);
        uploadRect(cx, cy, cw, ch, timData.data() + pos + 12, clutSize - 12);
        pos += clutSize;
    }

    if (pos + 12 > timData.size()) {
        return false;
    }
    const uint32_t pixSize = readU32Le(timData.data() + pos);
    if (pixSize < 12 || pos + pixSize > timData.size()) {
        return false;
    }
    const uint16_t px = readU16Le(timData.data() + pos + 4);
    const uint16_t py = readU16Le(timData.data() + pos + 6);
    const uint16_t pw = readU16Le(timData.data() + pos + 8);
    const uint16_t ph = readU16Le(timData.data() + pos + 10);
    uploadRect(px, py, pw, ph, timData.data() + pos + 12, pixSize - 12);
    return true;
}

void Ps1Vram::decodePageToRgba(uint16_t tpage, uint16_t clut, RgbaTexture& outTex) const {
    outTex.width = 256;
    outTex.height = 256;
    outTex.rgba.resize(256u * 256u * 4u);

    const int tx = (tpage & 0x0Fu) * 64;
    const int ty = ((tpage >> 4) & 0x01u) * 256;
    const int tp = (tpage >> 7) & 0x03u;
    const int clutX = (clut & 0x3Fu) * 16;
    const int clutY = (clut >> 6) & 0x1FFu;

    for (int v = 0; v < 256; ++v) {
        const int vy = (ty + v) % kHeight;
        for (int u = 0; u < 256; ++u) {
            uint16_t bgr = 0;
            if (tp == 0) {
                const int vx = (tx + (u >> 2)) % kWidth;
                const uint16_t w = words[static_cast<size_t>(vy) * kWidth + static_cast<size_t>(vx)];
                const int idx = (w >> ((u & 3) * 4)) & 0x0F;
                bgr = words[static_cast<size_t>(clutY) * kWidth + static_cast<size_t>((clutX + idx) % kWidth)];
            } else if (tp == 1) {
                const int vx = (tx + (u >> 1)) % kWidth;
                const uint16_t w = words[static_cast<size_t>(vy) * kWidth + static_cast<size_t>(vx)];
                const int idx = (w >> ((u & 1) * 8)) & 0xFF;
                bgr = words[static_cast<size_t>(clutY) * kWidth + static_cast<size_t>((clutX + idx) % kWidth)];
            } else {
                const int vx = (tx + u) % kWidth;
                bgr = words[static_cast<size_t>(vy) * kWidth + static_cast<size_t>(vx)];
            }
            const ColorRgba8 c = ps1Bgr555ToRgba(bgr);
            const size_t dst = (static_cast<size_t>(v) * 256u + static_cast<size_t>(u)) * 4u;
            outTex.rgba[dst + 0] = c.r;
            outTex.rgba[dst + 1] = c.g;
            outTex.rgba[dst + 2] = c.b;
            outTex.rgba[dst + 3] = c.a;
        }
    }
}

bool writeRgbaAsPpm(const RgbaTexture& tex, const std::string& ppmPath) {
    if (!tex.valid() || ppmPath.empty()) {
        return false;
    }
    std::ofstream f(ppmPath, std::ios::binary);
    if (!f.is_open()) {
        return false;
    }
    f << "P6\n" << tex.width << " " << tex.height << "\n255\n";
    std::vector<uint8_t> rgb(static_cast<size_t>(tex.width) * static_cast<size_t>(tex.height) * 3u);
    const size_t pixelCount = static_cast<size_t>(tex.width) * static_cast<size_t>(tex.height);
    for (size_t i = 0; i < pixelCount; ++i) {
        rgb[i * 3 + 0] = tex.rgba[i * 4 + 0];
        rgb[i * 3 + 1] = tex.rgba[i * 4 + 1];
        rgb[i * 3 + 2] = tex.rgba[i * 4 + 2];
    }
    f.write(reinterpret_cast<const char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
    return f.good();
}

}  // namespace disc_internal
}  // namespace turismo
