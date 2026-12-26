// Sinusoïdale — análise e processamento offline de áudio
#pragma once
#include <memory>
#include <vector>
#include "audiofile.h"

namespace sn {

// Time-stretch (WSOLA) + transposição por reamostragem.
// timeRatio > 1 alonga; semitones desloca a afinação sem mudar a duração.
std::vector<float> stretchAndShift(const float* stereo, size_t frames, int sr, double timeRatio, double semitones);

struct TempoEstimate {
    double bpm = 0;
    float confidence = 0;   // 0..1
};
TempoEstimate detectTempo(const Sample& s);

// Posições (em quadros) de transientes, no máximo maxCount, ordenadas
std::vector<size_t> detectOnsets(const Sample& s, int maxCount, float sensitivity = 0.5f);

// Flex pitch: detecção de notas em áudio monofônico e aplicação de correções
struct DetectedNote {
    double start, end;   // segundos
    float midi;          // altura mediana
    std::vector<float> curve;   // altura a cada ~10 ms (para desenhar a curva)
};
std::vector<DetectedNote> detectPitchNotes(const Sample& s);
struct PitchShiftSeg {
    double start, end;
    float semis;
};
std::vector<float> applyPitchShifts(const Sample& s, const std::vector<PitchShiftSeg>& segs);

// Loudness (ITU-R BS.1770 / EBU R128)
struct LoudnessResult {
    double integrated = -70;   // LUFS
    double shortTermMax = -70;
    double samplePeakDb = -120;
    double lra = 0;            // faixa de loudness (LU)
    double bands[4] = {0, 0, 0, 0};   // energia relativa (dB) em graves, médios-graves, médios-agudos e agudos
};
LoudnessResult measureLoudness(const float* stereo, size_t frames, int sr);

// Medidor contínuo (momentâneo 400 ms, curto prazo 3 s, integrado desde o reset)
class LoudnessMeter {
public:
    void reset(int sr);
    void push(const float* stereo, size_t frames);
    double momentary() const { return mom_; }
    double shortTerm() const { return st_; }
    double integrated() const;
    double peakDb() const { return peak_; }

private:
    int sr_ = 48000;
    struct Kw { double b0, b1, b2, a1, a2, z1[2], z2[2]; } f1_{}, f2_{};
    std::vector<double> blockPow_;   // potência de blocos de 100 ms
    double acc_ = 0;
    size_t accN_ = 0, blockLen_ = 4800;
    double mom_ = -70, st_ = -70, peak_ = -120;
    std::vector<double> gated_;      // blocos de 400 ms para o integrado
};

}  // namespace sn
