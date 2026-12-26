// Sinusoïdale 1.4 — efeitos: reverb FDN de alta densidade, compressor vintage (óptico/FET/VCA),
// saturação de fita, modelador de transientes, deslocador de frequência, dobrador (ADT),
// utilitário de canais, panorama binaural e crossfeed para fones.
#include <cstring>
#include "dsp.h"
#include "spatial.h"

namespace sn {

namespace {
ParamInfo PG(const char* g, const char* n, float mn, float mx, float d, const char* u = "", int f = PF_NONE, std::vector<std::string> ch = {}) {
    ParamInfo p;
    p.group = g; p.name = n; p.min = mn; p.max = mx; p.def = d; p.unit = u; p.flags = f; p.choices = std::move(ch);
    if (!p.choices.empty()) { p.min = 0; p.max = (float)p.choices.size() - 1; p.flags |= PF_INT; }
    return p;
}
inline float coefMs(float ms, double sr) { return (float)std::exp(-1.0 / (std::max(0.01f, ms) * 0.001 * sr)); }
inline float fastTanh(float x) {
    x = clampv(x, -4.5f, 4.5f);
    float x2 = x * x;
    return x * (27.f + x2) / (27.f + 9.f * x2);
}
// atraso com leitura cúbica (Hermite), usado onde a modulação precisa ser limpa
struct CubicDelay {
    std::vector<float> b;
    int w = 0, mask = 0;
    void init(int n) { int s = 4; while (s < n + 4) s <<= 1; b.assign(s, 0.f); mask = s - 1; w = 0; }
    void clear() { std::fill(b.begin(), b.end(), 0.f); }
    inline void push(float x) { b[w] = x; w = (w + 1) & mask; }
    inline float read(float d) const {
        float rp = (float)w - d;
        int i = (int)std::floor(rp);
        float f = rp - i;
        float y0 = b[(i - 1) & mask], y1 = b[i & mask], y2 = b[(i + 1) & mask], y3 = b[(i + 2) & mask];
        float c1 = 0.5f * (y2 - y0), c2 = y0 - 2.5f * y1 + 2 * y2 - 0.5f * y3, c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
        return ((c3 * f + c2) * f + c1) * f + y1;
    }
};
}  // namespace

// ===========================================================================
// Reverb de alta densidade: FDN de 16 linhas (Hadamard), decaimento em duas bandas,
// modulação suave das linhas, difusores de entrada e reflexões iniciais estéreo.
class FdnReverbEffect : public Effect {
public:
    static constexpr int N = 16;
    enum { PRE, SIZE, DECAY, DAMP, LOWMUL, DIFF, EARLY, MOD, WIDTH, FREEZE, LOCUT, HICUT, DRY, WET, COUNT };
    std::string typeId() const override { return "fdnverb"; }
    std::string name() const override { return "Reverb de Alta Densidade"; }
    bool groupedParams() const override { return true; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            PG("Espaço", "Pré-atraso", 0, 250, 15, "ms"), PG("Espaço", "Tamanho", 0.3f, 2.5f, 1, "×", PF_LOG),
            PG("Espaço", "Decaimento", 0.2f, 30, 2.4f, "s", PF_LOG), PG("Espaço", "Amortecimento", 1000, 20000, 6500, "Hz", PF_LOG),
            PG("Espaço", "Graves ×", 0.5f, 2.5f, 1.2f, "×"), PG("Espaço", "Difusão", 0, 1, 0.75f),
            PG("Espaço", "Reflexões iniciais", 0, 1, 0.4f), PG("Espaço", "Modulação", 0, 1, 0.35f),
            PG("Saída", "Largura", 0, 1.5f, 1), PG("Saída", "Congelar", 0, 1, 0, "", PF_TOGGLE | PF_INT),
            PG("Saída", "Corte graves", 20, 1000, 90, "Hz", PF_LOG), PG("Saída", "Corte agudos", 1000, 20000, 14000, "Hz", PF_LOG),
            PG("Saída", "Seco", 0, 1, 1), PG("Saída", "Molhado", 0, 1, 0.3f)};
        return ps;
    }
    void prepare(double sr, int mb) override {
        Effect::prepare(sr, mb);
        for (auto& d : line_) d.init((int)(sr * 0.25 * 2.6) + 64);
        for (int c = 0; c < 2; ++c) for (auto& d : diff_[c]) d.init((int)(sr * 0.03));
        pre_.init((int)(sr * 0.4));
        cache_.clear();
        reset();
    }
    void reset() override {
        for (auto& d : line_) d.clear();
        for (int c = 0; c < 2; ++c) for (auto& d : diff_[c]) d.clear();
        pre_.clear();
        for (int i = 0; i < N; ++i) { lp_[i] = 0; lo_[i] = 0; modPh_[i] = i / (float)N; }
        lc_.reset(); hc_.reset();
    }
    void update() {
        if (cache_ == p) return;
        cache_ = p;
        static const float base[N] = {29.7f, 37.1f, 41.1f, 43.7f, 47.3f, 53.1f, 59.3f, 61.7f, 67.1f, 71.3f, 73.9f, 79.7f, 83.1f, 89.3f, 97.1f, 101.9f};
        double T = p[DECAY], Tl = p[DECAY] * p[LOWMUL];
        for (int i = 0; i < N; ++i) {
            len_[i] = (float)(base[i] * 0.001 * p[SIZE] * sr_);
            g_[i] = (float)std::pow(10.0, -3.0 * len_[i] / (T * sr_));
            gl_[i] = (float)std::pow(10.0, -3.0 * len_[i] / (Tl * sr_));
            // absorção dos agudos: passa-baixas de 1ª ordem na volta (mais forte em linhas longas)
            double fc = p[DAMP] * std::pow(0.5, len_[i] / (sr_ * 0.1));
            dampC_[i] = (float)std::exp(-TWO_PI * std::max(400.0, fc) / sr_);
            modRate_[i] = 0.17f + 0.071f * i;
        }
        static const float dms[4] = {4.7f, 3.6f, 12.7f, 9.3f};
        for (int k = 0; k < 4; ++k) diffLen_[k] = dms[k] * 0.001f * (float)sr_ * (0.6f + 0.4f * (float)p[SIZE]);
        lowC_ = (float)std::exp(-TWO_PI * 250.0 / sr_);
        lc_.set(Biquad::HP, sr_, p[LOCUT], 0.7, 0);
        hc_.set(Biquad::LP, sr_, p[HICUT], 0.7, 0);
    }
    void process(float* L, float* R, int n, const ProcessContext&) override {
        update();
        bool freeze = p[FREEZE] > 0.5f;
        float dif = p[DIFF] * 0.72f, early = p[EARLY], width = p[WIDTH], dry = p[DRY], wet = p[WET];
        float modDepth = p[MOD] * (float)sr_ * 0.0006f;
        float preD = std::max(1.f, p[PRE] * 0.001f * (float)sr_);
        static const float erT[2][6] = {{5.3f, 9.7f, 14.1f, 19.3f, 26.9f, 33.1f}, {6.1f, 11.3f, 15.7f, 21.1f, 28.3f, 35.9f}};
        static const float erG[6] = {0.8f, 0.65f, -0.55f, 0.45f, -0.35f, 0.28f};
        for (int i = 0; i < n; ++i) {
            pre_.push((L[i] + R[i]) * 0.5f);
            float pd = pre_.read(preD);
            // estéreo de entrada preservado (lado leve)
            float inL = pd + (L[i] - R[i]) * 0.25f, inR = pd - (L[i] - R[i]) * 0.25f;
            if (freeze) { inL = inR = 0; }
            // difusores em série
            float x[2] = {inL, inR};
            for (int c = 0; c < 2; ++c)
                for (int k = 0; k < 4; ++k) {
                    float d = diff_[c][k].read(diffLen_[k] * (c ? 1.07f : 1.f));
                    float y = -dif * x[c] + d;
                    diff_[c][k].push(x[c] + dif * y);
                    x[c] = y;
                }
            // leitura das linhas (moduladas)
            float o[N];
            for (int k = 0; k < N; ++k) {
                modPh_[k] += modRate_[k] / (float)sr_;
                if (modPh_[k] >= 1) modPh_[k] -= 1;
                float m = modDepth * (0.5f + 0.5f * std::sin((float)TWO_PI * modPh_[k]));
                o[k] = line_[k].read(len_[k] + m + 2);
            }
            // matriz de Hadamard 16×16 (transformada rápida), normalizada
            float h[N];
            std::memcpy(h, o, sizeof h);
            for (int len = 1; len < N; len <<= 1)
                for (int a = 0; a < N; a += len << 1)
                    for (int b = a; b < a + len; ++b) { float u = h[b], v = h[b + len]; h[b] = u + v; h[b + len] = u - v; }
            for (int k = 0; k < N; ++k) {
                float v = h[k] * 0.25f;
                // absorção em duas bandas: graves com tempo próprio, agudos amortecidos
                lp_[k] = v + (lp_[k] - v) * dampC_[k];
                lo_[k] = lp_[k] + (lo_[k] - lp_[k]) * lowC_;
                float hi = lp_[k] - lo_[k];
                float y = freeze ? v : (lo_[k] * gl_[k] + hi * g_[k]);
                y += (k & 1) ? x[1] * ((k & 2) ? 0.5f : -0.5f) : x[0] * ((k & 2) ? -0.5f : 0.5f);
                line_[k].push(y);
            }
            float wl = 0, wr = 0;
            for (int k = 0; k < N; k += 2) { wl += o[k] * ((k & 4) ? -1.f : 1.f); wr += o[k + 1] * ((k & 4) ? 1.f : -1.f); }
            wl *= 0.3f; wr *= 0.3f;
            // reflexões iniciais
            if (early > 0)
                for (int t = 0; t < 6; ++t) {
                    wl += pre_.read(preD + erT[0][t] * 0.001f * (float)sr_ * (float)p[SIZE]) * erG[t] * early * 0.5f;
                    wr += pre_.read(preD + erT[1][t] * 0.001f * (float)sr_ * (float)p[SIZE]) * erG[t] * early * 0.5f;
                }
            wl = hc_.proc(lc_.proc(wl, 0), 0);
            wr = hc_.proc(lc_.proc(wr, 1), 1);
            float mid = (wl + wr) * 0.5f, side = (wl - wr) * 0.5f * width;
            L[i] = L[i] * dry + (mid + side) * wet;
            R[i] = R[i] * dry + (mid - side) * wet;
        }
    }

private:
    CubicDelay line_[N], diff_[2][4], pre_;
    float len_[N] = {}, g_[N] = {}, gl_[N] = {}, dampC_[N] = {}, lp_[N] = {}, lo_[N] = {}, modPh_[N] = {}, modRate_[N] = {}, diffLen_[4] = {}, lowC_ = 0;
    Biquad lc_, hc_;
    std::vector<float> cache_;
};

