#include "turismo/audio.h"
#include "../disc/disc_internal.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>
#include <vector>

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wpedantic"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wsign-conversion"
#endif
#define DR_MP3_IMPLEMENTATION
#include "dr_mp3.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#ifndef TURISMO_HOST_BUILD
#include <aaudio/AAudio.h>
#include <android/log.h>
#endif

namespace turismo {

namespace {

using disc_internal::readS16Le;
using disc_internal::readU16Le;
using disc_internal::readU32Le;

constexpr float kTwoPi = 6.28318530717958647692f;

// Standard PS1 SPU ADPCM 5-filter prediction coefficients (Q6 fixed point).
constexpr int32_t kSpuFilterPos[5] = {0, 60, 115, 98, 122};
constexpr int32_t kSpuFilterNeg[5] = {0, 0, -52, -55, -60};

// CD-XA uses the first 4 PS1 ADPCM filters.
constexpr int32_t kXaFilterPos[4] = {0, 60, 115, 98};
constexpr int32_t kXaFilterNeg[4] = {0, 0, -52, -55};

struct WavStreamInfo {
    uint64_t dataOffset = 0;
    uint64_t dataSize = 0;
    uint32_t sampleRate = 44100;
    uint16_t formatTag = 1;
    uint16_t channels = 2;
    uint16_t bitsPerSample = 16;
    uint16_t blockAlign = 4;
};

bool parseWavHeader(std::ifstream& f, WavStreamInfo& out) {
    uint8_t riff[12]{};
    f.seekg(0, std::ios::beg);
    if (!f.read(reinterpret_cast<char*>(riff), 12)) {
        return false;
    }
    if (std::memcmp(riff, "RIFF", 4) != 0 || std::memcmp(riff + 8, "WAVE", 4) != 0) {
        return false;
    }

    bool gotFmt = false;
    bool gotData = false;
    while (f) {
        uint8_t chHdr[8]{};
        if (!f.read(reinterpret_cast<char*>(chHdr), 8)) {
            break;
        }
        const uint32_t chunkSize = readU32Le(chHdr + 4);
        const std::streamoff payloadPos = f.tellg();
        if (std::memcmp(chHdr, "fmt ", 4) == 0 && chunkSize >= 16) {
            uint8_t fmt[40]{};
            const uint32_t toRead = std::min<uint32_t>(chunkSize, sizeof(fmt));
            if (!f.read(reinterpret_cast<char*>(fmt), toRead)) {
                return false;
            }
            out.formatTag = readU16Le(fmt + 0);
            out.channels = readU16Le(fmt + 2);
            out.sampleRate = readU32Le(fmt + 4);
            out.blockAlign = readU16Le(fmt + 12);
            out.bitsPerSample = readU16Le(fmt + 14);
            if (out.formatTag == 0xFFFE && chunkSize >= 40) {
                out.formatTag = readU16Le(fmt + 24);
            }
            gotFmt = (out.formatTag == 1 || out.formatTag == 3) &&
                     (out.channels >= 1 && out.channels <= 2) &&
                     (out.sampleRate >= 8000 && out.sampleRate <= 192000) &&
                     (out.blockAlign > 0);
        } else if (std::memcmp(chHdr, "data", 4) == 0) {
            out.dataOffset = static_cast<uint64_t>(payloadPos);
            out.dataSize = chunkSize;
            gotData = (chunkSize > 0);
            if (gotFmt && gotData) {
                return true;
            }
        }
        const uint64_t advance = static_cast<uint64_t>(chunkSize) + (chunkSize & 1u);
        f.seekg(payloadPos + static_cast<std::streamoff>(advance), std::ios::beg);
    }
    return gotFmt && gotData;
}

void convertWavBytesToStereoS16(const uint8_t* src,
                                size_t byteCount,
                                const WavStreamInfo& info,
                                std::vector<int16_t>& outStereo) {
    if (info.blockAlign == 0) {
        return;
    }
    const size_t frameCount = byteCount / info.blockAlign;
    const size_t bpsBytes = std::max<size_t>(1, info.bitsPerSample / 8u);
    auto readSample = [&](const uint8_t* p) -> int16_t {
        if (info.formatTag == 3 && info.bitsPerSample == 32) {
            float fv = 0.0f;
            std::memcpy(&fv, p, 4);
            fv = std::isfinite(fv) ? std::clamp(fv, -1.0f, 1.0f) : 0.0f;
            return static_cast<int16_t>(std::lrintf(fv * 32767.0f));
        }
        if (info.bitsPerSample == 8) {
            return static_cast<int16_t>((static_cast<int32_t>(p[0]) - 128) << 8);
        }
        if (info.bitsPerSample == 16) {
            return readS16Le(p);
        }
        if (info.bitsPerSample == 24) {
            const int32_t s24 = (static_cast<int32_t>(static_cast<int8_t>(p[2])) << 16) |
                                (static_cast<int32_t>(p[1]) << 8) |
                                static_cast<int32_t>(p[0]);
            return static_cast<int16_t>(s24 >> 8);
        }
        if (info.bitsPerSample == 32) {
            const int32_t s32 = static_cast<int32_t>(readU32Le(p));
            return static_cast<int16_t>(s32 >> 16);
        }
        return 0;
    };

    outStereo.reserve(outStereo.size() + frameCount * 2u);
    for (size_t i = 0; i < frameCount; ++i) {
        const uint8_t* frame = src + i * info.blockAlign;
        const int16_t l = readSample(frame);
        const int16_t r = (info.channels >= 2 && bpsBytes * 2 <= info.blockAlign)
            ? readSample(frame + bpsBytes)
            : l;
        outStereo.push_back(l);
        outStereo.push_back(r);
    }
}

std::string toLowerAscii(std::string_view sv) {
    std::string out(sv);
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

struct XaDecodeState {
    int32_t old[2] = {0, 0};
    int32_t older[2] = {0, 0};
};

bool decodeCdXaSectorWithState(const uint8_t rawSector2352[kRawSectorBytes],
                               XaDecodeState& state,
                               std::vector<int16_t>& outStereoPcm,
                               uint32_t& outSampleRate) {
    outStereoPcm.clear();
    if (!rawSector2352) {
        return false;
    }

    // Verify Mode 2, Form 2, Audio sector flags in CD header + XA subheader.
    const uint8_t mode = rawSector2352[15];
    const uint8_t submode = rawSector2352[18];
    if (mode != 2 || (submode & 0x24) != 0x24) {
        return false;
    }

    const uint8_t coding = rawSector2352[19];
    const bool stereo = (coding & 0x01) != 0;
    const bool halfRate = (coding & 0x04) != 0;
    const bool eightBit = (coding & 0x10) != 0;
    outSampleRate = halfRate ? 18900u : 37800u;

    const uint8_t* payload = rawSector2352 + 24;
    constexpr int kSoundGroups = 18;
    constexpr int kGroupBytes = 128;

    outStereoPcm.reserve(stereo ? (kSoundGroups * 4 * 28 * 2) : (kSoundGroups * 8 * 28 * 2));

    auto decodeSample = [&](int32_t shiftedNib, int shift, int filter, int ch) -> int16_t {
        const int32_t pred =
            (state.old[ch] * kXaFilterPos[filter] + state.older[ch] * kXaFilterNeg[filter] + 32) >> 6;
        int32_t sample = (shiftedNib >> shift) + pred;
        sample = std::clamp(sample, -32768, 32767);
        state.older[ch] = state.old[ch];
        state.old[ch] = sample;
        return static_cast<int16_t>(sample);
    };

    for (int g = 0; g < kSoundGroups; ++g) {
        const uint8_t* grp = payload + g * kGroupBytes;

        if (!eightBit) {
            // 4-bit ADPCM: 8 sound units x 28 samples.
            // Verified against retail GT1 MUSIC.DAT:
            //   grp[0..3] == grp[4..7] (SU 0..3), grp[8..11] == grp[12..15] (SU 4..7).
            uint8_t params[8];
            for (int u = 0; u < 4; ++u) {
                params[u] = grp[u];
                params[u + 4] = grp[8 + u];
            }

            if (stereo) {
                for (int pair = 0; pair < 4; ++pair) {
                    const int uL = pair * 2;
                    const int uR = pair * 2 + 1;
                    int shiftL = params[uL] & 0x0F;
                    if (shiftL > 12) shiftL = 9;
                    const int filterL = (params[uL] >> 4) & 0x03;

                    int shiftR = params[uR] & 0x0F;
                    if (shiftR > 12) shiftR = 9;
                    const int filterR = (params[uR] >> 4) & 0x03;

                    for (int s = 0; s < 28; ++s) {
                        const uint32_t word = readU32Le(grp + 16 + s * 4);
                        const int32_t nibL = static_cast<int16_t>(((word >> (uL * 4)) & 0x0F) << 12);
                        const int32_t nibR = static_cast<int16_t>(((word >> (uR * 4)) & 0x0F) << 12);
                        outStereoPcm.push_back(decodeSample(nibL, shiftL, filterL, 0));
                        outStereoPcm.push_back(decodeSample(nibR, shiftR, filterR, 1));
                    }
                }
            } else {
                for (int u = 0; u < 8; ++u) {
                    int shift = params[u] & 0x0F;
                    if (shift > 12) shift = 9;
                    const int filter = (params[u] >> 4) & 0x03;
                    for (int s = 0; s < 28; ++s) {
                        const uint32_t word = readU32Le(grp + 16 + s * 4);
                        const int32_t nib = static_cast<int16_t>(((word >> (u * 4)) & 0x0F) << 12);
                        const int16_t mono = decodeSample(nib, shift, filter, 0);
                        outStereoPcm.push_back(mono);
                        outStereoPcm.push_back(mono);
                    }
                }
            }
        } else {
            // 8-bit ADPCM: 4 sound units x 28 samples.
            const uint8_t* params = grp;
            if (stereo) {
                for (int pair = 0; pair < 2; ++pair) {
                    const int uL = pair * 2;
                    const int uR = pair * 2 + 1;
                    int shiftL = params[uL] & 0x0F;
                    if (shiftL > 8) shiftL = 8;
                    const int filterL = (params[uL] >> 4) & 0x03;

                    int shiftR = params[uR] & 0x0F;
                    if (shiftR > 8) shiftR = 8;
                    const int filterR = (params[uR] >> 4) & 0x03;

                    for (int s = 0; s < 28; ++s) {
                        const uint32_t word = readU32Le(grp + 16 + s * 4);
                        const int32_t byteL = static_cast<int16_t>(((word >> (uL * 8)) & 0xFF) << 8);
                        const int32_t byteR = static_cast<int16_t>(((word >> (uR * 8)) & 0xFF) << 8);
                        outStereoPcm.push_back(decodeSample(byteL, shiftL, filterL, 0));
                        outStereoPcm.push_back(decodeSample(byteR, shiftR, filterR, 1));
                    }
                }
            } else {
                for (int u = 0; u < 4; ++u) {
                    int shift = params[u] & 0x0F;
                    if (shift > 8) shift = 8;
                    const int filter = (params[u] >> 4) & 0x03;
                    for (int s = 0; s < 28; ++s) {
                        const uint32_t word = readU32Le(grp + 16 + s * 4);
                        const int32_t b = static_cast<int16_t>(((word >> (u * 8)) & 0xFF) << 8);
                        const int16_t mono = decodeSample(b, shift, filter, 0);
                        outStereoPcm.push_back(mono);
                        outStereoPcm.push_back(mono);
                    }
                }
            }
        }
    }

    return !outStereoPcm.empty();
}

struct EngineBand {
    int16_t div = 1000;
    int16_t minRpm = 0;
    int16_t maxRpm = 10000;
    float vol = 1.0f;
    uint32_t mul = 0x1000;
    SpuAdpcmSample sample;
};

struct EngineVoiceBank {
    std::vector<EngineBand> bands;
    double phase0 = 0.0;
    double phase1 = 0.0;
    int curBand0 = -1;
    int curBand1 = -1;
    float envGain0 = 1.0f;
    float envGain1 = 1.0f;
};

bool parseEngnBank(const std::vector<uint8_t>& entryBytes,
                   uint32_t groupIdx,
                   std::vector<EngineBand>& outBands) {
    outBands.clear();
    // ENGN header layout verified from turismo-decomp/src/GTMAIN/engine_sound.c and retail SOUND.DAT:
    //   +0x00: magic "ENGN" (0x4E474E45)
    //   +0x04: base
    //   +0x08: header_size
    //   +0x0C: spu_base
    //   +0x10: spu_data_size
    //   +0x14: spu_data_ptr (relocated relative to base)
    //   +0x18: groups[0] { u32 count, u32 samples_ptr }
    //   +0x20: groups[1] { u32 count, u32 samples_ptr }
    if (entryBytes.size() < 0x28 || groupIdx >= 2) {
        return false;
    }
    if (readU32Le(entryBytes.data() + 0x00) != 0x4E474E45u) {
        return false;
    }
    const uint32_t base = readU32Le(entryBytes.data() + 0x04);
    const uint32_t spuBase = readU32Le(entryBytes.data() + 0x0C);
    const uint32_t spuDataSize = readU32Le(entryBytes.data() + 0x10);
    const uint32_t spuDataPtr = readU32Le(entryBytes.data() + 0x14);
    if (spuDataPtr < base) {
        return false;
    }
    const uint32_t spuDataOff = spuDataPtr - base;
    if (spuDataOff > entryBytes.size()) {
        return false;
    }
    const uint32_t spuEnd = std::min<uint32_t>(
        static_cast<uint32_t>(entryBytes.size()), spuDataOff + spuDataSize);

    const uint32_t grpOff = 0x18u + groupIdx * 8u;
    const uint32_t count = readU32Le(entryBytes.data() + grpOff);
    const uint32_t samplesPtr = readU32Le(entryBytes.data() + grpOff + 4);
    if (count == 0 || count > 64 || samplesPtr < base) {
        return false;
    }
    const uint32_t samplesOff = samplesPtr - base;
    if (samplesOff + count * 16u > entryBytes.size()) {
        return false;
    }

    struct RawBand {
        int16_t div;
        int16_t minRpm;
        int16_t maxRpm;
        int16_t vol;
        uint32_t mul;
        uint32_t spuOff;
    };
    std::vector<RawBand> raw(count);
    std::vector<uint32_t> sortedOffs;
    sortedOffs.reserve(count + 1);
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* p = entryBytes.data() + samplesOff + i * 16u;
        raw[i].div = readS16Le(p + 0);
        raw[i].minRpm = readS16Le(p + 2);
        raw[i].maxRpm = readS16Le(p + 4);
        raw[i].vol = readS16Le(p + 6);
        raw[i].mul = readU32Le(p + 8);
        const uint32_t spuAddr = readU32Le(p + 12);
        raw[i].spuOff = (spuAddr >= spuBase) ? (spuDataOff + (spuAddr - spuBase)) : spuEnd;
        if (raw[i].spuOff < spuEnd) {
            sortedOffs.push_back(raw[i].spuOff);
        }
    }
    sortedOffs.push_back(spuEnd);
    std::sort(sortedOffs.begin(), sortedOffs.end());
    sortedOffs.erase(std::unique(sortedOffs.begin(), sortedOffs.end()), sortedOffs.end());

    for (uint32_t i = 0; i < count; ++i) {
        if (raw[i].spuOff >= spuEnd || raw[i].div <= 0) {
            continue;
        }
        auto nextIt = std::upper_bound(sortedOffs.begin(), sortedOffs.end(), raw[i].spuOff);
        const uint32_t sliceEnd = (nextIt != sortedOffs.end()) ? *nextIt : spuEnd;
        if (sliceEnd <= raw[i].spuOff + 16u) {
            continue;
        }
        EngineBand band;
        band.div = raw[i].div;
        band.minRpm = raw[i].minRpm;
        band.maxRpm = raw[i].maxRpm;
        band.vol = std::clamp(static_cast<float>(raw[i].vol) / 16384.0f, 0.0f, 1.5f);
        band.mul = raw[i].mul;
        const std::span<const uint8_t> adpcmSlice(
            entryBytes.data() + raw[i].spuOff, sliceEnd - raw[i].spuOff);
        if (decodeSpuAdpcm(adpcmSlice, band.sample)) {
            band.sample.loops = true;
            outBands.push_back(std::move(band));
        }
    }
    return !outBands.empty();
}

float sampleAdpcmLoop(const SpuAdpcmSample& s, double& phase, double step) {
    if (s.pcm.empty()) {
        return 0.0f;
    }
    const double total = static_cast<double>(s.pcm.size());
    const double loopStart =
        (s.loops && s.loopStartSample < s.pcm.size())
            ? static_cast<double>(s.loopStartSample)
            : 0.0;
    const double loopLen = std::max(1.0, total - loopStart);

    if (phase >= total) {
        phase = loopStart + std::fmod(phase - loopStart, loopLen);
    } else if (phase < 0.0) {
        phase = 0.0;
    }

    const size_t idx0 = static_cast<size_t>(phase) % s.pcm.size();
    size_t idx1 = idx0 + 1;
    if (idx1 >= s.pcm.size()) {
        idx1 = static_cast<size_t>(loopStart) % s.pcm.size();
    }
    const float frac = static_cast<float>(phase - std::floor(phase));
    const float s0 = static_cast<float>(s.pcm[idx0]) / 32768.0f;
    const float s1 = static_cast<float>(s.pcm[idx1]) / 32768.0f;
    phase += step;
    if (phase >= total) {
        phase = loopStart + std::fmod(phase - loopStart, loopLen);
    }
    return s0 + (s1 - s0) * frac;
}

float evalEngnBandsVoice(const std::vector<EngineBand>& bands,
                         double& phase0,
                         double& phase1,
                         int& curBand0,
                         int& curBand1,
                         float& envGain0,
                         float& envGain1,
                         float rpm,
                         float outputSampleRate,
                         float dopplerPitch) {
    if (bands.empty()) {
        return 0.0f;
    }
    const float clampedRpm = std::max(200.0f, rpm);
    const double clampedDoppler = std::clamp(static_cast<double>(dopplerPitch), 0.65, 1.50);
    int b0 = 0;
    int b1 = -1;
    float blend = 0.0f;  // 0 = pure b0, 1 = pure b1

    const int n = static_cast<int>(bands.size());
    bool matched = false;
    for (int i = 0; i < n; ++i) {
        const auto& cur = bands[i];
        if (clampedRpm >= cur.minRpm && clampedRpm <= cur.maxRpm) {
            b0 = i;
            b1 = -1;
            matched = true;
            break;
        }
        if (i > 0 && clampedRpm > bands[i - 1].maxRpm && clampedRpm < cur.minRpm) {
            b0 = i - 1;
            b1 = i;
            const float span = static_cast<float>(std::max(1, cur.minRpm - bands[i - 1].maxRpm));
            blend = std::clamp((clampedRpm - bands[i - 1].maxRpm) / span, 0.0f, 1.0f);
            matched = true;
            break;
        }
    }
    if (!matched) {
        b0 = (clampedRpm < bands.front().minRpm) ? 0 : (n - 1);
        b1 = -1;
    }

    if (b0 != curBand0) {
        if (b0 == curBand1) {
            std::swap(curBand0, curBand1);
            std::swap(phase0, phase1);
            std::swap(envGain0, envGain1);
        } else {
            curBand0 = b0;
            phase0 = 0.0;
            envGain0 = 0.0f;
        }
    }
    if (b1 != curBand1) {
        curBand1 = b1;
        phase1 = 0.0;
        envGain1 = 0.0f;
    }

    // NTSC GT1 anti-click slew ramp (~2ms at 48 kHz)
    constexpr float kEnvStep = 1.0f / 96.0f;
    envGain0 = std::min(1.0f, envGain0 + kEnvStep);
    envGain1 = std::min(1.0f, envGain1 + kEnvStep);

    auto bandStep = [&](const EngineBand& band) -> double {
        // GT1 SPU pitch word = (mul * rpm) / div * doppler, where 0x1000 (4096) == 44100 Hz.
        const double spuPitch = ((static_cast<double>(band.mul) * clampedRpm) /
                                 std::max(1.0, static_cast<double>(band.div))) *
                                clampedDoppler;
        const double hz = (spuPitch / 4096.0) * 44100.0;
        return std::clamp(hz / outputSampleRate, 0.05, 8.0);
    };

    if (b1 < 0) {
        const auto& e0 = bands[b0];
        return sampleAdpcmLoop(e0.sample, phase0, bandStep(e0)) * e0.vol * envGain0;
    }

    // Equal-power quarter-wave sine crossfade matching GT1's gt_sin_tbl.
    const float g0 = std::cos(blend * (kPi * 0.5f));
    const float g1 = std::sin(blend * (kPi * 0.5f));
    const auto& e0 = bands[b0];
    const auto& e1 = bands[b1];
    const float v0 = sampleAdpcmLoop(e0.sample, phase0, bandStep(e0)) * e0.vol * g0 * envGain0;
    const float v1 = sampleAdpcmLoop(e1.sample, phase1, bandStep(e1)) * e1.vol * g1 * envGain1;
    return v0 + v1;
}

float renderEngnVoice(EngineVoiceBank& bank, float rpm, float outputSampleRate, float dopplerPitch = 1.0f) {
    return evalEngnBandsVoice(bank.bands,
                              bank.phase0,
                              bank.phase1,
                              bank.curBand0,
                              bank.curBand1,
                              bank.envGain0,
                              bank.envGain1,
                              rpm,
                              outputSampleRate,
                              dopplerPitch);
}

}  // namespace

bool decodeSpuAdpcm(std::span<const uint8_t> adpcmBytes, SpuAdpcmSample& outSample) {
    outSample.pcm.clear();
    outSample.sampleRate = 22050;
    outSample.loopStartSample = 0;
    outSample.loops = false;

    if (adpcmBytes.size() < 16) {
        return false;
    }

    const size_t blockCount = adpcmBytes.size() / 16;
    outSample.pcm.reserve(blockCount * 28);

    int32_t old = 0;
    int32_t older = 0;

    for (size_t blk = 0; blk < blockCount; ++blk) {
        const uint8_t* p = adpcmBytes.data() + blk * 16;
        const uint8_t predictShift = p[0];
        int shift = predictShift & 0x0F;
        if (shift > 12) {
            shift = 9;
        }
        int filter = (predictShift >> 4) & 0x07;
        if (filter > 4) {
            filter = 4;
        }
        const uint8_t flags = p[1];

        if ((flags & 0x04u) != 0) {
            outSample.loopStartSample = static_cast<uint32_t>(outSample.pcm.size());
            outSample.loops = true;
        }
        if ((flags & 0x02u) != 0) {
            outSample.loops = true;
        }

        for (size_t i = 0; i < 14; ++i) {
            const uint8_t packed = p[2 + i];
            const uint8_t nibbles[2] = {
                static_cast<uint8_t>(packed & 0x0Fu),
                static_cast<uint8_t>((packed >> 4) & 0x0Fu)
            };
            for (uint8_t nib : nibbles) {
                const int32_t s = static_cast<int16_t>(static_cast<uint16_t>(nib) << 12);
                const int32_t pred =
                    (old * kSpuFilterPos[filter] + older * kSpuFilterNeg[filter] + 32) >> 6;
                int32_t sample = (s >> shift) + pred;
                sample = std::clamp(sample, -32768, 32767);
                older = old;
                old = sample;
                outSample.pcm.push_back(static_cast<int16_t>(sample));
            }
        }

        if ((flags & 0x01u) != 0) {
            break;
        }
    }

    return !outSample.pcm.empty();
}

bool decodeCdXaAdpcmSector(const uint8_t rawSector2352[kRawSectorBytes],
                           std::vector<int16_t>& outStereoPcm) {
    XaDecodeState freshState;
    uint32_t sampleRate = 37800;
    return decodeCdXaSectorWithState(rawSector2352, freshState, outStereoPcm, sampleRate);
}

struct AudioEngine::Impl {
    std::mutex mutex;
    uint32_t sampleRate = 48000;
    bool initialized = false;

