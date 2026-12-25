// Sinusoïdale — estação de trabalho de áudio digital
// Utilitários comuns
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#define SN_APP_NAME "Sinusoïdale"
#define SN_APP_VERSION "1.4.0"

namespace sn {

constexpr double PI = 3.14159265358979323846;
constexpr double TWO_PI = 2.0 * PI;
constexpr int MAX_CHUNK = 256;   // tamanho máximo de sub-bloco interno do motor

inline float dbToLin(float db) { return db <= -96.f ? 0.f : std::pow(10.f, db / 20.f); }
inline float linToDb(float l) { return l <= 1e-6f ? -120.f : 20.f * std::log10(l); }
template <class T> inline T clampv(T v, T a, T b) { return v < a ? a : (v > b ? b : v); }
inline float midiToHz(float n) { return 440.f * std::pow(2.f, (n - 69.f) / 12.f); }
// leitura cúbica (Hermite de 4 pontos) de áudio intercalado: d[k*ch + c], posição fracionária pos
inline float hermiteAt(const float* d, size_t frames, int ch, int c, double pos) {
    long k = (long)pos;
    float f = (float)(pos - (double)k);
    auto at = [&](long i) { return (i < 0 || i >= (long)frames) ? 0.f : d[(size_t)i * ch + c]; };
    float y0 = at(k - 1), y1 = at(k), y2 = at(k + 1), y3 = at(k + 2);
    float c1 = 0.5f * (y2 - y0), c2 = y0 - 2.5f * y1 + 2.f * y2 - 0.5f * y3, c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
    return ((c3 * f + c2) * f + c1) * f + y1;
}
// liga o modo "flush-to-zero/denormals-are-zero" da FPU vetorial (evita lentidão com números denormais)
void enableFlushToZero();

enum ParamFlags { PF_NONE = 0, PF_LOG = 1, PF_INT = 2, PF_TOGGLE = 4 };

struct ParamInfo {
    std::string name;
    float min = 0, max = 1, def = 0;
    std::string unit;
    int flags = PF_NONE;
    std::vector<std::string> choices;   // se não vazio: parâmetro de escolha (valor = índice)
    std::string group;                  // agrupamento visual no editor
};

struct ProcessContext {
    double sampleRate = 48000;
    double bpm = 120;
    double beat = 0;
    bool playing = false;
    int keyRoot = 0;
    bool keyMinor = false;
    const float* scL = nullptr;   // entrada lateral (sidechain) do efeito, quando configurada
    const float* scR = nullptr;
};

std::string noteName(int midiNote);
std::string formatTime(double seconds);

// Gerador pseudoaleatório simples e determinístico (independente da plataforma)
struct Rng {
    uint32_t s;
    explicit Rng(uint32_t seed = 1) : s(seed ? seed : 0x9E3779B9u) {}
    uint32_t next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
    float uni() { return (next() >> 8) * (1.0f / 16777216.0f); }        // [0,1)
    float bi() { return uni() * 2.f - 1.f; }                              // [-1,1)
    int range(int a, int b) { return a + (int)(uni() * (b - a + 1)); }    // [a,b]
};

}  // namespace sn