// ===========================================================================
// Compressor vintage: óptico (liberação dependente do programa), FET (rápido, colorido)
// e VCA de barramento (limpo, com filtro no detector). Mistura paralela e entrada lateral.
class VintageCompEffect : public Effect {
public:
    enum { MODEL, THRESH, RATIO, ATT, REL, AUTOREL, SCHP, COLOR, OUT, MIX, COUNT };
    std::string typeId() const override { return "compvintage"; }
    std::string name() const override { return "Compressor Vintage"; }
    bool usesSidechain() const override { return true; }
    bool showsGainReduction() const override { return true; }
    bool groupedParams() const override { return true; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            PG("Modelo", "Circuito", 0, 2, 2, "", PF_INT, {"Óptico (suave)", "FET (rápido e agressivo)", "VCA de barramento (cola a mixagem)"}),
            PG("Dinâmica", "Limiar / redução", -50, 0, -18, "dB"),
            PG("Dinâmica", "Razão", 0, 4, 1, "", PF_INT, {"2:1", "4:1", "8:1", "12:1", "20:1 (todos os botões)"}),
            PG("Dinâmica", "Ataque", 0.02f, 30, 3, "ms", PF_LOG), PG("Dinâmica", "Liberação", 30, 1500, 200, "ms", PF_LOG),
            PG("Dinâmica", "Liberação automática", 0, 1, 1, "", PF_TOGGLE | PF_INT),
            PG("Detector", "Filtro passa-altas", 0, 3, 1, "", PF_INT, {"Desligado", "60 Hz", "90 Hz", "150 Hz"}),
            PG("Saída", "Cor (saturação)", 0, 1, 0.3f), PG("Saída", "Ganho", -12, 24, 4, "dB"), PG("Saída", "Mistura (paralela)", 0, 1, 1)};
        return ps;
    }
    void reset() override { env_ = 0; slow_ = 0; rms_ = 0; hp_.reset(); dcX_[0] = dcX_[1] = dcY_[0] = dcY_[1] = 0; }
    void process(float* L, float* R, int n, const ProcessContext& ctx) override {
        int model = (int)p[MODEL];
        static const float hpf[4] = {0, 60, 90, 150};
        int hpi = (int)p[SCHP];
        if (hpCache_ != hpi) { hpCache_ = hpi; if (hpi) hp_.set(Biquad::HP, sr_, hpf[hpi], 0.7, 0); }
        static const float ratios[5] = {2, 4, 8, 12, 20};
        float ratio = model == 0 ? 3.f : ratios[clampv((int)p[RATIO], 0, 4)];
        float th = p[THRESH];
        float att = model == 0 ? 10.f : (model == 1 ? std::min(p[ATT], 0.8f) : p[ATT]);
        float ca = coefMs(att, sr_);
        float relMs = p[REL];
        float out = dbToLin(p[OUT]), mix = p[MIX], color = p[COLOR];
        bool allButtons = model == 1 && (int)p[RATIO] == 4;
        float rmsC = coefMs(8.f, sr_);
        const float dcR = 1.f - (float)(TWO_PI * 5.0 / sr_);
        float maxGr = 0;
        for (int i = 0; i < n; ++i) {
            float sl = ctx.scL ? ctx.scL[i] : L[i], sr2 = ctx.scR ? ctx.scR[i] : R[i];
            if (hpi) { sl = hp_.proc(sl, 0); sr2 = hp_.proc(sr2, 1); }
            // VCA e óptico: detector RMS (~8 ms), que não segue cada ciclo dos graves; FET: pico rápido
            float pk = std::max(std::fabs(sl), std::fabs(sr2));
            float lvl;
            if (model == 1) lvl = linToDb(pk);
            else {
                rms_ = rms_ * rmsC + (sl * sl + sr2 * sr2) * 0.5f * (1 - rmsC);
                lvl = 10.f * std::log10(rms_ * 2.f + 1e-12f);   // +3 dB: mesma escala do pico de um seno
            }
            float over = lvl - th, knee = model == 2 ? 4.f : (model == 0 ? 10.f : 2.f), red = 0;
            if (std::fabs(over) < knee / 2) { float t = over + knee / 2; red = (1 - 1 / ratio) * t * t / (2 * knee); }
            else if (over > 0) red = (1 - 1 / ratio) * over;
            if (model == 0) {
                // célula óptica: liberação rápida no início e lenta conforme o tempo comprimido
                slow_ = red > 0.5f ? std::min(1.f, slow_ + 1.f / (float)sr_) : std::max(0.f, slow_ - 0.3f / (float)sr_);
                float rel = 60.f + slow_ * 1500.f;
                float cr = coefMs(rel, sr_);
                env_ = red > env_ ? ca * env_ + (1 - ca) * red : cr * env_ + (1 - cr) * red;
            } else {
                float rel = relMs;
                if (p[AUTOREL] > 0.5f) rel = relMs * (0.4f + std::min(1.f, env_ / 10.f) * 1.6f);   // mais reduções, mais lenta
                float cr = coefMs(rel, sr_);
                env_ = red > env_ ? ca * env_ + (1 - ca) * red : cr * env_ + (1 - cr) * red;
            }
            float grDb = env_ * (allButtons ? 1.25f : 1.f);
            float g = dbToLin(-grDb);
            maxGr = std::max(maxGr, grDb);
            for (int c = 0; c < 2; ++c) {
                float& x = c ? R[i] : L[i];
                float y = x * g;
                if (color > 0) {   // coloração: FET mais ímpar, óptico/VCA mais suave
                    float drive = 1 + color * (model == 1 ? 3.f : 1.5f) + (allButtons ? 1.5f : 0.f);
                    y = fastTanh(y * drive) / fastTanh(drive);
                }
                float o = (x * (1 - mix) + y * mix) * out;
                float d = o - dcX_[c] + dcR * dcY_[c];   // bloqueio de DC
                dcX_[c] = o; dcY_[c] = d;
                x = d;
            }
        }
        gr_ = maxGr;
    }
    float gainReductionDb() const override { return gr_; }

