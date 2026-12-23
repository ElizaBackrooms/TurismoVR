#include "turismo/disc_reader.h"
#include "disc_internal.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>

namespace turismo {

namespace {

constexpr std::array<uint8_t, 12> kMode2Sync = {
    0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00
};

std::string toUpperAscii(std::string_view sv) {
    std::string out(sv);
    for (char& ch : out) {
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    }
    return out;
}

std::string normalizeIsoName(std::string_view sv) {
    while (!sv.empty() && (sv.front() == '/' || sv.front() == '\\')) {
        sv.remove_prefix(1);
    }
    const size_t semi = sv.find(';');
    if (semi != std::string_view::npos) {
        sv = sv.substr(0, semi);
    }
    return toUpperAscii(sv);
}

std::string trimRightSpaces(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\0')) {
        s.pop_back();
    }
    return s;
}

}  // namespace

struct DiscReader::Impl {
    mutable std::ifstream stream;
    mutable std::mutex ioMutex;
    std::string binPath;
    std::string volumeId;
    RegionCode region = RegionCode::Unknown;
    uint32_t totalSectors = 0;
    uint32_t sectorStride = kRawSectorBytes;
    uint32_t userOffset = kMode2UserOffset;
    std::vector<DiscFileEntry> files;
    bool open = false;

    bool readSector2048Unlocked(uint32_t lba, uint8_t out2048[kUserSectorBytes]) const {
        if (!open || lba >= totalSectors) {
            return false;
        }
        const uint64_t bytePos = static_cast<uint64_t>(lba) * sectorStride + userOffset;
        stream.seekg(static_cast<std::streamoff>(bytePos), std::ios::beg);
        if (!stream) {
            stream.clear();
            return false;
        }
        stream.read(reinterpret_cast<char*>(out2048), kUserSectorBytes);
        if (stream.gcount() != static_cast<std::streamsize>(kUserSectorBytes)) {
            stream.clear();
            return false;
        }
        return true;
    }

    bool parseDirectory(uint32_t dirLba, uint32_t dirSize, const std::string& prefix) {
        if (dirSize == 0 || dirSize > 4u * 1024u * 1024u) {
            return false;
        }
        const uint32_t numSectors = (dirSize + kUserSectorBytes - 1) / kUserSectorBytes;
        std::vector<uint8_t> buf(static_cast<size_t>(numSectors) * kUserSectorBytes);
        for (uint32_t i = 0; i < numSectors; ++i) {
            if (!readSector2048Unlocked(dirLba + i, buf.data() + i * kUserSectorBytes)) {
                return false;
            }
        }

        size_t offset = 0;
        while (offset < dirSize) {
            const uint8_t recLen = buf[offset];
            if (recLen == 0) {
                const size_t nextSector = ((offset / kUserSectorBytes) + 1) * kUserSectorBytes;
                if (nextSector >= dirSize) {
                    break;
                }
                offset = nextSector;
                continue;
            }
            if (offset + recLen > buf.size() || recLen < 34) {
                break;
            }

            const uint8_t* rec = buf.data() + offset;
            const uint32_t extentLba = disc_internal::readU32Le(rec + 2);
            const uint32_t extentSize = disc_internal::readU32Le(rec + 10);
            const uint8_t flags = rec[25];
            const uint8_t nameLen = rec[32];

            if (33u + nameLen <= recLen && nameLen > 0) {
                const bool isSpecialDot =
                    (nameLen == 1 && (rec[33] == 0x00 || rec[33] == 0x01));
                if (!isSpecialDot) {
                    std::string rawName(reinterpret_cast<const char*>(rec + 33), nameLen);
                    std::string cleanName = normalizeIsoName(rawName);
                    const bool isDir = (flags & 0x02u) != 0;
                    std::string fullName = prefix.empty() ? cleanName : (prefix + "/" + cleanName);
                    files.push_back(DiscFileEntry{
                        fullName,
                        extentLba,
                        extentSize,
                        isDir
                    });
                    if (isDir && extentLba != dirLba && prefix.size() < 128) {
                        parseDirectory(extentLba, extentSize, fullName);
                    }
                }
            }
            offset += recLen;
        }
        return true;
    }
};

DiscReader::DiscReader() : impl_(std::make_unique<Impl>()) {}
DiscReader::~DiscReader() = default;
DiscReader::DiscReader(DiscReader&&) noexcept = default;
DiscReader& DiscReader::operator=(DiscReader&&) noexcept = default;