    float sfxVolume = 0.85f;
    float musicVolume = 0.45f;

    EngineSoundParams params{};
    bool engineActive = false;
    float blowoffEnv = 0.0f;
    float impactEnv = 0.0f;
    float shiftClunkEnv = 0.0f;
    double shiftPhase = 0.0;

    // Decoded SOUND.DAT archive & ENGN banks
    bool soundArchiveReady = false;
    GtArcHeader soundArcHeader{};
    uint32_t soundArcBaseLba = 0;
    EngineVoiceBank intakeBank;
    EngineVoiceBank exhaustBank;
    uint16_t loadedBank0Id = 0xFFFF;
    uint16_t loadedBank1Id = 0xFFFF;

    static constexpr size_t kMaxRivalVoices = 5;
    std::vector<EngineBand> rivalSharedBands;  // Shared rival bank id=54 (SOUND.DAT index 57)
    struct RivalVoiceSlot {
        RivalEngineAudioState state{};
        double phase0 = 0.0;
        double phase1 = 0.0;
        int curBand0 = -1;
        int curBand1 = -1;
        float curGainL = 0.0f;
        float curGainR = 0.0f;
        float envGain0 = 1.0f;
        float envGain1 = 1.0f;
    };
    std::array<RivalVoiceSlot, kMaxRivalVoices> rivalVoices{};