private:
    float env_ = 0, slow_ = 0, gr_ = 0, rms_ = 0, dcX_[2] = {}, dcY_[2] = {};
    int hpCache_ = -1;
    Biquad hp_;
};

// ===========================================================================
// Saturação de fita: pré/de-ênfase, curva com memória (histerese aproximada), "head bump",
// perda de agudos pela velocidade, wow/flutter e chiado. Não linearidade a 2×.
class TapeSatEffect : public Effect {
public:
    enum { DRIVE, BIAS, SPEED, WOW, HISS, OUT, MIX, COUNT };
    std::string typeId() const override { return "tape"; }
    std::string name() const override { return "Saturação de Fita"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            PG("", "Saturação", 0, 24, 8, "dB"), PG("", "Bias", -1, 1, 0), PG("", "Velocidade", 0, 2, 1, "", PF_INT, {"19 cm/s (7,5 ips)", "38 cm/s (15 ips)", "76 cm/s (30 ips)"}),
            PG("", "Wow/flutter", 0, 1, 0.15f), PG("", "Chiado", 0, 1, 0.05f), PG("", "Saída", -24, 12, -3, "dB"), PG("", "Mistura", 0, 1, 1)};
        return ps;
    }
    void prepare(double sr, int mb) override {
        Effect::prepare(sr, mb);
        os_.prepare(2);
        lat_ = (int)os_.latency();
        for (auto& d : dl_) d.init((int)(sr * 0.02));
        for (auto& d : dry_) d.assign(lat_ + (int)(sr * 0.004) + 2, 0.f);
        spd_ = -1;
    }
    int latency() const override { return lat_ + (int)(sr_ * 0.004); }
    void reset() override { os_.reset(); for (auto& d : dl_) d.clear(); for (auto& b : pre_) b.reset(); for (auto& b : post_) b.reset(); h_[0] = h_[1] = 0; }
    void process(float* L, float* R, int n, const ProcessContext&) override {
        int spd = (int)p[SPEED];
        if (spd != spd_) {
            spd_ = spd;
            static const float bump[3] = {55, 85, 120}, hf[3] = {12000, 18000, 22000};
            pre_[0].set(Biquad::HIGHSHELF, sr_ * 2, 3000, 0.7, 6);      // pré-ênfase
            post_[0].set(Biquad::HIGHSHELF, sr_, 3000, 0.7, -6);        // de-ênfase
            post_[1].set(Biquad::PEAK, sr_, bump[spd], 1.2, 2.5);        // head bump
            post_[2].set(Biquad::LP, sr_, std::min((double)hf[spd], sr_ * 0.45), 0.6, 0);
            post_[3].set(Biquad::HP, sr_, 22, 0.7, 0);
        }
        float drive = dbToLin(p[DRIVE]), bias = p[BIAS] * 0.25f, out = dbToLin(p[OUT]), mix = p[MIX];
        float wowD = p[WOW] * (float)sr_ * 0.0012f;
        float hiss = p[HISS] * 0.003f;
        int base = (int)(sr_ * 0.004);
        int dn = (int)dry_[0].size();
        for (int i = 0; i < n; ++i) {
            wph_ += 0.7f / (float)sr_; if (wph_ >= 1) wph_ -= 1;
            fph_ += 9.3f / (float)sr_; if (fph_ >= 1) fph_ -= 1;
            float mod = wowD * std::sin((float)TWO_PI * wph_) + wowD * 0.15f * std::sin((float)TWO_PI * fph_);
            for (int c = 0; c < 2; ++c) {
                float& x = c ? R[i] : L[i];
                float in = x;
                float up[2];
                os_.up(x, c, up);
                for (int k = 0; k < 2; ++k) {
                    float v = pre_[0].proc(up[k], c) * drive;
                    // histerese simplificada: o estado magnético "atrasa" a resposta
                    float y = fastTanh(v + bias - h_[c] * 0.25f) - fastTanh(bias);
                    h_[c] = h_[c] + (y - h_[c]) * 0.35f;
                    up[k] = y / std::max(1.f, std::sqrt(drive));
                }
                float y = os_.down(up, c);
                for (auto& b : post_) y = b.proc(y, c);
                dl_[c].push(y);
                y = dl_[c].read((float)base + mod + 1);
                y += rng_.bi() * hiss;
                float dv = dry_[c][dpos_];
                dry_[c][dpos_] = in;
                x = (dv * (1 - mix) + y * mix) * out;
            }
            if (++dpos_ >= dn) dpos_ = 0;
        }
    }

