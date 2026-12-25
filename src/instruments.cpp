// Sinusoïdale — sintetizador subtrativo/FM, bateria sintetizada e sampler
#include "instruments.h"
#include <cstring>
#include <utility>
#include "soundbank.h"
#include "clap_host.h"
#include "vst3_host.h"

namespace sn {

static ParamInfo P(const char* g, const char* n, float mn, float mx, float d, const char* u = "", int f = PF_NONE,
                   std::vector<std::string> ch = {}) {
    ParamInfo p;
    p.group = g; p.name = n; p.min = mn; p.max = mx; p.def = d; p.unit = u; p.flags = f; p.choices = std::move(ch);
    if (!p.choices.empty()) { p.min = 0; p.max = (float)p.choices.size() - 1; p.flags |= PF_INT; }
    return p;
}

// Envelope ADSR (ataque linear, decaimento/liberação exponenciais)
struct Adsr {
    enum St { Idle, Att, Dec, Sus, Rel } st = Idle;
    float v = 0;
    float ai = 0, dc = 0, s = 0, rc = 0;
    void setup(float a, float d, float sl, float r, double sr) {
        ai = (float)(1.0 / std::max(1.0, a * sr));
        dc = (float)std::exp(-4.6 / std::max(1.0, d * sr));
        rc = (float)std::exp(-4.6 / std::max(1.0, r * sr));
        s = sl;
    }
    void on() { st = Att; }
    void off() { if (st != Idle) st = Rel; }
    inline float next() {
        switch (st) {
            case Att: v += ai; if (v >= 1) { v = 1; st = Dec; } break;
            case Dec: v = s + (v - s) * dc; if (std::fabs(v - s) < 1e-4f) { v = s; st = Sus; } break;
            case Sus: v = s; break;
            case Rel: v *= rc; if (v < 1e-4f) { v = 0; st = Idle; } break;
            default: break;
        }
        return v;
    }
};

static inline float polyBlep(float t, float dt) {
    if (t < dt) { t /= dt; return t + t - t * t - 1; }
    if (t > 1 - dt) { t = (t - 1) / dt; return t * t + t + t + 1; }
    return 0;
}

// correção PolyBLAMP (rampa limitada em banda) para os cantos do triângulo
static inline float polyBlamp(float t, float dt) {
    if (t < dt) { t = t / dt - 1; return -1.f / 3.f * t * t * t; }
    if (t > 1 - dt) { t = (t - 1) / dt + 1; return 1.f / 3.f * t * t * t; }
    return 0;
}

static inline float oscSample(int wave, float ph, float dt, Rng& rng) {
    switch (wave) {
        case 0: return 2 * ph - 1 - polyBlep(ph, dt);
        case 1: {
            float v = ph < 0.5f ? 1.f : -1.f;
            float p2 = ph + 0.5f; if (p2 >= 1) p2 -= 1;
            return v + polyBlep(ph, dt) - polyBlep(p2, dt);
        }
        case 2: {   // triângulo com cantos corrigidos (sem aliasing audível)
            float v = ph < 0.5f ? 4 * ph - 1 : 3 - 4 * ph;
            float p2 = ph + 0.5f; if (p2 >= 1) p2 -= 1;
            return v + 4 * dt * (polyBlamp(ph, dt) - polyBlamp(p2, dt));
        }
        case 3: return std::sin((float)TWO_PI * ph);
        default: return rng.bi();
    }
}

// ===========================================================================
// Sintetizador "Polissinte"
enum {
    S_O1W, S_O1OCT, S_O2W, S_O2OCT, S_O2DET, S_MIX, S_SUB, S_FM, S_UNI, S_SPREAD,
    S_FTYPE, S_CUT, S_RES, S_FENV, S_KEYT,
    S_AA, S_AD, S_AS, S_AR, S_FA, S_FD, S_FS, S_FR,
    S_LFOR, S_LFOP, S_LFOC, S_VELS, S_GLIDE, S_VOL, S_COUNT
};

class SynthInstrument : public Instrument {
public:
    static constexpr int NV = 16, MAXU = 4;
    SynthInstrument() { initDefaults(); }
    std::string typeId() const override { return "synth"; }
    std::string name() const override { return "Polissinte"; }
    const std::vector<ParamInfo>& params() const override {
        static const std::vector<std::string> waves = {"Serra", "Quadrada", "Triângulo", "Seno", "Ruído"};
        static std::vector<ParamInfo> ps = {
            P("Osciladores", "Osc 1 forma", 0, 4, 0, "", PF_INT, waves),
            P("Osciladores", "Osc 1 oitava", -2, 2, 0, "", PF_INT),
            P("Osciladores", "Osc 2 forma", 0, 4, 1, "", PF_INT, waves),
            P("Osciladores", "Osc 2 oitava", -2, 2, 0, "", PF_INT),
            P("Osciladores", "Osc 2 afinação", -100, 100, 7, "ct"),
            P("Osciladores", "Mistura 1↔2", 0, 1, 0.5f),
            P("Osciladores", "Sub-oscilador", 0, 1, 0),
            P("Osciladores", "FM (2→1)", 0, 1, 0),
            P("Osciladores", "Uníssono", 1, 4, 1, "", PF_INT),
            P("Osciladores", "Dispersão", 0, 50, 12, "ct"),
            P("Filtro", "Tipo", 0, 2, 0, "", PF_INT, {"Passa-baixas", "Passa-altas", "Passa-banda"}),
            P("Filtro", "Corte", 20, 20000, 3000, "Hz", PF_LOG),
            P("Filtro", "Ressonância", 0, 1, 0.2f),
            P("Filtro", "Env → corte", -1, 1, 0.3f),
            P("Filtro", "Acomp. teclado", 0, 1, 0.3f),
            P("Envelope amp.", "Ataque", 0.001f, 5, 0.005f, "s", PF_LOG),
            P("Envelope amp.", "Decaimento", 0.005f, 5, 0.3f, "s", PF_LOG),
            P("Envelope amp.", "Sustentação", 0, 1, 0.8f),
            P("Envelope amp.", "Liberação", 0.005f, 8, 0.3f, "s", PF_LOG),
            P("Envelope filtro", "Ataque", 0.001f, 5, 0.005f, "s", PF_LOG),
            P("Envelope filtro", "Decaimento", 0.005f, 5, 0.4f, "s", PF_LOG),
            P("Envelope filtro", "Sustentação", 0, 1, 0.3f),
            P("Envelope filtro", "Liberação", 0.005f, 8, 0.4f, "s", PF_LOG),
            P("Modulação", "LFO velocidade", 0.05f, 20, 5, "Hz", PF_LOG),
            P("Modulação", "LFO → afinação", 0, 1, 0, "st"),
            P("Modulação", "LFO → corte", 0, 1, 0),
            P("Modulação", "Sensib. velocidade", 0, 1, 0.6f),
            P("Modulação", "Glide", 0, 1, 0, "s"),
            P("Saída", "Volume", -36, 6, -6, "dB")};
        return ps;
    }
    std::vector<std::string> presets() const override {
        std::vector<std::string> r;
        for (auto& pr : presetTable()) r.push_back(pr.first);
        return r;
    }
    void loadPreset(int i) override {
        auto& t = presetTable();
        if (i < 0 || i >= (int)t.size()) return;
        initDefaults();
        for (auto& kv : t[i].second) p[kv.first] = kv.second;
        presetIndex = i;
    }
    void prepare(double sr) override { sr_ = sr; for (auto& v : voices) v = Voice(); }
    void noteOn(int note, float vel) override {
        Voice* v = nullptr;
        for (auto& x : voices) if (!x.active) { v = &x; break; }
        if (!v) {   // rouba a voz mais antiga (preferindo as em liberação)
            Voice* best = &voices[0];
            for (auto& x : voices) {
                bool xr = x.amp.st == Adsr::Rel, br = best->amp.st == Adsr::Rel;
                if ((xr && !br) || (xr == br && x.age < best->age)) best = &x;
            }
            v = best;
        }
        float start = (p[S_GLIDE] > 0.001f && lastNote >= 0) ? (float)lastNote : (float)note;
        *v = Voice();
        v->active = true; v->note = note; v->vel = vel; v->age = ++ageCounter;
        v->curPitch = start;
        for (int u = 0; u < MAXU; ++u) {
            v->ph1[u] = rng.uni(); v->ph2[u] = rng.uni();
        }
        v->amp.on(); v->fenv.on();
        lastNote = note;
    }
    void noteOff(int note) override {
        for (auto& v : voices)
            if (v.active && v.note == note && v.amp.st != Adsr::Rel && !v.held) {
                if (sus) v.held = true;
                else { v.amp.off(); v.fenv.off(); }
            }
    }
    void allNotesOff() override {
        sus = false;
        for (auto& v : voices) if (v.active) { v.held = false; v.amp.off(); v.fenv.off(); }
    }
    void sustain(bool on) override {
        sus = on;
        if (!on)
            for (auto& v : voices) if (v.held) { v.held = false; v.amp.off(); v.fenv.off(); }
    }
    void pitchBend(float s) override { bend = s; }
    void render(float* L, float* R, int n) override {
        int uni = clampv((int)p[S_UNI], 1, MAXU);
        float spread = p[S_SPREAD];
        float mix = p[S_MIX], sub = p[S_SUB], fm = p[S_FM] * 2.5f;
        int w1 = (int)p[S_O1W], w2 = (int)p[S_O2W];
        int mode = (int)p[S_FTYPE];
        float gain = dbToLin(p[S_VOL]) * 0.3f / std::sqrt((float)uni);
        float lfoInc = (float)(p[S_LFOR] / sr_);
        float glideC = p[S_GLIDE] > 0.001f ? (float)std::exp(-4.6 / (p[S_GLIDE] * sr_ / 16.0)) : 0.f;
        for (auto& v : voices) {
            if (!v.active) continue;
            v.amp.setup(p[S_AA], p[S_AD], p[S_AS], p[S_AR], sr_);
            v.fenv.setup(p[S_FA], p[S_FD], p[S_FS], p[S_FR], sr_);
            float velG = 1 - p[S_VELS] + p[S_VELS] * v.vel;
            for (int i = 0; i < n; ++i) {
                if ((v.ctr++ & 15) == 0) {
                    v.curPitch = glideC > 0 ? (float)v.note + (v.curPitch - v.note) * glideC : (float)v.note;
                    float lfo = std::sin((float)TWO_PI * lfoPh);
                    float pitch = v.curPitch + bend + lfo * p[S_LFOP];
                    for (int u = 0; u < uni; ++u) {
                        float det = uni > 1 ? (u - (uni - 1) * 0.5f) / ((uni - 1) * 0.5f) * spread / 100.f : 0.f;
                        v.dt1[u] = (float)(midiToHz(pitch + 12 * p[S_O1OCT] + det) / sr_);
                        v.dt2[u] = (float)(midiToHz(pitch + 12 * p[S_O2OCT] + p[S_O2DET] / 100.f + det) / sr_);
                    }
                    v.dtSub = (float)(midiToHz(pitch - 12) / sr_);
                    float oct = p[S_FENV] * v.fenv.v * 7.f + p[S_KEYT] * (v.note - 60) / 12.f + lfo * p[S_LFOC] * 3.f;
                    double fc = p[S_CUT] * std::pow(2.0, oct);
                    v.f[0].set(sr_, fc, p[S_RES]); v.f[1].set(sr_, fc, p[S_RES]);
                }
                float a = v.amp.next();
                v.fenv.next();
                if (v.amp.st == Adsr::Idle) { v.active = false; break; }
                float sl = 0, sr = 0;
                for (int u = 0; u < uni; ++u) {
                    float o2 = oscSample(w2, v.ph2[u], v.dt2[u], rng);
                    float p1 = v.ph1[u];
                    if (fm > 0) { p1 += fm * o2 * 0.25f; p1 -= std::floor(p1); }
                    float o1 = oscSample(w1, p1, v.dt1[u], rng);
                    float s = o1 * (1 - mix) + o2 * mix;
                    float pan = uni > 1 ? (u % 2 ? 0.75f : 0.25f) : 0.5f;
                    sl += s * (1 - pan) * 2; sr += s * pan * 2;
                    v.ph1[u] += v.dt1[u]; if (v.ph1[u] >= 1) v.ph1[u] -= 1;
                    v.ph2[u] += v.dt2[u]; if (v.ph2[u] >= 1) v.ph2[u] -= 1;
                }
                if (sub > 0) {
                    float so = std::sin((float)TWO_PI * v.phSub) * sub;
                    sl += so; sr += so;
                    v.phSub += v.dtSub; if (v.phSub >= 1) v.phSub -= 1;
                }
                float g = a * velG * gain;
                L[i] += v.f[0].proc(sl, mode) * g;
                R[i] += v.f[1].proc(sr, mode) * g;
            }
        }
        lfoPh += lfoInc * n;
        lfoPh -= std::floor(lfoPh);
    }

private:
    struct Voice {
        bool active = false, held = false;
        int note = 60;
        float vel = 1, curPitch = 60;
        uint32_t age = 0, ctr = 0;
        float ph1[MAXU] = {}, ph2[MAXU] = {}, dt1[MAXU] = {}, dt2[MAXU] = {}, phSub = 0, dtSub = 0;
        Adsr amp, fenv;
        Svf f[2];
    };
    typedef std::vector<std::pair<std::string, std::vector<std::pair<int, float>>>> PresetTable;
    static const PresetTable& presetTable() {
        static PresetTable t = {
            {"Inicial", {}},
            {"Pad quente", {{S_O1W, 0}, {S_O2W, 0}, {S_O2DET, 9}, {S_UNI, 3}, {S_SPREAD, 18}, {S_CUT, 1200}, {S_RES, 0.15f},
                            {S_FENV, 0.25f}, {S_AA, 1.2f}, {S_AD, 1.5f}, {S_AS, 0.8f}, {S_AR, 2.5f}, {S_FA, 1.5f}, {S_FD, 2},
                            {S_FS, 0.5f}, {S_LFOR, 0.3f}, {S_LFOC, 0.15f}, {S_VOL, -10}}},
            {"Baixo sintético", {{S_O1W, 0}, {S_O2W, 1}, {S_O1OCT, -1}, {S_O2OCT, -1}, {S_O2DET, -5}, {S_SUB, 0.6f}, {S_CUT, 400},
                                 {S_RES, 0.35f}, {S_FENV, 0.55f}, {S_AA, 0.002f}, {S_AD, 0.4f}, {S_AS, 0.7f}, {S_AR, 0.12f},
                                 {S_FD, 0.25f}, {S_FS, 0.1f}, {S_VOL, -6}}},
            {"Solo brilhante", {{S_O1W, 0}, {S_O2W, 0}, {S_O2DET, 12}, {S_UNI, 2}, {S_SPREAD, 10}, {S_CUT, 2500}, {S_RES, 0.3f},
                                {S_FENV, 0.4f}, {S_AA, 0.005f}, {S_AS, 0.9f}, {S_AR, 0.25f}, {S_LFOR, 5.5f}, {S_LFOP, 0.15f},
                                {S_GLIDE, 0.06f}, {S_VOL, -9}}},
            {"Pluck", {{S_O1W, 1}, {S_O2W, 0}, {S_O2OCT, 1}, {S_MIX, 0.35f}, {S_CUT, 600}, {S_RES, 0.25f}, {S_FENV, 0.75f},
                       {S_AA, 0.001f}, {S_AD, 0.35f}, {S_AS, 0}, {S_AR, 0.3f}, {S_FA, 0.001f}, {S_FD, 0.18f}, {S_FS, 0},
                       {S_VOL, -6}}},
            {"Cordas analógicas", {{S_O1W, 0}, {S_O2W, 0}, {S_O2DET, 6}, {S_UNI, 4}, {S_SPREAD, 22}, {S_CUT, 3500},
                                   {S_FENV, 0.1f}, {S_AA, 0.35f}, {S_AD, 1}, {S_AS, 0.85f}, {S_AR, 1.2f}, {S_LFOR, 4.5f},
                                   {S_LFOP, 0.05f}, {S_VOL, -12}}},
            {"Piano elétrico FM", {{S_O1W, 3}, {S_O2W, 3}, {S_O2OCT, 1}, {S_O2DET, 0}, {S_MIX, 0.08f}, {S_FM, 0.35f},
                                   {S_CUT, 5000}, {S_FENV, 0.35f}, {S_KEYT, 0.6f}, {S_AA, 0.002f}, {S_AD, 1.8f}, {S_AS, 0.15f},
                                   {S_AR, 0.5f}, {S_FA, 0.001f}, {S_FD, 0.6f}, {S_FS, 0.1f}, {S_LFOR, 4.5f}, {S_VOL, -6}}},
            {"Sino FM", {{S_O1W, 3}, {S_O2W, 3}, {S_O2OCT, 2}, {S_O2DET, 37}, {S_MIX, 0.05f}, {S_FM, 0.6f}, {S_CUT, 12000},
                         {S_FENV, 0}, {S_AA, 0.001f}, {S_AD, 3}, {S_AS, 0}, {S_AR, 3}, {S_VOL, -9}}},
            {"Sub grave", {{S_O1W, 3}, {S_O2W, 2}, {S_O1OCT, -1}, {S_O2OCT, -1}, {S_MIX, 0.2f}, {S_CUT, 300}, {S_FENV, 0.1f},
                           {S_AA, 0.003f}, {S_AS, 1}, {S_AR, 0.15f}, {S_VOL, -3}}},
            {"Órgão", {{S_O1W, 3}, {S_O2W, 3}, {S_O2OCT, 1}, {S_O2DET, 0}, {S_MIX, 0.45f}, {S_SUB, 0.5f}, {S_CUT, 9000},
                       {S_FENV, 0}, {S_AA, 0.004f}, {S_AS, 1}, {S_AR, 0.05f}, {S_LFOR, 6.5f}, {S_LFOP, 0.08f}, {S_VOL, -9}}},
            {"Metais sintéticos", {{S_O1W, 0}, {S_O2W, 0}, {S_O2DET, 8}, {S_UNI, 2}, {S_CUT, 900}, {S_RES, 0.1f}, {S_FENV, 0.6f},
                                   {S_AA, 0.04f}, {S_AS, 0.8f}, {S_AR, 0.3f}, {S_FA, 0.08f}, {S_FD, 0.5f}, {S_FS, 0.4f},
                                   {S_VOL, -9}}},
            {"Arpejo digital", {{S_O1W, 1}, {S_O2W, 1}, {S_O2OCT, 1}, {S_O2DET, 3}, {S_CUT, 1800}, {S_RES, 0.5f}, {S_FENV, 0.5f},
                                {S_AA, 0.001f}, {S_AD, 0.2f}, {S_AS, 0.2f}, {S_AR, 0.15f}, {S_FD, 0.15f}, {S_FS, 0.1f},
                                {S_VOL, -9}}},
        };
        return t;
    }
    double sr_ = 48000;
    Voice voices[NV];
    Rng rng{12345};
    uint32_t ageCounter = 0;
    int lastNote = -1;
    bool sus = false;
    float bend = 0, lfoPh = 0;
};

// ===========================================================================
// Bateria sintetizada "Kit Sintético"
const std::vector<DrumRow>& drumRows() {
    static std::vector<DrumRow> r = {
        {49, "Prato de ataque"}, {51, "Prato de condução"}, {46, "Chimbal aberto"}, {42, "Chimbal fechado"},
        {54, "Pandeirola"}, {70, "Chocalho"}, {56, "Campana"}, {50, "Tom agudo"}, {47, "Tom médio"},
        {43, "Tom grave"}, {39, "Palmas"}, {37, "Aro"}, {38, "Caixa"}, {36, "Bumbo"}};
    return r;
}

enum DrumType { D_NONE, D_KICK, D_SNARE, D_RIM, D_CLAP, D_HHC, D_HHO, D_TOML, D_TOMM, D_TOMH, D_CRASH, D_RIDE, D_COWBELL, D_SHAKER, D_TAMB };

static DrumType drumForNote(int n) {
    switch (n) {
        case 35: case 36: return D_KICK;
        case 38: case 40: return D_SNARE;
        case 37: return D_RIM;
        case 39: return D_CLAP;
        case 42: case 44: return D_HHC;
        case 46: return D_HHO;
        case 41: case 43: return D_TOML;
        case 45: case 47: return D_TOMM;
        case 48: case 50: return D_TOMH;
        case 49: case 52: case 55: case 57: return D_CRASH;
        case 51: case 53: case 59: return D_RIDE;
        case 56: return D_COWBELL;
        case 69: case 70: case 82: return D_SHAKER;
        case 54: return D_TAMB;
        default: return D_NONE;
    }
}

enum { DK_KIT, DK_KTUNE, DK_KDEC, DK_STUNE, DK_SNAP, DK_HDEC, DK_TTUNE, DK_CYM, DK_DRIVE, DK_VOL };

class DrumInstrument : public Instrument {
public:
    static constexpr int NV = 24;
    DrumInstrument() { initDefaults(); }
    std::string typeId() const override { return "drums"; }
    std::string name() const override { return "Kit Sintético"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            P("Kit", "Caráter", 0, 2, 0, "", PF_INT, {"Acústico", "Analógico", "Lo-fi"}),
            P("Bumbo", "Afinação", -12, 12, 0, "st"),
            P("Bumbo", "Decaimento", 0.2f, 2.5f, 1),
            P("Caixa", "Afinação", -12, 12, 0, "st"),
            P("Caixa", "Esteira", 0, 1, 0.6f),
            P("Pratos", "Decaimento chimbal", 0.2f, 3, 1),
            P("Tons", "Afinação", -12, 12, 0, "st"),
            P("Pratos", "Volume pratos", -24, 6, -4, "dB"),
            P("Saída", "Saturação", 0, 1, 0.1f),
            P("Saída", "Volume", -36, 6, -3, "dB")};
        return ps;
    }
    std::vector<std::string> presets() const override { return {"Acústico", "Analógico", "Lo-fi", "Grave e seco"}; }
    void loadPreset(int i) override {
        initDefaults();
        presetIndex = i;
        if (i == 1) { p[DK_KIT] = 1; p[DK_KDEC] = 1.8f; p[DK_KTUNE] = -2; p[DK_SNAP] = 0.8f; }
        if (i == 2) { p[DK_KIT] = 2; p[DK_DRIVE] = 0.5f; }
        if (i == 3) { p[DK_KTUNE] = -4; p[DK_KDEC] = 0.6f; p[DK_STUNE] = -3; p[DK_HDEC] = 0.5f; }
    }
    void prepare(double sr) override { sr_ = sr; for (auto& v : voices) v.active = false; }
    void noteOn(int note, float vel) override {
        DrumType t = drumForNote(note);
        if (t == D_NONE) return;
        if (t == D_HHC)   // chimbal fechado abafa o aberto
            for (auto& v : voices) if (v.active && v.type == D_HHO) v.choke = true;
        Voice* v = nullptr;
        for (auto& x : voices) if (!x.active) { v = &x; break; }
        if (!v) { v = &voices[0]; for (auto& x : voices) if (x.t > v->t) v = &x; }
        *v = Voice();
        v->active = true; v->type = t; v->vel = vel;
        int kit = (int)p[DK_KIT];
        auto tune = [](float st) { return std::pow(2.f, st / 12.f); };
        switch (t) {
            case D_KICK: v->f0 = (kit == 1 ? 46.f : 52.f) * tune(p[DK_KTUNE]); v->f1 = kit == 1 ? 140.f : 190.f;
                v->dec = (kit == 1 ? 0.55f : 0.32f) * p[DK_KDEC]; v->pan = 0.5f; break;
            case D_SNARE: v->f0 = 185.f * tune(p[DK_STUNE]); v->dec = 0.16f; v->pan = 0.48f;
                v->bq.set(Biquad::BP, sr_, 3500, 0.6, 0); break;
            case D_RIM: v->f0 = 820.f; v->dec = 0.03f; v->pan = 0.45f; v->bq.set(Biquad::BP, sr_, 2200, 2.0, 0); break;
            case D_CLAP: v->dec = 0.18f; v->pan = 0.52f; v->bq.set(Biquad::BP, sr_, 1300, 1.2, 0); break;
            case D_HHC: v->dec = 0.045f * p[DK_HDEC]; v->pan = 0.62f; v->bq.set(Biquad::HP, sr_, 7500, 0.7, 0); break;
            case D_HHO: v->dec = 0.35f * p[DK_HDEC]; v->pan = 0.62f; v->bq.set(Biquad::HP, sr_, 7000, 0.7, 0); break;
            case D_TOML: v->f0 = 92.f * tune(p[DK_TTUNE]); v->dec = 0.45f; v->pan = 0.68f; break;
            case D_TOMM: v->f0 = 128.f * tune(p[DK_TTUNE]); v->dec = 0.38f; v->pan = 0.5f; break;
            case D_TOMH: v->f0 = 172.f * tune(p[DK_TTUNE]); v->dec = 0.32f; v->pan = 0.32f; break;
            case D_CRASH: v->dec = 1.6f; v->pan = 0.3f; v->bq.set(Biquad::HP, sr_, 4200, 0.7, 0); break;
            case D_RIDE: v->dec = 2.2f; v->pan = 0.72f; v->bq.set(Biquad::BP, sr_, 6500, 0.8, 0); break;
            case D_COWBELL: v->dec = 0.28f; v->pan = 0.4f; v->bq.set(Biquad::BP, sr_, 800, 2.5, 0); break;
            case D_SHAKER: v->dec = 0.06f; v->pan = 0.35f; v->bq.set(Biquad::HP, sr_, 6000, 0.7, 0); break;
            case D_TAMB: v->dec = 0.15f; v->pan = 0.65f; v->bq.set(Biquad::BP, sr_, 9000, 1.0, 0); break;
            default: break;
        }
        for (int k = 0; k < 6; ++k) v->mph[k] = rng.uni();
    }
    void noteOff(int) override {}
    void allNotesOff() override {}
    void render(float* L, float* R, int n) override {
        float gain = dbToLin(p[DK_VOL]), cym = dbToLin(p[DK_CYM]), snap = p[DK_SNAP], drive = p[DK_DRIVE];
        int kit = (int)p[DK_KIT];
        float dt = (float)(1.0 / sr_);
        static const float metal[6] = {205.3f, 304.4f, 369.6f, 522.7f, 540.0f, 800.0f};
        for (auto& v : voices) {
            if (!v.active) continue;
            for (int i = 0; i < n; ++i) {
                float t = v.t, s = 0;
                float e = std::exp(-t / v.dec);
                if (v.choke) e *= std::exp(-v.chokeT / 0.01f), v.chokeT += dt;
                switch (v.type) {
                    case D_KICK: {
                        float f = v.f0 + (v.f1 - v.f0) * std::exp(-t * 28.f);
                        v.ph += f * dt; v.ph -= std::floor(v.ph);
                        s = std::sin((float)TWO_PI * v.ph) * e;
                        if (kit != 1 && t < 0.004f) s += rng.bi() * 0.5f * (1 - t / 0.004f);
                        break;
                    }
                    case D_SNARE: {
                        v.ph += v.f0 * dt; v.ph -= std::floor(v.ph);
                        v.ph2 += v.f0 * 1.78f * dt; v.ph2 -= std::floor(v.ph2);
                        float tone = (std::sin((float)TWO_PI * v.ph) + 0.6f * std::sin((float)TWO_PI * v.ph2)) * std::exp(-t / 0.06f);
                        float nz = v.bq.proc(rng.bi(), 0) * std::exp(-t / (0.08f + 0.17f * snap));
                        s = tone * (1 - snap * 0.5f) * 0.7f + nz * (0.6f + snap) * 1.6f;
                        break;
                    }
                    case D_RIM: {
                        v.ph += v.f0 * dt; v.ph -= std::floor(v.ph);
                        s = (std::sin((float)TWO_PI * v.ph) * 0.6f + v.bq.proc(rng.bi(), 0)) * e;
                        break;
                    }
                    case D_CLAP: {
                        float env = 0;
                        for (int k = 0; k < 3; ++k) { float tk = t - k * 0.011f; if (tk >= 0 && tk < 0.011f) env = std::max(env, std::exp(-tk / 0.004f)); }
                        if (t >= 0.033f) env = std::exp(-(t - 0.033f) / v.dec) * 0.8f;
                        s = v.bq.proc(rng.bi(), 0) * env * 2.5f;
                        break;
                    }
                    case D_HHC: case D_HHO: case D_CRASH: case D_RIDE: {
                        float m = 0;
                        float mul = v.type == D_RIDE ? 1.6f : (v.type == D_CRASH ? 1.2f : 1.f);
                        for (int k = 0; k < 6; ++k) {
                            v.mph[k] += metal[k] * mul * dt; v.mph[k] -= std::floor(v.mph[k]);
                            m += v.mph[k] < 0.5f ? 1.f : -1.f;
                        }
                        float nzMix = kit == 0 ? 0.6f : 0.25f;
                        float x = m * (1 - nzMix) * 0.18f + rng.bi() * nzMix;
                        s = v.bq.proc(x, 0) * e;
                        if (v.type == D_CRASH || v.type == D_RIDE) s *= cym * (v.type == D_RIDE ? 0.6f : 0.9f);
                        else s *= 0.8f;
                        break;
                    }
                    case D_TOML: case D_TOMM: case D_TOMH: {
                        float f = v.f0 * (1 + 0.5f * std::exp(-t * 20.f));
                        v.ph += f * dt; v.ph -= std::floor(v.ph);
                        s = std::sin((float)TWO_PI * v.ph) * e + rng.bi() * 0.08f * std::exp(-t / 0.02f);
                        break;
                    }
                    case D_COWBELL: {
                        v.ph += 540.f * dt; v.ph -= std::floor(v.ph);
                        v.ph2 += 800.f * dt; v.ph2 -= std::floor(v.ph2);
                        s = v.bq.proc((v.ph < 0.5f ? 1.f : -1.f) + (v.ph2 < 0.5f ? 1.f : -1.f), 0) * e * 0.6f;
                        break;
                    }
                    case D_SHAKER: case D_TAMB: {
                        float att = std::min(1.f, t / 0.004f);
                        s = v.bq.proc(rng.bi(), 0) * e * att * (v.type == D_TAMB ? 1.4f : 0.9f);
                        break;
                    }
                    default: break;
                }
                s *= v.vel * gain;
                if (drive > 0) s = std::tanh(s * (1 + drive * 4)) / (1 + drive);
                if (kit == 2) s = std::round(s * 64.f) / 64.f;
                L[i] += s * (1 - v.pan) * 1.4f;
                R[i] += s * v.pan * 1.4f;
                v.t += dt;
                if (v.t > v.dec * 7 + 0.05f || (v.choke && v.chokeT > 0.06f)) { v.active = false; break; }
            }
        }
    }

private:
    struct Voice {
        bool active = false, choke = false;
        DrumType type = D_NONE;
        float vel = 1, t = 0, chokeT = 0, f0 = 100, f1 = 100, dec = 0.2f, pan = 0.5f, ph = 0, ph2 = 0;
        float mph[6] = {};
        Biquad bq;
    };
    double sr_ = 48000;
    Voice voices[NV];
    Rng rng{777};
};

