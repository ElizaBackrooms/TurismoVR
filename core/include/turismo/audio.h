#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "turismo/disc_reader.h"
#include "turismo/types.h"

namespace turismo {

struct SpuAdpcmSample {
    std::vector<int16_t> pcm;
    uint32_t sampleRate = 22050;
    uint32_t loopStartSample = 0;
    bool loops = false;
};

struct EngineSoundParams {
    float rpm = 900.0f;
    float throttle = 0.0f;
    float turboSpool = 0.0f;
    bool blowoff = false;
    bool gearShifted = false;
    float tireScreech = 0.0f;
    float impactGain = 0.0f;
    float speedMps = 0.0f;
};

struct RivalEngineAudioState {
    float rpm = 0.0f;
    float dopplerPitch = 1.0f;  // 1.0 = neutral, >1 approaching, <1 receding
    float gainL = 0.0f;
    float gainR = 0.0f;
    bool active = false;
};

struct MusicTrackInfo {
    uint32_t index = 0;
    uint32_t startSector = 0;
    uint32_t sectorCount = 0;
    std::string title;
    bool isCustomFile = false;
    std::string filePath;
};

class AudioEngine {
public:
    AudioEngine();
    ~AudioEngine();
    AudioEngine(AudioEngine&&) noexcept;
    AudioEngine& operator=(AudioEngine&&) noexcept;
    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    bool initialize(uint32_t outputSampleRate = 48000);
    void shutdown();

    bool loadSoundDat(const DiscReader& disc);
    bool loadEngineBanks(const DiscReader& disc, uint16_t bank0Id, uint16_t bank1Id);

    bool startMusicTrack(const DiscReader& disc, uint32_t trackIndex, bool loop = true);
    bool startCustomMusicFile(const std::string& path, bool loop = true);
    void stopMusic();
    void setMusicPaused(bool paused);
    bool isMusicPaused() const;
    bool hasMusicTrackFinished() const;

    std::vector<MusicTrackInfo> listDiscMusicTracks(const DiscReader& disc) const;
    static std::vector<MusicTrackInfo> scanCustomMusicDir(const std::string& dirPath);

    void updateEngine(const EngineSoundParams& params);
    void updateRivalEngines(std::span<const RivalEngineAudioState> rivals);
    void setMasterVolume(float sfxVol, float musicVol);

    // Computes GT1-authentic inverse-distance gain, near-field softened stereo pan,
    // and physical 3D Doppler shift (fixing retail GT1's negative-shift srav bug).
    static RivalEngineAudioState computeSpatialCarAudio(const Pose& listenerPose,
                                                        const Vec3& listenerVel,
                                                        const Vec3& carPos,
                                                        const Vec3& carVel,
                                                        float carRpm);

    // Pull-based stereo float mixer (used by AAudio callback and host tests).
    void renderMix(float* outInterleavedStereo, uint32_t frameCount);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Decodes a PlayStation SPU 16-byte-framed ADPCM stream into 16-bit mono PCM.
bool decodeSpuAdpcm(std::span<const uint8_t> adpcmBytes, SpuAdpcmSample& outSample);

// Decodes one 2352-byte CD-XA Mode2/Form2 sector into interleaved stereo 16-bit PCM.
bool decodeCdXaAdpcmSector(const uint8_t rawSector2352[kRawSectorBytes],
                           std::vector<int16_t>& outStereoPcm);

}  // namespace turismo
