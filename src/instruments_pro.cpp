// Sinusoïdale — instrumentos profissionais originais:
// órgão de rodas fônicas, piano elétrico, modelagem física, tabelas de onda e vocoder.
#include <algorithm>
#include <cstring>
#include <mutex>
#include "fft.h"
#include "instruments.h"

namespace sn {

static ParamInfo P(const char* g, const char* n, float mn, float mx, float d, const char* u = "", int f = PF_NONE,
                   std::vector<std::string> ch = {}) {
    ParamInfo p;
    p.group = g; p.name = n; p.min = mn; p.max = mx; p.def = d; p.unit = u; p.flags = f; p.choices = std::move(ch);
    if (!p.choices.empty()) { p.min = 0; p.max = (float)p.choices.size() - 1; p.flags |= PF_INT; }
    return p;
}
static inline float fastTanh(float x) {
    x = clampv(x, -4.5f, 4.5f);
    float x2 = x * x;
    return x * (27.f + x2) / (27.f + 9.f * x2);
}

namespace {
// tabela de seno compartilhada
struct SinTab {
    static constexpr int N = 4096;
    float t[N + 1];
    SinTab() { for (int i = 0; i <= N; ++i) t[i] = (float)std::sin(TWO_PI * i / N); }
    inline float operator()(float ph) const {   // ph em [0,1)
        float x = ph * N;
        int i = (int)x;
        float f = x - i;
        return t[i] + (t[i + 1] - t[i]) * f;
    }
};
const SinTab& sinTab() { static SinTab s; return s; }

struct Env {   // ADSR com curvas exponenciais
    enum St { Idle, Att, Dec, Sus, Rel } st = Idle;
    float v = 0, ai = 0, dc = 0, s = 0, rc = 0;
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

struct Preset { const char* name; std::vector<std::pair<int, float>> vals; };

void applyPreset(std::vector<float>& p, const std::vector<ParamInfo>& ps, const Preset& pr) {
    for (size_t i = 0; i < ps.size() && i < p.size(); ++i) p[i] = ps[i].def;
    for (auto& kv : pr.vals) if (kv.first < (int)p.size()) p[kv.first] = kv.second;
}
}  // namespace

// ===========================================================================
// Órgão de rodas fônicas: 91 rodas girando sempre, 9 tirantes, percussão, clique,
// vibrato/chorus por linha de varredura, vazamento entre rodas e caixa rotativa embutida.
class OrganInstrument : public Instrument {
public:
    enum { DB0, DB1, DB2, DB3, DB4, DB5, DB6, DB7, DB8, PERC, PHARM, PDECAY, PVOL, VCMODE, CLICK, LEAK, DRIVE, ROT, ROTSPD, VOL, COUNT };
    OrganInstrument() { initDefaults(); rot_ = createEffect("rotary"); }
    std::string typeId() const override { return "organ"; }
    std::string name() const override { return "Órgão de Rodas Fônicas"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            P("Tirantes", "16'", 0, 8, 8, "", PF_INT), P("Tirantes", "5⅓'", 0, 8, 8, "", PF_INT), P("Tirantes", "8'", 0, 8, 8, "", PF_INT),
            P("Tirantes", "4'", 0, 8, 0, "", PF_INT), P("Tirantes", "2⅔'", 0, 8, 0, "", PF_INT), P("Tirantes", "2'", 0, 8, 0, "", PF_INT),
            P("Tirantes", "1⅗'", 0, 8, 0, "", PF_INT), P("Tirantes", "1⅓'", 0, 8, 0, "", PF_INT), P("Tirantes", "1'", 0, 8, 0, "", PF_INT),
            P("Percussão", "Percussão", 0, 1, 0, "", PF_TOGGLE | PF_INT), P("Percussão", "Harmônico", 0, 1, 1, "", PF_INT, {"2º (4')", "3º (2⅔')"}),
            P("Percussão", "Decaimento", 0, 1, 0, "", PF_INT, {"Rápido", "Lento"}), P("Percussão", "Volume", 0, 1, 0, "", PF_INT, {"Normal", "Suave"}),
            P("Timbre", "Vibrato/Chorus", 0, 6, 6, "", PF_INT, {"Desligado", "V1", "V2", "V3", "C1", "C2", "C3"}),
            P("Timbre", "Clique de tecla", 0, 1, 0.4f), P("Timbre", "Vazamento", 0, 1, 0.25f), P("Timbre", "Saturação", 0, 1, 0.2f),
            P("Caixa rotativa", "Ligada", 0, 1, 1, "", PF_TOGGLE | PF_INT), P("Caixa rotativa", "Velocidade", 0, 2, 0, "", PF_INT, {"Lenta", "Rápida", "Freio"}),
            P("Saída", "Volume", -30, 6, -6, "dB")};
        return ps;
    }
    std::vector<std::string> presets() const override { std::vector<std::string> v; for (auto& p : kPresets()) v.push_back(p.name); return v; }
    void loadPreset(int i) override {
        auto& pr = kPresets();
        if (i < 0 || i >= (int)pr.size()) return;
        applyPreset(p, params(), pr[i]);
        presetIndex = i;
    }
    void prepare(double sr) override {
        sr_ = sr;
        for (int w = 0; w < 91; ++w) {
            inc_[w] = midiToHz(24.f + w) / (float)sr;   // roda 0 = Dó1
            ph_[w] = (float)((w * 0.618034) - std::floor(w * 0.618034));
        }
        scan_.init((int)(sr * 0.01));
        rot_->prepare(sr, MAX_CHUNK);
        rot_->reset();
        clickLp_.set(Biquad::BP, sr, 3500, 0.8, 0);
        tone_.set(Biquad::LP, sr, 7000, 0.6, 0);
    }
    void noteOn(int n, float) override {
        if (n < 0 || n > 127) return;
        bool anyHeld = false;
        for (int k = 0; k < 128; ++k) if (keyOn_[k]) { anyHeld = true; break; }
        if (!keyOn_[n] && keyLvl_[n] < 0.01f) keyLvl_[n] = 0;
        keyOn_[n] = true;
        if (!anyHeld) { percEnv_ = 1; }   // percussão de disparo único (não redispara em legato)
        click_ += p[CLICK];
    }
    void noteOff(int n) override { if (n >= 0 && n < 128) { keyOn_[n] = false; click_ += p[CLICK] * 0.5f; } }
    void allNotesOff() override { for (auto& k : keyOn_) k = false; }
    void render(float* L, float* R, int n) override {
        static const int offs[9] = {-12, 7, 0, 12, 19, 24, 28, 31, 36};
        float dbar[9];
        for (int d = 0; d < 9; ++d) dbar[d] = p[DB0 + d] <= 0 ? 0.f : std::pow(10.f, (p[DB0 + d] - 8) * 3.f / 20.f);
        bool perc = p[PERC] > 0.5f;
        if (perc) dbar[8] = 0;   // como no original, o 1' é cortado com a percussão ligada
        int percOff = p[PHARM] > 0.5f ? 19 : 12;
        float percDec = (float)std::exp(-1.0 / (sr_ * (p[PDECAY] > 0.5f ? 1.0 : 0.25)));
        float percLvl = p[PVOL] > 0.5f ? 0.35f : 0.8f;
        float leak = p[LEAK] * 0.015f;
        float drive = 1 + p[DRIVE] * 6;
        float vol = dbToLin(p[VOL]);
        int vc = (int)p[VCMODE];
        static const float vdepth[4] = {0, 0.35f, 0.65f, 1.0f};
        float vd = vc == 0 ? 0 : vdepth[vc <= 3 ? vc : vc - 3] * (float)sr_ * 0.0011f;
        bool chorus = vc >= 4;
        float att = (float)(1.0 / (sr_ * 0.004)), rel = (float)(1.0 / (sr_ * 0.008));
        // teclas ativas
        int act[128], na = 0;
        for (int k = 0; k < 128; ++k) if (keyOn_[k] || keyLvl_[k] > 0) act[na++] = k;
        const SinTab& st = sinTab();
        for (int i = 0; i < n; ++i) {
            float wv[91];
            for (int w = 0; w < 91; ++w) {
                ph_[w] += inc_[w]; if (ph_[w] >= 1) ph_[w] -= 1;
                wv[w] = st(ph_[w]);
            }
            float s = 0, leakSum = 0;
            for (int a = 0; a < na; ++a) {
                int k = act[a];
                float& lv = keyLvl_[k];
                if (keyOn_[k]) lv = std::min(1.f, lv + att); else lv = std::max(0.f, lv - rel);
                if (lv <= 0) continue;
                float ks = 0;
                for (int d = 0; d < 9; ++d) {
                    if (dbar[d] <= 0) continue;
                    int w = k + offs[d] - 24;
                    while (w < 0) w += 12;           // dobra do grave
                    while (w > 90) w -= 12;          // dobra do agudo
                    ks += wv[w] * dbar[d];
                    leakSum += wv[(w + 7) % 91] * dbar[d];
                }
                if (perc && percEnv_ > 1e-4f) {
                    int w = k + percOff - 24;
                    while (w > 90) w -= 12;
                    if (w >= 0) ks += wv[w] * percEnv_ * percLvl * 2.f;
                }
                s += ks * lv;
            }
            percEnv_ *= percDec;
            s = s * 0.12f + leakSum * leak * 0.12f;
            // clique de contato
            if (click_ > 0.001f) { s += clickLp_.proc(rng_.bi(), 0) * click_ * 0.25f; click_ *= 0.996f; }
            // vibrato/chorus por linha de varredura
            if (vc > 0) {
                scan_.push(s);
                vph_ += 6.9f / (float)sr_; if (vph_ >= 1) vph_ -= 1;
                float d = 1.5f + vd * (0.5f + 0.5f * st(vph_));
                float wet = scan_.read(d);
                s = chorus ? (s + wet) * 0.6f : wet;
            }
            s = fastTanh(s * drive) / std::min(drive, 2.5f);
            s = tone_.proc(s, 0) * vol;
            L[i] += s; R[i] += s;
        }
        if (p[ROT] > 0.5f) applyRotary(L, R, n);
    }

private:
    // a caixa rotativa age sobre o trecho recém-renderizado (o buffer da trilha só contém este instrumento)
    void applyRotary(float* L, float* R, int n) {
        if (!rot_ || rot_->p.size() < 10) return;
        rot_->p[0] = std::round(p[ROTSPD]);
        ProcessContext ctx;
        ctx.sampleRate = sr_;
        rot_->process(L, R, n, ctx);
    }
    static const std::vector<Preset>& kPresets() {
        static std::vector<Preset> v = {
            {"Jazz suave (88 8000 000)", {{DB0, 8}, {DB1, 8}, {DB2, 8}, {DB3, 0}, {PERC, 1}, {PHARM, 1}, {VCMODE, 6}}},
            {"Gospel completo (88 8888 888)", {{DB3, 8}, {DB4, 8}, {DB5, 8}, {DB6, 8}, {DB7, 8}, {DB8, 8}, {ROTSPD, 1}, {DRIVE, 0.35f}}},
            {"Rock saturado (88 8800 000)", {{DB3, 8}, {DRIVE, 0.75f}, {CLICK, 0.6f}, {VCMODE, 3}}},
            {"Balada (00 8400 000)", {{DB0, 0}, {DB1, 0}, {DB2, 8}, {DB3, 4}, {VCMODE, 5}, {DRIVE, 0.05f}}},
            {"Flautas (00 8000 000)", {{DB0, 0}, {DB1, 0}, {DB2, 8}, {VCMODE, 0}, {CLICK, 0.15f}}},
            {"Igreja (86 8606 004)", {{DB1, 6}, {DB3, 6}, {DB4, 0}, {DB5, 6}, {DB8, 4}, {ROT, 0}, {VCMODE, 0}, {CLICK, 0}}},
            {"Percussivo (88 8000 000 + 3º)", {{PERC, 1}, {PHARM, 1}, {PDECAY, 0}, {VCMODE, 0}}},
            {"Cheio rápido (88 8888 888)", {{DB3, 8}, {DB4, 8}, {DB5, 8}, {DB6, 8}, {DB7, 8}, {DB8, 8}, {ROTSPD, 1}, {DRIVE, 0.6f}}},
        };
        return v;
    }
    double sr_ = 48000;
    float inc_[91] = {}, ph_[91] = {};
    bool keyOn_[128] = {};
    float keyLvl_[128] = {};
    float percEnv_ = 0, click_ = 0, vph_ = 0;
    DelayLine scan_;
    Biquad clickLp_, tone_;
    Rng rng_{99};
    std::unique_ptr<Effect> rot_;
};

// ===========================================================================
// Piano elétrico: modelos de pinos (tine), palhetas (reed) e cordas percutidas,
// com martelo sensível à velocidade, captador não linear, tremolo estéreo e ruído de abafador.
class EPianoInstrument : public Instrument {
public:
    enum { MODEL, BELL, HAMMER, PICKUP, DECAY, REL, TREMR, TREMD, DRIVE, TONE, VELS, VOL, COUNT };
    static constexpr int NV = 24;
    EPianoInstrument() { initDefaults(); }
    std::string typeId() const override { return "epiano"; }
    std::string name() const override { return "Piano Elétrico"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            P("Mecanismo", "Modelo", 0, 2, 0, "", PF_INT, {"Pinos (tine)", "Palhetas (reed)", "Cordas percutidas"}),
            P("Mecanismo", "Sino", 0, 1, 0.45f), P("Mecanismo", "Dureza do martelo", 0, 1, 0.5f),
            P("Mecanismo", "Captador (assimetria)", 0, 1, 0.4f), P("Mecanismo", "Sustentação", 0.2f, 3, 1, "×", PF_LOG),
            P("Mecanismo", "Abafador", 0.02f, 1, 0.12f, "s", PF_LOG),
            P("Tremolo", "Taxa", 0.5f, 10, 4.5f, "Hz"), P("Tremolo", "Profundidade", 0, 1, 0.3f),
            P("Saída", "Saturação", 0, 1, 0.15f), P("Saída", "Tom", 0, 1, 0.6f), P("Saída", "Sensib. velocidade", 0, 1, 0.8f),
            P("Saída", "Volume", -30, 6, -4, "dB")};
        return ps;
    }
    std::vector<std::string> presets() const override {
        return {"Pinos clássico", "Pinos brilhante (balada)", "Pinos sujo (rock)", "Palhetas vintage", "Palhetas com tremolo", "Cordas funk", "Mala estéreo"};
    }
    void loadPreset(int i) override {
        static const std::vector<Preset> pr = {
            {"", {}},
            {"", {{BELL, 0.8f}, {HAMMER, 0.7f}, {TREMD, 0.15f}, {TONE, 0.85f}}},
            {"", {{DRIVE, 0.7f}, {PICKUP, 0.8f}, {HAMMER, 0.8f}, {TREMD, 0}}},
            {"", {{MODEL, 1}, {TREMD, 0}, {DRIVE, 0.25f}}},
            {"", {{MODEL, 1}, {TREMD, 0.6f}, {TREMR, 5.5f}}},
            {"", {{MODEL, 2}, {DECAY, 0.5f}, {DRIVE, 0.3f}, {TREMD, 0}, {TONE, 0.9f}}},
            {"", {{TREMD, 0.8f}, {TREMR, 3.5f}, {BELL, 0.55f}}},
        };
        if (i < 0 || i >= (int)pr.size()) return;
        applyPreset(p, params(), pr[i]);
        presetIndex = i;
    }
    void prepare(double sr) override { sr_ = sr; for (auto& v : v_) v.active = false; thump_.set(Biquad::LP, sr, 300, 0.7, 0); }
    void noteOn(int n, float vel) override {
        Voice* v = nullptr;
        for (auto& x : v_) if (!x.active) { v = &x; break; }
        if (!v) { v = &v_[0]; for (auto& x : v_) if (x.amp < v->amp) v = &x; }
        float vs = p[VELS];
        float g = (1 - vs) + vs * vel;
        *v = Voice{};
        v->active = true; v->held = true; v->note = n; v->vel = vel;
        v->f = midiToHz((float)n);
        v->amp = g;
        float hard = p[HAMMER] * 0.6f + vel * 0.6f;
        v->bell = p[BELL] * (0.3f + vel * 0.9f) * (n > 84 ? 0.5f : 1.f);
        v->hard = hard;
        float decayBase = 1.6f * p[DECAY] * std::pow(2.f, (60 - n) / 24.f);
        v->dec = (float)std::exp(-1.0 / (sr_ * std::max(0.15f, decayBase) * 3.0));
        v->bellDec = (float)std::exp(-1.0 / (sr_ * 0.18));
        v->strike = 1.f;
        v->ph2 = 0.25f;
    }
    void noteOff(int n) override { for (auto& v : v_) if (v.active && v.note == n && v.held) { v.held = false; if (!sustain_) release(v); } }
    void sustain(bool on) override {
        sustain_ = on;
        if (!on) for (auto& v : v_) if (v.active && !v.held && !v.released) release(v);
    }
    void allNotesOff() override { for (auto& v : v_) if (v.active) release(v); }
    void render(float* L, float* R, int n) override {
        int model = (int)p[MODEL];
        float asym = p[PICKUP] * 0.8f, drive = 1 + p[DRIVE] * 5, vol = dbToLin(p[VOL]);
        float relC = (float)std::exp(-1.0 / (sr_ * p[REL]));
        float tremInc = p[TREMR] / (float)sr_, tremD = p[TREMD];
        if (toneCache_ != p[TONE]) { toneCache_ = p[TONE]; tone_.set(Biquad::LP, sr_, 1500 + p[TONE] * p[TONE] * 12000, 0.6, 0); }
        const SinTab& st = sinTab();
        for (int i = 0; i < n; ++i) {
            float mix = 0;
            for (auto& v : v_) {
                if (!v.active) continue;
                float inc = v.f / (float)sr_;
                v.ph += inc; if (v.ph >= 1) v.ph -= 1;
                float s = 0;
                if (model == 0) {   // pinos: fundamental + parcial de sino inarmônico + captador
                    v.ph2 += inc * 7.1f; if (v.ph2 >= 1) v.ph2 -= 1;
                    float fund = st(v.ph);
                    float bell = st(v.ph2) * v.bell * v.bellAmp;
                    float x = (fund + bell) * (0.6f + v.hard * 0.5f) + asym;
                    s = x / (1 + std::fabs(x)) - asym / (1 + asym);   // captador eletromagnético
                    s *= 1.6f;
                } else if (model == 1) {   // palhetas: onda rica em ímpares, brilho pela velocidade
                    float b = 0.3f + v.hard * 1.2f;
                    float x = st(v.ph) * (1 + b * 2.5f);
                    s = fastTanh(x + asym * 0.5f) - fastTanh(asym * 0.5f);
                    v.ph2 += inc * 2; if (v.ph2 >= 1) v.ph2 -= 1;
                    s += st(v.ph2) * 0.15f * v.bellAmp * v.bell;
                } else {   // cordas percutidas: pulso filtrado com decaimento curto e "funk"
                    float pw = 0.15f + (1 - v.hard) * 0.25f;
                    float sq = (v.ph < pw ? 1.f : -1.f) * 0.6f;
                    v.lp += (sq - v.lp) * (0.05f + v.hard * 0.45f) * v.bellAmp + (sq - v.lp) * 0.02f;
                    s = v.lp * 1.4f;
                }
                // ruído do martelo no ataque
                if (v.strike > 0.001f) { s += rng_.bi() * v.strike * v.hard * 0.3f; v.strike *= 0.985f; }
                v.bellAmp *= v.bellDec;
                v.amp *= v.released ? relC : v.dec;
                mix += s * v.amp;
                if (v.amp < 1e-4f) v.active = false;
            }
            // ruído de abafador ao soltar
            if (thumpE_ > 1e-4f) { mix += thump_.proc(rng_.bi(), 0) * thumpE_; thumpE_ *= 0.995f; }
            mix = fastTanh(mix * 0.35f * drive) / std::min(drive, 2.f);
            mix = tone_.proc(mix, 0) * vol;
            tph_ += tremInc; if (tph_ >= 1) tph_ -= 1;
            float t = st(tph_) * tremD;
            if (model == 0) { L[i] += mix * (1 - t * 0.9f) ; R[i] += mix * (1 + t * 0.9f) ; }   // tremolo estéreo (panorâmico)
            else { float g = 1 - (0.5f + 0.5f * t) * tremD; L[i] += mix * g; R[i] += mix * g; }
        }
    }

private:
    struct Voice {
        bool active = false, held = false, released = false;
        int note = 0;
        float vel = 0, f = 440, ph = 0, ph2 = 0, amp = 0, dec = 0.9999f, bell = 0, bellAmp = 1, bellDec = 0.999f, hard = 0.5f, strike = 0, lp = 0;
    };
    void release(Voice& v) { v.released = true; thumpE_ += 0.04f * v.vel; }
    Voice v_[NV];
    double sr_ = 48000;
    bool sustain_ = false;
    float tph_ = 0, thumpE_ = 0, toneCache_ = -1;
    Biquad tone_, thump_;
    Rng rng_{5};
};

