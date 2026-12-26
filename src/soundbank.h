// Sinusoïdale — bancos de timbres: SoundFont 2 (.sf2) e SFZ (.sfz)
#pragma once
#include <memory>
#include <string>
#include <vector>
#include "audiofile.h"

namespace sn {

class Instrument;

struct BankZone {
    std::shared_ptr<Sample> sample;
    int loKey = 0, hiKey = 127, loVel = 0, hiVel = 127;
    int rootKey = 60;
    float tune = 0;          // cents
    float keytrack = 100;    // cents por tecla
    float gainDb = 0, pan = 0;   // pan -1..1
    int loopMode = 0;        // 0 sem laço, 1 contínuo, 2 até soltar, 3 one-shot
    size_t loopStart = 0, loopEnd = 0, offset = 0, end = 0;
    float attack = 0.001f, hold = 0, decay = 0.001f, sustain = 1, release = 0.05f;
    float velTrack = 1;      // 0..1
    int group = 0, offBy = 0;   // grupos de abafamento
};

struct BankPreset {
    std::string name;
    int bank = 0, program = 0;
    std::vector<BankZone> zones;
};

struct SoundBank {
    std::string path, name, format;
    std::vector<BankPreset> presets;
};

std::shared_ptr<SoundBank> loadSoundBank(const std::string& path, std::string* err = nullptr);
bool isSoundBankFile(const std::string& path);

// instrumento "Tocador de Bancos"
std::unique_ptr<Instrument> createBankInstrument();
bool bankSet(Instrument* inst, std::shared_ptr<SoundBank> b);
std::shared_ptr<SoundBank> bankGet(Instrument* inst);

}  // namespace sn
