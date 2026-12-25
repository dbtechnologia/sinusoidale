// Sinusoïdale — geradores musicais (baterista virtual e músico de sessão)
#pragma once
#include "common.h"

namespace sn {

struct Note {
    double start = 0, length = 1;   // em tempos (semínimas), relativos ao início da região
    int pitch = 60;
    float vel = 0.8f;
    bool sel = false;
};

struct DrummerParams {
    int genre = 0;
    float complexity = 0.5f, loudness = 0.6f, fills = 0.5f, swing = 0.f;
    int seed = 1;
    bool kick = true, snare = true, hats = true, cymbals = true, toms = true, perc = false;
    bool ride = false;   // condução no prato em vez do chimbal
};

struct SessionParams {
    std::string chords = "C Am F G";
    int style = 0;
    double beatsPerChord = 4;
    int octave = 0;
    float complexity = 0.5f, intensity = 0.6f;
    int seed = 1;
};

struct Chord {
    int root = 0, bass = 0;
    std::vector<int> iv;
};

const std::vector<std::string>& drummerGenres();
const std::vector<std::string>& sessionStyles();
std::vector<Note> generateDrums(const DrummerParams& p, double lengthBeats, int tsNum, int tsDen);
bool parseChord(const std::string& sym, Chord& out);
std::vector<Note> generateSession(const SessionParams& p, double lengthBeats, std::string* err = nullptr);

// utilidades de edição MIDI
void quantizeNotes(std::vector<Note>& notes, double grid, float strength, bool onlySelected, float swing = 0);
void humanizeNotes(std::vector<Note>& notes, double timing, float velocity, uint32_t seed, bool onlySelected);

}  // namespace sn