// ===========================================================================
// Modelagem física: corda dedilhada, corda friccionada (arco), barras de madeira,
// sino metálico, vidro e membrana — guias de onda e bancos de ressonadores modais.
class ModeledInstrument : public Instrument {
public:
    enum { MODEL, HARD, POS, DECAY, DAMP, INHARM, BODY, BRIGHT, ATTACK, RELEASE, VOL, COUNT };
    static constexpr int NV = 16, NM = 12;
    ModeledInstrument() { initDefaults(); }
    std::string typeId() const override { return "modeled"; }
    std::string name() const override { return "Modelagem Física"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            P("Objeto", "Modelo", 0, 6, 0, "", PF_INT, {"Corda dedilhada", "Corda friccionada (arco)", "Marimba (madeira)", "Vibrafone (metal)", "Sino", "Vidro", "Membrana (tambor)"}),
            P("Excitação", "Dureza", 0, 1, 0.5f), P("Excitação", "Posição", 0.02f, 0.5f, 0.15f),
            P("Material", "Decaimento", 0.05f, 20, 2, "s", PF_LOG), P("Material", "Amortecimento agudos", 0, 1, 0.4f),
            P("Material", "Inarmonicidade", 0, 1, 0.1f), P("Corpo", "Ressonância do corpo", 0, 1, 0.4f), P("Corpo", "Brilho", 0, 1, 0.6f),
            P("Envelope", "Ataque (arco)", 0.005f, 2, 0.08f, "s", PF_LOG), P("Envelope", "Liberação", 0.01f, 5, 0.3f, "s", PF_LOG),
            P("Saída", "Volume", -30, 6, -6, "dB")};
        return ps;
    }
    std::vector<std::string> presets() const override {
        return {"Violão de nylon", "Harpa", "Violoncelo com arco", "Marimba", "Vibrafone", "Sinos de igreja", "Taças de cristal", "Tímpano"};
    }
    void loadPreset(int i) override {
        static const std::vector<Preset> pr = {
            {"", {{MODEL, 0}, {HARD, 0.35f}, {POS, 0.18f}, {DECAY, 3}, {DAMP, 0.5f}, {BODY, 0.6f}}},
            {"", {{MODEL, 0}, {HARD, 0.2f}, {POS, 0.3f}, {DECAY, 6}, {DAMP, 0.3f}, {BODY, 0.3f}, {BRIGHT, 0.7f}}},
            {"", {{MODEL, 1}, {DECAY, 4}, {DAMP, 0.5f}, {BODY, 0.8f}, {ATTACK, 0.15f}, {RELEASE, 0.4f}}},
            {"", {{MODEL, 2}, {HARD, 0.5f}, {DECAY, 1.2f}, {BODY, 0.6f}}},
            {"", {{MODEL, 3}, {HARD, 0.4f}, {DECAY, 5}, {BODY, 0.2f}}},
            {"", {{MODEL, 4}, {HARD, 0.7f}, {DECAY, 9}, {INHARM, 0.3f}}},
            {"", {{MODEL, 5}, {HARD, 0.15f}, {DECAY, 7}, {ATTACK, 0.4f}}},
            {"", {{MODEL, 6}, {HARD, 0.6f}, {DECAY, 2.5f}, {BODY, 0.5f}}},
        };
        if (i < 0 || i >= (int)pr.size()) return;
        applyPreset(p, params(), pr[i]);
        presetIndex = i;
    }
    void prepare(double sr) override {
        sr_ = sr;
        for (auto& v : v_) { v.active = false; v.dl.assign((size_t)(sr / 20) + 8, 0.f); }
        body_[0].set(Biquad::PEAK, sr, 110, 1.5, 6);
        body_[1].set(Biquad::PEAK, sr, 240, 1.8, 4);
        body_[2].set(Biquad::PEAK, sr, 520, 2.0, 3);
    }
    void noteOn(int n, float vel) override {
        Voice* v = nullptr;
        for (auto& x : v_) if (!x.active) { v = &x; break; }
        if (!v) { v = &v_[0]; for (auto& x : v_) if (x.level < v->level) v = &x; }
        int model = (int)p[MODEL];
        v->active = true; v->held = true; v->note = n; v->vel = vel; v->level = 1; v->model = model;
        v->rel = false; v->bowEnv = 0; v->exc = 0;
        float f = midiToHz((float)n);
        float hard = p[HARD];
        v->excLen = (int)(sr_ * (0.0006 + (1 - hard) * 0.004));
        v->excLp = 0.05f + hard * 0.9f;
        if (model <= 1) {
            double period = sr_ / f;
            v->delay = (float)clampv(period - 0.5, 2.0, (double)v->dl.size() - 4);
            std::fill(v->dl.begin(), v->dl.end(), 0.f);
            v->w = 0;
            // perda por volta para atingir -60 dB no tempo de decaimento
            v->loopG = (float)std::pow(10.0, -3.0 / (p[DECAY] * f));
            v->lpS = 0;
            // excitação inicial (corda dedilhada) já escrita na linha, com filtro de posição
            if (model == 0) {
                int len = (int)v->delay;
                float lp = 0;
                std::vector<float> tmp(len);
                for (int i = 0; i < len; ++i) { lp += (rng_.bi() - lp) * v->excLp; tmp[i] = lp; }
                int pd = std::max(1, (int)(p[POS] * len));
                for (int i = 0; i < len; ++i) v->dl[i] = (tmp[i] - tmp[(i + pd) % len]) * vel;
                v->w = len % (int)v->dl.size();
            }
        } else {
            static const float ratios[5][NM] = {
                {1, 3.99f, 10.65f, 20.0f, 0, 0, 0, 0, 0, 0, 0, 0},                       // marimba
                {1, 3.98f, 9.83f, 17.5f, 0, 0, 0, 0, 0, 0, 0, 0},                        // vibrafone
                {0.56f, 0.92f, 1.19f, 1.71f, 2.0f, 2.74f, 3.0f, 3.76f, 4.07f, 4.8f, 5.3f, 0}, // sino
                {1, 2.32f, 4.25f, 6.63f, 9.38f, 12.4f, 0, 0, 0, 0, 0, 0},                // vidro
                {1, 1.59f, 2.14f, 2.30f, 2.65f, 2.92f, 3.16f, 3.50f, 3.60f, 4.06f, 4.15f, 0}, // membrana
            };
            static const float gains[5][NM] = {
                {1, 0.35f, 0.1f, 0.04f}, {1, 0.4f, 0.15f, 0.06f},
                {0.6f, 0.9f, 1, 0.7f, 0.65f, 0.5f, 0.4f, 0.3f, 0.25f, 0.18f, 0.12f},
                {1, 0.5f, 0.35f, 0.2f, 0.12f, 0.08f},
                {1, 0.8f, 0.7f, 0.55f, 0.5f, 0.4f, 0.35f, 0.3f, 0.25f, 0.2f, 0.15f}};
            int mi = model - 2;
            static const float modelGain[5] = {0.25f, 0.32f, 0.09f, 0.4f, 0.13f};
            float inh = p[INHARM];
            v->nModes = 0;
            for (int m = 0; m < NM; ++m) {
                float r = ratios[mi][m];
                if (r <= 0) break;
                float fr = f * r * (1 + inh * 0.02f * m * m);
                if (fr > sr_ * 0.45) break;
                float t60 = p[DECAY] / (1 + m * (0.4f + p[DAMP] * 2.5f) * (mi == 4 ? 2.f : 1.f));
                double rr = std::exp(-6.907755 / (t60 * sr_));
                double w0 = TWO_PI * fr / sr_;
                Mode& md = v->modes[v->nModes++];
                md.a1 = (float)(2 * rr * std::cos(w0));
                md.a2 = (float)(-rr * rr);
                // a posição de golpe atenua alguns modos; dureza favorece modos altos
                float posG = std::fabs(std::sin((float)PI * (m + 1) * p[POS] * 2));
                md.g = gains[mi][m] * (0.3f + 0.7f * posG) * (m == 0 ? 1.f : (0.3f + hard * 0.9f)) * (float)std::sin(w0) * 0.5f * modelGain[mi];
                md.y1 = md.y2 = 0;
            }
            v->exc = 1;
        }
    }
    void noteOff(int n) override { for (auto& v : v_) if (v.active && v.note == n && v.held) { v.held = false; v.rel = true; } }
    void allNotesOff() override { for (auto& v : v_) if (v.active) { v.held = false; v.rel = true; } }
    void render(float* L, float* R, int n) override {
        float vol = dbToLin(p[VOL]);
        float relC = (float)std::exp(-1.0 / (sr_ * p[RELEASE]));
        float bowA = (float)(1.0 / (sr_ * p[ATTACK]));
        float damp = 0.08f + (1 - p[DAMP]) * 0.9f;
        float bright = p[BRIGHT], body = p[BODY];
        if (brCache_ != bright) { brCache_ = bright; tone_.set(Biquad::LP, sr_, 1200 + bright * bright * 16000, 0.6, 0); }
        for (int i = 0; i < n; ++i) {
            float mix = 0;
            for (auto& v : v_) {
                if (!v.active) continue;
                float out = 0;
                if (v.model <= 1) {
                    int N = (int)v.dl.size();
                    float rp = (float)v.w - v.delay;
                    while (rp < 0) rp += N;
                    int i0 = (int)rp; float fr = rp - i0;
                    int i1 = (i0 + 1) % N;
                    float y = v.dl[i0 % N] + (v.dl[i1] - v.dl[i0 % N]) * fr;
                    v.lpS += (y - v.lpS) * damp;            // perda de agudos por volta
                    float fb = v.lpS * v.loopG;
                    if (v.model == 1) {                      // arco: excitação contínua não linear
                        if (v.held) v.bowEnv = std::min(1.f, v.bowEnv + bowA);
                        float bowV = v.bowEnv * v.vel * 0.3f;
                        float dv = bowV - fb;
                        float fric = dv * std::exp(-dv * dv * 8.f) * 1.4f + rng_.bi() * 0.004f * v.bowEnv;
                        fb = fb * 0.995f + fric * v.bowEnv;
                    }
                    if (v.rel) fb *= v.model == 1 ? 0.995f : 0.996f;
                    v.dl[v.w] = fb;
                    v.w = (v.w + 1) % N;
                    out = y;
                    v.level = v.level * 0.9995f + std::fabs(y) * 0.0005f;
                    if (v.rel && v.level < 1e-4f) v.active = false;
                    if (!v.rel && v.model == 0 && v.level < 2e-5f) v.active = false;
                } else {
                    float e = 0;
                    if (v.exc > 0) {   // excitação curta (martelo/baqueta)
                        e = rng_.bi() * 0.4f + 0.6f;
                        v.excS += (e - v.excS) * v.excLp;
                        e = v.excS * v.vel * (8.f / v.excLen);
                        if (++v.excPos >= v.excLen) { v.exc = 0; v.excPos = 0; }
                    }
                    for (int m = 0; m < v.nModes; ++m) {
                        Mode& md = v.modes[m];
                        float y = md.a1 * md.y1 + md.a2 * md.y2 + e * md.g;
                        md.y2 = md.y1; md.y1 = y;
                        out += y;
                    }
                    out *= 1.2f;
                    if (v.rel && v.model != 4) for (int m = 0; m < v.nModes; ++m) { v.modes[m].y1 *= relC; v.modes[m].y2 *= relC; }
                    v.level = v.level * 0.999f + std::fabs(out) * 0.001f;
                    if (v.exc == 0 && v.level < 1e-5f) v.active = false;
                }
                mix += out;
            }
            float b = mix;
            if (body > 0) { float c = b; for (auto& bq : body_) c = bq.proc(c, 0); b = b * (1 - body) + c * body; }
            b = tone_.proc(b, 0) * vol;
            L[i] += b; R[i] += b;
        }
    }