private:
    Oversampler os_;
    Biquad pre_[1], post_[4];
    DelayLine dl_[2];
    std::vector<float> dry_[2];
    int lat_ = 31, dpos_ = 0, spd_ = -1;
    float h_[2] = {}, wph_ = 0, fph_ = 0;
    Rng rng_{91};
};

// ===========================================================================
// Modelador de transientes: realça ou suaviza ataques e sustentação, independente do nível
class TransientEffect : public Effect {
public:
    std::string typeId() const override { return "transient"; }
    std::string name() const override { return "Modelador de Transientes"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            PG("", "Ataque", -100, 100, 30, "%"), PG("", "Sustentação", -100, 100, 0, "%"),
            PG("", "Velocidade", 0, 1, 0.5f), PG("", "Saída", -12, 12, 0, "dB")};
        return ps;
    }
    void reset() override { fast_ = slow_ = 0; }
    void process(float* L, float* R, int n, const ProcessContext&) override {
        float spd = p[2];
        float fa = coefMs(0.3f + (1 - spd) * 2, sr_), fr = coefMs(15 + (1 - spd) * 40, sr_);
        float sa = coefMs(20 + (1 - spd) * 40, sr_), sr2 = coefMs(150 + (1 - spd) * 300, sr_);
        float atk = p[0] / 100.f, sus = p[1] / 100.f, out = dbToLin(p[3]);
        for (int i = 0; i < n; ++i) {
            float x = std::max(std::fabs(L[i]), std::fabs(R[i])) + 1e-9f;
            fast_ = x > fast_ ? fa * fast_ + (1 - fa) * x : fr * fast_ + (1 - fr) * x;
            slow_ = x > slow_ ? sa * slow_ + (1 - sa) * x : sr2 * slow_ + (1 - sr2) * x;
            float d = linToDb(fast_ + 1e-9f) - linToDb(slow_ + 1e-9f);
            float gdb = (d > 0 ? atk * d * 1.5f : sus * -d * 1.2f);
            float g = dbToLin(clampv(gdb, -24.f, 18.f)) * out;
            L[i] *= g; R[i] *= g;
        }
    }