    // Procedural synth fallback oscillators
    double synthPhase = 0.0;
    double turboPhase = 0.0;
    double screechPhase = 0.0;
    double impactPhase = 0.0;
    uint32_t noiseState = 0x13572468u;

    // Streaming Music state (CD-XA / WAV / MP3)
    enum class MusicSourceKind : uint8_t {
        None = 0,
        DiscXa,
        CustomWav,
        CustomMp3
    };
    MusicSourceKind musicKind = MusicSourceKind::None;
    std::string musicBinPath;
    uint32_t musicStartLba = 0;
    uint32_t musicTotalSectors = 0;
    uint32_t musicCurOffset = 0;
    uint32_t musicChannel = 0;
    bool musicPlaying = false;
    bool musicPaused = false;
    bool musicLoop = true;
    bool musicSourceEnded = false;  // non-looping source fully decoded into musicPcmBuffer
    bool musicFinished = false;     // non-looping track fully decoded AND fully played out
    XaDecodeState xaState{};

    std::string customMusicPath;
    WavStreamInfo wavInfo{};
    uint64_t wavCursorBytes = 0;
    drmp3 mp3Decoder{};
    bool mp3Open = false;

    std::vector<int16_t> musicPcmBuffer;
    double musicReadCursor = 0.0;
    uint32_t musicSourceRate = 37800;
    std::thread musicThread;
    std::condition_variable musicCv;
    bool musicThreadStop = false;

#ifndef TURISMO_HOST_BUILD
    AAudioStream* aaudioStream = nullptr;
#endif