private:
    struct Mode { float a1 = 0, a2 = 0, g = 0, y1 = 0, y2 = 0; };
    struct Voice {
        bool active = false, held = false, rel = false;
        int note = 0, model = 0, w = 0, nModes = 0, exc = 0, excPos = 0, excLen = 32;
        float vel = 0, level = 0, delay = 100, loopG = 0.99f, lpS = 0, bowEnv = 0, excLp = 0.5f, excS = 0;
        std::vector<float> dl;
        Mode modes[NM];
    };
    Voice v_[NV];
    double sr_ = 48000;
    Biquad body_[3], tone_;
    float brCache_ = -1;
    Rng rng_{31};
};

// ===========================================================================
// Sintetizador de tabelas de onda: tabelas geradas por síntese aditiva, com mipmaps
// limitados em banda (sem aliasing), posição modulável, uníssono, sub, ruído e filtro.
namespace {
constexpr int WT_N = 2048, WT_FRAMES = 16, WT_MIPS = 11;
struct WaveTable { std::vector<float> d; };   // [frame][mip][WT_N]
const std::vector<std::string>& wtNames() {
    static std::vector<std::string> v = {"Básicas (seno→serra)", "Pulso variável", "Vocal (formantes)", "Órgão aditivo", "Sino digital", "Harmônicos pares", "Metálico", "Suave → brilhante"};
    return v;
}
// amplitude do harmônico h (1..) no quadro f (0..1) para a tabela t
float wtHarm(int t, int h, float f, float& phase) {
    phase = 0;
    switch (t) {
        case 0: {   // seno → triângulo → serra → quadrada
            float saw = 1.f / h, sq = (h & 1) ? 1.f / h : 0.f, tri = (h & 1) ? ((h / 2) % 2 ? -1.f : 1.f) / (h * h) : 0.f, sine = h == 1 ? 1.f : 0.f;
            if (f < 0.33f) { float k = f / 0.33f; return sine * (1 - k) + tri * k; }
            if (f < 0.66f) { float k = (f - 0.33f) / 0.33f; return tri * (1 - k) + saw * k; }
            float k = (f - 0.66f) / 0.34f; return saw * (1 - k) + sq * k;
        }
        case 1: { float w = 0.5f - f * 0.47f; return 2.f * std::sin((float)PI * h * w) / ((float)PI * h); }
        case 2: {   // formantes de vogais (a→e→i→o→u) sobre fundamental de ~110 Hz
            static const float F[5][2] = {{800, 1200}, {500, 1900}, {300, 2300}, {500, 900}, {320, 750}};
            float pos = f * 4; int a = std::min(3, (int)pos); float k = pos - a;
            float f1 = F[a][0] + (F[a + 1][0] - F[a][0]) * k, f2 = F[a][1] + (F[a + 1][1] - F[a][1]) * k;
            float hz = 110.f * h;
            float g = std::exp(-std::pow((hz - f1) / 120.f, 2)) + 0.6f * std::exp(-std::pow((hz - f2) / 180.f, 2));
            return (g + 0.02f) / std::sqrt((float)h);
        }
        case 3: { static const int dh[9] = {1, 2, 3, 4, 6, 8, 10, 12, 16}; for (int i = 0; i < 9; ++i) if (dh[i] == h) return (i <= (int)(f * 8.99f) ? 1.f : 0.15f) / (1 + i * 0.3f); return 0; }
        case 4: { float r = h * (1 + f * 0.03f * h); (void)r; return (h == 1 || h == 3 || h == 7 || h == 11 || h == 17) ? 1.f / std::sqrt((float)h) * (h == 1 ? 1 : f + 0.1f) : 0.f; }
        case 5: return h == 1 ? 1.f : ((h & 1) ? 0.f : (1.f / h) * (0.2f + f));
        case 6: { Rng r((uint32_t)(h * 7919 + 13)); float a = r.uni(); phase = r.uni(); return a * a / std::pow((float)h, 0.6f - f * 0.4f); }
        default: return std::pow((float)h, -2.5f + f * 1.6f);
    }
}
const WaveTable& waveTable(int t) {
    static std::mutex m;
    static std::vector<std::unique_ptr<WaveTable>> cache(8);
    std::lock_guard<std::mutex> lk(m);
    t = clampv(t, 0, 7);
    if (!cache[t]) {
        auto wt = std::make_unique<WaveTable>();
        wt->d.assign((size_t)WT_FRAMES * WT_MIPS * WT_N, 0.f);
        Fft fft; fft.init(WT_N);
        std::vector<Cpx> buf(WT_N);
        for (int fr = 0; fr < WT_FRAMES; ++fr) {
            float fpos = fr / (float)(WT_FRAMES - 1);
            for (int mip = 0; mip < WT_MIPS; ++mip) {
                int maxH = std::max(1, (WT_N / 2 - 1) >> mip);
                std::fill(buf.begin(), buf.end(), Cpx{});
                for (int h = 1; h <= maxH; ++h) {
                    float ph = 0, a = wtHarm(t, h, fpos, ph);
                    // seno: X[h] = -i*a/2 ; X[N-h] = conj
                    float c = std::cos((float)TWO_PI * ph), s = std::sin((float)TWO_PI * ph);
                    Cpx v{a * 0.5f * s, -a * 0.5f * c};
                    buf[h] = v;
                    buf[WT_N - h] = {v.re, -v.im};
                }
                fft.inverse(buf.data());
                float* dst = &wt->d[((size_t)fr * WT_MIPS + mip) * WT_N];
                float pk = 1e-9f;
                for (int i = 0; i < WT_N; ++i) { dst[i] = buf[i].re * WT_N; pk = std::max(pk, std::fabs(dst[i])); }
                for (int i = 0; i < WT_N; ++i) dst[i] /= pk;
            }
        }
        cache[t] = std::move(wt);
    }
    return *cache[t];
}
inline int wtMip(float inc) {
    float harm = 0.5f / std::max(1e-6f, inc);
    int mip = 0;
    while (mip < WT_MIPS - 1 && ((WT_N / 2 - 1) >> mip) > harm) ++mip;
    return mip;
}
// lê a tabela no mip já escolhido (o mip é calculado na taxa de controle)
inline float wtRead(const WaveTable& wt, float pos, float ph, int mip) {
    float fp = clampv(pos, 0.f, 1.f) * (WT_FRAMES - 1);
    int f0 = (int)fp; int f1 = std::min(WT_FRAMES - 1, f0 + 1); float fk = fp - f0;
    float x = ph * WT_N; int i0 = (int)x & (WT_N - 1); int i1 = (i0 + 1) & (WT_N - 1); float xf = x - (int)x;
    const float* a = &wt.d[((size_t)f0 * WT_MIPS + mip) * WT_N];
    const float* b = &wt.d[((size_t)f1 * WT_MIPS + mip) * WT_N];
    float va = a[i0] + (a[i1] - a[i0]) * xf, vb = b[i0] + (b[i1] - b[i0]) * xf;
    return va + (vb - va) * fk;
}
}  // namespace

class WavetableInstrument : public Instrument {
public:
    enum {
        T1, POS1, OCT1, LVL1, T2, POS2, OCT2, DET2, LVL2, UNI, UDET, USPREAD, SUB, NOISE,
        FTYPE, CUT, RES, FDRIVE, FENV, KEYT,
        AA, AD, AS, AR, MA, MD, MS, MR, MPOS,
        LRATE, LSHAPE, LDEST, LAMT, GLIDE, VELS, VOL, COUNT
    };
    static constexpr int NV = 16, MAXU = 8;
    WavetableInstrument() { initDefaults(); }
    std::string typeId() const override { return "wavetable"; }
    std::string name() const override { return "Tabelas de Onda"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            P("Oscilador A", "Tabela", 0, 7, 0, "", PF_INT, wtNames()), P("Oscilador A", "Posição", 0, 1, 0.6f),
            P("Oscilador A", "Oitava", -2, 2, 0, "", PF_INT), P("Oscilador A", "Nível", 0, 1, 0.8f),
            P("Oscilador B", "Tabela", 0, 7, 1, "", PF_INT, wtNames()), P("Oscilador B", "Posição", 0, 1, 0.3f),
            P("Oscilador B", "Oitava", -2, 2, 0, "", PF_INT), P("Oscilador B", "Afinação", -100, 100, 7, "ct"), P("Oscilador B", "Nível", 0, 1, 0.5f),
            P("Uníssono", "Vozes", 1, 8, 3, "", PF_INT), P("Uníssono", "Desafinação", 0, 60, 14, "ct"), P("Uníssono", "Abertura estéreo", 0, 1, 0.7f),
            P("Uníssono", "Sub-oscilador", 0, 1, 0), P("Uníssono", "Ruído", 0, 1, 0),
            P("Filtro", "Tipo", 0, 3, 0, "", PF_INT, {"Passa-baixas", "Passa-altas", "Passa-banda", "Desligado"}),
            P("Filtro", "Corte", 20, 20000, 4500, "Hz", PF_LOG), P("Filtro", "Ressonância", 0, 1, 0.25f),
            P("Filtro", "Drive", 0, 1, 0.1f), P("Filtro", "Env → corte", -1, 1, 0.35f), P("Filtro", "Acomp. teclado", 0, 1, 0.4f),
            P("Envelope amp.", "Ataque", 0.001f, 5, 0.01f, "s", PF_LOG), P("Envelope amp.", "Decaimento", 0.005f, 5, 0.4f, "s", PF_LOG),
            P("Envelope amp.", "Sustentação", 0, 1, 0.75f), P("Envelope amp.", "Liberação", 0.005f, 8, 0.5f, "s", PF_LOG),
            P("Envelope mod.", "Ataque", 0.001f, 5, 0.005f, "s", PF_LOG), P("Envelope mod.", "Decaimento", 0.005f, 5, 0.6f, "s", PF_LOG),
            P("Envelope mod.", "Sustentação", 0, 1, 0.2f), P("Envelope mod.", "Liberação", 0.005f, 8, 0.6f, "s", PF_LOG),
            P("Envelope mod.", "Env → posição", -1, 1, 0.3f),
            P("LFO", "Taxa", 0.05f, 20, 0.8f, "Hz", PF_LOG), P("LFO", "Forma", 0, 3, 0, "", PF_INT, {"Seno", "Triângulo", "Quadrada", "Aleatória"}),
            P("LFO", "Destino", 0, 3, 0, "", PF_INT, {"Posição das tabelas", "Corte do filtro", "Afinação (vibrato)", "Volume (tremolo)"}),
            P("LFO", "Quantidade", 0, 1, 0.2f),
            P("Saída", "Portamento", 0, 1, 0, "s"), P("Saída", "Sensib. velocidade", 0, 1, 0.6f), P("Saída", "Volume", -30, 6, -8, "dB")};
        return ps;
    }
    std::vector<std::string> presets() const override {
        return {"Pad evolutivo", "Baixo de pulso", "Lead supersserra", "Coro digital", "Sinos de cristal", "Pluck brilhante", "Textura metálica"};
    }
    void loadPreset(int i) override {
        static const std::vector<Preset> pr = {
            {"", {{T1, 7}, {POS1, 0.2f}, {T2, 2}, {LVL2, 0.4f}, {AA, 1.2f}, {AR, 2.5f}, {LDEST, 0}, {LAMT, 0.4f}, {LRATE, 0.15f}, {CUT, 3000}, {UNI, 4}}},
            {"", {{T1, 1}, {POS1, 0.5f}, {OCT1, -1}, {LVL2, 0}, {SUB, 0.6f}, {UNI, 1}, {CUT, 800}, {FENV, 0.6f}, {AD, 0.25f}, {AS, 0.5f}, {RES, 0.4f}}},
            {"", {{T1, 0}, {POS1, 0.7f}, {T2, 0}, {POS2, 0.7f}, {UNI, 7}, {UDET, 25}, {CUT, 9000}, {GLIDE, 0.06f}}},
            {"", {{T1, 2}, {POS1, 0.3f}, {T2, 2}, {POS2, 0.7f}, {AA, 0.4f}, {AR, 1.5f}, {LAMT, 0.5f}, {LDEST, 0}, {LRATE, 0.3f}, {FTYPE, 3}}},
            {"", {{T1, 4}, {POS1, 0.7f}, {T2, 4}, {OCT2, 1}, {AS, 0}, {AD, 1.8f}, {AR, 1.8f}, {FTYPE, 3}, {UNI, 2}}},
            {"", {{T1, 0}, {POS1, 0.66f}, {AS, 0}, {AD, 0.3f}, {AR, 0.3f}, {FENV, 0.8f}, {CUT, 600}, {MD, 0.25f}, {MS, 0}}},
            {"", {{T1, 6}, {POS1, 0.4f}, {T2, 6}, {POS2, 0.8f}, {MPOS, 0.8f}, {MD, 2}, {AA, 0.5f}, {AR, 3}, {RES, 0.5f}}},
        };
        if (i < 0 || i >= (int)pr.size()) return;
        applyPreset(p, params(), pr[i]);
        presetIndex = i;
    }
    void prepare(double sr) override {
        sr_ = sr;
        for (auto& v : v_) v.active = false;
        waveTable((int)p[T1]); waveTable((int)p[T2]);
    }
    void noteOn(int n, float vel) override {
        Voice* v = nullptr;
        for (auto& x : v_) if (!x.active) { v = &x; break; }
        if (!v) { v = &v_[0]; for (auto& x : v_) if (x.amp.v < v->amp.v) v = &x; }
        float from = lastNote_ >= 0 && p[GLIDE] > 0.001f ? (float)lastNote_ : (float)n;
        bool reuse = v->active;
        v->active = true; v->held = true; v->note = n; v->vel = vel; v->pitch = from; v->target = (float)n;
        v->amp.setup(p[AA], p[AD], p[AS], p[AR], sr_);
        v->mod.setup(p[MA], p[MD], p[MS], p[MR], sr_);
        if (!reuse) { v->amp.v = 0; v->mod.v = 0; for (int u = 0; u < MAXU; ++u) { v->ph1[u] = rng_.uni(); v->ph2[u] = rng_.uni(); } v->svf.reset(); }
        v->amp.on(); v->mod.on();
        v->ctlFresh = true;
        lastNote_ = n;
    }
    void noteOff(int n) override { for (auto& v : v_) if (v.active && v.note == n && v.held) { v.held = false; if (!sustain_) { v.amp.off(); v.mod.off(); } } }
    void sustain(bool on) override { sustain_ = on; if (!on) for (auto& v : v_) if (v.active && !v.held) { v.amp.off(); v.mod.off(); } }
    void pitchBend(float st) override { bend_ = st; }
    void allNotesOff() override { for (auto& v : v_) if (v.active) { v.held = false; v.amp.off(); v.mod.off(); } }
    void render(float* L, float* R, int n) override {
        const WaveTable& wa = waveTable((int)p[T1]);
        const WaveTable& wb = waveTable((int)p[T2]);
        int uni = clampv((int)p[UNI], 1, MAXU);
        float vol = dbToLin(p[VOL]) / std::sqrt((float)uni);
        float glideC = p[GLIDE] > 0.001f ? (float)std::exp(-1.0 / (sr_ * p[GLIDE])) : 0.f;
        int ftype = (int)p[FTYPE];
        float lfoInc = p[LRATE] / (float)sr_;
        int ldest = (int)p[LDEST];
        float lamt = p[LAMT];
        const SinTab& st = sinTab();
        for (auto& v : v_) {
            if (!v.active) continue;
            for (int i = 0; i < n; ++i) {
                if (i % 16 == 0) {   // taxa de controle
                    lfoPh_ += lfoInc * 16; if (lfoPh_ >= 1) { lfoPh_ -= 1; lfoRnd_ = rng_.bi(); }
                }
                float lfo;
                switch ((int)p[LSHAPE]) {
                    case 1: lfo = lfoPh_ < 0.5f ? lfoPh_ * 4 - 1 : 3 - lfoPh_ * 4; break;
                    case 2: lfo = lfoPh_ < 0.5f ? 1.f : -1.f; break;
                    case 3: lfo = lfoRnd_; break;
                    default: lfo = st(lfoPh_);
                }
                v.pitch = v.target + (v.pitch - v.target) * glideC;
                float ae = v.amp.next(), me = v.mod.next();
                float pitch = v.pitch + bend_ + (ldest == 2 ? lfo * lamt * 0.5f : 0.f);
                float posMod = me * p[MPOS] + (ldest == 0 ? lfo * lamt * 0.5f : 0.f);
                float pa = clampv(p[POS1] + posMod, 0.f, 1.f), pb = clampv(p[POS2] + posMod, 0.f, 1.f);
                if (i % 16 == 0 || v.ctlFresh) {   // frequências, mips e incrementos na taxa de controle
                    v.ctlFresh = false;
                    v.fa = midiToHz(pitch + 12 * p[OCT1]);
                    float fb = midiToHz(pitch + 12 * p[OCT2] + p[DET2] / 100.f);
                    for (int u = 0; u < uni; ++u) {
                        float spreadPos = uni == 1 ? 0.f : (u / (float)(uni - 1)) * 2 - 1;
                        float det = std::pow(2.f, spreadPos * p[UDET] / 1200.f);
                        v.ia[u] = v.fa * det / (float)sr_; v.ib[u] = fb * det / (float)sr_;
                        v.ma[u] = wtMip(v.ia[u]); v.mb[u] = wtMip(v.ib[u]);
                        float pan = spreadPos * p[USPREAD];
                        v.gl[u] = (1 - pan) * 0.5f; v.gr[u] = (1 + pan) * 0.5f;
                    }
                }
                float fa = v.fa;
                float sl = 0, sr = 0;
                for (int u = 0; u < uni; ++u) {
                    v.ph1[u] += v.ia[u]; if (v.ph1[u] >= 1) v.ph1[u] -= 1;
                    v.ph2[u] += v.ib[u]; if (v.ph2[u] >= 1) v.ph2[u] -= 1;
                    float s = wtRead(wa, pa, v.ph1[u], v.ma[u]) * p[LVL1];
                    if (p[LVL2] > 0) s += wtRead(wb, pb, v.ph2[u], v.mb[u]) * p[LVL2];
                    sl += s * v.gl[u]; sr += s * v.gr[u];
                }
                if (p[SUB] > 0) { v.sub += fa * 0.5f / (float)sr_; if (v.sub >= 1) v.sub -= 1; float s = st(v.sub) * p[SUB]; sl += s * 0.5f; sr += s * 0.5f; }
                if (p[NOISE] > 0) { float s = rng_.bi() * p[NOISE] * 0.5f; sl += s; sr += s; }
                if (ftype < 3) {
                    if (i % 8 == 0) {
                        float cut = p[CUT] * std::pow(2.f, p[FENV] * me * 6 + p[KEYT] * (pitch - 60) / 12.f + (ldest == 1 ? lfo * lamt * 3 : 0.f));
                        v.svf.set(sr_, clampv(cut, 20.f, 20000.f), p[RES]);
                        v.svf2.set(sr_, clampv(cut, 20.f, 20000.f), p[RES]);
                    }
                    float dr = 1 + p[FDRIVE] * 4;
                    sl = v.svf.proc(fastTanh(sl * dr) / dr * (1 + p[FDRIVE]), ftype);
                    sr = v.svf2.proc(fastTanh(sr * dr) / dr * (1 + p[FDRIVE]), ftype);
                }
                float g = ae * ((1 - p[VELS]) + p[VELS] * v.vel) * vol * (ldest == 3 ? 1 - (0.5f + 0.5f * lfo) * lamt : 1.f);
                L[i] += sl * g; R[i] += sr * g;
            }
            if (v.amp.st == Env::Idle) v.active = false;
        }
    }