private:
    float fast_ = 0, slow_ = 0;
};

// ===========================================================================
// Deslocador de frequência (Hilbert por passa-tudo) e modulador em anel
class FreqShiftEffect : public Effect {
public:
    enum { MODE, FREQ, STEREO, LFOR, LFOD, FB, MIX, COUNT };
    std::string typeId() const override { return "freqshift"; }
    std::string name() const override { return "Deslocador de Frequência / Anel"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            PG("", "Modo", 0, 2, 0, "", PF_INT, {"Deslocar para cima", "Deslocar para baixo", "Modulação em anel"}),
            PG("", "Frequência", 0.1f, 5000, 40, "Hz", PF_LOG), PG("", "Estéreo (L↑ R↓)", 0, 1, 0, "", PF_TOGGLE | PF_INT),
            PG("", "LFO taxa", 0.01f, 10, 0.3f, "Hz", PF_LOG), PG("", "LFO profund.", 0, 1, 0),
            PG("", "Realimentação", 0, 0.9f, 0), PG("", "Mistura", 0, 1, 1)};
        return ps;
    }
    void reset() override { std::memset(st_, 0, sizeof st_); fb_[0] = fb_[1] = 0; }
    void process(float* L, float* R, int n, const ProcessContext&) override {
        static const double ca[4] = {0.6923878, 0.9360654322959, 0.9882295226860, 0.9987488452737};
        static const double cb[4] = {0.4021921162426, 0.8561710882420, 0.9722909545651, 0.9952884791278};
        int mode = (int)p[MODE];
        bool stereo = p[STEREO] > 0.5f;
        float mix = p[MIX], fbk = p[FB];
        for (int i = 0; i < n; ++i) {
            lph_ += p[LFOR] / (float)sr_; if (lph_ >= 1) lph_ -= 1;
            float f = p[FREQ] * std::pow(2.f, std::sin((float)TWO_PI * lph_) * p[LFOD] * 2);
            ph_ += f / (float)sr_; if (ph_ >= 1) ph_ -= 1;
            float co = std::cos((float)TWO_PI * ph_), si = std::sin((float)TWO_PI * ph_);
            for (int c = 0; c < 2; ++c) {
                float& x = c ? R[i] : L[i];
                float in = x + fb_[c] * fbk;
                float y;
                if (mode == 2) y = in * si;
                else {
                    // duas cadeias de passa-tudo com 90° de diferença de fase (Niemitalo)
                    float a = in, b = in;
                    for (int k = 0; k < 4; ++k) {
                        float* s = st_[c][0][k];
                        float a2 = (float)(ca[k] * ca[k]);
                        float y0 = a2 * (a + s[2]) - s[0];
                        s[0] = s[1]; s[1] = a; s[2] = s[3]; s[3] = y0;
                        a = y0;
                    }
                    for (int k = 0; k < 4; ++k) {
                        float* s = st_[c][1][k];
                        float a2 = (float)(cb[k] * cb[k]);
                        float y0 = a2 * (b + s[2]) - s[0];
                        s[0] = s[1]; s[1] = b; s[2] = s[3]; s[3] = y0;
                        b = y0;
                    }
                    // o ramo A atrasado de uma amostra fica 90° atrás do ramo B (sinal analítico)
                    float re = b, im = bd_[c];
                    bd_[c] = a;
                    bool up = mode == 0;
                    if (stereo && c == 1) up = !up;
                    y = up ? re * co - im * si : re * co + im * si;
                }
                fb_[c] = y;
                x = x * (1 - mix) + y * mix;
            }
        }
    }

