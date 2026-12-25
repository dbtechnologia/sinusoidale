// Sinusoïdale — importação e exportação de arquivos MIDI padrão (SMF)
#pragma once
#include "project.h"

namespace sn {

struct MidiImportTrack {
    std::string name;
    std::vector<Note> notes;   // em tempos absolutos
    bool drums = false;
};

bool writeMidiFile(const std::string& path, const Project& p, std::string& err);
bool readMidiFile(const std::string& path, std::vector<MidiImportTrack>& out, double& bpm, std::string& err,
                  std::vector<std::pair<double, double>>* tempos = nullptr);

}  // namespace sn