private:
    struct Voice {
        bool active = false, held = false;
        int note = 0;
        float vel = 0, pitch = 60, target = 60, sub = 0;
        float ph1[MAXU] = {}, ph2[MAXU] = {}, ia[MAXU] = {}, ib[MAXU] = {}, gl[MAXU] = {}, gr[MAXU] = {}, fa = 440;
        int ma[MAXU] = {}, mb[MAXU] = {};
        bool ctlFresh = true;
        Env amp, mod;
        Svf svf, svf2;
    };
    Voice v_[NV];
    double sr_ = 48000;
    int lastNote_ = -1;
    bool sustain_ = false;
    float bend_ = 0, lfoPh_ = 0, lfoRnd_ = 0;
    Rng rng_{2024};
};

// ===========================================================================
// Vocoder: o áudio da trilha escolhida como entrada lateral (voz) modula um sintetizador
// polifônico tocado pelo teclado. Sem entrada lateral, funciona como sintetizador de formantes.
class VocoderInstrument : public Instrument {
public:
    enum { BANDS, LOWF, HIGHF, CARRIER, Q, ATT, REL, SIB, VOWEL, FORMSHIFT, UNVOICED, CAMP, CREL, MIX, VOL, COUNT };
    static constexpr int NV = 12, MAXB = 32;
    VocoderInstrument() { initDefaults(); }
    std::string typeId() const override { return "vocoder"; }
    std::string name() const override { return "Vocoder"; }
    bool usesSidechain() const override { return true; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            P("Análise", "Bandas", 8, 32, 20, "", PF_INT), P("Análise", "Freq. mínima", 60, 400, 120, "Hz", PF_LOG),
            P("Análise", "Freq. máxima", 3000, 12000, 8000, "Hz", PF_LOG),
            P("Portadora", "Forma", 0, 3, 0, "", PF_INT, {"Serra", "Pulso", "Serra + ruído", "Coro (serras desafinadas)"}),
            P("Análise", "Seletividade (Q)", 2, 30, 8, "", PF_LOG), P("Análise", "Ataque", 0.5f, 50, 3, "ms", PF_LOG),
            P("Análise", "Liberação", 5, 500, 40, "ms", PF_LOG), P("Análise", "Sibilância", 0, 1, 0.4f),
            P("Sem entrada lateral", "Vogal", 0, 4, 0, "", PF_INT, {"A", "É", "I", "Ó", "U"}),
            P("Formantes", "Deslocamento", -12, 12, 0, "st"), P("Formantes", "Consoantes (ruído)", 0, 1, 0.3f),
            P("Portadora", "Ataque", 0.001f, 2, 0.01f, "s", PF_LOG), P("Portadora", "Liberação", 0.01f, 4, 0.25f, "s", PF_LOG),
            P("Saída", "Voz original", 0, 1, 0), P("Saída", "Volume", -30, 12, -6, "dB")};
        return ps;
    }
    void prepare(double sr) override { sr_ = sr; cache_.clear(); for (auto& v : v_) v.active = false; for (auto& e : env_) e = 0; }
    void setSidechainInput(const float* L, const float* R, int n) override { scL_ = L; scR_ = R; scN_ = n; scPos_ = 0; }
    void noteOn(int n, float vel) override {
        Voice* v = nullptr;
        for (auto& x : v_) if (!x.active) { v = &x; break; }
        if (!v) v = &v_[0];
        v->active = true; v->held = true; v->note = n; v->vel = vel;
        v->env.setup(p[CAMP], 0.1f, 1, p[CREL], sr_);
        v->env.on();
    }
    void noteOff(int n) override { for (auto& v : v_) if (v.active && v.note == n && v.held) { v.held = false; v.env.off(); } }
    void allNotesOff() override { for (auto& v : v_) if (v.active) { v.held = false; v.env.off(); } }
    void render(float* L, float* R, int n) override {
        rebuild();
        int nb = nb_;
        float ca = (float)std::exp(-1.0 / (sr_ * p[ATT] * 0.001)), cr = (float)std::exp(-1.0 / (sr_ * p[REL] * 0.001));
        float vol = dbToLin(p[VOL]), mixOrig = p[MIX], sib = p[SIB], unv = p[UNVOICED];
        int form = (int)p[CARRIER];
        bool haveSc = scL_ != nullptr;
        const SinTab& st = sinTab();
        for (int i = 0; i < n; ++i) {
            // portadora polifônica
            float car = 0;
            for (auto& v : v_) {
                if (!v.active) continue;
                float e = v.env.next();
                if (v.env.st == Env::Idle) { v.active = false; continue; }
                float f = midiToHz((float)v.note);
                float inc = f / (float)sr_;
                v.ph += inc; if (v.ph >= 1) v.ph -= 1;
                float s;
                if (form == 1) s = v.ph < 0.3f ? 1.f : -0.43f;
                else s = 2 * v.ph - 1;
                if (form == 3) { v.ph2 += inc * 1.006f; if (v.ph2 >= 1) v.ph2 -= 1; v.ph3 += inc * 0.994f; if (v.ph3 >= 1) v.ph3 -= 1; s = (s + (2 * v.ph2 - 1) + (2 * v.ph3 - 1)) * 0.5f; }
                car += s * e * (0.5f + 0.5f * v.vel);
            }
            if (form == 2) car += rng_.bi() * 0.25f * (car != 0 ? 1.f : 0.f);
            // moduladora: entrada lateral, ou formantes sintéticos de uma vogal
            float mod = 0;
            if (haveSc && scPos_ < scN_) { mod = (scL_[scPos_] + scR_[scPos_]) * 0.5f; ++scPos_; }
            float out = 0;
            if (haveSc) {
                for (int b = 0; b < nb; ++b) {
                    float a = std::fabs(an_[b].proc(mod, 0));
                    env_[b] = a > env_[b] ? ca * env_[b] + (1 - ca) * a : cr * env_[b] + (1 - cr) * a;
                    out += sy_[b].proc(car, 0) * env_[b];
                }
                out *= 4.f * std::sqrt(20.f / nb);
                // sibilância e consoantes: agudos da voz passam direto, misturados com ruído
                float hi = hp_.proc(mod, 0);
                out += hi * sib + rng_.bi() * std::fabs(hi) * unv * 2.f;
                out += mod * mixOrig;
            } else {
                for (int k = 0; k < 3; ++k) out += fm_[k].proc(car, 0) * fg_[k];
                out *= 1.5f;
            }
            out = fastTanh(out * vol);
            (void)st;
            L[i] += out; R[i] += out;
        }
    }

private:
    void rebuild() {
        std::vector<float> key = {p[BANDS], p[LOWF], p[HIGHF], p[Q], p[VOWEL], p[FORMSHIFT]};
        if (key == cache_) return;
        cache_ = key;
        nb_ = clampv((int)p[BANDS], 8, MAXB);
        float shift = std::pow(2.f, p[FORMSHIFT] / 12.f);
        for (int b = 0; b < nb_; ++b) {
            double f = p[LOWF] * std::pow((double)p[HIGHF] / p[LOWF], b / (double)(nb_ - 1));
            an_[b].set(Biquad::BP, sr_, f, p[Q], 0);
            sy_[b].set(Biquad::BP, sr_, std::min(sr_ * 0.45, f * shift), p[Q], 0);
        }
        hp_.set(Biquad::HP, sr_, 5000, 0.7, 0);
        static const float F[5][3] = {{800, 1150, 2900}, {500, 1700, 2500}, {300, 2200, 3000}, {450, 800, 2830}, {325, 700, 2530}};
        int vw = clampv((int)p[VOWEL], 0, 4);
        static const float G[3] = {1.0f, 0.6f, 0.35f};
        for (int k = 0; k < 3; ++k) { fm_[k].set(Biquad::BP, sr_, F[vw][k] * shift, 8, 0); fg_[k] = G[k] * 2; }
    }
    struct Voice { bool active = false, held = false; int note = 0; float vel = 0, ph = 0, ph2 = 0.3f, ph3 = 0.7f; Env env; };
    Voice v_[NV];
    Biquad an_[MAXB], sy_[MAXB], hp_, fm_[3];
    float env_[MAXB] = {}, fg_[3] = {};
    int nb_ = 20;
    std::vector<float> cache_;
    double sr_ = 48000;
    const float* scL_ = nullptr; const float* scR_ = nullptr;
    int scN_ = 0, scPos_ = 0;
    Rng rng_{8};
};

// ===========================================================================
// utilidades da 1.4
namespace {
inline float blep(float t, float dt) {
    if (t < dt) { t /= dt; return t + t - t * t - 1; }
    if (t > 1 - dt) { t = (t - 1) / dt; return t * t + t + t + 1; }
    return 0;
}
// oscilador analógico limitado em banda (serra, triângulo, quadrada/pulso), PolyBLEP
inline float vaOsc(int wave, float ph, float dt, float pw) {
    switch (wave) {
        case 0: return 2 * ph - 1 - blep(ph, dt);
        case 1: {   // pulso com largura variável
            float p2 = ph + (1 - pw); if (p2 >= 1) p2 -= 1;
            float sa = 2 * ph - 1 - blep(ph, dt), sb = 2 * p2 - 1 - blep(p2, dt);
            return (sa - sb) + (1 - 2 * pw) * 0.f;
        }
        case 2: {
            float v = ph < 0.5f ? 4 * ph - 1 : 3 - 4 * ph;
            auto blamp = [](float t, float d) {
                if (t < d) { t = t / d - 1; return -1.f / 3.f * t * t * t; }
                if (t > 1 - d) { t = (t - 1) / d + 1; return 1.f / 3.f * t * t * t; }
                return 0.f;
            };
            float p2 = ph + 0.5f; if (p2 >= 1) p2 -= 1;
            return v + 4 * dt * (blamp(ph, dt) - blamp(p2, dt));
        }
        default: return std::sin((float)TWO_PI * ph);
    }
}
// filtro ladder de 4 polos com atraso zero (TPT), não linear na entrada; estável até a auto-oscilação
struct Ladder {
    float s[4] = {}, G = 0, g = 0, k = 0;
    void set(double sr, double fc, float res) {
        fc = clampv(fc, 10.0, sr * 0.45);
        g = (float)std::tan(PI * fc / sr);
        G = g / (1 + g);
        k = res * 4.1f;
    }
    inline float proc(float x) {
        float G2 = G * G, G3 = G2 * G, G4 = G3 * G;
        float S = G3 * s[0] / (1 + g) + G2 * s[1] / (1 + g) + G * s[2] / (1 + g) + s[3] / (1 + g);
        float y4 = (G4 * x + S) / (1 + k * G4);
        float u = fastTanh(x - k * y4);
        for (int i = 0; i < 4; ++i) {
            float v = (u - s[i]) * G;
            float y = v + s[i];
            s[i] = y + v;
            u = y;
        }
        return u * (1 + k * 0.3f);   // compensa a perda de graves com ressonância alta
    }
    void reset() { for (auto& v : s) v = 0; }
};
}  // namespace