    void stopMusicStreamThread() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            musicPlaying = false;
            musicPaused = false;
            musicThreadStop = true;
        }
        musicCv.notify_all();
        if (musicThread.joinable()) {
            musicThread.join();
        }
        std::lock_guard<std::mutex> lock(mutex);
        if (mp3Open) {
            drmp3_uninit(&mp3Decoder);
            mp3Open = false;
        }
        musicKind = MusicSourceKind::None;
        musicThreadStop = false;
        musicSourceEnded = false;
        musicFinished = false;
        musicPcmBuffer.clear();
        musicReadCursor = 0.0;
    }

    void musicWorkerLoop() {
        std::ifstream bin;
        std::ifstream wavFile;
        MusicSourceKind kind = MusicSourceKind::None;
        {
            std::lock_guard<std::mutex> lock(mutex);
            kind = musicKind;
            if (kind == MusicSourceKind::DiscXa && !musicBinPath.empty()) {
                bin.open(musicBinPath, std::ios::binary);
            } else if (kind == MusicSourceKind::CustomWav && !customMusicPath.empty()) {
                wavFile.open(customMusicPath, std::ios::binary);
            }
        }
        if ((kind == MusicSourceKind::DiscXa && !bin.is_open()) ||
            (kind == MusicSourceKind::CustomWav && !wavFile.is_open()) ||
            (kind == MusicSourceKind::CustomMp3 && !mp3Open)) {
            std::lock_guard<std::mutex> lock(mutex);
            musicSourceEnded = true;  // drain the pre-buffered PCM, then report finished
            return;
        }

        uint8_t raw[kRawSectorBytes];
        std::vector<int16_t> batch;
        std::vector<uint8_t> wavBuf;
        std::vector<int16_t> mp3Tmp;

        while (true) {
            uint32_t startLba = 0;
            uint32_t totalSectors = 0;
            uint32_t curOff = 0;
            uint32_t ch = 0;
            bool loop = true;
            XaDecodeState localXa{};
            WavStreamInfo localWav{};
            uint64_t localWavCursor = 0;

            {
                std::unique_lock<std::mutex> lock(mutex);
                musicCv.wait_for(lock, std::chrono::milliseconds(40), [&]() {
                    if (musicThreadStop || !musicPlaying) {
                        return true;
                    }
                    const size_t avail = musicPcmBuffer.size() / 2;
                    const size_t cur = static_cast<size_t>(musicReadCursor);
                    return avail < cur + 72000;
                });
                if (musicThreadStop || !musicPlaying) {
                    break;
                }
                const size_t avail = musicPcmBuffer.size() / 2;
                const size_t cur = static_cast<size_t>(musicReadCursor);
                if (avail >= cur + 72000) {
                    continue;
                }
                kind = musicKind;
                startLba = musicStartLba;
                totalSectors = musicTotalSectors;
                curOff = musicCurOffset;
                ch = musicChannel;
                loop = musicLoop;
                localXa = xaState;
                localWav = wavInfo;
                localWavCursor = wavCursorBytes;
            }

            batch.clear();
            uint32_t latestRate = musicSourceRate;
            bool stopPlayback = false;

            if (kind == MusicSourceKind::DiscXa) {
                if (totalSectors == 0) {
                    break;
                }
                uint32_t scanned = 0;
                std::vector<int16_t> decoded;
                while (batch.size() < 24576 * 2 && scanned < 64) {
                    if (curOff >= totalSectors) {
                        if (!loop) {
                            stopPlayback = true;
                            break;
                        }
                        curOff = 0;
                        localXa = XaDecodeState{};
                    }
                    const uint64_t byteOff = static_cast<uint64_t>(startLba + curOff) * kRawSectorBytes;
                    ++curOff;
                    ++scanned;
                    bin.seekg(static_cast<std::streamoff>(byteOff), std::ios::beg);
                    if (!bin.read(reinterpret_cast<char*>(raw), kRawSectorBytes)) {
                        bin.clear();
                        break;
                    }
                    if (raw[17] != static_cast<uint8_t>(ch)) {
                        continue;
                    }
                    uint32_t rate = 37800;
                    if (decodeCdXaSectorWithState(raw, localXa, decoded, rate)) {
                        latestRate = rate;
                        batch.insert(batch.end(), decoded.begin(), decoded.end());
                    }
                    if ((raw[18] & 0x80u) != 0) {
                        if (loop) {
                            curOff = 0;
                            localXa = XaDecodeState{};
                        } else {
                            stopPlayback = true;
                            break;
                        }
                    }
                }
            } else if (kind == MusicSourceKind::CustomWav) {
                latestRate = localWav.sampleRate;
                const size_t wantBytes = 8192u * std::max<size_t>(1, localWav.blockAlign);
                wavBuf.resize(wantBytes);
                size_t gotTotal = 0;
                while (gotTotal < wantBytes) {
                    if (localWavCursor >= localWav.dataSize) {
                        if (!loop) {
                            stopPlayback = true;
                            break;
                        }
                        localWavCursor = 0;
                    }
                    const uint64_t remain = localWav.dataSize - localWavCursor;
                    const size_t chunk = static_cast<size_t>(
                        std::min<uint64_t>(remain, wantBytes - gotTotal));
                    const size_t alignedChunk = (chunk / localWav.blockAlign) * localWav.blockAlign;
                    if (alignedChunk == 0) {
                        localWavCursor = localWav.dataSize;
                        continue;
                    }
                    wavFile.seekg(static_cast<std::streamoff>(localWav.dataOffset + localWavCursor),
                                  std::ios::beg);
                    if (!wavFile.read(reinterpret_cast<char*>(wavBuf.data() + gotTotal),
                                      static_cast<std::streamsize>(alignedChunk))) {
                        wavFile.clear();
                        stopPlayback = true;
                        break;
                    }
                    gotTotal += alignedChunk;
                    localWavCursor += alignedChunk;
                }
                if (gotTotal > 0) {
                    convertWavBytesToStereoS16(wavBuf.data(), gotTotal, localWav, batch);
                }
            } else if (kind == MusicSourceKind::CustomMp3) {
                latestRate = std::clamp<uint32_t>(mp3Decoder.sampleRate, 8000u, 192000u);
                const drmp3_uint32 chCnt = std::max<drmp3_uint32>(1, mp3Decoder.channels);
                constexpr drmp3_uint64 kWantFrames = 8192;
                mp3Tmp.resize(kWantFrames * chCnt);
                drmp3_uint64 framesRead = drmp3_read_pcm_frames_s16(&mp3Decoder, kWantFrames, mp3Tmp.data());
                if (framesRead == 0) {
                    if (loop && drmp3_seek_to_pcm_frame(&mp3Decoder, 0)) {
                        framesRead = drmp3_read_pcm_frames_s16(&mp3Decoder, kWantFrames, mp3Tmp.data());
                    }
                    if (framesRead == 0) {
                        stopPlayback = true;
                    }
                }
                if (framesRead > 0) {
                    batch.reserve(static_cast<size_t>(framesRead) * 2u);
                    for (drmp3_uint64 f = 0; f < framesRead; ++f) {
                        const int16_t l = mp3Tmp[f * chCnt];
                        const int16_t r = (chCnt >= 2) ? mp3Tmp[f * chCnt + 1] : l;
                        batch.push_back(l);
                        batch.push_back(r);
                    }
                }
            }

            {
                std::lock_guard<std::mutex> lock(mutex);
                if (musicThreadStop || !musicPlaying) {
                    break;
                }
                musicCurOffset = curOff;
                xaState = localXa;
                wavCursorBytes = localWavCursor;
                musicSourceRate = latestRate;
                if (!batch.empty()) {
                    musicPcmBuffer.insert(musicPcmBuffer.end(), batch.begin(), batch.end());
                }
                if (stopPlayback) {
                    // Keep musicPlaying so renderMix drains the tail; if already drained, finish now.
                    musicSourceEnded = true;
                    const size_t remain = (musicPcmBuffer.size() / 2 > static_cast<size_t>(musicReadCursor))
                        ? (musicPcmBuffer.size() / 2 - static_cast<size_t>(musicReadCursor))
                        : 0;
                    if (remain <= 1) {
                        musicPlaying = false;
                        musicFinished = true;
                    }
                    break;
                }
            }
        }
    }

    float nextNoise() {
        noiseState = noiseState * 1664525u + 1013904223u;
        return static_cast<float>(static_cast<int32_t>(noiseState >> 16)) / 32768.0f;
    }

    void renderMixInternal(float* out, uint32_t frameCount) {
        std::lock_guard<std::mutex> lock(mutex);
        const float sr = static_cast<float>(std::max<uint32_t>(8000, sampleRate));

        const float rpm = std::isfinite(params.rpm) ? std::clamp(params.rpm, 400.0f, 18000.0f) : 900.0f;
        const float throttle = std::isfinite(params.throttle) ? std::clamp(params.throttle, 0.0f, 1.0f) : 0.0f;
        const float turbo = std::isfinite(params.turboSpool) ? std::clamp(params.turboSpool, 0.0f, 1.0f) : 0.0f;
        const float screech = std::isfinite(params.tireScreech) ? std::clamp(params.tireScreech, 0.0f, 1.0f) : 0.0f;

        const bool hasEngn = !intakeBank.bands.empty() || !exhaustBank.bands.empty();
        const float engLoadGain = 0.45f + 0.55f * throttle;
        const double engineFundHz = std::clamp((rpm / 60.0) * 2.0, 20.0, 600.0);
        const double turboHz = 950.0 + turbo * 3200.0;
        const double musicStep = static_cast<double>(musicSourceRate) / static_cast<double>(sr);

        for (uint32_t i = 0; i < frameCount; ++i) {
            float engSample = 0.0f;
            if (engineActive) {
                if (hasEngn) {
                    const float intake = renderEngnVoice(intakeBank, rpm, sr);
                    const float exhaust = renderEngnVoice(exhaustBank, rpm, sr);
                    // GT1 bumper/cockpit mix matrix: ~60% intake, ~30% exhaust
                    engSample = (intake * 0.60f + exhaust * 0.35f) * engLoadGain;
                } else {
                    // Procedural multi-harmonic fallback engine synth
                    const float p = static_cast<float>(synthPhase);
                    const float h1 = std::sin(p);
                    const float h2 = 0.55f * std::sin(2.0f * p + 0.3f);
                    const float h3 = 0.30f * std::sin(3.0f * p + 0.7f);
                    const float h4 = 0.18f * std::sin(4.0f * p);
                    const float pulse = (h1 + h2 + h3 + h4) * 0.32f;
                    engSample = pulse * engLoadGain;
                    synthPhase += (kTwoPi * engineFundHz) / sr;
                    if (synthPhase >= kTwoPi) {
                        synthPhase -= kTwoPi;
                    }
                }
            }

            // Twin-turbo spool whine + blowoff valve flutter
            float turboSample = 0.0f;
            if (turbo > 0.02f || blowoffEnv > 0.005f) {
                const float whine = std::sin(static_cast<float>(turboPhase)) * turbo * 0.14f;
                const float flutter =
                    blowoffEnv * (0.5f + 0.5f * std::sin(static_cast<float>(turboPhase) * 0.04f)) *
                    nextNoise() * 0.25f;
                turboSample = whine + flutter;
                turboPhase += (kTwoPi * turboHz) / sr;
                if (turboPhase >= kTwoPi) {
                    turboPhase -= kTwoPi;
                }
                blowoffEnv *= std::exp(-10.0f / sr);
            }

            // Tire screech on paved surfaces
            float screechSample = 0.0f;
            if (screech > 0.02f) {
                const float s1 = std::sin(static_cast<float>(screechPhase));
                const float s2 = std::sin(static_cast<float>(screechPhase) * 1.19f);
                screechSample = (0.6f * (s1 + 0.5f * s2) + 0.25f * nextNoise()) * screech * 0.20f;
                screechPhase += (kTwoPi * 1650.0) / sr;
                if (screechPhase >= kTwoPi) {
                    screechPhase -= kTwoPi;
                }
            }

            // Collision thump envelope
            float impactSample = 0.0f;
            if (impactEnv > 0.002f) {
                impactSample = std::sin(static_cast<float>(impactPhase)) * impactEnv * 0.45f;
                impactPhase += (kTwoPi * 72.0) / sr;
                if (impactPhase >= kTwoPi) {
                    impactPhase -= kTwoPi;
                }
                impactEnv *= std::exp(-18.0f / sr);
            }

            // Mechanical gearbox shift clunk + high-RPM off-throttle exhaust overrun burble
            float shiftSample = 0.0f;
            if (shiftClunkEnv > 0.002f) {
                const float body = std::sin(static_cast<float>(shiftPhase)) * 0.65f +
                                   std::sin(static_cast<float>(shiftPhase) * 2.35f) * 0.35f;
                const float click = (shiftClunkEnv > 0.65f) ? (nextNoise() * 0.28f) : 0.0f;
                shiftSample = (body + click) * shiftClunkEnv * 0.24f;
                shiftPhase += (kTwoPi * 96.0) / sr;
                if (shiftPhase >= kTwoPi) {
                    shiftPhase -= kTwoPi;
                }
                shiftClunkEnv *= std::exp(-34.0f / sr);
            }
            float burbleSample = 0.0f;
            if (engineActive && rpm > 4200.0f && throttle < 0.08f) {
                const float overrunAmt = std::clamp((rpm - 4200.0f) / 3500.0f, 0.0f, 1.0f);
                burbleSample = nextNoise() * overrunAmt * 0.035f;
            }

            const float sfxMono =
                (engSample + turboSample + screechSample + impactSample + shiftSample + burbleSample) * sfxVolume;

            float rivalL = 0.0f;
            float rivalR = 0.0f;
            if (!rivalSharedBands.empty()) {
                constexpr float kPanSlew = 0.008f;
                for (auto& rv : rivalVoices) {
                    const float targetL = rv.state.active ? rv.state.gainL : 0.0f;
                    const float targetR = rv.state.active ? rv.state.gainR : 0.0f;
                    rv.curGainL += (targetL - rv.curGainL) * kPanSlew;
                    rv.curGainR += (targetR - rv.curGainR) * kPanSlew;
                    if (!rv.state.active && rv.curGainL < 1e-4f && rv.curGainR < 1e-4f) {
                        continue;
                    }
                    const float mono = evalEngnBandsVoice(rivalSharedBands,
                                                          rv.phase0,
                                                          rv.phase1,
                                                          rv.curBand0,
                                                          rv.curBand1,
                                                          rv.envGain0,
                                                          rv.envGain1,
                                                          rv.state.rpm,
                                                          sr,
                                                          rv.state.dopplerPitch);
                    rivalL += mono * rv.curGainL;
                    rivalR += mono * rv.curGainR;
                }
                rivalL *= sfxVolume;
                rivalR *= sfxVolume;
            }

            float musL = 0.0f;
            float musR = 0.0f;
            if (musicPlaying && !musicPaused && !musicPcmBuffer.empty()) {
                const size_t totalFrames = musicPcmBuffer.size() / 2;
                const size_t idx0 = static_cast<size_t>(musicReadCursor);
                if (idx0 + 1 < totalFrames) {
                    const float frac = static_cast<float>(musicReadCursor - std::floor(musicReadCursor));
                    const float l0 = static_cast<float>(musicPcmBuffer[idx0 * 2]) / 32768.0f;
                    const float r0 = static_cast<float>(musicPcmBuffer[idx0 * 2 + 1]) / 32768.0f;
                    const float l1 = static_cast<float>(musicPcmBuffer[(idx0 + 1) * 2]) / 32768.0f;
                    const float r1 = static_cast<float>(musicPcmBuffer[(idx0 + 1) * 2 + 1]) / 32768.0f;
                    musL = (l0 + (l1 - l0) * frac) * musicVolume;
                    musR = (r0 + (r1 - r0) * frac) * musicVolume;
                    musicReadCursor += musicStep;
                }
            }

            const float outL = std::tanh(sfxMono + rivalL + musL);
            const float outR = std::tanh(sfxMono + rivalR + musR);
            out[i * 2] = std::isfinite(outL) ? std::clamp(outL, -0.98f, 0.98f) : 0.0f;
            out[i * 2 + 1] = std::isfinite(outR) ? std::clamp(outR, -0.98f, 0.98f) : 0.0f;
        }

        if (musicPlaying && !musicPaused) {
            const size_t consumed = static_cast<size_t>(musicReadCursor);
            if (consumed > 8192 && consumed * 2 <= musicPcmBuffer.size()) {
                musicPcmBuffer.erase(
                    musicPcmBuffer.begin(),
                    musicPcmBuffer.begin() + static_cast<std::ptrdiff_t>(consumed * 2));
                musicReadCursor -= static_cast<double>(consumed);
            }
            const size_t remain = (musicPcmBuffer.size() / 2 > static_cast<size_t>(musicReadCursor))
                ? (musicPcmBuffer.size() / 2 - static_cast<size_t>(musicReadCursor))
                : 0;
            if (musicSourceEnded && remain <= 1) {
                musicPlaying = false;
                musicFinished = true;
            } else if (remain < 48000 && !musicSourceEnded) {
                musicCv.notify_one();
            }
        }
    }
};

