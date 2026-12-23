#include "disc_internal.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>

namespace turismo::disc_internal {

namespace {

size_t align4(size_t v) {
    return (v + 3u) & ~size_t{3};
}

bool readPackedStrings(std::span<const uint8_t> data,
                       size_t& pos,
                       int count,
                       std::vector<std::string>& out) {
    out.clear();
    out.reserve(static_cast<size_t>(std::max(0, count)));
    for (int i = 0; i < count; ++i) {
        if (pos >= data.size()) {
            return false;
        }
        const uint8_t len = data[pos];
        if (pos + 1u + len > data.size()) {
            return false;
        }
        std::string s = readFixedAscii(data.data() + pos + 1u, len);
        out.push_back(std::move(s));
        pos += 1u + len;
    }
    pos = align4(pos);
    return true;
}

bool readPackedU16Lists(std::span<const uint8_t> data,
                        size_t& pos,
                        int count,
                        std::vector<std::vector<uint16_t>>& out) {
    out.clear();
    out.reserve(static_cast<size_t>(std::max(0, count)));
    for (int i = 0; i < count; ++i) {
        if (pos >= data.size()) {
            return false;
        }
        const uint8_t n = data[pos];
        if (pos + 1u + static_cast<size_t>(n) * 2u > data.size()) {
            return false;
        }
        std::vector<uint16_t> list(n);
        for (uint8_t j = 0; j < n; ++j) {
            list[j] = readU16Le(data.data() + pos + 1u + static_cast<size_t>(j) * 2u);
        }
        out.push_back(std::move(list));
        pos += 1u + static_cast<size_t>(n) * 2u;
    }
    pos = align4(pos);
    return true;
}

std::string toLowerAscii(std::string_view sv) {
    std::string out(sv);
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

}  // namespace

bool SystemDat::parse(std::span<const uint8_t> data) {
    courses.clear();
    cars.clear();
    musicTracks.clear();
    streamClips.clear();
    envVars.clear();
    carinfUncompressedSize = 0;

    if (data.size() < 72 || std::memcmp(data.data(), "@(#)GTENV\0", 10) != 0) {
        return false;
    }

    const int n0 = readS16Le(data.data() + 12);  // courses
    const int n1 = readS16Le(data.data() + 14);  // carcodes
    const int n2 = readS16Le(data.data() + 16);
    const int n3 = readS16Le(data.data() + 18);  // music tracks
    const int n4 = readS16Le(data.data() + 20);  // stream clips
    if (n0 < 0 || n1 < 0 || n2 < 0 || n3 < 0 || n4 < 0) {
        return false;
    }

    size_t pos = 72;  // 0x48

    std::vector<std::string> courseKeys;
    if (!readPackedStrings(data, pos, n0, courseKeys)) {
        return false;
    }
    if (pos + static_cast<size_t>(n0) * 16u > data.size()) {
        return false;
    }
    const size_t courseInfoOff = pos;
    pos = align4(pos + static_cast<size_t>(n0) * 16u);

    std::vector<std::string> courseNames;
    if (!readPackedStrings(data, pos, n0, courseNames)) {
        return false;
    }

    courses.resize(static_cast<size_t>(n0));
    for (int i = 0; i < n0; ++i) {
        auto& c = courses[static_cast<size_t>(i)];
        c.key = courseKeys[static_cast<size_t>(i)];
        c.name = courseNames[static_cast<size_t>(i)];
        const uint8_t* infoPtr = data.data() + courseInfoOff + static_cast<size_t>(i) * 16u;
        std::memcpy(c.rawInfo.data(), infoPtr, 16);
        c.skyIndex = infoPtr[0] & 0x7Fu;
        c.isNightOrSpecial = (infoPtr[0] & 0x80u) != 0u;
    }

    // p24: carcode table (32-byte header + n1 * 6 bytes)
    if (pos + 32u + static_cast<size_t>(n1) * 6u > data.size()) {
        return false;
    }
    const size_t carcodeOff = pos + 32u;
    pos = align4(pos + 32u + static_cast<size_t>(n1) * 6u);

    // p28: packed u16 color lists per carcode
    std::vector<std::vector<uint16_t>> colorLists;
    if (!readPackedU16Lists(data, pos, n1, colorLists)) {
        return false;
    }

    // p2c: display names per carcode
    std::vector<std::string> carNames;
    if (!readPackedStrings(data, pos, n1, carNames)) {
        return false;
    }

    cars.resize(static_cast<size_t>(n1));
    for (int i = 0; i < n1; ++i) {
        auto& car = cars[static_cast<size_t>(i)];
        car.code = readFixedAscii(data.data() + carcodeOff + static_cast<size_t>(i) * 6u, 6);
        std::string disp = carNames[static_cast<size_t>(i)];
        if (!disp.empty() && static_cast<uint8_t>(disp.front()) == 0x7Fu) {
            disp.erase(disp.begin());
        }
        car.displayName = std::move(disp);
        car.colorIds = std::move(colorLists[static_cast<size_t>(i)]);
    }

    // p30: n2 * 2 bytes
    if (pos + static_cast<size_t>(n2) * 2u > data.size()) {
        return false;
    }
    pos = align4(pos + static_cast<size_t>(n2) * 2u);

    // p34: music track names (n3)
    std::vector<std::string> musicNames;
    if (!readPackedStrings(data, pos, n3, musicNames)) {
        return false;
    }

    // p38: XaTrack { s32 offset; s32 sectors; } (n3 * 8)
    if (pos + static_cast<size_t>(n3) * 8u > data.size()) {
        return false;
    }
    musicTracks.resize(static_cast<size_t>(n3));
    for (int i = 0; i < n3; ++i) {
        const uint8_t* xp = data.data() + pos + static_cast<size_t>(i) * 8u;
        const int32_t offsetSec = readS32Le(xp + 0);
        const int32_t countSec = readS32Le(xp + 4);
        MusicTrackInfo info{};
        info.index = static_cast<uint32_t>(i);
        info.startSector = static_cast<uint32_t>(std::max(0, offsetSec));
        info.sectorCount = static_cast<uint32_t>(std::max(0, countSec));
        info.title = musicNames[static_cast<size_t>(i)];
        musicTracks[static_cast<size_t>(i)] = std::move(info);
    }
    pos = align4(pos + static_cast<size_t>(n3) * 8u);

    // p3c: n3 strings
    std::vector<std::string> unusedMusicExtra;
    if (!readPackedStrings(data, pos, n3, unusedMusicExtra)) {
        return false;
    }

    // p40: STREAM.DAT clips (n4 * 8)
    if (pos + static_cast<size_t>(n4) * 8u > data.size()) {
        return false;
    }
    streamClips.resize(static_cast<size_t>(n4));
    for (int i = 0; i < n4; ++i) {
        const uint8_t* sp = data.data() + pos + static_cast<size_t>(i) * 8u;
        const int32_t offsetSec = readS32Le(sp + 0);
        const int32_t countSec = readS32Le(sp + 4);
        streamClips[static_cast<size_t>(i)] = StreamClipInfo{
            static_cast<uint32_t>(i),
            static_cast<uint32_t>(std::max(0, offsetSec)),
            static_cast<uint32_t>(std::max(0, countSec))
        };
    }
    pos = align4(pos + static_cast<size_t>(n4) * 8u);

    // p44: NUL-terminated KEY=VALUE environment strings
    while (pos < data.size()) {
        if (data[pos] == '\0') {
            break;
        }
        size_t end = pos;
        while (end < data.size() && data[end] != '\0') {
            ++end;
        }
        std::string kv(reinterpret_cast<const char*>(data.data() + pos), end - pos);
        const std::string lower = toLowerAscii(kv);
        if (lower.rfind("carinf.file=", 0) == 0) {
            const size_t comma = kv.find(',');
            if (comma != std::string::npos) {
                carinfUncompressedSize = static_cast<uint32_t>(
                    std::strtoul(kv.c_str() + comma + 1, nullptr, 10));
            }
        }
        envVars.push_back(std::move(kv));
        pos = end + 1u;
    }

    return true;
}

bool loadSystemDat(const DiscReader& disc, SystemDat& outSys) {
    std::vector<uint8_t> raw;
    if (!disc.readFile("SYSTEM.DAT", raw)) {
        return false;
    }
    return outSys.parse(raw);
}

bool loadCarInfEntries(const DiscReader& disc,
                       const SystemDat& sys,
                       std::vector<CarInfEntry>& outEntries) {
    outEntries.clear();
    std::vector<uint8_t> compressed;
    if (!disc.readFile("CARINF.DAT", compressed)) {
        return false;
    }

    const uint32_t unpackedSize =
        (sys.carinfUncompressedSize > 0) ? sys.carinfUncompressedSize : 483784u;

    std::vector<uint8_t> buf;
    if (compressed.size() >= 12 && std::memcmp(compressed.data(), "@(#)GT-ARC", 10) == 0) {
        buf = std::move(compressed);
    } else if (!decompressLz77Stream(compressed, unpackedSize, buf)) {
        return false;
    }

    if (buf.size() < 16u + 39u * 12u) {
        return false;
    }

    // Table 13 (0x0D) holds base CarDbEntry records.
    const uint32_t t13Off = readU32Le(buf.data() + 16u + 13u * 12u);
    if (t13Off + 24u > buf.size()) {
        return false;
    }

    const uint16_t count = readU16Le(buf.data() + t13Off + 14u);
    const int32_t stride = readS32Le(buf.data() + t13Off + 20u);
    if (stride < 420 || t13Off + 24u + static_cast<size_t>(count) * static_cast<size_t>(stride) > buf.size()) {
        return false;
    }

    // Parse string groups following the entry array (matching src/GTMENU/init_string_table_ptrs.c).
    std::vector<std::vector<std::string>> stringGroups;
    size_t strBase = static_cast<size_t>(t13Off) + 24u +
                     static_cast<size_t>(count) * static_cast<size_t>(stride);
    if (strBase + 4u <= buf.size()) {
        const int32_t groupCount = readS32Le(buf.data() + strBase);
        if (groupCount > 0 && strBase + 4u + static_cast<size_t>(groupCount) * 4u <= buf.size()) {
            size_t p = strBase + 4u + static_cast<size_t>(groupCount) * 4u;
            stringGroups.resize(static_cast<size_t>(groupCount));
            for (int32_t g = 0; g < groupCount && p + 2u <= buf.size(); ++g) {
                const uint16_t sc = readU16Le(buf.data() + p);
                p += 2u;
                auto& strs = stringGroups[static_cast<size_t>(g)];
                strs.reserve(sc);
                for (uint16_t si = 0; si < sc && p < buf.size(); ++si) {
                    const uint8_t slen = buf[p];
                    if (p + 1u + slen >= buf.size()) {
                        p = buf.size();
                        break;
                    }
                    strs.emplace_back(reinterpret_cast<const char*>(buf.data() + p + 1u), slen);
                    p += static_cast<size_t>(slen) + 2u;
                }
                if ((p & 1u) != 0u) {
                    ++p;
                }
            }
        }
    }

    auto lookupStr = [&](uint32_t key) -> std::string {
        const uint32_t grp = key >> 16;
        const uint32_t idx = key & 0xFFFFu;
        if (grp < stringGroups.size() && idx < stringGroups[grp].size()) {
            return stringGroups[grp][idx];
        }
        return {};
    };

    const bool western = (disc.region() != RegionCode::Japan);
    outEntries.resize(count);
    for (uint16_t i = 0; i < count; ++i) {
        const uint8_t* ep = buf.data() + t13Off + 24u + static_cast<size_t>(i) * static_cast<size_t>(stride);
        auto& e = outEntries[i];
        e.code = readFixedAscii(ep, 16);
        e.massKg = readU16Le(ep + 90);
        e.drivetrain = ep[138];
        e.price = readS32Le(ep + 388);
        if (western) {
            const uint32_t mKey = readU32Le(ep + 392);
            const uint32_t sKey = readU32Le(ep + 396);
            e.modelName = lookupStr(mKey);
            e.suffixName = lookupStr(sKey);
            e.lengthMm = readU16Le(ep + 404);
            e.displacementCc = readU16Le(ep + 406);
            e.powerPs = readU16Le(ep + 408);
            e.powerRpm = readU16Le(ep + 410);
            e.torqueRaw = readU16Le(ep + 412);
            e.torqueRpm = readU16Le(ep + 414);
            e.dealerCode = static_cast<int8_t>(ep[416]);
            e.aspiration = ep[419];
        } else {
            const uint32_t mKey = readU32Le(ep + 396);
            const uint32_t sKey = readU32Le(ep + 404);
            e.modelName = lookupStr(mKey);
            e.suffixName = lookupStr(sKey);
            e.lengthMm = readU16Le(ep + 432);
            e.displacementCc = readU16Le(ep + 434);
            e.powerPs = readU16Le(ep + 436);
            e.powerRpm = readU16Le(ep + 438);
            e.torqueRaw = readU16Le(ep + 440);
            e.torqueRpm = readU16Le(ep + 442);
            e.dealerCode = static_cast<int8_t>(ep[444]);
        }
        e.rawEntry.assign(ep, ep + stride);
    }
    return true;
}

bool enumerateMusicTracks(const DiscReader& disc, std::vector<MusicTrackInfo>& outTracks) {
    SystemDat sys;
    if (!loadSystemDat(disc, sys)) {
        return false;
    }
    outTracks = std::move(sys.musicTracks);
    return !outTracks.empty();
}

bool readMusicTrackRawSectors(const DiscReader& disc,
                              uint32_t trackIndex,
                              uint32_t maxSectors,
                              std::vector<uint8_t>& outRawSectors) {
    outRawSectors.clear();
    const auto musicFile = disc.findFile("MUSIC.DAT");
    if (!musicFile.has_value()) {
        return false;
    }
    SystemDat sys;
    if (!loadSystemDat(disc, sys) || trackIndex >= sys.musicTracks.size()) {
        return false;
    }
    const auto& trk = sys.musicTracks[trackIndex];
    const uint32_t count = std::min(trk.sectorCount, maxSectors);
    outRawSectors.resize(static_cast<size_t>(count) * kRawSectorBytes);
    for (uint32_t i = 0; i < count; ++i) {
        if (!disc.readRawSector2352(musicFile->lba + trk.startSector + i,
                                    outRawSectors.data() + static_cast<size_t>(i) * kRawSectorBytes)) {
            outRawSectors.clear();
            return false;
        }
    }
    return true;
}

bool enumerateStreamClips(const DiscReader& disc, std::vector<StreamClipInfo>& outClips) {
    SystemDat sys;
    if (!loadSystemDat(disc, sys)) {
        return false;
    }
    outClips = std::move(sys.streamClips);
    return !outClips.empty();
}

}  // namespace turismo::disc_internal