// ===========================================================================
// Sintetizador FM de 6 operadores, 8 algoritmos, realimentação, sobreamostragem 2×
class FmInstrument : public Instrument {
public:
    static constexpr int NV = 16, NOP = 6, OPP = 8;   // parâmetros por operador
    enum { O_RATIO, O_FINE, O_LEVEL, O_A, O_D, O_S, O_R, O_VEL };
    enum { ALGO = NOP * OPP, FEEDBACK, BRIGHT, VIBR, VIBD, VELS_, GLIDE, VOL, COUNT };
    FmInstrument() { initDefaults(); loadPreset(0); }
    std::string typeId() const override { return "fm"; }
    std::string name() const override { return "Sintetizador FM"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = [] {
            std::vector<ParamInfo> v;
            static const char* g[NOP] = {"Operador 1", "Operador 2", "Operador 3", "Operador 4", "Operador 5", "Operador 6"};
            for (int o = 0; o < NOP; ++o) {
                v.push_back(P(g[o], "Razão", 0.5f, 16, 1, "×"));
                v.push_back(P(g[o], "Ajuste", -50, 50, 0, "ct"));
                v.push_back(P(g[o], "Nível", 0, 1, o == 0 ? 0.9f : 0.5f));
                v.push_back(P(g[o], "Ataque", 0.001f, 5, 0.002f, "s", PF_LOG));
                v.push_back(P(g[o], "Decaimento", 0.01f, 10, 1.2f, "s", PF_LOG));
                v.push_back(P(g[o], "Sustentação", 0, 1, 0.4f));
                v.push_back(P(g[o], "Liberação", 0.01f, 10, 0.4f, "s", PF_LOG));
                v.push_back(P(g[o], "Sensib. velocidade", 0, 1, 0.5f));
            }
            v.push_back(P("Global", "Algoritmo", 0, 7, 1, "", PF_INT, {"1: 2→1, 6→5→4→3", "2: três pares (piano elétrico)", "3: 3→2→1, 6→5→4", "4: pilha 6→…→1",
                                                                      "5: 2,3→1 · 5,6→4", "6: 2→1 · 6→3,4,5", "7: aditivo (todos portadores)", "8: 6→5→4 · 3,2→1"}));
            v.push_back(P("Global", "Realimentação", 0, 1, 0.2f));
            v.push_back(P("Global", "Brilho", 0, 1, 0.7f));
            v.push_back(P("Global", "Vibrato taxa", 0.1f, 10, 5.5f, "Hz"));
            v.push_back(P("Global", "Vibrato profund.", 0, 1, 0));
            v.push_back(P("Global", "Sensib. velocidade", 0, 1, 0.7f));
            v.push_back(P("Global", "Portamento", 0, 1, 0, "s"));
            v.push_back(P("Global", "Volume", -30, 6, -8, "dB"));
            return v;
        }();
        return ps;
    }
    std::vector<std::string> presets() const override {
        return {"Piano elétrico FM", "Baixo FM sólido", "Sinos tubulares", "Metais brilhantes", "Órgão FM", "Marimba FM", "Pad vítreo", "Clavinete FM"};
    }
    void loadPreset(int i) override {
        // {algoritmo, realimentação, {razão, nível, A, D, S, R} × 6}
        struct Op { float r, l, a, d, s, rl; };
        struct Pr { int algo; float fb; Op op[6]; float bright; };
        static const Pr pr[] = {
            {1, 0.1f, {{1, 0.9f, .002f, 2.5f, 0.0f, .5f}, {14, 0.35f, .001f, 0.6f, 0, .3f}, {1, 0.8f, .002f, 2.2f, 0, .5f}, {1, 0.45f, .002f, 1.5f, 0.1f, .4f}, {1, 0.7f, .002f, 2.0f, 0, .4f}, {1, 0.2f, .001f, 0.8f, 0, .3f}}, 0.8f},
            {0, 0.5f, {{0.5f, 0.95f, .001f, 1.5f, 0.6f, .1f}, {1, 0.7f, .001f, 0.4f, 0.3f, .1f}, {1, 0.4f, .001f, .3f, .2f, .1f}, {1, 0.3f, .001f, .3f, 0, .1f}, {2, 0.2f, .001f, .2f, 0, .1f}, {1, 0.2f, .001f, .2f, 0, .1f}}, 0.7f},
            {3, 0.0f, {{1, 0.9f, .001f, 6, 0, 4}, {3.5f, 0.6f, .001f, 4, 0, 3}, {1, 0.9f, .001f, 5, 0, 4}, {3.5f, 0.5f, .001f, 3, 0, 3}, {1, 0.7f, .001f, 5, 0, 4}, {7.1f, 0.3f, .001f, 2, 0, 2}}, 0.8f},
            {0, 0.6f, {{1, 0.9f, .04f, .5f, .8f, .2f}, {1, 0.6f, .06f, .4f, .6f, .2f}, {1, 0.9f, .05f, .5f, .8f, .2f}, {1, 0.4f, .07f, .4f, .5f, .2f}, {1, 0.5f, .05f, .3f, .5f, .2f}, {1, 0.4f, .05f, .3f, .4f, .2f}}, 0.9f},
            {6, 0.0f, {{1, 0.8f, .005f, 1, 1, .05f}, {2, 0.6f, .005f, 1, 1, .05f}, {3, 0.5f, .005f, 1, 1, .05f}, {4, 0.4f, .005f, 1, 1, .05f}, {6, 0.3f, .005f, 1, 1, .05f}, {8, 0.25f, .005f, 1, 1, .05f}}, 0.6f},
            {4, 0.0f, {{1, 0.9f, .001f, .6f, 0, .3f}, {3.98f, 0.5f, .001f, .15f, 0, .1f}, {10.6f, 0.2f, .001f, .08f, 0, .1f}, {1, 0.4f, .001f, .4f, 0, .3f}, {4, 0.3f, .001f, .15f, 0, .1f}, {1, 0.2f, .001f, .1f, 0, .1f}}, 0.8f},
            {2, 0.2f, {{1, 0.8f, .8f, 3, .8f, 2.5f}, {2.01f, 0.35f, 1.2f, 3, .6f, 2.5f}, {1, 0.4f, 1.5f, 4, .5f, 2}, {0.5f, 0.7f, .9f, 3, .8f, 2.5f}, {1.5f, 0.3f, 1.4f, 3, .6f, 2}, {3, 0.2f, 2, 3, .5f, 2}}, 0.6f},
            {5, 0.3f, {{1, 0.9f, .001f, .7f, .3f, .1f}, {3, 0.6f, .001f, .2f, .1f, .1f}, {1, 0.5f, .001f, .3f, 0, .1f}, {1, 0.8f, .001f, .6f, .3f, .1f}, {5, 0.4f, .001f, .1f, 0, .1f}, {2, 0.3f, .001f, .2f, 0, .1f}}, 0.9f},
        };
        if (i < 0 || i >= 8) return;
        const auto& ps = params();
        for (size_t k = 0; k < ps.size(); ++k) p[k] = ps[k].def;
        p[ALGO] = (float)pr[i].algo; p[FEEDBACK] = pr[i].fb; p[BRIGHT] = pr[i].bright;
        for (int o = 0; o < NOP; ++o) {
            float* q = &p[o * OPP];
            q[O_RATIO] = pr[i].op[o].r; q[O_LEVEL] = pr[i].op[o].l; q[O_A] = pr[i].op[o].a;
            q[O_D] = pr[i].op[o].d; q[O_S] = pr[i].op[o].s; q[O_R] = pr[i].op[o].rl;
        }
        presetIndex = i;
    }
    void prepare(double sr) override { sr_ = sr; os_.prepare(2); for (auto& v : v_) v.active = false; }
    void noteOn(int n, float vel) override {
        Voice* v = nullptr;
        for (auto& x : v_) if (!x.active) { v = &x; break; }
        if (!v) { v = &v_[0]; for (auto& x : v_) if (x.env[0].v < v->env[0].v) v = &x; }
        float from = (last_ >= 0 && p[GLIDE] > 0.001f) ? (float)last_ : (float)n;
        bool reuse = v->active;
        v->active = true; v->held = true; v->note = n; v->vel = vel; v->pitch = from; v->target = (float)n;
        for (int o = 0; o < NOP; ++o) {
            const float* q = &p[o * OPP];
            v->env[o].setup(q[O_A], q[O_D], q[O_S], q[O_R], sr_ * 2);
            if (!reuse) { v->env[o].v = 0; v->ph[o] = 0; }
            v->env[o].on();
        }
        v->fb1 = v->fb2 = 0;
        v->fresh = true;
        last_ = n;
    }
    void noteOff(int n) override { for (auto& v : v_) if (v.active && v.note == n && v.held) { v.held = false; if (!sus_) for (auto& e : v.env) e.off(); } }
    void sustain(bool on) override { sus_ = on; if (!on) for (auto& v : v_) if (v.active && !v.held) for (auto& e : v.env) e.off(); }
    void pitchBend(float st) override { bend_ = st; }
    void allNotesOff() override { for (auto& v : v_) if (v.active) { v.held = false; for (auto& e : v.env) e.off(); } }
    void render(float* L, float* R, int n) override {
        int algo = clampv((int)p[ALGO], 0, 7);
        // matriz de modulação: mod[o] = lista de operadores que modulam o; car = portadores
        static const int mods[8][6][3] = {
            {{1, -1}, {-1}, {3, -1}, {4, -1}, {5, -1}, {-1}},
            {{1, -1}, {-1}, {3, -1}, {-1}, {5, -1}, {-1}},
            {{1, -1}, {2, -1}, {-1}, {4, -1}, {5, -1}, {-1}},
            {{1, -1}, {2, -1}, {3, -1}, {4, -1}, {5, -1}, {-1}},
            {{1, 2, -1}, {-1}, {-1}, {4, 5, -1}, {-1}, {-1}},
            {{1, -1}, {-1}, {5, -1}, {5, -1}, {5, -1}, {-1}},
            {{-1}, {-1}, {-1}, {-1}, {-1}, {-1}},
            {{1, 2, -1}, {-1}, {-1}, {4, -1}, {5, -1}, {-1}},
        };
        static const bool car[8][6] = {
            {1, 0, 1, 0, 0, 0}, {1, 0, 1, 0, 1, 0}, {1, 0, 0, 1, 0, 0}, {1, 0, 0, 0, 0, 0},
            {1, 0, 0, 1, 0, 0}, {1, 0, 1, 1, 1, 0}, {1, 1, 1, 1, 1, 1}, {1, 0, 0, 1, 0, 0}};
        int ncar = 0; for (int o = 0; o < NOP; ++o) ncar += car[algo][o];
        float vol = dbToLin(p[VOL]) / std::sqrt((float)ncar) * 0.6f;
        float fb = p[FEEDBACK] * 0.9f, bright = 0.25f + p[BRIGHT] * 0.75f;
        float glideC = p[GLIDE] > 0.001f ? (float)std::exp(-1.0 / (sr_ * p[GLIDE])) : 0.f;
        const SinTab& st = sinTab();
        double sr2 = sr_ * 2;
        for (int i = 0; i < n; ++i) {
            vph_ += p[VIBR] / (float)sr_; if (vph_ >= 1) vph_ -= 1;
            float vib = st(vph_) * p[VIBD] * 0.3f;
            float acc2[2] = {0, 0};
            for (auto& v : v_) {
                if (!v.active) continue;
                v.pitch = v.target + (v.pitch - v.target) * glideC;
                if ((i & 15) == 0 || v.fresh) {   // frequências e níveis na taxa de controle
                    v.fresh = false;
                    float f0 = midiToHz(v.pitch + bend_ + vib);
                    for (int o = 0; o < NOP; ++o) {
                        const float* q = &p[o * OPP];
                        v.incs[o] = (float)(f0 * q[O_RATIO] * std::pow(2.0, q[O_FINE] / 1200.0) / sr2);
                        float velG = 1 - q[O_VEL] + q[O_VEL] * v.vel;
                        // portadores: amplitude; moduladores: índice em ciclos, com curva quadrática
                        // (nível 0,6 ≈ 2,5 rad, nível 1 ≈ 7 rad), como nos sintetizadores FM clássicos
                        v.lvl[o] = car[algo][o] ? q[O_LEVEL] * velG : q[O_LEVEL] * q[O_LEVEL] * velG * bright * 1.3f;
                    }
                }
                const float* incs = v.incs;
                const float* lvl = v.lvl;
                for (int k = 0; k < 2; ++k) {   // duas amostras na taxa dobrada
                    float out[NOP], sum = 0;
                    for (int o = NOP - 1; o >= 0; --o) {
                        float m = 0;
                        for (int j = 0; j < 3 && mods[algo][o][j] >= 0; ++j) m += out[mods[algo][o][j]];
                        if (o == 5) m += (v.fb1 + v.fb2) * 0.5f * fb;
                        v.ph[o] += incs[o]; if (v.ph[o] >= 1) v.ph[o] -= 1;
                        float ph = v.ph[o] + m; ph -= std::floor(ph);
                        out[o] = st(ph) * v.env[o].next() * lvl[o];
                        if (o == 5) { v.fb2 = v.fb1; v.fb1 = out[5]; }
                        if (car[algo][o]) sum += out[o];
                    }
                    acc2[k] += sum * ((1 - p[VELS_]) + p[VELS_] * v.vel);
                }
                bool alive = false;
                for (int o = 0; o < NOP; ++o) if (car[algo][o] && v.env[o].st != Env::Idle) alive = true;
                if (!alive) v.active = false;
            }
            float y = os_.down(acc2, 0) * vol;
            L[i] += y; R[i] += y;
        }
    }

private:
    struct Voice { bool active = false, held = false, fresh = true; int note = 0; float vel = 0, pitch = 60, target = 60, ph[NOP] = {}, fb1 = 0, fb2 = 0, incs[NOP] = {}, lvl[NOP] = {}; Env env[NOP]; };
    Voice v_[NV];
    Oversampler os_;
    double sr_ = 48000;
    int last_ = -1;
    bool sus_ = false;
    float bend_ = 0, vph_ = 0;
};

