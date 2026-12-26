// Sinusoïdale — leitura e escrita de arquivos de áudio
#pragma once
#include <memory>
#include <string>
#include <vector>

namespace sn {

struct Sample {
    static constexpr int PEAK_BLOCK = 256;
    std::string path;
    int sampleRate = 48000;
    size_t frames = 0;
    std::vector<float> data;    // estéreo intercalado (mono é duplicado)
    std::vector<float> peaks;   // pares (mín, máx) por bloco de PEAK_BLOCK quadros
    double durationSec() const { return sampleRate > 0 ? (double)frames / sampleRate : 0; }
    float peakAbs() const;
    void buildPeaks();
};

// Lê WAV/FLAC/MP3 (cache por caminho)
std::shared_ptr<Sample> loadSample(const std::string& path, std::string* err = nullptr);
std::shared_ptr<Sample> makeSample(const std::string& path, std::vector<float>&& stereo, int sampleRate);
// bits: 16, 24 (inteiro) ou 32 (ponto flutuante)
bool writeWav(const std::string& path, const float* stereo, size_t frames, int sampleRate, int bits,
              std::string* err = nullptr, int channels = 2);
bool isAudioFile(const std::string& path);

// Exportação em vários formatos (via libsndfile quando disponível; WAV sempre)
enum class AudioFormat { WAV, AIFF, CAF, W64, RF64, FLAC, ALAC, OGG, OPUS, MP3 };
struct AudioFormatInfo {
    AudioFormat fmt;
    const char* name;
    const char* ext;
    bool lossless;
    bool available;
};
std::vector<AudioFormatInfo> audioFormats();
// bits: 16/24/32 (32 = ponto flutuante quando o formato permite); quality 0..1 para formatos com perdas
bool writeAudioFile(const std::string& path, const float* stereo, size_t frames, int sampleRate, AudioFormat fmt, int bits,
                    float quality, bool dither, std::string* err = nullptr, int channels = 2);
// reamostragem sinc de alta qualidade (dados intercalados com ch canais; ratio = taxa nova / taxa original)
std::vector<float> resampleSinc(const float* in, size_t frames, int ch, double ratio);
std::string audioBackendInfo();
bool isMidiFile(const std::string& path);

}  // namespace sn