bool DiscReader::open(const std::string& binPath) {
    close();

    std::ifstream f(binPath, std::ios::binary | std::ios::ate);
    if (!f.is_open()) {
        return false;
    }
    const std::streamoff fileSizeOff = f.tellg();
    if (fileSizeOff <= 0) {
        return false;
    }
    const uint64_t fileSize = static_cast<uint64_t>(fileSizeOff);

    // Detect raw MODE2/2352 vs plain 2048-byte ISO sector layout.
    uint32_t stride = kRawSectorBytes;
    uint32_t userOff = kMode2UserOffset;
    if (fileSize >= 17ull * kRawSectorBytes) {
        std::array<uint8_t, 24> syncBuf{};
        f.seekg(0, std::ios::beg);
        f.read(reinterpret_cast<char*>(syncBuf.data()), syncBuf.size());
        if (std::memcmp(syncBuf.data(), kMode2Sync.data(), kMode2Sync.size()) == 0) {
            stride = kRawSectorBytes;
            userOff = kMode2UserOffset;
        } else if (fileSize % kUserSectorBytes == 0 && fileSize % kRawSectorBytes != 0) {
            stride = kUserSectorBytes;
            userOff = 0;
        }
    }

    impl_->stream = std::move(f);
    impl_->binPath = binPath;
    impl_->sectorStride = stride;
    impl_->userOffset = userOff;
    impl_->totalSectors = static_cast<uint32_t>(fileSize / stride);
    impl_->open = true;

    // Walk ISO 9660 volume descriptors starting at sector 16 (matching src/GTMENU/cd_dir_read.c).
    uint8_t sec[kUserSectorBytes]{};
    bool foundPvd = false;
    uint32_t rootLba = 0;
    uint32_t rootSize = 0;

    for (uint32_t lba = 16; lba < 64 && lba < impl_->totalSectors; ++lba) {
        if (!impl_->readSector2048Unlocked(lba, sec)) {
            close();
            return false;
        }
        if (std::memcmp(sec + 1, "CD001", 5) != 0) {
            break;
        }
        const uint8_t volType = sec[0];
        if (volType == 255) {
            break;  // Volume Descriptor Set Terminator
        }
        if (volType == 1) {
            // Primary Volume Descriptor
            impl_->volumeId = trimRightSpaces(
                std::string(reinterpret_cast<const char*>(sec + 40), 32));
            rootLba = disc_internal::readU32Le(sec + 156 + 2);
            rootSize = disc_internal::readU32Le(sec + 156 + 10);
            foundPvd = true;
            break;
        }
    }

    if (!foundPvd || rootLba == 0 || rootSize == 0) {
        close();
        return false;
    }

    if (!impl_->parseDirectory(rootLba, rootSize, "")) {
        close();
        return false;
    }

    if (findFile("SCUS_941.94").has_value()) {
        impl_->region = RegionCode::Usa;
    } else if (findFile("SCPS_100.45").has_value()) {
        impl_->region = RegionCode::Japan;
    } else if (findFile("SCES_009.84").has_value()) {
        impl_->region = RegionCode::Europe;
    } else {
        impl_->region = RegionCode::Unknown;
    }

    return true;
}

void DiscReader::close() {
    if (impl_->stream.is_open()) {
        impl_->stream.close();
    }
    impl_->binPath.clear();
    impl_->volumeId.clear();
    impl_->region = RegionCode::Unknown;
    impl_->totalSectors = 0;
    impl_->files.clear();
    impl_->open = false;
}

bool DiscReader::isOpen() const { return impl_->open; }
const std::string& DiscReader::path() const { return impl_->binPath; }
const std::string& DiscReader::volumeId() const { return impl_->volumeId; }
RegionCode DiscReader::region() const { return impl_->region; }
const std::vector<DiscFileEntry>& DiscReader::files() const { return impl_->files; }

std::optional<DiscFileEntry> DiscReader::findFile(std::string_view name) const {
    const std::string target = normalizeIsoName(name);
    for (const auto& entry : impl_->files) {
        if (entry.name == target) {
            return entry;
        }
    }
    // Also allow matching basename if a subdirectory prefix was omitted or included.
    const size_t slash = target.rfind('/');
    const std::string base = (slash != std::string::npos) ? target.substr(slash + 1) : target;
    for (const auto& entry : impl_->files) {
        const size_t eslash = entry.name.rfind('/');
        const std::string ebase =
            (eslash != std::string::npos) ? entry.name.substr(eslash + 1) : entry.name;
        if (ebase == base) {
            return entry;
        }
    }
    return std::nullopt;
}