// ===========================================================================
// Analógico: 3 osciladores com deriva, ruído, filtro ladder não linear, mono/legato/poli
class AnalogInstrument : public Instrument {
public:
    static constexpr int NV = 8;
    enum { O1W, O1OCT, O1LVL, O2W, O2OCT, O2DET, O2LVL, O3W, O3OCT, O3DET, O3LVL, PW, NOISE, DRIFT,
           CUT, RES, FENV, KEYT, DRIVE, FA, FD, FS, FR, AA, AD, AS, AR, MODE, GLIDE, LRATE, LDEST, LAMT, VELS, VOL, COUNT };
    AnalogInstrument() { initDefaults(); }
    std::string typeId() const override { return "analog"; }
    std::string name() const override { return "Analógico"; }
    const std::vector<ParamInfo>& params() const override {
        static const std::vector<std::string> waves = {"Serra", "Pulso", "Triângulo", "Seno"};
        static std::vector<ParamInfo> ps = {
            P("Oscilador 1", "Forma", 0, 3, 0, "", PF_INT, waves), P("Oscilador 1", "Oitava", -2, 2, 0, "", PF_INT), P("Oscilador 1", "Nível", 0, 1, 0.8f),
            P("Oscilador 2", "Forma", 0, 3, 0, "", PF_INT, waves), P("Oscilador 2", "Oitava", -2, 2, 0, "", PF_INT), P("Oscilador 2", "Afinação", -12, 12, 0.07f, "st"), P("Oscilador 2", "Nível", 0, 1, 0.7f),
            P("Oscilador 3", "Forma", 0, 3, 1, "", PF_INT, waves), P("Oscilador 3", "Oitava", -2, 2, -1, "", PF_INT), P("Oscilador 3", "Afinação", -12, 12, 0, "st"), P("Oscilador 3", "Nível", 0, 1, 0.4f),
            P("Mixer", "Largura de pulso", 0.05f, 0.5f, 0.35f), P("Mixer", "Ruído", 0, 1, 0), P("Mixer", "Deriva analógica", 0, 1, 0.35f),
            P("Filtro ladder", "Corte", 20, 20000, 1800, "Hz", PF_LOG), P("Filtro ladder", "Ressonância", 0, 1, 0.3f),
            P("Filtro ladder", "Envelope", -1, 1, 0.5f), P("Filtro ladder", "Acomp. teclado", 0, 1, 0.5f), P("Filtro ladder", "Drive", 0, 1, 0.25f),
            P("Envelope do filtro", "Ataque", 0.001f, 5, 0.005f, "s", PF_LOG), P("Envelope do filtro", "Decaimento", 0.005f, 5, 0.35f, "s", PF_LOG),
            P("Envelope do filtro", "Sustentação", 0, 1, 0.3f), P("Envelope do filtro", "Liberação", 0.005f, 5, 0.3f, "s", PF_LOG),
            P("Envelope de volume", "Ataque", 0.001f, 5, 0.003f, "s", PF_LOG), P("Envelope de volume", "Decaimento", 0.005f, 5, 0.4f, "s", PF_LOG),
            P("Envelope de volume", "Sustentação", 0, 1, 0.8f), P("Envelope de volume", "Liberação", 0.005f, 5, 0.25f, "s", PF_LOG),
            P("Execução", "Vozes", 0, 2, 2, "", PF_INT, {"Mono", "Legato", "Poli (8)"}), P("Execução", "Portamento", 0, 1, 0, "s"),
            P("LFO", "Taxa", 0.05f, 20, 5, "Hz", PF_LOG), P("LFO", "Destino", 0, 2, 0, "", PF_INT, {"Afinação", "Corte", "Largura de pulso"}), P("LFO", "Quantidade", 0, 1, 0),
            P("Saída", "Sensib. velocidade", 0, 1, 0.4f), P("Saída", "Volume", -30, 6, -8, "dB")};
        return ps;
    }
    std::vector<std::string> presets() const override { return {"Baixo gordo", "Lead clássico", "Metais analógicos", "Pad quente", "Baixo ácido", "Sincronizado agudo", "Cordas analógicas"}; }
    void loadPreset(int i) override {
        static const std::vector<Preset> pr = {
            {"", {{MODE, 0}, {O1OCT, -1}, {O2OCT, -1}, {O3OCT, -2}, {O3W, 0}, {CUT, 500}, {RES, 0.25f}, {FENV, 0.6f}, {FD, 0.25f}, {FS, 0.1f}, {AS, 1}, {DRIVE, 0.5f}}},
            {"", {{MODE, 1}, {GLIDE, 0.08f}, {CUT, 2500}, {RES, 0.45f}, {FENV, 0.35f}, {LDEST, 0}, {LAMT, 0.08f}, {O2DET, 0.12f}}},
            {"", {{O1W, 0}, {O2W, 0}, {O3LVL, 0}, {CUT, 900}, {FENV, 0.7f}, {FA, 0.06f}, {FD, 0.5f}, {FS, 0.5f}, {AA, 0.03f}}},
            {"", {{O1W, 1}, {O2W, 0}, {O3LVL, 0.2f}, {CUT, 1200}, {RES, 0.15f}, {FENV, 0.25f}, {FA, 1.2f}, {AA, 0.9f}, {AR, 1.5f}, {FR, 1.5f}, {LDEST, 2}, {LAMT, 0.3f}, {LRATE, 0.4f}}},
            {"", {{MODE, 1}, {O1W, 0}, {O2LVL, 0}, {O3LVL, 0}, {O1OCT, -1}, {CUT, 400}, {RES, 0.82f}, {FENV, 0.8f}, {FD, 0.18f}, {FS, 0}, {DRIVE, 0.7f}, {GLIDE, 0.05f}}},
            {"", {{O1W, 1}, {O2W, 1}, {O2DET, 7}, {CUT, 4000}, {RES, 0.3f}, {MODE, 1}}},
            {"", {{O1W, 0}, {O2W, 0}, {O2DET, 0.15f}, {O3W, 0}, {O3OCT, 1}, {O3DET, -0.1f}, {CUT, 2200}, {AA, 0.4f}, {AR, 1.2f}, {FENV, 0}}},
        };
        if (i < 0 || i >= (int)pr.size()) return;
        applyPreset(p, params(), pr[i]);
        presetIndex = i;
    }
    void prepare(double sr) override { sr_ = sr; os_.prepare(2); for (auto& v : v_) { v.active = false; v.flt.reset(); } }
    void noteOn(int n, float vel) override {
        int mode = (int)p[MODE];
        held_.push_back(n);
        Voice* v = nullptr;
        if (mode < 2) {
            v = &v_[0];
            bool legato = mode == 1 && v->active && v->held;
            v->target = (float)n;
            if (!v->active || p[GLIDE] < 0.001f) v->pitch = (float)n;
            v->note = n; v->vel = vel; v->held = true;
            if (!legato) startEnv(*v);
            v->active = true;
            return;
        }
        for (auto& x : v_) if (!x.active) { v = &x; break; }
        if (!v) { v = &v_[0]; for (auto& x : v_) if (x.amp.v < v->amp.v) v = &x; }
        float from = (last_ >= 0 && p[GLIDE] > 0.001f) ? (float)last_ : (float)n;
        v->note = n; v->vel = vel; v->held = true; v->pitch = from; v->target = (float)n;
        if (!v->active) { v->flt.reset(); for (int o = 0; o < 3; ++o) v->ph[o] = rng_.uni(); }
        v->active = true;
        startEnv(*v);
        last_ = n;
    }
    void noteOff(int n) override {
        held_.erase(std::remove(held_.begin(), held_.end(), n), held_.end());
        int mode = (int)p[MODE];
        if (mode < 2) {
            Voice& v = v_[0];
            if (!held_.empty()) { v.target = (float)held_.back(); v.note = held_.back(); if (p[GLIDE] < 0.001f) v.pitch = v.target; if (mode == 0) startEnv(v); return; }
            if (v.note == n || true) { v.held = false; if (!sus_) { v.amp.off(); v.fe.off(); } }
            return;
        }
        for (auto& v : v_) if (v.active && v.note == n && v.held) { v.held = false; if (!sus_) { v.amp.off(); v.fe.off(); } }
    }
    void sustain(bool on) override { sus_ = on; if (!on) for (auto& v : v_) if (v.active && !v.held) { v.amp.off(); v.fe.off(); } }
    void pitchBend(float st) override { bend_ = st; }
    void allNotesOff() override { held_.clear(); for (auto& v : v_) if (v.active) { v.held = false; v.amp.off(); v.fe.off(); } }
    void render(float* L, float* R, int n) override {
        double sr2 = sr_ * 2;
        float vol = dbToLin(p[VOL]);
        float glideC = p[GLIDE] > 0.001f ? (float)std::exp(-1.0 / (sr_ * p[GLIDE])) : 0.f;
        float drive = 1 + p[DRIVE] * 4;
        int ldest = (int)p[LDEST];
        const SinTab& st = sinTab();
        float driftC = (float)std::exp(-1.0 / (sr_ * 0.8));
        for (int i = 0; i < n; ++i) {
            lph_ += p[LRATE] / (float)sr_; if (lph_ >= 1) lph_ -= 1;
            float lfo = st(lph_) * p[LAMT];
            float acc[2] = {0, 0};
            for (auto& v : v_) {
                if (!v.active) continue;
                v.pitch = v.target + (v.pitch - v.target) * glideC;
                float ae = v.amp.next(), fe = v.fe.next();
                if (v.amp.st == Env::Idle) { v.active = false; continue; }
                float pitch = v.pitch + bend_ + (ldest == 0 ? lfo * 0.6f : 0.f);
                float pw = clampv(p[PW] + (ldest == 2 ? lfo * 0.2f : 0.f), 0.05f, 0.5f);
                if ((i & 15) == 0) {
                    for (int o = 0; o < 3; ++o) {   // deriva lenta e aleatória, como osciladores analógicos
                        v.drift[o] = rng_.bi() * p[DRIFT] * 0.12f + (v.drift[o] - rng_.bi() * p[DRIFT] * 0.12f) * driftC;
                    }
                    float fc = p[CUT] * std::pow(2.f, p[FENV] * fe * 6 + p[KEYT] * (pitch - 60) / 12.f + (ldest == 1 ? lfo * 2.5f : 0.f));
                    v.flt.set(sr2, clampv(fc, 20.f, 22000.f), p[RES]);
                }
                static const int oct[3] = {O1OCT, O2OCT, O3OCT};
                static const int wav[3] = {O1W, O2W, O3W};
                static const int lvl[3] = {O1LVL, O2LVL, O3LVL};
                float detune[3] = {0, p[O2DET], p[O3DET]};
                float inc[3];
                for (int o = 0; o < 3; ++o) inc[o] = midiToHz(pitch + 12 * p[oct[o]] + detune[o] + v.drift[o] * 0.25f) / (float)sr2;
                float g = ae * ((1 - p[VELS]) + p[VELS] * v.vel);
                for (int k = 0; k < 2; ++k) {
                    float sig = 0;
                    for (int o = 0; o < 3; ++o) {
                        if (p[lvl[o]] <= 0) continue;
                        v.ph[o] += inc[o]; if (v.ph[o] >= 1) v.ph[o] -= 1;
                        sig += vaOsc((int)p[wav[o]], v.ph[o], inc[o], pw) * p[lvl[o]];
                    }
                    sig += rng_.bi() * p[NOISE];
                    float y = v.flt.proc(sig * 0.45f * drive) / std::sqrt(drive);
                    acc[k] += y * g;
                }
            }
            float y = os_.down(acc, 0) * vol;
            L[i] += y; R[i] += y;
        }
    }

private:
    struct Voice { bool active = false, held = false; int note = 0; float vel = 0, pitch = 60, target = 60, ph[3] = {}, drift[3] = {}; Env amp, fe; Ladder flt; };
    void startEnv(Voice& v) {
        v.amp.setup(p[AA], p[AD], p[AS], p[AR], sr_); v.fe.setup(p[FA], p[FD], p[FS], p[FR], sr_);
        v.amp.on(); v.fe.on();
    }
    Voice v_[NV];
    Oversampler os_;
    std::vector<int> held_;
    double sr_ = 48000;
    int last_ = -1;
    bool sus_ = false;
    float bend_ = 0, lph_ = 0;
    Rng rng_{4242};
};

// ===========================================================================
// Piano de cauda modelado: parciais inarmônicos (rigidez das cordas), pares de cordas com
// batimento e decaimento em dois estágios, martelo dependente da velocidade, abafadores,
// ressonância simpática com o pedal e tampo harmônico.
class PianoInstrument : public Instrument {
public:
    static constexpr int NV = 24, NP = 40;
    enum { BRIGHT, HARD, INHARM, DETUNE, DECAY, DAMPER, SYMP, BODY, HAMMERN, WIDTH, MIC, VELS, VOL, COUNT };
    PianoInstrument() { initDefaults(); }
    std::string typeId() const override { return "piano"; }
    std::string name() const override { return "Piano de Cauda"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            P("Timbre", "Brilho (tampa)", 0, 1, 0.6f), P("Timbre", "Dureza do martelo", 0, 1, 0.5f), P("Timbre", "Rigidez das cordas", 0, 2, 1, "×"),
            P("Timbre", "Desafinação entre cordas", 0, 3, 1, "ct"), P("Cordas", "Sustentação", 0.3f, 2, 1, "×", PF_LOG), P("Cordas", "Abafadores", 0, 1, 0.7f),
            P("Cordas", "Ressonância simpática", 0, 1, 0.35f), P("Corpo", "Tampo harmônico", 0, 1, 0.5f), P("Corpo", "Ruído do martelo", 0, 1, 0.35f),
            P("Imagem", "Largura estéreo", 0, 1, 0.6f), P("Imagem", "Microfone", 0, 2, 1, "", PF_INT, {"Perto (brilhante)", "Pianista", "Sala"}),
            P("Saída", "Sensib. velocidade", 0, 1, 0.85f), P("Saída", "Volume", -30, 6, -6, "dB")};
        return ps;
    }
    std::vector<std::string> presets() const override { return {"Cauda de concerto", "Piano de estúdio brilhante", "Piano suave (felt)", "Pop brilhante", "Piano antigo de sala"}; }
    void loadPreset(int i) override {
        static const std::vector<Preset> pr = {
            {"", {}},
            {"", {{BRIGHT, 0.85f}, {HARD, 0.7f}, {MIC, 0}}},
            {"", {{BRIGHT, 0.2f}, {HARD, 0.1f}, {HAMMERN, 0.6f}, {DAMPER, 0.5f}, {MIC, 1}}},
            {"", {{BRIGHT, 0.95f}, {HARD, 0.85f}, {WIDTH, 0.8f}, {MIC, 0}}},
            {"", {{DETUNE, 2.6f}, {BRIGHT, 0.45f}, {INHARM, 1.4f}, {MIC, 2}, {BODY, 0.8f}}},
        };
        if (i < 0 || i >= (int)pr.size()) return;
        applyPreset(p, params(), pr[i]);
        presetIndex = i;
    }
    void prepare(double sr) override {
        sr_ = sr;
        for (auto& v : v_) v.active = false;
        static const float bf[8] = {92, 155, 230, 340, 520, 800, 1300, 2300};
        for (int k = 0; k < 8; ++k) body_[k].set(Biquad::BP, sr, bf[k], 2.5 + k * 0.4, 0);
        for (int c = 0; c < 2; ++c) for (int k = 0; k < 4; ++k) { apLen_[c][k] = (int)(sr * (0.0071 + 0.0043 * k + c * 0.0017)); ap_[c][k].init(apLen_[c][k] + 4); }
        sympDl_.init((int)(sr * 0.12));
        hammerF_.set(Biquad::BP, sr, 2500, 0.7, 0);
        roomLp_.set(Biquad::LP, sr, 6000, 0.6, 0);
    }
    void noteOn(int n, float vel) override {
        Voice* v = nullptr;
        for (auto& x : v_) if (x.active && x.note == n) { v = &x; break; }   // a mesma corda é golpeada de novo
        if (!v) for (auto& x : v_) if (!x.active) { v = &x; break; }
        if (!v) { v = &v_[0]; for (auto& x : v_) if (x.level < v->level) v = &x; }
        float vs = p[VELS];
        float velG = (1 - vs) + vs * vel;
        v->active = true; v->held = true; v->note = n; v->vel = vel; v->damped = false; v->t = 0;
        double f0 = 440.0 * std::pow(2.0, (n - 69) / 12.0);
        // rigidez: B maior nos agudos (cordas curtas e grossas) e no grave extremo
        double B = 0.00025 * p[INHARM] * std::pow(2.0, (n - 60) / 22.0) + (n < 36 ? 0.0004 * p[INHARM] * (36 - n) / 24.0 : 0);
        // afinação esticada (Railsback): agudos levemente mais altos, graves mais baixos
        double stretch = std::pow(2.0, ((n - 60) * std::fabs(n - 60) * 0.00006) / 12.0);
        f0 *= stretch;
        // tempo de decaimento base por altura (graves longos, agudos curtos)
        double tau0 = p[DECAY] * 14.0 * std::pow(0.5, (n - 21) / 20.0) + 0.25;
        float hard = clampv(p[HARD] * 0.5f + vel * 0.8f, 0.05f, 1.3f);
        float bright = 0.4f + p[BRIGHT] * 0.9f;
        double strikePos = 1.0 / 7.5;                 // martelo a ~1/8 do comprimento
        v->np = 0;
        double det = p[DETUNE] * (0.6 + 0.8 * rng_.uni());   // centésimos entre as cordas
        for (int k = 1; k <= NP; ++k) {
            double fk = k * f0 * std::sqrt(1 + B * k * k);
            if (fk > sr_ * 0.45 || fk > 18000) break;
            Partial& pp = v->p[v->np++];
            double amp = std::fabs(std::sin(k * PI * strikePos)) / std::pow((double)k, 1.0 + (1.3 - hard) * 0.6);
            amp *= std::exp(-fk / (2000.0 + 9000.0 * hard * bright));   // feltro mais duro = mais agudos
            pp.amp = (float)(amp * velG);
            double w = TWO_PI * fk / sr_;
            pp.c = (float)std::cos(w); pp.s = (float)std::sin(w);
            pp.re = 0; pp.im = 1;   // começa no seno (fase zero)
            // dois estágios: queda rápida (cordas fora de fase) e cauda longa
            double tauFast = tau0 * 0.18 / (1 + k * 0.08), tauSlow = tau0 / (1 + 0.0006 * k * k * (1 + (n - 21) / 40.0));
            pp.dFast = (float)std::exp(-1.0 / (tauFast * sr_));
            pp.dSlow = (float)std::exp(-1.0 / (tauSlow * sr_));
            pp.eFast = 0.6f; pp.eSlow = 0.4f;
            // batimento entre cordas
            double beat = fk * (std::pow(2.0, det / 1200.0) - 1) * (0.6 + 0.4 * rng_.uni());
            double bw = TWO_PI * beat / sr_;
            pp.bc = (float)std::cos(bw); pp.bs = (float)std::sin(bw); pp.bre = 1; pp.bim = 0;
        }
        v->hammer = vel * p[HAMMERN] * 0.6f;
        v->hammerEnv = 1;
        v->pan = clampv((n - 64) / 40.f, -1.f, 1.f) * p[WIDTH];
        v->level = 1;
        v->dampC = (float)std::exp(-1.0 / (sr_ * (0.08 + 0.25 * (1 - p[DAMPER])) * std::pow(1.6, (60 - n) / 24.0)));
    }
    void noteOff(int n) override { for (auto& v : v_) if (v.active && v.note == n && v.held) { v.held = false; if (!sus_) v.damped = true; } }
    void sustain(bool on) override { sus_ = on; if (!on) for (auto& v : v_) if (v.active && !v.held) v.damped = true; }
    void allNotesOff() override { for (auto& v : v_) if (v.active) { v.held = false; v.damped = true; } }
    void render(float* L, float* R, int n) override {
        float vol = dbToLin(p[VOL]) * 0.35f;
        int mic = (int)p[MIC];
        float bodyMix = p[BODY] * 0.5f, room = mic == 2 ? 0.45f : (mic == 1 ? 0.15f : 0.05f);
        float symp = sus_ ? p[SYMP] : p[SYMP] * 0.15f;
        for (int i = 0; i < n; ++i) {
            float sl = 0, sr = 0, mono = 0;
            for (auto& v : v_) {
                if (!v.active) continue;
                float s = 0;
                // abafadores: não existem nas cordas mais agudas (como num piano real)
                bool damping = v.damped && v.note < 89;
                for (int k = 0; k < v.np; ++k) {
                    Partial& pp = v.p[k];
                    float re = pp.re * pp.c - pp.im * pp.s, im = pp.re * pp.s + pp.im * pp.c;
                    pp.re = re; pp.im = im;
                    float bre = pp.bre * pp.bc - pp.bim * pp.bs, bim = pp.bre * pp.bs + pp.bim * pp.bc;
                    pp.bre = bre; pp.bim = bim;
                    pp.eFast *= pp.dFast; pp.eSlow *= pp.dSlow;
                    if (damping) { pp.eFast *= v.dampC; pp.eSlow *= v.dampC; }
                    float env = pp.eFast * (0.6f + 0.4f * pp.bre) + pp.eSlow;
                    s += im * pp.amp * env;
                }
                if ((v.t & 255) == 0) {   // renormaliza os osciladores recursivos e mede o nível
                    float lv = 0;
                    for (int k = 0; k < v.np; ++k) {
                        Partial& pp = v.p[k];
                        float m = 1.f / std::sqrt(pp.re * pp.re + pp.im * pp.im);
                        pp.re *= m; pp.im *= m;
                        float bm = 1.f / std::sqrt(pp.bre * pp.bre + pp.bim * pp.bim);
                        pp.bre *= bm; pp.bim *= bm;
                        lv += pp.amp * (pp.eFast + pp.eSlow);
                    }
                    v.level = lv;
                    if (lv < 2e-5f) { v.active = false; continue; }
                }
                ++v.t;
                if (v.hammerEnv > 1e-4f) { s += hammerF_.proc(rng_.bi(), 0) * v.hammer * v.hammerEnv; v.hammerEnv *= 0.992f; }
                float a = (v.pan + 1) * (float)PI / 4;
                sl += s * std::cos(a); sr += s * std::sin(a);
                mono += s;
            }
            // tampo harmônico e ressonância simpática (pedal levantado: as cordas soltas vibram juntas)
            float b = 0;
            for (auto& bq : body_) b += bq.proc(mono, 0);
            sympDl_.push(mono + sympFb_);
            float sy = sympDl_.read((float)(sr_ * 0.0231)) * 0.5f + sympDl_.read((float)(sr_ * 0.0437)) * 0.3f + sympDl_.read((float)(sr_ * 0.0613)) * 0.2f;
            sympFb_ = sy * 0.55f * symp;
            float add = b * bodyMix * 0.25f + sy * symp * 0.4f;
            float outL = sl + add, outR = sr + add;
            // reflexões da sala (difusão por passa-tudo)
            if (room > 0) {
                float rin = roomLp_.proc(mono, 0);
                for (int c = 0; c < 2; ++c) {
                    float x = rin;
                    for (int k = 0; k < 4; ++k) {
                        float d = ap_[c][k].read((float)apLen_[c][k]);
                        float y = -0.6f * x + d;
                        ap_[c][k].push(x + 0.6f * y);
                        x = y;
                    }
                    (c ? outR : outL) += x * room;
                }
            }
            float bright = mic == 0 ? 1.f : 0.9f;
            L[i] += outL * vol * bright; R[i] += outR * vol * bright;
        }
    }