private:
    float st_[2][2][4][4] = {}, bd_[2] = {}, fb_[2] = {}, ph_ = 0, lph_ = 0;
};

// ===========================================================================
// Dobrador (ADT): duas cópias com microvariações de tempo e afinação, abertas no estéreo
class DoublerEffect : public Effect {
public:
    std::string typeId() const override { return "doubler"; }
    std::string name() const override { return "Dobrador (ADT)"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            PG("", "Atraso", 5, 60, 22, "ms"), PG("", "Variação", 0, 1, 0.5f), PG("", "Desafinação", 0, 20, 7, "ct"),
            PG("", "Abertura", 0, 1, 0.8f), PG("", "Tom", 1000, 20000, 9000, "Hz", PF_LOG), PG("", "Mistura", 0, 1, 0.5f)};
        return ps;
    }
    void prepare(double sr, int mb) override { Effect::prepare(sr, mb); for (auto& d : dl_) d.init((int)(sr * 0.1)); tone_ = -1; }
    void reset() override { for (auto& d : dl_) d.clear(); lp_.reset(); }
    void process(float* L, float* R, int n, const ProcessContext&) override {
        if (tone_ != p[4]) { tone_ = p[4]; lp_.set(Biquad::LP, sr_, p[4], 0.7, 0); }
        float base = p[0] * 0.001f * (float)sr_, var = p[1], det = p[2], spread = p[3], mix = p[5];
        // a desafinação vem de uma rampa lenta de atraso (Doppler) que inverte o sentido
        float drift = det / 1200.f * 0.693f;   // fração de variação da taxa
        for (int i = 0; i < n; ++i) {
            float in = (L[i] + R[i]) * 0.5f;
            dl_[0].push(in); dl_[1].push(in);
            float o[2];
            for (int k = 0; k < 2; ++k) {
                ph_[k] += (0.11f + 0.07f * k) / (float)sr_; if (ph_[k] >= 1) ph_[k] -= 1;
                if (((i + k * 97) & 255) == 0) tgt_[k] = rng_.bi() * var;
                rnd_[k] += (tgt_[k] - rnd_[k]) * 0.0005f;
                float tri = ph_[k] < 0.5f ? ph_[k] * 4 - 1 : 3 - ph_[k] * 4;
                float d = base * (k ? 1.35f : 1.f) + tri * drift * (float)sr_ * 2.f + rnd_[k] * (float)sr_ * 0.003f;
                o[k] = lp_.proc(dl_[k].read(std::max(2.f, d)), k);
            }
            float a = (1 - spread) * 0.5f;
            float wl = o[0] * (1 - a) + o[1] * a, wr = o[1] * (1 - a) + o[0] * a;
            L[i] = L[i] * (1 - mix * 0.5f) + wl * mix;
            R[i] = R[i] * (1 - mix * 0.5f) + wr * mix;
        }
    }