bool DiscReader::readSector2048(uint32_t lba, uint8_t out2048[kUserSectorBytes]) const {
    std::lock_guard<std::mutex> lock(impl_->ioMutex);
    return impl_->readSector2048Unlocked(lba, out2048);
}

bool DiscReader::readRawSector2352(uint32_t lba, uint8_t out2352[kRawSectorBytes]) const {
    std::lock_guard<std::mutex> lock(impl_->ioMutex);
    if (!impl_->open || lba >= impl_->totalSectors || impl_->sectorStride != kRawSectorBytes) {
        return false;
    }
    const uint64_t bytePos = static_cast<uint64_t>(lba) * kRawSectorBytes;
    impl_->stream.seekg(static_cast<std::streamoff>(bytePos), std::ios::beg);
    if (!impl_->stream) {
        impl_->stream.clear();
        return false;
    }
    impl_->stream.read(reinterpret_cast<char*>(out2352), kRawSectorBytes);
    if (impl_->stream.gcount() != static_cast<std::streamsize>(kRawSectorBytes)) {
        impl_->stream.clear();
        return false;
    }
    return true;
}

bool DiscReader::readBytesAtLba(uint32_t baseLba,
                                uint64_t byteOffset,
                                uint32_t byteSize,
                                std::vector<uint8_t>& outData) const {
    outData.clear();
    if (!impl_->open) {
        return false;
    }
    if (byteSize == 0) {
        return true;
    }

    const uint32_t startLba = baseLba + static_cast<uint32_t>(byteOffset / kUserSectorBytes);
    const uint32_t inSectorOffset = static_cast<uint32_t>(byteOffset % kUserSectorBytes);
    const uint32_t sectorsNeeded =
        (inSectorOffset + byteSize + kUserSectorBytes - 1) / kUserSectorBytes;

    outData.resize(byteSize);
    std::array<uint8_t, kUserSectorBytes> sectorBuf{};
    uint32_t written = 0;

    std::lock_guard<std::mutex> lock(impl_->ioMutex);
    for (uint32_t i = 0; i < sectorsNeeded; ++i) {
        if (!impl_->readSector2048Unlocked(startLba + i, sectorBuf.data())) {
            outData.clear();
            return false;
        }
        const uint32_t srcStart = (i == 0) ? inSectorOffset : 0;
        const uint32_t avail = kUserSectorBytes - srcStart;
        const uint32_t toCopy = std::min(avail, byteSize - written);
        std::memcpy(outData.data() + written, sectorBuf.data() + srcStart, toCopy);
        written += toCopy;
    }
    return true;
}

bool DiscReader::readFile(std::string_view name, std::vector<uint8_t>& outData) const {
    const auto entry = findFile(name);
    if (!entry.has_value() || entry->isDirectory) {
        return false;
    }
    return readBytesAtLba(entry->lba, 0, entry->size, outData);
}

bool DiscReader::openArchive(std::string_view fileName,
                             GtArcHeader& outHeader,
                             uint32_t& outBaseLba) const {
    outHeader = GtArcHeader{};
    outBaseLba = 0;
    const auto entry = findFile(fileName);
    if (!entry.has_value() || entry->isDirectory) {
        return false;
    }
    outBaseLba = entry->lba;

    std::vector<uint8_t> firstSector;
    if (!readBytesAtLba(outBaseLba, 0, kUserSectorBytes, firstSector)) {
        return false;
    }
    if (std::memcmp(firstSector.data(), "@(#)GT-ARC\0\0", 12) != 0) {
        return false;
    }

    outHeader.flags = disc_internal::readU16Le(firstSector.data() + 12);
    outHeader.count = disc_internal::readU16Le(firstSector.data() + 14);
    const uint32_t headerBytes = static_cast<uint32_t>(outHeader.count) * 12u + 16u;

    std::vector<uint8_t> fullHeader;
    if (headerBytes <= kUserSectorBytes) {
        fullHeader = std::move(firstSector);
    } else if (!readBytesAtLba(outBaseLba, 0, headerBytes, fullHeader)) {
        return false;
    }

    outHeader.entries.resize(outHeader.count);
    for (uint16_t i = 0; i < outHeader.count; ++i) {
        const uint8_t* p = fullHeader.data() + 16u + static_cast<size_t>(i) * 12u;
        outHeader.entries[i].offset = disc_internal::readU32Le(p + 0);
        outHeader.entries[i].compSize = disc_internal::readU32Le(p + 4);
        outHeader.entries[i].size = disc_internal::readU32Le(p + 8);
    }
    return true;
}