#ifndef TURISMO_HOST_BUILD
namespace {

aaudio_data_callback_result_t onAAudioDataCallback(AAudioStream* /*stream*/,
                                                   void* userData,
                                                   void* audioData,
                                                   int32_t numFrames) {
    auto* engine = static_cast<AudioEngine*>(userData);
    if (!engine || !audioData || numFrames <= 0) {
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }
    engine->renderMix(static_cast<float*>(audioData), static_cast<uint32_t>(numFrames));
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

}  // namespace
#endif

AudioEngine::AudioEngine() : impl_(std::make_unique<Impl>()) {}
AudioEngine::~AudioEngine() { shutdown(); }
AudioEngine::AudioEngine(AudioEngine&&) noexcept = default;
AudioEngine& AudioEngine::operator=(AudioEngine&&) noexcept = default;

bool AudioEngine::initialize(uint32_t outputSampleRate) {
    shutdown();
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->sampleRate = std::clamp(outputSampleRate, 8000u, 192000u);
        impl_->initialized = true;
    }

#ifndef TURISMO_HOST_BUILD
    AAudioStreamBuilder* builder = nullptr;
    if (AAudio_createStreamBuilder(&builder) == AAUDIO_OK && builder != nullptr) {
        AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
        AAudioStreamBuilder_setSampleRate(builder, static_cast<int32_t>(impl_->sampleRate));
        AAudioStreamBuilder_setChannelCount(builder, 2);
        AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_FLOAT);
        AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
        AAudioStreamBuilder_setSharingMode(builder, AAUDIO_SHARING_MODE_SHARED);
        AAudioStreamBuilder_setDataCallback(builder, onAAudioDataCallback, this);