// ===========================================================================
// Sampler
enum { SM_ROOT, SM_FINE, SM_ATT, SM_REL, SM_MODE, SM_VELS, SM_VOL, SM_CUT };

class SamplerInstrument : public Instrument {
public:
    static constexpr int NV = 16;
    SamplerInstrument() { initDefaults(); }
    std::string typeId() const override { return "sampler"; }
    std::string name() const override { return "Sampler"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            P("Amostra", "Nota raiz", 0, 127, 60, "", PF_INT),
            P("Amostra", "Afinação fina", -100, 100, 0, "ct"),
            P("Envelope", "Ataque", 0.001f, 2, 0.002f, "s", PF_LOG),
            P("Envelope", "Liberação", 0.005f, 5, 0.2f, "s", PF_LOG),
            P("Envelope", "Modo", 0, 1, 0, "", PF_INT, {"Sustentado", "One-shot"}),
            P("Saída", "Sensib. velocidade", 0, 1, 0.7f),
            P("Saída", "Volume", -36, 6, 0, "dB"),
            P("Saída", "Corte", 200, 20000, 20000, "Hz", PF_LOG)};
        return ps;
    }
    void prepare(double sr) override { sr_ = sr; for (auto& v : voices) v.active = false; }
    void noteOn(int note, float vel) override {
        if (!sample) return;
        Voice* v = nullptr;
        for (auto& x : voices) if (!x.active) { v = &x; break; }
        if (!v) v = &voices[0];
        *v = Voice();
        v->active = true; v->note = note; v->vel = vel; v->smp = sample;
        v->env.on();
    }
    void noteOff(int note) override {
        if (p[SM_MODE] > 0.5f) return;
        for (auto& v : voices)
            if (v.active && v.note == note) { if (sus) v.held = true; else v.env.off(); }
    }
    void allNotesOff() override { for (auto& v : voices) if (v.active) v.env.off(); sus = false; }
    void sustain(bool on) override {
        sus = on;
        if (!on) for (auto& v : voices) if (v.held) { v.held = false; v.env.off(); }
    }
    void pitchBend(float s) override { bend = s; }
    void render(float* L, float* R, int n) override {
        float gain = dbToLin(p[SM_VOL]);
        bool lp = p[SM_CUT] < 19900.f;
        for (auto& v : voices) {
            if (!v.active || !v.smp) { v.active = false; continue; }
            const Sample& s = *v.smp;
            v.env.setup(p[SM_ATT], 0.01f, 1.f, p[SM_REL], sr_);
            double ratio = std::pow(2.0, (v.note - p[SM_ROOT] + p[SM_FINE] / 100.0 + bend) / 12.0) * s.sampleRate / sr_;
            float velG = 1 - p[SM_VELS] + p[SM_VELS] * v.vel;
            if (lp) { v.f[0].set(sr_, p[SM_CUT], 0.1); v.f[1].set(sr_, p[SM_CUT], 0.1); }
            for (int i = 0; i < n; ++i) {
                size_t i0 = (size_t)v.pos;
                if (i0 + 1 >= s.frames) { v.active = false; break; }
                float l = hermiteAt(s.data.data(), s.frames, 2, 0, v.pos);
                float r = hermiteAt(s.data.data(), s.frames, 2, 1, v.pos);
                float e = v.env.next();
                if (v.env.st == Adsr::Idle) { v.active = false; break; }
                if (lp) { l = v.f[0].proc(l, 0); r = v.f[1].proc(r, 0); }
                float g = e * velG * gain;
                L[i] += l * g; R[i] += r * g;
                v.pos += ratio;
            }
        }
    }
    int sampleSlots() const override { return 1; }
    void setSlotSample(int, std::shared_ptr<Sample> s) override { sample = std::move(s); }
    std::shared_ptr<Sample> slotSample(int) const override { return sample; }
    std::shared_ptr<Sample> sample;