bool DiscReader::readArchiveEntry(uint32_t baseLba,
                                  const GtArcHeader& header,
                                  uint32_t index,
                                  std::vector<uint8_t>& outData) const {
    outData.clear();
    if (index >= header.entries.size()) {
        return false;
    }
    const GtArcEntry& e = header.entries[index];
    if (e.size == 0) {
        return true;
    }

    if (!header.isCompressed()) {
        const uint32_t entryLba = baseLba + (e.offset / kUserSectorBytes);
        return readBytesAtLba(entryLba, e.offset % kUserSectorBytes, e.size, outData);
    }

    std::vector<uint8_t> compressed;
    const uint32_t readLen = (e.compSize > 0) ? e.compSize : e.size;
    if (!readBytesAtLba(baseLba, e.offset, readLen, compressed)) {
        return false;
    }
    return decompressLz77Stream(compressed, e.size, outData);
}

bool DiscReader::extractBootSplash(RgbaTexture& outSplash) const {
    outSplash = RgbaTexture{};
    if (!isOpen()) {
        return false;
    }

    std::vector<std::string> bootCandidates;
    std::vector<uint8_t> sysCnf;
    if (readFile("SYSTEM.CNF", sysCnf)) {
        const std::string cnf(reinterpret_cast<const char*>(sysCnf.data()), sysCnf.size());
        const size_t pos = cnf.find("cdrom:");
        if (pos != std::string::npos) {
            size_t start = pos + 6;
            while (start < cnf.size() && (cnf[start] == '\\' || cnf[start] == '/')) {
                ++start;
            }
            size_t end = start;
            while (end < cnf.size() && cnf[end] != ';' && cnf[end] != '\r' &&
                   cnf[end] != '\n' && cnf[end] != ' ' && cnf[end] != '\t') {
                ++end;
            }
            if (end > start) {
                bootCandidates.push_back(cnf.substr(start, end - start));
            }
        }
    }
    bootCandidates.emplace_back("SCUS_941.94");
    bootCandidates.emplace_back("SCPS_100.45");
    bootCandidates.emplace_back("SCES_009.84");

    std::vector<uint8_t> exeData;
    for (const auto& name : bootCandidates) {
        if (readFile(name, exeData) && exeData.size() >= 0x820u) {
            break;
        }
        exeData.clear();
    }
    if (exeData.size() < 0x820u || std::memcmp(exeData.data(), "PS-X EXE", 8) != 0) {
        return false;
    }

    const uint32_t pc0 = disc_internal::readU32Le(exeData.data() + 0x10u);
    const uint32_t tAddr = disc_internal::readU32Le(exeData.data() + 0x18u);

    size_t pslzOff = exeData.size();
    if (pc0 >= tAddr + 0x1Cu) {
        const uint64_t expectedOff =
            static_cast<uint64_t>(pc0 - 0x1Cu - tAddr) + 0x800u;
        if (expectedOff + 0x1Cu <= exeData.size() &&
            std::memcmp(exeData.data() + expectedOff, "PSLZ", 4) == 0) {
            pslzOff = static_cast<size_t>(expectedOff);
        }
    }
    if (pslzOff + 0x1Cu > exeData.size()) {
        for (size_t i = 0x800u; i + 0x1Cu <= exeData.size(); i += 4u) {
            if (std::memcmp(exeData.data() + i, "PSLZ", 4) == 0) {
                pslzOff = i;
                break;
            }
        }
    }
    if (pslzOff + 0x1Cu > exeData.size()) {
        return false;
    }

    const uint32_t dstLast = disc_internal::readU32Le(exeData.data() + pslzOff + 4u);
    const uint32_t unpackedSize = disc_internal::readU32Le(exeData.data() + pslzOff + 8u);
    const uint32_t srcLast = disc_internal::readU32Le(exeData.data() + pslzOff + 12u);
    if (unpackedSize == 0 || unpackedSize > (8u * 1024u * 1024u) ||
        srcLast < tAddr || dstLast < tAddr) {
        return false;
    }

    const uint64_t srcOffset = static_cast<uint64_t>(srcLast - tAddr);
    const uint64_t dstOffset = static_cast<uint64_t>(dstLast - tAddr);
    const uint64_t bodyLen = srcOffset + 1u;
    if (dstOffset >= unpackedSize || 0x800u + bodyLen > exeData.size()) {
        return false;
    }

    std::vector<uint8_t> unpacked(unpackedSize, 0);
    std::memcpy(unpacked.data(), exeData.data() + 0x800u, static_cast<size_t>(bodyLen));

    int64_t src = static_cast<int64_t>(srcOffset);
    int64_t dst = static_cast<int64_t>(dstOffset);
    while (src >= 0 && src < dst) {
        uint8_t flags = unpacked[static_cast<size_t>(src--)];
        for (int bit = 0; bit < 8 && src >= 0 && src < dst; ++bit, flags >>= 1) {
            if ((flags & 1u) == 0u) {
                unpacked[static_cast<size_t>(dst--)] = unpacked[static_cast<size_t>(src--)];
            } else {
                if (src < 1) {
                    return false;
                }
                const uint32_t matchLen = static_cast<uint32_t>(unpacked[static_cast<size_t>(src--)]) + 3u;
                const uint32_t b1 = unpacked[static_cast<size_t>(src--)];
                uint32_t dist = 0;
                if ((b1 & 0x80u) == 0u) {
                    dist = (b1 & 0x7Fu) + 1u;
                } else {
                    if (src < 0) {
                        return false;
                    }
                    const uint32_t b2 = unpacked[static_cast<size_t>(src--)];
                    dist = (((b1 & 0x7Fu) << 8) | b2) + 1u;
                }
                for (uint32_t k = 0; k < matchLen && dst >= 0; ++k) {
                    const int64_t ref = dst + static_cast<int64_t>(dist);
                    if (ref >= static_cast<int64_t>(unpackedSize)) {
                        return false;
                    }
                    unpacked[static_cast<size_t>(dst--)] = unpacked[static_cast<size_t>(ref)];
                }
            }
        }
    }

    // Extract the primary @(#)GT-ZIP boot splash TIM (k_boot_splash_main_gtzip, 640x480).
    constexpr std::array<uint8_t, 12> kGtZipMagic = {
        '@', '(', '#', ')', 'G', 'T', '-', 'Z', 'I', 'P', '\0', '\0'
    };
    for (size_t pos = 0; pos + 16u <= unpacked.size(); ++pos) {
        if (std::memcmp(unpacked.data() + pos, kGtZipMagic.data(), kGtZipMagic.size()) != 0) {
            continue;
        }
        std::vector<uint8_t> timBytes;
        if (!decompressGtZip(std::span<const uint8_t>(unpacked).subspan(pos), timBytes)) {
            continue;
        }
        RgbaTexture candidate;
        if (decodeTimToRgba(timBytes, candidate, 0) &&
            candidate.width == 640 && candidate.height == 480) {
            // Boot splash is an opaque full-screen background; preserve black pixels at alpha=255.
            for (size_t i = 3; i < candidate.rgba.size(); i += 4) {
                candidate.rgba[i] = 255;
            }
            outSplash = std::move(candidate);
            return outSplash.valid();
        }
    }
    return false;
}