private:
    CubicDelay dl_[2];
    Biquad lp_;
    float tone_ = -1, ph_[2] = {0, 0.37f}, rnd_[2] = {}, tgt_[2] = {};
    Rng rng_{55};
};

// ===========================================================================
// Utilitário de canais: ganho, fase, roteamento mono/dual/troca, largura, balanço, graves em mono
class UtilityEffect : public Effect {
public:
    enum { GAIN, INVL, INVR, ROUTE, WIDTH, BAL, MONOBASS, DC, COUNT };
    std::string typeId() const override { return "utility"; }
    std::string name() const override { return "Utilitário de Canais"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            PG("", "Ganho", -48, 24, 0, "dB"), PG("", "Inverter fase L", 0, 1, 0, "", PF_TOGGLE | PF_INT), PG("", "Inverter fase R", 0, 1, 0, "", PF_TOGGLE | PF_INT),
            PG("", "Canais", 0, 4, 0, "", PF_INT, {"Estéreo", "Mono (L+R)", "Só L nos dois", "Só R nos dois", "Trocar L/R"}),
            PG("", "Largura", 0, 2, 1, "×"), PG("", "Balanço", -1, 1, 0),
            PG("", "Graves em mono abaixo de", 0, 300, 0, "Hz"), PG("", "Remover DC", 0, 1, 0, "", PF_TOGGLE | PF_INT)};
        return ps;
    }
    void reset() override { lo_.reset(); dc_[0] = dc_[1] = dcx_[0] = dcx_[1] = 0; }
    void process(float* L, float* R, int n, const ProcessContext&) override {
        float g = dbToLin(p[GAIN]);
        float il = p[INVL] > 0.5f ? -1.f : 1.f, ir = p[INVR] > 0.5f ? -1.f : 1.f;
        int route = (int)p[ROUTE];
        float width = p[WIDTH], bal = p[BAL];
        bool mb = p[MONOBASS] >= 20;
        if (mb && mbCache_ != p[MONOBASS]) { mbCache_ = p[MONOBASS]; lo_.set(false, sr_, p[MONOBASS]); hi_.set(true, sr_, p[MONOBASS]); }
        bool dc = p[DC] > 0.5f;
        float bl = bal > 0 ? 1 - bal : 1.f, br = bal < 0 ? 1 + bal : 1.f;
        for (int i = 0; i < n; ++i) {
            float l = L[i] * il, r = R[i] * ir;
            switch (route) {
                case 1: l = r = (l + r) * 0.5f; break;
                case 2: r = l; break;
                case 3: l = r; break;
                case 4: std::swap(l, r); break;
                default: break;
            }
            if (dc) {
                float y = l - dcx_[0] + 0.9995f * dc_[0]; dcx_[0] = l; dc_[0] = y; l = y;
                y = r - dcx_[1] + 0.9995f * dc_[1]; dcx_[1] = r; dc_[1] = y; r = y;
            }
            float m = (l + r) * 0.5f, s = (l - r) * 0.5f * width;
            l = m + s; r = m - s;
            if (mb) {   // graves somados em mono (fase alinhada pelo cruzamento Linkwitz-Riley)
                float ll = lo_.proc(l, 0), lr = lo_.proc(r, 1);
                float hl = hi_.proc(l, 0), hr = hi_.proc(r, 1);
                float lm = (ll + lr) * 0.5f;
                l = hl + lm; r = hr + lm;
            }
            L[i] = l * g * bl; R[i] = r * g * br;
        }
    }

private:
    struct LR4s { Biquad a, b; void set(bool hp, double sr, double f) { a.set(hp ? Biquad::HP : Biquad::LP, sr, f, 0.7071, 0); b = a; } float proc(float x, int c) { return b.proc(a.proc(x, c), c); } void reset() { a.reset(); b.reset(); } };
    LR4s lo_, hi_;
    float mbCache_ = -1, dc_[2] = {}, dcx_[2] = {};
};