private:
    struct Voice {
        bool active = false, held = false;
        int note = 60;
        float vel = 1;
        double pos = 0;
        Adsr env;
        Svf f[2];
        std::shared_ptr<Sample> smp;
    };
    double sr_ = 48000;
    Voice voices[NV];
    bool sus = false;
    float bend = 0;
};

bool samplerSetSample(Instrument* inst, std::shared_ptr<Sample> s) {
    if (!inst || inst->sampleSlots() < 1) return false;
    inst->setSlotSample(0, std::move(s));
    return true;
}

std::shared_ptr<Sample> samplerGetSample(Instrument* inst) {
    return inst && inst->sampleSlots() > 0 ? inst->slotSample(0) : nullptr;
}

// ===========================================================================
// Bateria de amostras: 16 pads (notas 36–51). Pads sem amostra usam o Kit Sintético.
class PadKitInstrument : public Instrument {
public:
    static constexpr int NP = 16, NV = 24, FIRST = 36;
    PadKitInstrument() : fallback_(createInstrument("drums")) { initDefaults(); }
    std::string typeId() const override { return "padkit"; }
    std::string name() const override { return "Bateria de Amostras"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = [] {
            std::vector<ParamInfo> v;
            for (int i = 0; i < NP; ++i) {
                std::string g = "Pad " + std::to_string(i + 1);
                v.push_back(P(g.c_str(), "Volume", -36, 12, 0, "dB"));
                v.push_back(P(g.c_str(), "Pan", -1, 1, 0));
                v.push_back(P(g.c_str(), "Afinação", -24, 24, 0, "st"));
                v.push_back(P(g.c_str(), "Decaimento", 0.02f, 1, 1));
            }
            v.push_back(P("Saída", "Volume geral", -36, 6, 0, "dB"));
            return v;
        }();
        return ps;
    }
    int sampleSlots() const override { return NP; }
    void setSlotSample(int i, std::shared_ptr<Sample> s) override { if (i >= 0 && i < NP) pads_[i] = std::move(s); }
    std::shared_ptr<Sample> slotSample(int i) const override { return i >= 0 && i < NP ? pads_[i] : nullptr; }
    std::string slotName(int i) const override {
        for (auto& r : drumRows()) if (r.note == FIRST + i) return r.name;
        return "Pad " + std::to_string(i + 1);
    }
    void prepare(double sr) override { sr_ = sr; fallback_->prepare(sr); for (auto& v : voices_) v.active = false; }
    void noteOn(int note, float vel) override {
        int pad = note - FIRST;
        if (pad < 0 || pad >= NP || !pads_[pad]) { fallback_->noteOn(note, vel); return; }
        Voice* v = nullptr;
        for (auto& x : voices_) if (!x.active) { v = &x; break; }
        if (!v) { v = &voices_[0]; for (auto& x : voices_) if (x.pos > v->pos) v = &x; }
        // o mesmo pad corta a nota anterior (comportamento de bateria eletrônica)
        for (auto& x : voices_) if (x.active && x.pad == pad) x.fade = true;
        *v = Voice();
        v->active = true; v->pad = pad; v->vel = vel; v->smp = pads_[pad];
    }
    void noteOff(int note) override { fallback_->noteOff(note); }
    void allNotesOff() override { fallback_->allNotesOff(); }
    void render(float* L, float* R, int n) override {
        float master = dbToLin(p[NP * 4]);
        // o kit sintético de reserva respeita o volume geral
        std::vector<float> tl(n, 0.f), tr(n, 0.f);
        fallback_->render(tl.data(), tr.data(), n);
        for (int i = 0; i < n; ++i) { L[i] += tl[i] * master; R[i] += tr[i] * master; }
        for (auto& v : voices_) {
            if (!v.active || !v.smp) continue;
            const Sample& s = *v.smp;
            float* pp = &p[v.pad * 4];
            float g = dbToLin(pp[0]) * master * v.vel;
            float a = (pp[1] + 1) * (float)PI / 4, gl = std::cos(a) * 1.4142f, gr = std::sin(a) * 1.4142f;
            double ratio = std::pow(2.0, pp[2] / 12.0) * s.sampleRate / sr_;
            double maxPos = s.frames * clampv(pp[3], 0.02f, 1.f);
            for (int i = 0; i < n; ++i) {
                size_t k = (size_t)v.pos;
                if (k + 1 >= s.frames || v.pos >= maxPos) { v.active = false; break; }
                float l = hermiteAt(s.data.data(), s.frames, 2, 0, v.pos);
                float r = hermiteAt(s.data.data(), s.frames, 2, 1, v.pos);
                float env = 1;
                double rem = maxPos - v.pos;
                if (rem < sr_ * 0.005) env = (float)(rem / (sr_ * 0.005));
                if (v.fade) { v.fadeG *= 0.995f; env *= v.fadeG; if (v.fadeG < 0.001f) { v.active = false; break; } }
                L[i] += l * g * gl * env;
                R[i] += r * g * gr * env;
                v.pos += ratio;
            }
        }
    }

private:
    struct Voice {
        bool active = false, fade = false;
        int pad = 0;
        float vel = 1, fadeG = 1;
        double pos = 0;
        std::shared_ptr<Sample> smp;
    };
    double sr_ = 48000;
    std::shared_ptr<Sample> pads_[NP];
    Voice voices_[NV];
    std::unique_ptr<Instrument> fallback_;
};

static std::vector<InstrumentDesc> baseInstruments() {
    return {{"synth", "Polissinte (sintetizador)"}, {"drums", "Kit Sintético (bateria)"}, {"padkit", "Bateria de Amostras (16 pads)"},
            {"sampler", "Sampler"}, {"bank", "Tocador de Bancos (SF2/SFZ)"}};
}
std::vector<InstrumentDesc> builtinInstruments() { auto v = baseInstruments(); appendProInstruments(v); return v; }

std::unique_ptr<Instrument> createInstrument(const std::string& id) {
    if (id == "synth") return std::unique_ptr<Instrument>(new SynthInstrument);
    if (id == "drums") return std::unique_ptr<Instrument>(new DrumInstrument);
    if (id == "sampler") return std::unique_ptr<Instrument>(new SamplerInstrument);
    if (id == "padkit") return std::unique_ptr<Instrument>(new PadKitInstrument);
    if (id == "bank") return createBankInstrument();
    if (id.rfind("clap:", 0) == 0) return createClapInstrument(id);
    if (id.rfind("vst3:", 0) == 0) return createVst3Instrument(id);
    return createProInstrument(id);
}

}  // namespace sn