bool DiscReader::extractTitleBackdrop(RgbaTexture& outBackdrop) const {
    if (!isOpen()) {
        return false;
    }
    GtArcHeader hdr{};
    uint32_t baseLba = 0;
    if (!openArchive("ARCADE2.DAT", hdr, baseLba)) {
        return false;
    }

    std::vector<uint8_t> timBytes;
    for (uint32_t idx : {4u, 5u}) {
        if (idx >= hdr.entries.size()) {
            continue;
        }
        if (!readArchiveEntry(baseLba, hdr, idx, timBytes)) {
            continue;
        }
        RgbaTexture candidate;
        if (decodeTimToRgba(timBytes, candidate, 0) &&
            candidate.width >= 256 && candidate.height >= 200) {
            for (size_t i = 3; i < candidate.rgba.size(); i += 4) {
                candidate.rgba[i] = 255;
            }
            outBackdrop = std::move(candidate);
            return outBackdrop.valid();
        }
    }
    return false;
}

bool DiscReader::extractTitleLogo(RgbaTexture& outLogo) const {
    if (!isOpen()) {
        return false;
    }
    GtArcHeader hdr{};
    uint32_t baseLba = 0;
    if (!openArchive("ARCADE2.DAT", hdr, baseLba) || hdr.entries.size() <= 22u) {
        return false;
    }

    std::vector<uint8_t> timBytes;
    if (!readArchiveEntry(baseLba, hdr, 22u, timBytes)) {
        return false;
    }

    RgbaTexture sheet;
    if (!decodeTimToRgba(timBytes, sheet, 0) || sheet.width < 170 || sheet.height < 84) {
        return false;
    }

    // Crop the official GT1 emblem + "GRAN TURISMO / THE REAL DRIVING SIMULATOR" box,
    // excluding the 3px outer white border and keying out the engine-bay background.
    constexpr int kCropX = 29;
    constexpr int kCropY = 29;
    constexpr int kCropW = 141;
    constexpr int kCropH = 53;

    std::vector<uint8_t> fgMask(static_cast<size_t>(kCropW) * static_cast<size_t>(kCropH), 0);
    for (int y = 0; y < kCropH; ++y) {
        const uint8_t* srcRow = &sheet.rgba[static_cast<size_t>(kCropY + y) * sheet.width * 4u + kCropX * 4u];
        for (int x = 0; x < kCropW; ++x) {
            const int r = srcRow[x * 4 + 0];
            const int g = srcRow[x * 4 + 1];
            const int b = srcRow[x * 4 + 2];
            const int minC = std::min({r, g, b});
            const int maxC = std::max({r, g, b});
            const bool isBlueEmblem = (b >= 135 && r <= 70 && b > g + 10);
            const bool isRedEmblem = (r >= 135 && b <= 65 && r > g + 35);
            const int whiteThresh = (y >= 38) ? 120 : 150;
            const bool isWhiteText = (minC >= whiteThresh && (maxC - minC) <= 50);
            if (isBlueEmblem || isRedEmblem || isWhiteText) {
                fgMask[static_cast<size_t>(y) * kCropW + x] = 1;
            }
        }
    }

    RgbaTexture cropped{};
    cropped.width = kCropW;
    cropped.height = kCropH;
    cropped.rgba.assign(static_cast<size_t>(kCropW) * static_cast<size_t>(kCropH) * 4u, 0);
    for (int y = 0; y < kCropH; ++y) {
        const uint8_t* srcRow = &sheet.rgba[static_cast<size_t>(kCropY + y) * sheet.width * 4u + kCropX * 4u];
        uint8_t* dstRow = &cropped.rgba[static_cast<size_t>(y) * kCropW * 4u];
        for (int x = 0; x < kCropW; ++x) {
            if (fgMask[static_cast<size_t>(y) * kCropW + x]) {
                dstRow[x * 4 + 0] = srcRow[x * 4 + 0];
                dstRow[x * 4 + 1] = srcRow[x * 4 + 1];
                dstRow[x * 4 + 2] = srcRow[x * 4 + 2];
                dstRow[x * 4 + 3] = 255;
            } else {
                bool nearFg = false;
                for (int dy = -1; dy <= 1 && !nearFg; ++dy) {
                    const int ny = y + dy;
                    if (ny < 0 || ny >= kCropH) continue;
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = x + dx;
                        if (nx >= 0 && nx < kCropW && fgMask[static_cast<size_t>(ny) * kCropW + nx]) {
                            nearFg = true;
                            break;
                        }
                    }
                }
                if (nearFg) {
                    dstRow[x * 4 + 0] = 8;
                    dstRow[x * 4 + 1] = 10;
                    dstRow[x * 4 + 2] = 16;
                    dstRow[x * 4 + 3] = 215;
                }
            }
        }
    }
    outLogo = std::move(cropped);
    return outLogo.valid();
}

std::string locateDiscImage(const std::vector<std::string>& extraSearchPaths) {
    std::vector<std::string> candidates;
    candidates.reserve(extraSearchPaths.size() + 8);
    for (const auto& p : extraSearchPaths) {
        if (!p.empty()) {
            candidates.push_back(p);
        }
    }
    candidates.emplace_back("/sdcard/Android/data/com.turismovr.app/files/gt1.bin");
    candidates.emplace_back("/sdcard/TurismoVR/gt1.bin");
    candidates.emplace_back(
        "/mnt/c/Users/flowp/gan turismo/Gran Turismo (USA) (Rev 1)/Gran Turismo (USA) (Rev 1)/Gran Turismo (USA) (Rev 1).bin");
    candidates.emplace_back(
        "C:\\Users\\flowp\\gan turismo\\Gran Turismo (USA) (Rev 1)\\Gran Turismo (USA) (Rev 1)\\Gran Turismo (USA) (Rev 1).bin");

    std::error_code ec;
    for (const auto& candidate : candidates) {
        if (std::filesystem::is_regular_file(candidate, ec)) {
            return candidate;
        }
    }
    return {};
}

}  // namespace turismo