        AAudioStream* stream = nullptr;
        if (AAudioStreamBuilder_openStream(builder, &stream) == AAUDIO_OK && stream != nullptr) {
            impl_->sampleRate = static_cast<uint32_t>(AAudioStream_getSampleRate(stream));
            if (AAudioStream_requestStart(stream) == AAUDIO_OK) {
                impl_->aaudioStream = stream;
            } else {
                AAudioStream_close(stream);
            }
        } else {
            __android_log_print(ANDROID_LOG_WARN, "TurismoVR",
                                "AAudioStream open failed; continuing with silent audio stub");
        }
        AAudioStreamBuilder_delete(builder);
    }
#endif
    return true;
}

void AudioEngine::shutdown() {
#ifndef TURISMO_HOST_BUILD
    if (impl_ && impl_->aaudioStream != nullptr) {
        AAudioStream_requestStop(impl_->aaudioStream);
        AAudioStream_close(impl_->aaudioStream);
        impl_->aaudioStream = nullptr;
    }
#endif
    if (impl_) {
        impl_->stopMusicStreamThread();
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->engineActive = false;
        impl_->initialized = false;
        impl_->rivalSharedBands.clear();
        for (auto& rv : impl_->rivalVoices) {
            rv = Impl::RivalVoiceSlot{};
        }
    }
}

bool AudioEngine::loadSoundDat(const DiscReader& disc) {
    if (!disc.isOpen()) {
        return false;
    }
    GtArcHeader hdr{};
    uint32_t baseLba = 0;
    if (!disc.openArchive("SOUND.DAT", hdr, baseLba)) {
        return false;
    }
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->soundArcHeader = std::move(hdr);
    impl_->soundArcBaseLba = baseLba;
    impl_->soundArchiveReady = true;
    return true;
}

bool AudioEngine::loadEngineBanks(const DiscReader& disc, uint16_t bank0Id, uint16_t bank1Id) {
    if (!disc.isOpen()) {
        return false;
    }
    bool needSoundDat = false;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        needSoundDat = !impl_->soundArchiveReady;
    }
    if (needSoundDat && !loadSoundDat(disc)) {
        return false;
    }

    GtArcHeader hdr;
    uint32_t baseLba = 0;
    bool needRivalBank = false;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        needRivalBank = impl_->rivalSharedBands.empty();
        if (impl_->loadedBank0Id == bank0Id && impl_->loadedBank1Id == bank1Id &&
            (!impl_->intakeBank.bands.empty() || !impl_->exhaustBank.bands.empty()) &&
            !needRivalBank) {
            return true;
        }
        hdr = impl_->soundArcHeader;
        baseLba = impl_->soundArcBaseLba;
    }

    auto loadEngnArchiveEntry = [&](uint16_t bankId, uint32_t groupIdx, std::vector<EngineBand>& out) {
        // GT1 indexes SOUND.DAT at bankId + 3; fall back to bankId or shared rival bank (57).
        const uint32_t candidates[] = {
            static_cast<uint32_t>(bankId) + 3u,
            static_cast<uint32_t>(bankId),
            57u
        };
        std::vector<uint8_t> entryData;
        for (uint32_t idx : candidates) {
            if (idx < hdr.count && disc.readArchiveEntry(baseLba, hdr, idx, entryData)) {
                if (parseEngnBank(entryData, groupIdx, out)) {
                    return true;
                }
            }
        }
        return false;
    };

    std::vector<EngineBand> intakeBands;
    std::vector<EngineBand> exhaustBands;
    const bool ok0 = loadEngnArchiveEntry(bank0Id, 0, intakeBands);
    const bool ok1 = loadEngnArchiveEntry(bank1Id, 1, exhaustBands);
    if (!ok1 && ok0) {
        // Some banks store both groups inside bank0Id + 3.
        loadEngnArchiveEntry(bank0Id, 1, exhaustBands);
    }

    std::vector<EngineBand> rivalBands;
    if (needRivalBank && 57u < hdr.count) {
        std::vector<uint8_t> rivalEntry;
        if (disc.readArchiveEntry(baseLba, hdr, 57u, rivalEntry)) {
            if (!parseEngnBank(rivalEntry, 1, rivalBands)) {
                parseEngnBank(rivalEntry, 0, rivalBands);
            }
        }
    }

    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->intakeBank.bands = std::move(intakeBands);
    impl_->intakeBank.curBand0 = -1;
    impl_->intakeBank.curBand1 = -1;
    impl_->intakeBank.envGain0 = 1.0f;
    impl_->intakeBank.envGain1 = 1.0f;
    impl_->exhaustBank.bands = std::move(exhaustBands);
    impl_->exhaustBank.curBand0 = -1;
    impl_->exhaustBank.curBand1 = -1;
    impl_->exhaustBank.envGain0 = 1.0f;
    impl_->exhaustBank.envGain1 = 1.0f;
    if (needRivalBank && !rivalBands.empty()) {
        impl_->rivalSharedBands = std::move(rivalBands);
        for (auto& rv : impl_->rivalVoices) {
            rv = Impl::RivalVoiceSlot{};
        }
    }
    impl_->loadedBank0Id = bank0Id;
    impl_->loadedBank1Id = bank1Id;
    return !impl_->intakeBank.bands.empty() || !impl_->exhaustBank.bands.empty();
}