// ===========================================================================
// Panorama binaural como efeito: posiciona qualquer sinal (bus, grupo) no espaço 3D,
// com órbita automática sincronizável.
class BinauralPanEffect : public Effect {
public:
    enum { AZ, EL, DIST, SPREAD, ROOM, ORBIT, ORBDIR, COUNT };
    std::string typeId() const override { return "binpan"; }
    std::string name() const override { return "Panorama Binaural (3D)"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            PG("", "Azimute", -180, 180, 0, "°"), PG("", "Elevação", -45, 90, 0, "°"), PG("", "Distância", 0.2f, 20, 1.5f, "m", PF_LOG),
            PG("", "Abertura", 0, 180, 60, "°"), PG("", "Sala", 0, 1, 0.3f), PG("", "Órbita", 0, 2, 0, "Hz"),
            PG("", "Sentido", 0, 1, 0, "", PF_INT, {"Horário", "Anti-horário"})};
        return ps;
    }
    void prepare(double sr, int mb) override { Effect::prepare(sr, mb); bp_[0].prepare(sr); bp_[1].prepare(sr); tl_.assign(mb, 0.f); tr_.assign(mb, 0.f); }
    void reset() override { bp_[0].reset(); bp_[1].reset(); }
    void process(float* L, float* R, int n, const ProcessContext&) override {
        if ((int)tl_.size() < n) { tl_.resize(n); tr_.resize(n); }
        orbit_ += p[ORBIT] * 360.f * n / (float)sr_ * (p[ORBDIR] > 0.5f ? -1.f : 1.f);
        orbit_ = std::fmod(orbit_, 360.f);
        float az = p[AZ] + orbit_;
        std::fill(tl_.begin(), tl_.begin() + n, 0.f);
        std::fill(tr_.begin(), tr_.begin() + n, 0.f);
        bp_[0].setTarget(az - p[SPREAD] * 0.5f, p[EL], p[DIST], p[ROOM]);
        bp_[1].setTarget(az + p[SPREAD] * 0.5f, p[EL], p[DIST], p[ROOM]);
        bp_[0].process(L, tl_.data(), tr_.data(), n, true);
        bp_[1].process(R, tl_.data(), tr_.data(), n, true);
        for (int i = 0; i < n; ++i) { L[i] = tl_[i] * 0.7071f; R[i] = tr_[i] * 0.7071f; }
    }

private:
    BinauralPanner bp_[2];
    std::vector<float> tl_, tr_;
    float orbit_ = 0;
};

// ===========================================================================
// Fones: crossfeed (suave/forte) ou alto-falantes virtuais binaurais
class HeadphoneEffect : public Effect {
public:
    std::string typeId() const override { return "headphone"; }
    std::string name() const override { return "Crossfeed para Fones"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            PG("", "Modo", 0, 2, 0, "", PF_INT, {"Crossfeed suave", "Crossfeed forte", "Alto-falantes virtuais"}),
            PG("", "Quantidade", 0, 1, 0.5f), PG("", "Corte", 300, 2000, 700, "Hz", PF_LOG)};
        return ps;
    }
    void prepare(double sr, int mb) override { Effect::prepare(sr, mb); cf_.prepare(sr); vs_.prepare(sr); }
    void process(float* L, float* R, int n, const ProcessContext&) override {
        int m = (int)p[0];
        if (m == 2) { vs_.process(L, R, n); return; }
        cf_.setAmount(p[1] * (m == 1 ? 1.f : 0.6f), p[2]);
        cf_.process(L, R, n);
    }

private:
    Crossfeed cf_;
    VirtualSpeakers vs_;
};

// ===========================================================================
void appendProEffects2(std::vector<EffectDesc>& v) {
    v.push_back({"fdnverb", "Reverb de Alta Densidade (FDN 16 linhas)", "Tempo"});
    v.push_back({"compvintage", "Compressor Vintage (óptico, FET, VCA)", "Dinâmica"});
    v.push_back({"transient", "Modelador de Transientes", "Dinâmica"});
    v.push_back({"tape", "Saturação de Fita", "Distorção"});
    v.push_back({"freqshift", "Deslocador de Frequência / Anel", "Modulação"});
    v.push_back({"doubler", "Dobrador (ADT)", "Modulação"});
    v.push_back({"utility", "Utilitário de Canais", "Utilitários"});
    v.push_back({"binpan", "Panorama Binaural (3D)", "Espacial"});
    v.push_back({"headphone", "Crossfeed para Fones", "Espacial"});
}

std::unique_ptr<Effect> createProEffect2(const std::string& id) {
    std::unique_ptr<Effect> e;
    if (id == "fdnverb") e.reset(new FdnReverbEffect);
    else if (id == "compvintage") e.reset(new VintageCompEffect);
    else if (id == "transient") e.reset(new TransientEffect);
    else if (id == "tape") e.reset(new TapeSatEffect);
    else if (id == "freqshift") e.reset(new FreqShiftEffect);
    else if (id == "doubler") e.reset(new DoublerEffect);
    else if (id == "utility") e.reset(new UtilityEffect);
    else if (id == "binpan") e.reset(new BinauralPanEffect);
    else if (id == "headphone") e.reset(new HeadphoneEffect);
    if (e) e->initDefaults();
    return e;
}

}  // namespace sn