private:
    struct Partial { float amp, c, s, re, im, dFast, dSlow, eFast, eSlow, bc, bs, bre, bim; };
    struct Voice {
        bool active = false, held = false, damped = false;
        int note = 0, np = 0;
        unsigned t = 0;
        float vel = 0, pan = 0, level = 0, hammer = 0, hammerEnv = 0, dampC = 0.999f;
        Partial p[NP];
    };
    Voice v_[NV];
    Biquad body_[8], hammerF_, roomLp_;
    DelayLine ap_[2][4], sympDl_;
    int apLen_[2][4] = {};
    float sympFb_ = 0;
    double sr_ = 48000;
    bool sus_ = false;
    Rng rng_{606};
};

// ===========================================================================
// Conjunto de cordas: divisão de oitavas com registros e ensemble de três linhas moduladas
class StringEnsembleInstrument : public Instrument {
public:
    static constexpr int NV = 32;
    enum { VIOLIN, VIOLA, CELLO, BASS, ATT, REL, TONE, ENS, ENSRATE, CRESC, VOL, COUNT };
    StringEnsembleInstrument() { initDefaults(); }
    std::string typeId() const override { return "strings"; }
    std::string name() const override { return "Conjunto de Cordas"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            P("Registros", "Violino (4')", 0, 1, 0.8f), P("Registros", "Viola (8')", 0, 1, 0.7f), P("Registros", "Violoncelo (8')", 0, 1, 0.4f),
            P("Registros", "Contrabaixo (16')", 0, 1, 0.3f), P("Envelope", "Ataque", 0.005f, 4, 0.25f, "s", PF_LOG), P("Envelope", "Liberação", 0.02f, 6, 0.9f, "s", PF_LOG),
            P("Timbre", "Tom", 0, 1, 0.55f), P("Ensemble", "Profundidade", 0, 1, 0.75f), P("Ensemble", "Velocidade", 0.2f, 2, 0.6f, "×"),
            P("Envelope", "Crescendo pela velocidade", 0, 1, 0.3f), P("Saída", "Volume", -30, 6, -8, "dB")};
        return ps;
    }
    std::vector<std::string> presets() const override { return {"Cordas clássicas", "Violinos etéreos", "Celos escuros", "Orquestra de papel"}; }
    void loadPreset(int i) override {
        static const std::vector<Preset> pr = {
            {"", {}}, {"", {{VIOLA, 0.3f}, {CELLO, 0}, {BASS, 0}, {TONE, 0.8f}, {ATT, 0.6f}}},
            {"", {{VIOLIN, 0}, {VIOLA, 0.3f}, {CELLO, 0.9f}, {BASS, 0.6f}, {TONE, 0.35f}}},
            {"", {{ENS, 1}, {ENSRATE, 1.4f}, {ATT, 0.05f}, {REL, 0.4f}}}};
        if (i < 0 || i >= (int)pr.size()) return;
        applyPreset(p, params(), pr[i]);
        presetIndex = i;
    }
    void prepare(double sr) override {
        sr_ = sr;
        for (auto& v : v_) v.active = false;
        for (auto& d : ens_) d.init((int)(sr * 0.03));
        hp_.set(Biquad::HP, sr, 70, 0.7, 0);
        formant_[0].set(Biquad::PEAK, sr, 450, 1.2, 3); formant_[1].set(Biquad::PEAK, sr, 2800, 1.5, 2);
        toneCache_ = -1;
    }
    void noteOn(int n, float vel) override {
        Voice* v = nullptr;
        for (auto& x : v_) if (!x.active) { v = &x; break; }
        if (!v) { v = &v_[0]; for (auto& x : v_) if (x.env.v < v->env.v) v = &x; }
        float att = p[ATT] * (1 + p[CRESC] * (1 - vel) * 3);
        v->env.setup(att, 0.1f, 1, p[REL], sr_);
        v->env.v = 0; v->env.on();
        v->active = true; v->held = true; v->note = n; v->vel = vel;
        for (auto& ph : v->ph) ph = rng_.uni();
        static const float oc[4] = {12, 0, 0, -12};
        for (int r = 0; r < 4; ++r) v->inc[r] = midiToHz(n + oc[r]) / (float)sr_;
    }
    void noteOff(int n) override { for (auto& v : v_) if (v.active && v.note == n && v.held) { v.held = false; if (!sus_) v.env.off(); } }
    void sustain(bool on) override { sus_ = on; if (!on) for (auto& v : v_) if (v.active && !v.held) v.env.off(); }
    void allNotesOff() override { for (auto& v : v_) if (v.active) { v.held = false; v.env.off(); } }
    void render(float* L, float* R, int n) override {
        if (toneCache_ != p[TONE]) { toneCache_ = p[TONE]; tone_.set(Biquad::LP, sr_, 1500 + p[TONE] * p[TONE] * 9000, 0.6, 0); }
        float vol = dbToLin(p[VOL]) * 1.6f;
        float reg[4] = {p[VIOLIN], p[VIOLA], p[CELLO], p[BASS]};
        float depth = p[ENS] * (float)sr_ * 0.0035f, rate = p[ENSRATE];
        const SinTab& st = sinTab();
        for (int i = 0; i < n; ++i) {
            float s = 0;
            for (auto& v : v_) {
                if (!v.active) continue;
                float e = v.env.next();
                if (v.env.st == Env::Idle) { v.active = false; continue; }
                float x = 0;
                for (int r = 0; r < 4; ++r) {
                    if (reg[r] <= 0) continue;
                    float inc = v.inc[r];
                    v.ph[r] += inc; if (v.ph[r] >= 1) v.ph[r] -= 1;
                    float w = r == 2 ? vaOsc(1, v.ph[r], inc, 0.3f) * 0.7f : vaOsc(0, v.ph[r], inc, 0.5f);   // celo: pulso mais escuro
                    x += w * reg[r];
                }
                s += x * e * (0.6f + 0.4f * v.vel);
            }
            s = tone_.proc(hp_.proc(s, 0), 0);
            s = formant_[1].proc(formant_[0].proc(s, 0), 0) * 0.25f;
            // ensemble: três linhas com LFO lento + rápido a 120°
            float yl = 0, yr = 0;
            e1_ += 0.63f * rate / (float)sr_; if (e1_ >= 1) e1_ -= 1;
            e2_ += 6.1f * rate / (float)sr_; if (e2_ >= 1) e2_ -= 1;
            for (int k = 0; k < 3; ++k) {
                float ph1 = e1_ + k / 3.f, ph2 = e2_ + k / 3.f;
                ph1 -= std::floor(ph1); ph2 -= std::floor(ph2);
                ens_[k].push(s);
                float d = (float)sr_ * 0.006f + depth * (0.5f + 0.4f * st(ph1) + 0.1f * st(ph2));
                float o = ens_[k].read(d);
                yl += o * (k == 0 ? 0.6f : (k == 1 ? 0.25f : 0.15f));
                yr += o * (k == 2 ? 0.6f : (k == 1 ? 0.25f : 0.15f));
            }
            float dry = 1 - p[ENS] * 0.7f;
            L[i] += (s * dry + yl * p[ENS]) * vol;
            R[i] += (s * dry + yr * p[ENS]) * vol;
        }
    }

private:
    struct Voice { bool active = false, held = false; int note = 0; float vel = 0, ph[4] = {}, inc[4] = {}; Env env; };
    Voice v_[NV];
    DelayLine ens_[3];
    Biquad hp_, tone_, formant_[2];
    float toneCache_ = -1, e1_ = 0, e2_ = 0.3f;
    double sr_ = 48000;
    bool sus_ = false;
    Rng rng_{77};
};