std::vector<MusicTrackInfo> AudioEngine::listDiscMusicTracks(const DiscReader& disc) const {
    std::vector<MusicTrackInfo> tracks;
    if (!disc.isOpen()) {
        return tracks;
    }
    if (disc_internal::enumerateMusicTracks(disc, tracks) && !tracks.empty()) {
        for (size_t i = 0; i < tracks.size(); ++i) {
            tracks[i].isCustomFile = false;
            tracks[i].filePath.clear();
            const std::string rawName = tracks[i].title;
            char buf[64];
            std::snprintf(buf, sizeof(buf), "GT1 #%02u", static_cast<unsigned>(i + 1));
            tracks[i].title = rawName.empty() ? std::string(buf) : (std::string(buf) + ": " + rawName);
        }
        return tracks;
    }

    const auto musicEntry = disc.findFile("MUSIC.DAT");
    if (musicEntry && musicEntry->size >= kRawSectorBytes) {
        const uint32_t totalSectors = musicEntry->size / kRawSectorBytes;
        for (uint32_t i = 0; i < 4; ++i) {
            MusicTrackInfo t{};
            t.index = i;
            t.startSector = i;
            t.sectorCount = totalSectors > i ? (totalSectors - i) : 0;
            t.title = "GT1 Track #" + std::to_string(i + 1);
            tracks.push_back(std::move(t));
        }
    }
    return tracks;
}

std::vector<MusicTrackInfo> AudioEngine::scanCustomMusicDir(const std::string& dirPath) {
    std::vector<MusicTrackInfo> out;
    if (dirPath.empty()) {
        return out;
    }
    std::error_code ec;
    if (!std::filesystem::is_directory(dirPath, ec)) {
        return out;
    }
    std::vector<std::filesystem::path> files;
    for (const auto& entry : std::filesystem::directory_iterator(dirPath, ec)) {
        if (ec || !entry.is_regular_file(ec)) {
            continue;
        }
        const std::string ext = toLowerAscii(entry.path().extension().string());
        if (ext == ".mp3" || ext == ".wav") {
            files.push_back(entry.path());
        }
    }
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) {
        return a.filename().string() < b.filename().string();
    });
    for (size_t i = 0; i < files.size(); ++i) {
        MusicTrackInfo info{};
        info.index = static_cast<uint32_t>(i);
        info.title = files[i].stem().string();
        info.isCustomFile = true;
        info.filePath = files[i].string();
        out.push_back(std::move(info));
    }
    return out;
}

bool AudioEngine::startMusicTrack(const DiscReader& disc, uint32_t trackIndex, bool loop) {
    if (!disc.isOpen()) {
        return false;
    }
    const auto musicEntry = disc.findFile("MUSIC.DAT");
    if (!musicEntry || musicEntry->size < kRawSectorBytes) {
        return false;
    }

    impl_->stopMusicStreamThread();

    const uint32_t totalSectors = musicEntry->size / kRawSectorBytes;
    uint32_t trackStartSector = 0;
    uint32_t trackSectors = totalSectors;
    std::vector<MusicTrackInfo> sysTracks;
    if (disc_internal::enumerateMusicTracks(disc, sysTracks) && !sysTracks.empty()) {
        const auto& t = sysTracks[trackIndex % sysTracks.size()];
        if (t.startSector < totalSectors) {
            trackStartSector = t.startSector;
            trackSectors = std::max(1u, std::min(t.sectorCount, totalSectors - t.startSector));
        }
    } else {
        const uint32_t groupIndex = (trackIndex / 4u) % 4u;
        trackStartSector = (totalSectors / 4u) * groupIndex + (trackIndex & 3u);
        trackSectors = std::max(1u, totalSectors - trackStartSector);
    }

    const uint32_t startLba = musicEntry->lba + trackStartSector;
    uint8_t firstRaw[kRawSectorBytes]{};
    uint32_t channel = trackStartSector & 3u;
    if (disc.readRawSector2352(startLba, firstRaw) && (firstRaw[18] & 0x24u) == 0x24u) {
        channel = firstRaw[17];
    }

    // Synchronously pre-buffer initial ~1s so immediate host renderMix() sees PCM right away.
    XaDecodeState initXa{};
    std::vector<int16_t> initPcm;
    uint32_t initRate = 37800;
    uint32_t initOffset = 0;
    uint8_t raw[kRawSectorBytes];
    std::vector<int16_t> decoded;
    bool initEnded = false;
    for (uint32_t scanned = 0; scanned < 128 && (initPcm.size() / 2) < 48000; ++scanned) {
        if (initOffset >= trackSectors) {
            if (!loop) {
                initEnded = true;
                break;
            }
            initOffset = 0;
            initXa = XaDecodeState{};
        }
        if (!disc.readRawSector2352(startLba + initOffset++, raw)) {
            continue;
        }
        if (raw[17] != static_cast<uint8_t>(channel)) {
            continue;
        }
        uint32_t rate = 37800;
        if (decodeCdXaSectorWithState(raw, initXa, decoded, rate)) {
            initRate = rate;
            initPcm.insert(initPcm.end(), decoded.begin(), decoded.end());
        }
        if ((raw[18] & 0x80u) != 0) {
            if (loop) {
                initOffset = 0;
                initXa = XaDecodeState{};
            } else {
                initEnded = true;
                break;
            }
        }
    }

    if (initPcm.empty()) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->musicKind = Impl::MusicSourceKind::DiscXa;
        impl_->musicBinPath = disc.path();
        impl_->musicStartLba = startLba;
        impl_->musicTotalSectors = trackSectors;
        impl_->musicCurOffset = initOffset;
        impl_->musicChannel = channel;
        impl_->musicLoop = loop;
        impl_->musicPlaying = true;
        impl_->musicPaused = false;
        impl_->musicThreadStop = false;
        impl_->musicSourceEnded = initEnded || impl_->musicBinPath.empty();
        impl_->musicFinished = false;
        impl_->xaState = initXa;
        impl_->musicPcmBuffer = std::move(initPcm);
        impl_->musicReadCursor = 0.0;
        impl_->musicSourceRate = initRate;
        if (!impl_->musicSourceEnded && !impl_->musicBinPath.empty()) {
            impl_->musicThread = std::thread([p = impl_.get()]() { p->musicWorkerLoop(); });
        }
    }
    return true;
}

