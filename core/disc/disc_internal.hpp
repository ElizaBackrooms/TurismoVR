#pragma once

#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "turismo/audio.h"
#include "turismo/disc_reader.h"
#include "turismo/types.h"

namespace turismo::disc_internal {

inline uint16_t readU16Le(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline int16_t readS16Le(const uint8_t* p) {
    return static_cast<int16_t>(readU16Le(p));
}

inline uint32_t readU32Le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline int32_t readS32Le(const uint8_t* p) {
    return static_cast<int32_t>(readU32Le(p));
}

inline std::string readFixedAscii(const uint8_t* p, size_t maxLen) {
    size_t len = 0;
    while (len < maxLen && p[len] != '\0') {
        ++len;
    }
    return std::string(reinterpret_cast<const char*>(p), len);
}

// Converts PS1 16-bit BGR555 word to RGBA8888.
// Color 0x0000 is treated as transparent; non-zero pixels are opaque (255).
inline ColorRgba8 ps1Bgr555ToRgba(uint16_t c) {
    if (c == 0) {
        return {0, 0, 0, 0};
    }
    const uint8_t r = static_cast<uint8_t>((c & 0x1Fu) << 3);
    const uint8_t g = static_cast<uint8_t>(((c >> 5) & 0x1Fu) << 3);
    const uint8_t b = static_cast<uint8_t>(((c >> 10) & 0x1Fu) << 3);
    return {
        static_cast<uint8_t>(r | (r >> 5)),
        static_cast<uint8_t>(g | (g >> 5)),
        static_cast<uint8_t>(b | (b >> 5)),
        255
    };
}

// Virtual 1024x512 16-bit PS1 VRAM used to resolve TIMs + (tpage, clut) references.
struct Ps1Vram {
    static constexpr int kWidth = 1024;
    static constexpr int kHeight = 512;
    std::vector<uint16_t> words;

    Ps1Vram() : words(kWidth * kHeight, 0) {}

    bool uploadTim(std::span<const uint8_t> timData);
    void decodePageToRgba(uint16_t tpage, uint16_t clut, RgbaTexture& outTex) const;
};

// Decodes all 16 sub-palettes (4x4 grid of 256x256 tiles) from a CarTexFile
// into a single 1024x1024 RGBA8888 texture atlas.
bool decodeCarTexAtlasRgba(std::span<const uint8_t> carTexFile,
                           int clutIndex,
                           RgbaTexture& outAtlas);

// Writes an RgbaTexture to a binary P6 PPM file (RGB).
bool writeRgbaAsPpm(const RgbaTexture& tex, const std::string& ppmPath);

struct StreamClipInfo {
    uint32_t index = 0;
    uint32_t startSector = 0;
    uint32_t sectorCount = 0;
};

struct SystemCourseEntry {
    std::string key;
    std::string name;
    uint8_t skyIndex = 0;
    bool isNightOrSpecial = false;
    std::array<uint8_t, 16> rawInfo{};
};

struct SystemCarCodeEntry {
    std::string code;
    std::string displayName;
    std::vector<uint16_t> colorIds;
};

struct SystemDat {
    std::vector<SystemCourseEntry> courses;
    std::vector<SystemCarCodeEntry> cars;
    std::vector<MusicTrackInfo> musicTracks;
    std::vector<StreamClipInfo> streamClips;
    uint32_t carinfUncompressedSize = 0;
    std::vector<std::string> envVars;

    bool parse(std::span<const uint8_t> data);
};

bool loadSystemDat(const DiscReader& disc, SystemDat& outSys);

struct CarInfEntry {
    std::string code;
    std::string modelName;
    std::string suffixName;
    uint16_t massKg = 1200;
    uint8_t drivetrain = 0;
    int32_t price = 0;
    uint16_t lengthMm = 4200;
    uint16_t displacementCc = 1998;
    uint16_t powerPs = 200;
    uint16_t powerRpm = 6500;
    uint16_t torqueRaw = 2400;  // 0.1 kgf*m or similar GT1 unit
    uint16_t torqueRpm = 4500;
    int8_t dealerCode = 0;
    uint8_t aspiration = 0;
    std::vector<uint8_t> rawEntry;
};

bool loadCarInfEntries(const DiscReader& disc,
                       const SystemDat& sys,
                       std::vector<CarInfEntry>& outEntries);

bool enumerateMusicTracks(const DiscReader& disc, std::vector<MusicTrackInfo>& outTracks);
bool readMusicTrackRawSectors(const DiscReader& disc,
                              uint32_t trackIndex,
                              uint32_t maxSectors,
                              std::vector<uint8_t>& outRawSectors);
bool enumerateStreamClips(const DiscReader& disc, std::vector<StreamClipInfo>& outClips);

}  // namespace turismo::disc_internal