// ===========================================================================
// Granular: nuvens de grãos a partir de uma amostra (ou de uma fonte interna de vozes)
class GranularInstrument : public Instrument {
public:
    static constexpr int NV = 8, NG = 48;
    enum { POS, POSRND, SCAN, SIZE, DENS, PITCHRND, SPREAD, WINDOW, REVERSE, ROOT, AA, AD, AS, AR, CUT, VOL, COUNT };
    GranularInstrument() { initDefaults(); }
    std::string typeId() const override { return "granular"; }
    std::string name() const override { return "Granular"; }
    int sampleSlots() const override { return 1; }
    void setSlotSample(int, std::shared_ptr<Sample> s) override { sample_ = s; }
    std::shared_ptr<Sample> slotSample(int) const override { return sample_; }
    std::string slotName(int) const override { return "Fonte dos grãos"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            P("Fonte", "Posição", 0, 1, 0.3f), P("Fonte", "Aleatoriedade", 0, 1, 0.1f), P("Fonte", "Varredura", -1, 1, 0, "×"),
            P("Grãos", "Tamanho", 5, 500, 90, "ms", PF_LOG), P("Grãos", "Densidade", 2, 120, 30, "/s", PF_LOG),
            P("Grãos", "Variação de afinação", 0, 12, 0.1f, "st"), P("Grãos", "Espalhamento estéreo", 0, 1, 0.7f),
            P("Grãos", "Janela", 0, 2, 0, "", PF_INT, {"Hann (suave)", "Tukey (cheia)", "Percussiva"}), P("Grãos", "Reversos", 0, 1, 0),
            P("Fonte", "Nota de referência", 24, 96, 60, "", PF_INT),
            P("Envelope", "Ataque", 0.001f, 8, 0.5f, "s", PF_LOG), P("Envelope", "Decaimento", 0.01f, 8, 1, "s", PF_LOG),
            P("Envelope", "Sustentação", 0, 1, 0.9f), P("Envelope", "Liberação", 0.01f, 10, 2, "s", PF_LOG),
            P("Saída", "Corte", 200, 20000, 14000, "Hz", PF_LOG), P("Saída", "Volume", -30, 12, -4, "dB")};
        return ps;
    }
    std::vector<std::string> presets() const override { return {"Nuvem suave", "Textura congelada", "Chuva de grãos", "Coro granular", "Reverso etéreo"}; }
    void loadPreset(int i) override {
        static const std::vector<Preset> pr = {
            {"", {}},
            {"", {{SCAN, 0}, {POSRND, 0.02f}, {SIZE, 220}, {DENS, 60}, {AA, 1.5f}}},
            {"", {{SIZE, 15}, {DENS, 110}, {POSRND, 0.6f}, {PITCHRND, 5}, {WINDOW, 2}}},
            {"", {{SIZE, 140}, {DENS, 40}, {PITCHRND, 0.25f}, {SPREAD, 1}, {SCAN, 0.2f}}},
            {"", {{REVERSE, 0.8f}, {SIZE, 300}, {DENS, 18}, {AA, 2}, {AR, 4}}}};
        if (i < 0 || i >= (int)pr.size()) return;
        applyPreset(p, params(), pr[i]);
        presetIndex = i;
    }
    void prepare(double sr) override {
        sr_ = sr;
        for (auto& v : v_) v.active = false;
        if (!internal_) buildInternal();
        tone_.set(Biquad::LP, sr, p[CUT], 0.6, 0);
        cutCache_ = p[CUT];
    }
    void noteOn(int n, float vel) override {
        Voice* v = nullptr;
        for (auto& x : v_) if (!x.active) { v = &x; break; }
        if (!v) { v = &v_[0]; for (auto& x : v_) if (x.env.v < v->env.v) v = &x; }
        v->active = true; v->held = true; v->note = n; v->vel = vel; v->scan = 0; v->next = 0;
        for (auto& g : v->g) g.on = false;
        v->env.setup(p[AA], p[AD], p[AS], p[AR], sr_); v->env.v = 0; v->env.on();
    }
    void noteOff(int n) override { for (auto& v : v_) if (v.active && v.note == n && v.held) { v.held = false; if (!sus_) v.env.off(); } }
    void sustain(bool on) override { sus_ = on; if (!on) for (auto& v : v_) if (v.active && !v.held) v.env.off(); }
    void allNotesOff() override { for (auto& v : v_) if (v.active) { v.held = false; v.env.off(); } }
    void render(float* L, float* R, int n) override {
        const Sample* src = sample_ ? sample_.get() : internal_.get();
        if (!src || src->frames < 64) return;
        if (cutCache_ != p[CUT]) { cutCache_ = p[CUT]; tone_.set(Biquad::LP, sr_, p[CUT], 0.6, 0); }
        float vol = dbToLin(p[VOL]) * 4.f;
        double rateBase = (double)src->sampleRate / sr_;
        double interval = sr_ / p[DENS];
        int glen = std::max(16, (int)(p[SIZE] * 0.001 * sr_));
        int win = (int)p[WINDOW];
        for (int i = 0; i < n; ++i) {
            float ol = 0, orr = 0;
            for (auto& v : v_) {
                if (!v.active) continue;
                float e = v.env.next();
                if (v.env.st == Env::Idle) { v.active = false; continue; }
                v.scan += p[SCAN] * 0.05 / sr_;
                if (--v.next <= 0) {   // novo grão
                    v.next = interval * (0.7 + 0.6 * rng_.uni());
                    for (auto& g : v.g) if (!g.on) {
                        g.on = true; g.age = 0; g.len = glen;
                        double pos = p[POS] + v.scan + rng_.bi() * p[POSRND] * 0.5;
                        pos -= std::floor(pos);
                        g.pos = pos * (src->frames - 2);
                        float pr = rng_.bi() * p[PITCHRND];
                        g.rate = rateBase * std::pow(2.0, (v.note - p[ROOT] + pr) / 12.0);
                        if (rng_.uni() < p[REVERSE]) g.rate = -g.rate;
                        float pan = rng_.bi() * p[SPREAD];
                        float a = (pan + 1) * (float)PI / 4;
                        g.gl = std::cos(a); g.gr = std::sin(a);
                        break;
                    }
                }
                float gs = e * (0.4f + 0.6f * v.vel);
                for (auto& g : v.g) {
                    if (!g.on) continue;
                    float t = g.age / (float)g.len, w;
                    switch (win) {
                        case 1: w = t < 0.15f ? 0.5f - 0.5f * std::cos((float)PI * t / 0.15f) : (t > 0.85f ? 0.5f - 0.5f * std::cos((float)PI * (1 - t) / 0.15f) : 1.f); break;
                        case 2: w = std::min(1.f, t * 40.f) * std::exp(-t * 5.f); break;
                        default: w = 0.5f - 0.5f * std::cos((float)TWO_PI * t);
                    }
                    double rp = g.pos;
                    while (rp < 0) rp += src->frames - 1;
                    while (rp >= src->frames - 1) rp -= src->frames - 1;
                    float x = (hermiteAt(src->data.data(), src->frames, 2, 0, rp) + hermiteAt(src->data.data(), src->frames, 2, 1, rp)) * 0.5f;
                    ol += x * w * g.gl * gs; orr += x * w * g.gr * gs;
                    g.pos += g.rate;
                    if (++g.age >= g.len) g.on = false;
                }
            }
            float norm = 1.f / std::sqrt(std::max(1.f, p[DENS] * p[SIZE] * 0.001f));
            L[i] += tone_.proc(ol * norm, 0) * vol;
            R[i] += tone_.proc(orr * norm, 1) * vol;
        }
    }

private:
    void buildInternal() {   // fonte interna: 6 s de coro sintético (vogais mudando lentamente)
        auto s = std::make_shared<Sample>();
        s->sampleRate = (int)sr_;
        size_t N = (size_t)(sr_ * 6);
        s->frames = N;
        s->data.assign(N * 2, 0.f);
        Rng r(11);
        const float F[5][3] = {{800, 1150, 2900}, {500, 1700, 2500}, {300, 2200, 3000}, {450, 800, 2830}, {325, 700, 2530}};
        Biquad bp[2][3];
        float ph[6] = {};
        for (size_t i = 0; i < N; ++i) {
            if (i % 256 == 0) {
                float t = (float)i / N * 4.f;
                int a = std::min(3, (int)t); float k = t - a;
                for (int f = 0; f < 3; ++f) {
                    float fr = F[a][f] + (F[a + 1][f] - F[a][f]) * k;
                    bp[0][f].set(Biquad::BP, sr_, fr, 6, 0); bp[1][f].set(Biquad::BP, sr_, fr * 1.03, 6, 0);
                }
            }
            float src = 0;
            for (int k = 0; k < 6; ++k) {   // seis "cantores" levemente desafinados em Dó3
                ph[k] += (float)(130.81 * (1 + (k - 2.5) * 0.004) / sr_); if (ph[k] >= 1) ph[k] -= 1;
                src += 2 * ph[k] - 1;
            }
            src = src / 6 + r.bi() * 0.05f;
            for (int c = 0; c < 2; ++c) {
                float y = 0;
                for (int f = 0; f < 3; ++f) y += bp[c][f].proc(src, 0) * (f == 0 ? 1.f : (f == 1 ? 0.6f : 0.3f));
                s->data[i * 2 + c] = y * 1.5f;
            }
        }
        internal_ = s;
    }
    struct Grain { bool on = false; double pos = 0, rate = 1; int age = 0, len = 1; float gl = 0.7f, gr = 0.7f; };
    struct Voice { bool active = false, held = false; int note = 0; float vel = 0; double scan = 0, next = 0; Env env; Grain g[NG]; };
    Voice v_[NV];
    std::shared_ptr<Sample> sample_, internal_;
    Biquad tone_;
    float cutCache_ = -1;
    double sr_ = 48000;
    bool sus_ = false;
    Rng rng_{3};
};

// ===========================================================================
// Aditivo: até 64 parciais com forma espectral, formante, inarmonicidade e envelope de brilho
class AdditiveInstrument : public Instrument {
public:
    static constexpr int NV = 12, NPART = 64;
    enum { PARTS, TILT, ODDEVEN, STRETCH, FORMF, FORMW, FORMG, SPREAD, BRIGHTENV, HIDELAY, AA, AD, AS, AR, VELS, VOL, COUNT };
    AdditiveInstrument() { initDefaults(); }
    std::string typeId() const override { return "additive"; }
    std::string name() const override { return "Aditivo"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            P("Espectro", "Parciais", 1, 64, 32, "", PF_INT), P("Espectro", "Inclinação", -12, 3, -6, "dB/oit"),
            P("Espectro", "Pares ↔ ímpares", -1, 1, 0), P("Espectro", "Inarmonicidade", -0.05f, 0.05f, 0),
            P("Formante", "Frequência", 200, 8000, 1500, "Hz", PF_LOG), P("Formante", "Largura", 0.1f, 3, 0.8f, "oit"),
            P("Formante", "Ganho", -24, 24, 0, "dB"), P("Imagem", "Espalhamento estéreo", 0, 1, 0.5f),
            P("Movimento", "Envelope de brilho", 0, 1, 0.4f), P("Movimento", "Atraso dos agudos", 0, 1, 0.2f),
            P("Envelope", "Ataque", 0.001f, 5, 0.01f, "s", PF_LOG), P("Envelope", "Decaimento", 0.01f, 8, 1.2f, "s", PF_LOG),
            P("Envelope", "Sustentação", 0, 1, 0.6f), P("Envelope", "Liberação", 0.01f, 8, 0.6f, "s", PF_LOG),
            P("Saída", "Sensib. velocidade", 0, 1, 0.6f), P("Saída", "Volume", -30, 6, -6, "dB")};
        return ps;
    }
    std::vector<std::string> presets() const override { return {"Órgão de tubos", "Clarinete aditivo", "Sino de vidro", "Pad vocal", "Serra perfeita"}; }
    void loadPreset(int i) override {
        static const std::vector<Preset> pr = {
            {"", {{TILT, -4}, {PARTS, 24}, {BRIGHTENV, 0}, {AA, 0.05f}, {AS, 1}}},
            {"", {{ODDEVEN, 1}, {TILT, -5}, {FORMF, 1400}, {FORMG, 6}, {AA, 0.04f}, {AS, 0.9f}}},
            {"", {{STRETCH, 0.035f}, {TILT, -3}, {AS, 0}, {AD, 4}, {AR, 4}, {HIDELAY, 0}}},
            {"", {{FORMF, 700}, {FORMG, 12}, {FORMW, 0.6f}, {AA, 0.8f}, {AR, 2}, {SPREAD, 1}}},
            {"", {{TILT, -6.02f}, {PARTS, 64}, {BRIGHTENV, 0}, {SPREAD, 0}}}};
        if (i < 0 || i >= (int)pr.size()) return;
        applyPreset(p, params(), pr[i]);
        presetIndex = i;
    }
    void prepare(double sr) override { sr_ = sr; for (auto& v : v_) v.active = false; }
    void noteOn(int n, float vel) override {
        Voice* v = nullptr;
        for (auto& x : v_) if (!x.active) { v = &x; break; }
        if (!v) { v = &v_[0]; for (auto& x : v_) if (x.env.v < v->env.v) v = &x; }
        v->active = true; v->held = true; v->note = n; v->vel = vel; v->t = 0;
        v->env.setup(p[AA], p[AD], p[AS], p[AR], sr_); v->env.v = 0; v->env.on();
        double f0 = midiToHz((float)n);
        int np = (int)p[PARTS];
        v->np = 0;
        for (int k = 1; k <= np; ++k) {
            double fk = f0 * k * (1 + p[STRETCH] * (k - 1));
            if (fk <= 0 || fk > sr_ * 0.45) break;
            Part& q = v->part[v->np++];
            double tilt = std::pow(10.0, p[TILT] * std::log2((double)k) / 20.0);
            double oe = (k % 2 == 1) ? (1 + std::max(0.f, p[ODDEVEN])) : (1 + std::max(0.f, -p[ODDEVEN]));
            if (k > 1) oe *= (k % 2 == 1) ? (1 - std::max(0.f, -p[ODDEVEN])) : (1 - std::max(0.f, p[ODDEVEN]));
            double oct = std::log2(fk / p[FORMF]) / p[FORMW];
            double form = std::pow(10.0, p[FORMG] * std::exp(-oct * oct) / 20.0);
            q.amp = (float)(tilt * oe * form);
            double w = TWO_PI * fk / sr_;
            q.c = (float)std::cos(w); q.s = (float)std::sin(w);
            float ph = (float)(rng_.uni() * TWO_PI);
            q.re = std::cos(ph); q.im = std::sin(ph);
            q.pan = (k == 1) ? 0.f : ((k % 2) ? 1.f : -1.f) * p[SPREAD] * std::min(1.f, k / 6.f);
            q.delay = (float)(p[HIDELAY] * 0.25 * std::log2((double)k + 1) * sr_);
            q.g = 0; q.ginc = 0;
        }
        // normaliza a soma de amplitudes
        float sum = 0; for (int k = 0; k < v->np; ++k) sum += v->part[k].amp * v->part[k].amp;
        v->norm = sum > 0 ? 0.5f / std::sqrt(sum) : 0.f;
    }
    void noteOff(int n) override { for (auto& v : v_) if (v.active && v.note == n && v.held) { v.held = false; if (!sus_) v.env.off(); } }
    void sustain(bool on) override { sus_ = on; if (!on) for (auto& v : v_) if (v.active && !v.held) v.env.off(); }
    void allNotesOff() override { for (auto& v : v_) if (v.active) { v.held = false; v.env.off(); } }
    void render(float* L, float* R, int n) override {
        float vol = dbToLin(p[VOL]) * 0.6f;
        float benv = p[BRIGHTENV];
        for (auto& v : v_) {
            if (!v.active) continue;
            float vg = ((1 - p[VELS]) + p[VELS] * v.vel) * v.norm * vol;
            for (int i = 0; i < n; ++i) {
                float e = v.env.next();
                if (v.env.st == Env::Idle) { v.active = false; break; }
                // envelope de brilho: os agudos acompanham o envelope com mais força
                if ((v.t & 31) == 0) {   // ganhos de brilho na taxa de controle
                    float bright = std::max(1e-4f, 1 - benv + benv * e);
                    float lb = std::log(bright);
                    for (int k = 0; k < v.np; ++k) {
                        Part& q = v.part[k];
                        float tgt = q.amp * (k == 0 ? 1.f : std::exp(lb * (0.3f + k * 0.05f)));
                        q.ginc = (tgt - q.g) / 32.f;
                    }
                }
                float sl = 0, sr = 0;
                for (int k = 0; k < v.np; ++k) {
                    Part& q = v.part[k];
                    float re = q.re * q.c - q.im * q.s, im = q.re * q.s + q.im * q.c;
                    q.re = re; q.im = im;
                    q.g += q.ginc;
                    if (v.t < q.delay) continue;
                    float a = q.g;
                    float x = im * a;
                    sl += x * (1 - q.pan) * 0.5f; sr += x * (1 + q.pan) * 0.5f;
                }
                if ((v.t & 511) == 0)
                    for (int k = 0; k < v.np; ++k) { Part& q = v.part[k]; float m = 1.f / std::sqrt(q.re * q.re + q.im * q.im); q.re *= m; q.im *= m; }
                ++v.t;
                L[i] += sl * e * vg * 2; R[i] += sr * e * vg * 2;
            }
        }
    }

private:
    struct Part { float amp, c, s, re, im, pan, delay, g = 0, ginc = 0; };
    struct Voice { bool active = false, held = false; int note = 0, np = 0; unsigned t = 0; float vel = 0, norm = 1; Env env; Part part[NPART]; };
    Voice v_[NV];
    double sr_ = 48000;
    bool sus_ = false;
    Rng rng_{12};
};

// ===========================================================================
void appendProInstruments(std::vector<InstrumentDesc>& v) {
    v.push_back({"organ", "Órgão de Rodas Fônicas"});
    v.push_back({"epiano", "Piano Elétrico"});
    v.push_back({"wavetable", "Tabelas de Onda (sintetizador)"});
    v.push_back({"modeled", "Modelagem Física (cordas, madeiras, sinos)"});
    v.push_back({"vocoder", "Vocoder"});
    v.push_back({"piano", "Piano de Cauda (modelado)"});
    v.push_back({"fm", "Sintetizador FM (6 operadores)"});
    v.push_back({"analog", "Analógico (filtro ladder)"});
    v.push_back({"strings", "Conjunto de Cordas"});
    v.push_back({"granular", "Granular"});
    v.push_back({"additive", "Aditivo (64 parciais)"});
}

std::unique_ptr<Instrument> createProInstrument(const std::string& id) {
    if (id == "organ") return std::unique_ptr<Instrument>(new OrganInstrument);
    if (id == "epiano") return std::unique_ptr<Instrument>(new EPianoInstrument);
    if (id == "wavetable") return std::unique_ptr<Instrument>(new WavetableInstrument);
    if (id == "modeled") return std::unique_ptr<Instrument>(new ModeledInstrument);
    if (id == "vocoder") return std::unique_ptr<Instrument>(new VocoderInstrument);
    if (id == "piano") return std::unique_ptr<Instrument>(new PianoInstrument);
    if (id == "fm") return std::unique_ptr<Instrument>(new FmInstrument);
    if (id == "analog") return std::unique_ptr<Instrument>(new AnalogInstrument);
    if (id == "strings") return std::unique_ptr<Instrument>(new StringEnsembleInstrument);
    if (id == "granular") return std::unique_ptr<Instrument>(new GranularInstrument);
    if (id == "additive") return std::unique_ptr<Instrument>(new AdditiveInstrument);
    return nullptr;
}

}  // namespace sn