bool AudioEngine::startCustomMusicFile(const std::string& path, bool loop) {
    if (path.empty()) {
        return false;
    }
    impl_->stopMusicStreamThread();

    const std::string ext = toLowerAscii(std::filesystem::path(path).extension().string());
    if (ext == ".wav") {
        std::ifstream f(path, std::ios::binary);
        if (!f.is_open()) {
            return false;
        }
        WavStreamInfo winfo{};
        if (!parseWavHeader(f, winfo)) {
            return false;
        }

        const size_t wantBytes = 32768u * std::max<size_t>(1, winfo.blockAlign);
        std::vector<uint8_t> rawBuf(wantBytes);
        const size_t toRead = static_cast<size_t>(std::min<uint64_t>(winfo.dataSize, wantBytes));
        const size_t alignedRead = (toRead / winfo.blockAlign) * winfo.blockAlign;
        if (alignedRead == 0) {
            return false;
        }
        f.seekg(static_cast<std::streamoff>(winfo.dataOffset), std::ios::beg);
        if (!f.read(reinterpret_cast<char*>(rawBuf.data()), static_cast<std::streamsize>(alignedRead))) {
            return false;
        }
        std::vector<int16_t> initPcm;
        convertWavBytesToStereoS16(rawBuf.data(), alignedRead, winfo, initPcm);
        if (initPcm.empty()) {
            return false;
        }

        const bool wavEnded = (!loop && alignedRead >= winfo.dataSize);
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->musicKind = Impl::MusicSourceKind::CustomWav;
        impl_->customMusicPath = path;
        impl_->wavInfo = winfo;
        impl_->wavCursorBytes = alignedRead;
        impl_->musicLoop = loop;
        impl_->musicPlaying = true;
        impl_->musicPaused = false;
        impl_->musicThreadStop = false;
        impl_->musicSourceEnded = wavEnded;
        impl_->musicFinished = false;
        impl_->musicPcmBuffer = std::move(initPcm);
        impl_->musicReadCursor = 0.0;
        impl_->musicSourceRate = winfo.sampleRate;
        if (!wavEnded) {
            impl_->musicThread = std::thread([p = impl_.get()]() { p->musicWorkerLoop(); });
        }
        return true;
    }

    if (ext == ".mp3") {
        if (!drmp3_init_file(&impl_->mp3Decoder, path.c_str(), nullptr)) {
            return false;
        }
        const uint32_t rate = std::clamp<uint32_t>(impl_->mp3Decoder.sampleRate, 8000u, 192000u);
        const drmp3_uint32 chCnt = std::max<drmp3_uint32>(1, impl_->mp3Decoder.channels);
        constexpr drmp3_uint64 kInitFrames = 32768;
        std::vector<int16_t> tmp(kInitFrames * chCnt);
        const drmp3_uint64 framesRead =
            drmp3_read_pcm_frames_s16(&impl_->mp3Decoder, kInitFrames, tmp.data());
        if (framesRead == 0) {
            drmp3_uninit(&impl_->mp3Decoder);
            return false;
        }
        std::vector<int16_t> initPcm;
        initPcm.reserve(static_cast<size_t>(framesRead) * 2u);
        for (drmp3_uint64 i = 0; i < framesRead; ++i) {
            const int16_t l = tmp[i * chCnt];
            const int16_t r = (chCnt >= 2) ? tmp[i * chCnt + 1] : l;
            initPcm.push_back(l);
            initPcm.push_back(r);
        }

        const bool mp3Ended = (!loop && framesRead < kInitFrames);
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->musicKind = Impl::MusicSourceKind::CustomMp3;
        impl_->customMusicPath = path;
        impl_->mp3Open = true;
        impl_->musicLoop = loop;
        impl_->musicPlaying = true;
        impl_->musicPaused = false;
        impl_->musicThreadStop = false;
        impl_->musicSourceEnded = mp3Ended;
        impl_->musicFinished = false;
        impl_->musicPcmBuffer = std::move(initPcm);
        impl_->musicReadCursor = 0.0;
        impl_->musicSourceRate = rate;
        if (!mp3Ended) {
            impl_->musicThread = std::thread([p = impl_.get()]() { p->musicWorkerLoop(); });
        }
        return true;
    }

    return false;
}

void AudioEngine::stopMusic() {
    impl_->stopMusicStreamThread();
}

void AudioEngine::setMusicPaused(bool paused) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->musicPaused = paused;
}

bool AudioEngine::isMusicPaused() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->musicPaused;
}

bool AudioEngine::hasMusicTrackFinished() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->musicFinished;
}

void AudioEngine::updateEngine(const EngineSoundParams& params) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->params = params;
    impl_->engineActive = (std::isfinite(params.rpm) && params.rpm > 0.0f);
    if (params.blowoff) {
        impl_->blowoffEnv = 1.0f;
    }
    if (params.gearShifted) {
        impl_->shiftClunkEnv = 1.0f;
        impl_->shiftPhase = 0.0;
    }
    if (params.impactGain > 0.05f) {
        impl_->impactEnv = std::max(impl_->impactEnv, std::clamp(params.impactGain, 0.0f, 1.0f));
    }
}

void AudioEngine::updateRivalEngines(std::span<const RivalEngineAudioState> rivals) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    for (size_t i = 0; i < Impl::kMaxRivalVoices; ++i) {
        if (i < rivals.size() && rivals[i].active && std::isfinite(rivals[i].rpm) && rivals[i].rpm > 0.0f) {
            impl_->rivalVoices[i].state = rivals[i];
            impl_->rivalVoices[i].state.dopplerPitch = std::clamp(rivals[i].dopplerPitch, 0.65f, 1.50f);
            impl_->rivalVoices[i].state.gainL = std::clamp(rivals[i].gainL, 0.0f, 1.2f);
            impl_->rivalVoices[i].state.gainR = std::clamp(rivals[i].gainR, 0.0f, 1.2f);
        } else {
            impl_->rivalVoices[i].state.active = false;
            impl_->rivalVoices[i].state.gainL = 0.0f;
            impl_->rivalVoices[i].state.gainR = 0.0f;
        }
    }
}

RivalEngineAudioState AudioEngine::computeSpatialCarAudio(const Pose& listenerPose,
                                                          const Vec3& listenerVel,
                                                          const Vec3& carPos,
                                                          const Vec3& carVel,
                                                          float carRpm) {
    RivalEngineAudioState out{};
    const Vec3 delta = carPos - listenerPose.position;
    const float dist = delta.length();
    if (!std::isfinite(carRpm) || carRpm <= 100.0f || !std::isfinite(dist) || dist > 85.0f) {
        return out;
    }

    const Vec3 posDir = (dist > 1e-3f) ? (delta / dist) : Vec3{0.0f, 0.0f, -1.0f};

    // Physical 3D Doppler without retail GT1's negative-shift srav zeroing bug
    const float vCarAlong = carVel.dot(posDir);       // + moving away from listener
    const float vCamAlong = listenerVel.dot(posDir);  // + listener closing gap
    constexpr float kSpeedOfSound = 343.0f;
    const float doppler =
        std::clamp((kSpeedOfSound + vCamAlong) / std::max(60.0f, kSpeedOfSound + vCarAlong), 0.72f, 1.38f);

    // Inverse-distance rolloff with smooth fade out from 65m..85m, weighted by GT1 external exhaust bus (0.60)
    float fade = 1.0f;
    if (dist > 65.0f) {
        fade = std::clamp((85.0f - dist) / 20.0f, 0.0f, 1.0f);
    }
    const float vol = std::clamp(6.5f / (dist + 5.0f), 0.0f, 1.0f) * fade * (2457.0f / 4096.0f);

    // Near-field stereo pan softening (race_audio_banks.c:147-162)
    const Vec3 localDir = listenerPose.orientation.conjugate().rotate(posDir);
    const float horizLen = std::hypot(localDir.x, localDir.z);
    float dx = (horizLen > 1e-4f) ? (localDir.x / horizLen) : 0.0f;  // -1 left, +1 right
    if (dist < 8.0f) {
        dx *= (dist / 8.0f);
    }
    const float angle = (std::clamp(dx, -1.0f, 1.0f) + 1.0f) * (kPi * 0.25f);

    out.rpm = carRpm;
    out.dopplerPitch = doppler;
    out.gainL = vol * std::cos(angle);
    out.gainR = vol * std::sin(angle);
    out.active = (out.gainL > 1e-4f || out.gainR > 1e-4f);
    return out;
}

void AudioEngine::setMasterVolume(float sfxVol, float musicVol) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->sfxVolume = std::isfinite(sfxVol) ? std::clamp(sfxVol, 0.0f, 1.5f) : 0.85f;
    impl_->musicVolume = std::isfinite(musicVol) ? std::clamp(musicVol, 0.0f, 1.5f) : 0.45f;
}

void AudioEngine::renderMix(float* outInterleavedStereo, uint32_t frameCount) {
    if (!outInterleavedStereo || frameCount == 0) {
        return;
    }
    impl_->renderMixInternal(outInterleavedStereo, frameCount);
}

}  // namespace turismo
