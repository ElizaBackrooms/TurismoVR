#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "turismo/types.h"

namespace turismo {

inline constexpr uint32_t kRawSectorBytes = 2352;
inline constexpr uint32_t kMode2UserOffset = 24;
inline constexpr uint32_t kUserSectorBytes = 2048;
inline constexpr uint32_t kXaPayloadBytes = 2336;
inline constexpr uint16_t kGtArcCompressedFlag = 0x8000;

struct DiscFileEntry {
    std::string name;
    uint32_t lba = 0;
    uint32_t size = 0;
    bool isDirectory = false;
};

struct GtArcEntry {
    uint32_t offset = 0;
    uint32_t compSize = 0;
    uint32_t size = 0;
};

struct GtArcHeader {
    uint16_t flags = 0;
    uint16_t count = 0;
    std::vector<GtArcEntry> entries;

    bool isCompressed() const {
        return (flags & kGtArcCompressedFlag) != 0;
    }
};

struct RgbaTexture {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> rgba;  // width * height * 4 bytes (RGBA8888)

    bool valid() const {
        return width > 0 && height > 0 &&
               rgba.size() == static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    }
};

class DiscReader {
public:
    DiscReader();
    ~DiscReader();
    DiscReader(DiscReader&&) noexcept;
    DiscReader& operator=(DiscReader&&) noexcept;
    DiscReader(const DiscReader&) = delete;
    DiscReader& operator=(const DiscReader&) = delete;

    bool open(const std::string& binPath);
    void close();

    bool isOpen() const;
    const std::string& path() const;
    const std::string& volumeId() const;
    RegionCode region() const;

    const std::vector<DiscFileEntry>& files() const;
    std::optional<DiscFileEntry> findFile(std::string_view name) const;

    // Reads 2048-byte Mode2/Form1 user payload at LBA.
    bool readSector2048(uint32_t lba, uint8_t out2048[kUserSectorBytes]) const;

    // Reads raw 2352-byte sector at LBA (used for CD-XA Mode2/Form2 music & FMV).
    bool readRawSector2352(uint32_t lba, uint8_t out2352[kRawSectorBytes]) const;

    // Reads an entire ISO9660 file into outData.
    bool readFile(std::string_view name, std::vector<uint8_t>& outData) const;

    // Reads byte range starting at baseLba * 2048 + byteOffset in user-data space.
    bool readBytesAtLba(uint32_t baseLba,
                        uint64_t byteOffset,
                        uint32_t byteSize,
                        std::vector<uint8_t>& outData) const;

    // Opens a @(#)GT-ARC archive header from an ISO file.
    bool openArchive(std::string_view fileName,
                     GtArcHeader& outHeader,
                     uint32_t& outBaseLba) const;

    // Reads and (if header.isCompressed()) decompresses an @(#)GT-ARC entry.
    bool readArchiveEntry(uint32_t baseLba,
                          const GtArcHeader& header,
                          uint32_t index,
                          std::vector<uint8_t>& outData) const;

    // Extracts the GT1 boot splash image into RGBA8888.
    bool extractBootSplash(RgbaTexture& outSplash) const;

    // Extracts the 1997 GT1 arcade title backdrop & official logo from ARCADE2.DAT.
    bool extractTitleBackdrop(RgbaTexture& outBackdrop) const;
    bool extractTitleLogo(RgbaTexture& outLogo) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Decompresses a @(#)GT-ZIP container (12-byte magic + 4-byte LE size + forward LZ77).
bool decompressGtZip(std::span<const uint8_t> input, std::vector<uint8_t>& output);

// Decompresses a raw forward LZ77 stream (as used inside compressed @(#)GT-ARC entries).
bool decompressLz77Stream(std::span<const uint8_t> stream,
                          uint32_t uncompressedSize,
                          std::vector<uint8_t>& output);

// Decodes a PlayStation TIM image into RGBA8888.
bool decodeTimToRgba(std::span<const uint8_t> timData,
                     RgbaTexture& outTex,
                     int clutIndex = 0);

// Decodes a CAR.DAT raw VRAM image (64x256 16-bit words -> 256x256 4bpp or 128x256 8bpp)
// using a 0x200-byte PS1 BGR555 CLUT into RGBA8888.
bool decodeCarTexToRgba(std::span<const uint8_t> carTexFile,
                        int clutIndex,
                        RgbaTexture& outTex);

// Checks Quest 3 primary & fallback paths plus optional extra paths for gt1.bin.
std::string locateDiscImage(const std::vector<std::string>& extraSearchPaths = {});

}  // namespace turismo
