#include <deque>
// Sinusoïdale — implementação dos efeitos internos
#include "dsp.h"
#include <cstring>
#include "ladspa_host.h"
#include "lv2_host.h"
#include "clap_host.h"
#include "vst3_host.h"
#include "midifx.h"

namespace sn {

const std::vector<std::string> kDivisionNames = {
    "1/1", "1/2", "1/4", "1/8", "1/16", "1/32",
    "1/2 pont.", "1/4 pont.", "1/8 pont.", "1/4 terc.", "1/8 terc.", "1/16 terc."};

double divisionToBeats(int idx) {
    static const double t[] = {4, 2, 1, 0.5, 0.25, 0.125, 3, 1.5, 0.75, 2.0 / 3, 1.0 / 3, 1.0 / 6};
    return t[clampv(idx, 0, 11)];
}

std::string noteName(int n) {
    static const char* names[] = {"Dó", "Dó#", "Ré", "Ré#", "Mi", "Fá", "Fá#", "Sol", "Sol#", "Lá", "Lá#", "Si"};
    if (n < 0) n = 0;
    return std::string(names[n % 12]) + std::to_string(n / 12 - 1);
}

std::string formatTime(double s) {
    if (s < 0) s = 0;
    int m = (int)(s / 60);
    double sec = s - m * 60;
    char b[32];
    snprintf(b, sizeof b, "%02d:%06.3f", m, sec);
    return b;
}

// ---------------------------------------------------------------------------
// Biquad (fórmulas clássicas do "cookbook" de filtros de áudio)
void Biquad::set(Type t, double sr, double f, double q, double gainDb) {
    type = t;
    f = clampv(f, 5.0, sr * 0.49);
    q = std::max(0.05, q);
    double A = std::pow(10.0, gainDb / 40.0);
    double w0 = TWO_PI * f / sr, cw = std::cos(w0), sw = std::sin(w0);
    double alpha = sw / (2 * q);
    double B0 = 1, B1 = 0, B2 = 0, A0 = 1, A1 = 0, A2 = 0;
    switch (t) {
        case LP: B0 = (1 - cw) / 2; B1 = 1 - cw; B2 = B0; A0 = 1 + alpha; A1 = -2 * cw; A2 = 1 - alpha; break;
        case HP: B0 = (1 + cw) / 2; B1 = -(1 + cw); B2 = B0; A0 = 1 + alpha; A1 = -2 * cw; A2 = 1 - alpha; break;
        case BP: B0 = alpha; B1 = 0; B2 = -alpha; A0 = 1 + alpha; A1 = -2 * cw; A2 = 1 - alpha; break;
        case NOTCH: B0 = 1; B1 = -2 * cw; B2 = 1; A0 = 1 + alpha; A1 = -2 * cw; A2 = 1 - alpha; break;
        case PEAK: B0 = 1 + alpha * A; B1 = -2 * cw; B2 = 1 - alpha * A; A0 = 1 + alpha / A; A1 = -2 * cw; A2 = 1 - alpha / A; break;
        case LOWSHELF: {
            double s = 2 * std::sqrt(A) * alpha;
            B0 = A * ((A + 1) - (A - 1) * cw + s); B1 = 2 * A * ((A - 1) - (A + 1) * cw); B2 = A * ((A + 1) - (A - 1) * cw - s);
            A0 = (A + 1) + (A - 1) * cw + s; A1 = -2 * ((A - 1) + (A + 1) * cw); A2 = (A + 1) + (A - 1) * cw - s; break;
        }
        case HIGHSHELF: {
            double s = 2 * std::sqrt(A) * alpha;
            B0 = A * ((A + 1) + (A - 1) * cw + s); B1 = -2 * A * ((A - 1) + (A + 1) * cw); B2 = A * ((A + 1) + (A - 1) * cw - s);
            A0 = (A + 1) - (A - 1) * cw + s; A1 = 2 * ((A - 1) - (A + 1) * cw); A2 = (A + 1) - (A - 1) * cw - s; break;
        }
    }
    b0 = (float)(B0 / A0); b1 = (float)(B1 / A0); b2 = (float)(B2 / A0);
    a1 = (float)(A1 / A0); a2 = (float)(A2 / A0);
}

double Biquad::magnitudeDb(double f, double sr) const {
    double w = TWO_PI * f / sr;
    double c1 = std::cos(w), s1 = std::sin(w), c2 = std::cos(2 * w), s2 = std::sin(2 * w);
    double nr = b0 + b1 * c1 + b2 * c2, ni = -(b1 * s1 + b2 * s2);
    double dr = 1 + a1 * c1 + a2 * c2, di = -(a1 * s1 + a2 * s2);
    double mag = std::sqrt((nr * nr + ni * ni) / std::max(1e-20, dr * dr + di * di));
    return 20 * std::log10(std::max(1e-9, mag));
}

static ParamInfo P(const char* n, float mn, float mx, float d, const char* u = "", int f = PF_NONE,
                   std::vector<std::string> ch = {}) {
    ParamInfo p;
    p.name = n; p.min = mn; p.max = mx; p.def = d; p.unit = u; p.flags = f; p.choices = std::move(ch);
    if (!p.choices.empty()) { p.min = 0; p.max = (float)p.choices.size() - 1; p.flags |= PF_INT; }
    return p;
}

static inline float msCoef(float ms, double sr) {
    return (float)std::exp(-1.0 / (std::max(0.01f, ms) * 0.001 * sr));
}

// ---------------------------------------------------------------------------
// EQ paramétrico de 6 bandas
class EqEffect : public Effect {
public:
    std::string typeId() const override { return "eq"; }
    std::string name() const override { return "EQ Paramétrico"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            P("Passa-altas", 20, 1000, 20, "Hz", PF_LOG),
            P("Graves freq.", 30, 500, 100, "Hz", PF_LOG),
            P("Graves ganho", -18, 18, 0, "dB"),
            P("Médios 1 freq.", 100, 5000, 500, "Hz", PF_LOG),
            P("Médios 1 ganho", -18, 18, 0, "dB"),
            P("Médios 1 Q", 0.2f, 10, 1, "", PF_LOG),
            P("Médios 2 freq.", 500, 15000, 2500, "Hz", PF_LOG),
            P("Médios 2 ganho", -18, 18, 0, "dB"),
            P("Médios 2 Q", 0.2f, 10, 1, "", PF_LOG),
            P("Agudos freq.", 1000, 18000, 8000, "Hz", PF_LOG),
            P("Agudos ganho", -18, 18, 0, "dB"),
            P("Passa-baixas", 1000, 20000, 20000, "Hz", PF_LOG),
            P("Saída", -24, 24, 0, "dB")};
        return ps;
    }
    void prepare(double sr, int mb) override { Effect::prepare(sr, mb); cache.clear(); }
    void reset() override { for (auto& b : bq) b.reset(); }
    void update() {
        if (cache == p) return;
        cache = p;
        bq[0].set(Biquad::HP, sr_, p[0], 0.707, 0);
        bq[1].set(Biquad::LOWSHELF, sr_, p[1], 0.707, p[2]);
        bq[2].set(Biquad::PEAK, sr_, p[3], p[5], p[4]);
        bq[3].set(Biquad::PEAK, sr_, p[6], p[8], p[7]);
        bq[4].set(Biquad::HIGHSHELF, sr_, p[9], 0.707, p[10]);
        bq[5].set(Biquad::LP, sr_, p[11], 0.707, 0);
    }
    void process(float* L, float* R, int n, const ProcessContext&) override {
        update();
        bool hp = p[0] > 20.5f, lp = p[11] < 19900.f;
        bool act[6] = {hp, std::fabs(p[2]) > 0.01f, std::fabs(p[4]) > 0.01f, std::fabs(p[7]) > 0.01f, std::fabs(p[10]) > 0.01f, lp};
        float g = dbToLin(p[12]);
        for (int i = 0; i < n; ++i) {
            float l = L[i], r = R[i];
            for (int b = 0; b < 6; ++b)
                if (act[b]) { l = bq[b].proc(l, 0); r = bq[b].proc(r, 1); }
            L[i] = l * g; R[i] = r * g;
        }
    }
    bool response(const std::vector<double>& f, std::vector<double>& out) const override {
        const_cast<EqEffect*>(this)->update();
        bool hp = p[0] > 20.5f, lp = p[11] < 19900.f;
        out.assign(f.size(), p[12]);
        for (size_t i = 0; i < f.size(); ++i) {
            for (int b = 0; b < 6; ++b) {
                if ((b == 0 && !hp) || (b == 5 && !lp)) continue;
                out[i] += bq[b].magnitudeDb(f[i], sr_);
            }
        }
        return true;
    }

private:
    Biquad bq[6];
    std::vector<float> cache;
};

// ---------------------------------------------------------------------------
class CompEffect : public Effect {
public:
    std::string typeId() const override { return "comp"; }
    std::string name() const override { return "Compressor"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            P("Limiar", -60, 0, -18, "dB"), P("Razão", 1, 20, 4, ":1", PF_LOG),
            P("Ataque", 0.1f, 200, 10, "ms", PF_LOG), P("Liberação", 10, 2000, 150, "ms", PF_LOG),
            P("Joelho", 0, 24, 6, "dB"), P("Compensação", 0, 30, 0, "dB"), P("Mix", 0, 1, 1)};
        return ps;
    }
    void reset() override { env = 0; gr = 0; }
    bool usesSidechain() const override { return true; }
    bool showsGainReduction() const override { return true; }
    void process(float* L, float* R, int n, const ProcessContext& ctx) override {
        float th = p[0], ratio = p[1], knee = p[4];
        float ca = msCoef(p[2], sr_), cr = msCoef(p[3], sr_);
        float mk = dbToLin(p[5]), mix = p[6];
        float maxGr = 0;
        for (int i = 0; i < n; ++i) {
            float x = ctx.scL ? std::max(std::fabs(ctx.scL[i]), std::fabs(ctx.scR[i])) : std::max(std::fabs(L[i]), std::fabs(R[i]));
            float xd = linToDb(x);
            float over = xd - th, red = 0;
            if (knee > 0 && over > -knee / 2 && over < knee / 2) {
                float t = over + knee / 2;
                red = (1 - 1 / ratio) * t * t / (2 * knee);
            } else if (over >= knee / 2) {
                red = (1 - 1 / ratio) * over;
            }
            env = red > env ? ca * env + (1 - ca) * red : cr * env + (1 - cr) * red;
            float g = dbToLin(-env) * mk;
            L[i] = L[i] * (1 - mix) + L[i] * g * mix;
            R[i] = R[i] * (1 - mix) + R[i] * g * mix;
            maxGr = std::max(maxGr, env);
        }
        gr = maxGr;
    }
    float gainReductionDb() const override { return gr; }

private:
    float env = 0, gr = 0;
};

// ---------------------------------------------------------------------------
class GateEffect : public Effect {
public:
    std::string typeId() const override { return "gate"; }
    std::string name() const override { return "Porta de Ruído"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            P("Limiar", -80, 0, -50, "dB"), P("Ataque", 0.1f, 50, 1, "ms", PF_LOG),
            P("Retenção", 0, 500, 50, "ms"), P("Liberação", 5, 2000, 100, "ms", PF_LOG),
            P("Atenuação", -80, 0, -80, "dB")};
        return ps;
    }
    void reset() override { g = 0; hold = 0; }
    bool usesSidechain() const override { return true; }
    bool showsGainReduction() const override { return true; }
    void process(float* L, float* R, int n, const ProcessContext& ctx) override {
        float th = dbToLin(p[0]), floorG = dbToLin(p[4]);
        float ca = msCoef(p[1], sr_), cr = msCoef(p[3], sr_);
        int holdS = (int)(p[2] * 0.001 * sr_);
        float minG = 1;
        for (int i = 0; i < n; ++i) {
            float x = ctx.scL ? std::max(std::fabs(ctx.scL[i]), std::fabs(ctx.scR[i])) : std::max(std::fabs(L[i]), std::fabs(R[i]));
            float target;
            if (x > th) { hold = holdS; target = 1; }
            else if (hold > 0) { --hold; target = 1; }
            else target = floorG;
            g = target > g ? ca * g + (1 - ca) * target : cr * g + (1 - cr) * target;
            L[i] *= g; R[i] *= g;
            minG = std::min(minG, g);
        }
        gr = -linToDb(minG);
    }
    float gainReductionDb() const override { return gr; }

private:
    float g = 0, gr = 0;
    int hold = 0;
};

// ---------------------------------------------------------------------------
class SaturationEffect : public Effect {
public:
    std::string typeId() const override { return "sat"; }
    std::string name() const override { return "Saturação"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            P("Tipo", 0, 3, 0, "", PF_INT, {"Suave", "Válvula", "Clip duro", "Bitcrusher"}),
            P("Drive", 0, 36, 12, "dB"), P("Tom", 500, 20000, 8000, "Hz", PF_LOG),
            P("Mix", 0, 1, 1), P("Saída", -24, 12, -6, "dB")};
        return ps;
    }
    void prepare(double sr, int mb) override {
        Effect::prepare(sr, mb);
        os.prepare(4);
        lat = (int)std::lround(os.latency());
        for (auto& d : dry) d.assign(lat + 1, 0.f);
        dpos = 0;
    }
    void reset() override { tone.reset(); holdL = holdR = 0; holdN = 0; os.reset(); for (auto& d : dry) std::fill(d.begin(), d.end(), 0.f); }
    int latency() const override { return lat; }
    // a não linearidade roda a 4× com filtros de fase linear: sem dobras de aliasing audíveis
    void process(float* L, float* R, int n, const ProcessContext&) override {
        int type = (int)p[0];
        float drive = dbToLin(p[1]), mix = p[3], out = dbToLin(p[4]);
        if (p[2] != lastTone) { tone.set(Biquad::LP, sr_, p[2], 0.707, 0); lastTone = p[2]; }
        float bits = 16.f - p[1] / 36.f * 13.f;
        float q = std::pow(2.f, bits);
        int down = 4 * (1 + (int)(p[1] / 6.f));
        // compensação de nível: o drive não deve só aumentar o volume
        float comp = type == 3 ? 1.f : 1.f / std::max(1.f, std::sqrt(drive) * 0.9f);
        for (int i = 0; i < n; ++i) {
            float in[2] = {L[i], R[i]}, o[2];
            for (int c = 0; c < 2; ++c) {
                float up[4];
                os.up(in[c], c, up);
                for (int k = 0; k < 4; ++k) {
                    float x = up[k] * drive, y;
                    switch (type) {
                        case 0: y = std::tanh(x); break;
                        case 1: y = x >= 0 ? 1 - std::exp(-x) : -(1 - std::exp(x)) * 0.8f; break;   // assimétrica
                        case 2: y = clampv(x, -1.f, 1.f); break;
                        default: {
                            float& h = c ? holdR : holdL;
                            if (holdN == 0) h = std::round(up[k] * q) / q;
                            y = h;
                        }
                    }
                    up[k] = y * comp;
                    if (type == 3 && c == 1 && ++holdN >= down) holdN = 0;
                }
                o[c] = tone.proc(os.down(up, c), c);
                // seco alinhado com a latência da sobreamostragem
                float dv = dry[c][dpos];
                dry[c][dpos] = in[c];
                in[c] = dv;
            }
            if (++dpos > lat) dpos = 0;
            L[i] = (in[0] * (1 - mix) + o[0] * mix) * out;
            R[i] = (in[1] * (1 - mix) + o[1] * mix) * out;
        }
    }

private:
    Biquad tone;
    Oversampler os;
    std::vector<float> dry[2];
    int dpos = 0, lat = 31;
    float lastTone = -1, holdL = 0, holdR = 0;
    int holdN = 0;
};

// ---------------------------------------------------------------------------
class ChorusEffect : public Effect {
public:
    std::string typeId() const override { return "chorus"; }
    std::string name() const override { return "Chorus / Flanger"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            P("Velocidade", 0.05f, 5, 0.6f, "Hz", PF_LOG), P("Profundidade", 0, 1, 0.5f),
            P("Atraso", 1, 30, 12, "ms"), P("Realimentação", 0, 0.9f, 0), P("Mix", 0, 1, 0.5f)};
        return ps;
    }
    void prepare(double sr, int mb) override {
        Effect::prepare(sr, mb);
        dl[0].init((int)(sr * 0.08)); dl[1].init((int)(sr * 0.08));
    }
    void reset() override { dl[0].clear(); dl[1].clear(); }
    void process(float* L, float* R, int n, const ProcessContext&) override {
        float inc = (float)(p[0] / sr_), depth = p[1], base = p[2] * 0.001f * (float)sr_, fb = p[3], mix = p[4];
        for (int i = 0; i < n; ++i) {
            ph += inc; if (ph >= 1) ph -= 1;
            float m0 = std::sin((float)TWO_PI * ph), m1 = std::sin((float)TWO_PI * (ph + 0.25f));
            float d0 = std::max(1.f, base * (1 + 0.9f * depth * m0)), d1 = std::max(1.f, base * (1 + 0.9f * depth * m1));
            float y0 = dl[0].read(d0), y1 = dl[1].read(d1);
            dl[0].push(L[i] + y0 * fb); dl[1].push(R[i] + y1 * fb);
            L[i] = L[i] * (1 - mix * 0.5f) + y0 * mix;
            R[i] = R[i] * (1 - mix * 0.5f) + y1 * mix;
        }
    }

private:
    DelayLine dl[2];
    float ph = 0;
};

// ---------------------------------------------------------------------------
class PhaserEffect : public Effect {
public:
    std::string typeId() const override { return "phaser"; }
    std::string name() const override { return "Phaser"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            P("Velocidade", 0.05f, 8, 0.5f, "Hz", PF_LOG), P("Profundidade", 0, 1, 0.7f),
            P("Realimentação", 0, 0.95f, 0.5f), P("Estágios", 0, 3, 1, "", PF_INT, {"4", "6", "8", "12"}),
            P("Mix", 0, 1, 0.5f)};
        return ps;
    }
    void reset() override { std::memset(z, 0, sizeof z); fbs[0] = fbs[1] = 0; }
    void process(float* L, float* R, int n, const ProcessContext&) override {
        static const int st[] = {4, 6, 8, 12};
        int stages = st[clampv((int)p[3], 0, 3)];
        float inc = (float)(p[0] / sr_), depth = p[1], fb = p[2], mix = p[4];
        for (int i = 0; i < n; ++i) {
            ph += inc; if (ph >= 1) ph -= 1;
            float in[2] = {L[i], R[i]};
            for (int c = 0; c < 2; ++c) {
                float lfo = 0.5f + 0.5f * std::sin((float)TWO_PI * (ph + c * 0.2f));
                float f = 200.f * std::pow(20.f, lfo * depth);
                float t = std::tan((float)PI * f / (float)sr_);
                float a = (t - 1) / (t + 1);
                float x = in[c] + fbs[c] * fb;
                for (int s = 0; s < stages; ++s) {
                    float y = a * x + z[c][s];
                    z[c][s] = x - a * y;
                    x = y;
                }
                fbs[c] = x;
                if (c == 0) L[i] = in[0] * (1 - mix * 0.5f) + x * mix;
                else R[i] = in[1] * (1 - mix * 0.5f) + x * mix;
            }
        }
    }

private:
    float z[2][12] = {}, fbs[2] = {0, 0}, ph = 0;
};

// ---------------------------------------------------------------------------
class DelayEffect : public Effect {
public:
    std::string typeId() const override { return "delay"; }
    std::string name() const override { return "Eco (Delay)"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            P("Sincronizar", 0, 1, 1, "", PF_TOGGLE),
            P("Divisão", 0, 11, 8, "", PF_INT, kDivisionNames),
            P("Tempo", 1, 2000, 375, "ms", PF_LOG), P("Realimentação", 0, 0.95f, 0.4f),
            P("Pingue-pongue", 0, 1, 0, "", PF_TOGGLE),
            P("Corte graves", 20, 2000, 100, "Hz", PF_LOG), P("Corte agudos", 1000, 20000, 6000, "Hz", PF_LOG),
            P("Mix", 0, 1, 0.3f)};
        return ps;
    }
    void prepare(double sr, int mb) override {
        Effect::prepare(sr, mb);
        dl[0].init((int)(sr * 4.2)); dl[1].init((int)(sr * 4.2));
        lastLo = lastHi = -1;
    }
    void reset() override { dl[0].clear(); dl[1].clear(); for (auto& b : hp) b.reset(); for (auto& b : lp) b.reset(); }
    void process(float* L, float* R, int n, const ProcessContext& ctx) override {
        double ms = p[0] > 0.5f ? divisionToBeats((int)p[1]) * 60000.0 / ctx.bpm : p[2];
        float target = (float)clampv(ms * 0.001 * sr_, 1.0, sr_ * 4.0);
        if (cur <= 0) cur = target;
        if (p[5] != lastLo) { hp[0].set(Biquad::HP, sr_, p[5], 0.707, 0); hp[1] = hp[0]; lastLo = p[5]; }
        if (p[6] != lastHi) { lp[0].set(Biquad::LP, sr_, p[6], 0.707, 0); lp[1] = lp[0]; lastHi = p[6]; }
        float fb = p[3], mix = p[7];
        bool pp = p[4] > 0.5f;
        for (int i = 0; i < n; ++i) {
            cur += (target - cur) * 0.0005f;
            float y0 = dl[0].read(cur), y1 = dl[1].read(cur);
            float f0 = lp[0].proc(hp[0].proc(y0, 0), 0), f1 = lp[1].proc(hp[1].proc(y1, 1), 1);
            if (pp) {
                float mono = (L[i] + R[i]) * 0.5f;
                dl[0].push(mono + f1 * fb);
                dl[1].push(f0 * fb);
            } else {
                dl[0].push(L[i] + f0 * fb);
                dl[1].push(R[i] + f1 * fb);
            }
            L[i] = L[i] * (1 - mix * 0.5f) + y0 * mix;
            R[i] = R[i] * (1 - mix * 0.5f) + y1 * mix;
        }
    }

private:
    DelayLine dl[2];
    Biquad hp[2], lp[2];
    float lastLo = -1, lastHi = -1, cur = -1;
};

// ---------------------------------------------------------------------------
// Reverberação algorítmica: rede de filtros pente com amortecimento + passa-tudos em série
class ReverbEffect : public Effect {
public:
    std::string typeId() const override { return "reverb"; }
    std::string name() const override { return "Espaço (Reverb)"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            P("Tamanho", 0, 1, 0.6f), P("Amortecimento", 0, 1, 0.5f), P("Largura", 0, 1, 1),
            P("Pré-atraso", 0, 200, 10, "ms"), P("Mix", 0, 1, 0.3f), P("Corte graves", 20, 1000, 150, "Hz", PF_LOG)};
        return ps;
    }
    static constexpr int NC = 8, NA = 4;
    void prepare(double sr, int mb) override {
        Effect::prepare(sr, mb);
        // comprimentos (em amostras a 48 kHz), escolhidos como números primos espaçados
        static const int combs[NC] = {1213, 1297, 1381, 1453, 1531, 1607, 1693, 1777};
        static const int aps[NA] = {601, 467, 373, 241};
        double sc = sr / 48000.0;
        for (int c = 0; c < 2; ++c) {
            int spread = c ? 29 : 0;
            for (int i = 0; i < NC; ++i) { comb[c][i].init((int)((combs[i] + spread) * sc)); cst[c][i] = 0; }
            for (int i = 0; i < NA; ++i) ap[c][i].init((int)((aps[i] + spread) * sc));
        }
        pre.init((int)(sr * 0.25));
        lastLo = -1;
    }
    void reset() override {
        for (int c = 0; c < 2; ++c) { for (auto& d : comb[c]) d.clear(); for (auto& d : ap[c]) d.clear(); }
        pre.clear();
    }
    void process(float* L, float* R, int n, const ProcessContext&) override {
        float fb = 0.70f + p[0] * 0.28f, damp = p[1] * 0.45f, width = p[2], mix = p[4];
        float preS = std::max(1.f, p[3] * 0.001f * (float)sr_);
        if (p[5] != lastLo) { hp.set(Biquad::HP, sr_, p[5], 0.707, 0); lastLo = p[5]; }
        float w1 = (width * 0.5f + 0.5f), w2 = (1 - width) * 0.5f;
        for (int i = 0; i < n; ++i) {
            float in = (L[i] + R[i]) * 0.5f;
            float x = pre.read(preS);
            pre.push(in);
            x *= 0.03f;
            float o[2];
            for (int c = 0; c < 2; ++c) {
                float s = 0;
                for (int k = 0; k < NC; ++k) {
                    DelayLine& d = comb[c][k];
                    float y = d.buf[d.w];   // amostra mais antiga (atraso = tamanho do buffer)
                    cst[c][k] = y * (1 - damp) + cst[c][k] * damp;
                    d.push(x + cst[c][k] * fb);
                    s += y;
                }
                for (int k = 0; k < NA; ++k) {
                    DelayLine& d = ap[c][k];
                    float bo = d.buf[d.w];
                    float y = -s + bo;
                    d.push(s + bo * 0.5f);
                    s = y;
                }
                o[c] = hp.proc(s, c);
            }
            float wl = o[0] * w1 + o[1] * w2, wr = o[1] * w1 + o[0] * w2;
            L[i] = L[i] * (1 - mix) + wl * mix * 2.f;
            R[i] = R[i] * (1 - mix) + wr * mix * 2.f;
        }
    }

private:
    DelayLine comb[2][NC], ap[2][NA], pre;
    float cst[2][NC] = {};
    Biquad hp;
    float lastLo = -1;
};

// ---------------------------------------------------------------------------
class LimiterEffect : public Effect {
public:
    std::string typeId() const override { return "limiter"; }
    std::string name() const override { return "Limitador"; }
    bool showsGainReduction() const override { return true; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            P("Teto", -12, 0, -0.3f, "dB"), P("Ganho de entrada", 0, 24, 0, "dB"),
            P("Liberação", 1, 1000, 50, "ms", PF_LOG),
            P("True peak (entre amostras)", 0, 1, 1, "", PF_TOGGLE | PF_INT),
            P("Antecipação", 0.5f, 5, 1.5f, "ms"),
            P("Vincular canais", 0, 1, 1, "", PF_TOGGLE | PF_INT)};
        return ps;
    }
    void prepare(double sr, int mb) override {
        Effect::prepare(sr, mb);
        maxLa = (int)(sr * 0.005) + 2;
        for (int c = 0; c < 2; ++c) { dl[c].assign(maxLa * 2 + 8, 0.f); hist[c].assign(16, 0.f); boxSum[c] = 0; }
        for (int c = 0; c < 2; ++c) { minQ[c].clear(); box[c].assign(maxLa + 2, 1.f); }
        // interpolador polifásico 4× (sinc janelado de 16 pontos) para detectar picos entre amostras
        for (int ph = 1; ph < 4; ++ph)
            for (int k = 0; k < 16; ++k) {
                double x = (k - 7) - ph / 4.0;
                double sinc = std::fabs(x) < 1e-9 ? 1 : std::sin(PI * x) / (PI * x);
                double w = 0.42 - 0.5 * std::cos(TWO_PI * (k + 1 - ph / 4.0) / 17.0) + 0.08 * std::cos(2 * TWO_PI * (k + 1 - ph / 4.0) / 17.0);
                tp[ph - 1][k] = (float)(sinc * w);
            }
        pos = 0; hpos = 0; t = 0; g[0] = g[1] = 1;
        setLookahead();
    }
    void reset() override { prepare(sr_, maxBlock_); }
    void process(float* L, float* R, int n, const ProcessContext&) override {
        if (std::fabs(p[4] - laMs) > 1e-4f) setLookahead();
        float ceil = dbToLin(p[0]), ing = dbToLin(p[1]);
        float cr = msCoef(p[2], sr_);
        bool truePk = p[3] > 0.5f, link = p[5] > 0.5f;
        float minG = 1;
        int N = (int)dl[0].size();
        for (int i = 0; i < n; ++i) {
            float x[2] = {L[i] * ing, R[i] * ing}, pk[2];
            for (int c = 0; c < 2; ++c) {
                hist[c][hpos] = x[c];
                float m = std::fabs(x[c]);
                if (truePk) {
                    for (int ph = 0; ph < 3; ++ph) {
                        float acc = 0;
                        for (int k = 0; k < 16; ++k) acc += tp[ph][k] * hist[c][(hpos - 15 + k) & 15];
                        m = std::max(m, std::fabs(acc));
                    }
                    m = std::max(m, std::fabs(hist[c][(hpos - 8) & 15]));
                }
                pk[c] = m;
            }
            hpos = (hpos + 1) & 15;
            if (link) pk[0] = pk[1] = std::max(pk[0], pk[1]);
            for (int c = 0; c < 2; ++c) {
                float need = pk[c] > ceil ? ceil / pk[c] : 1.f;
                // mínimo deslizante (fila monótona) sobre a janela de antecipação
                auto& q = minQ[c];
                while (!q.empty() && q.back().second >= need) q.pop_back();
                q.emplace_back(t, need);
                while (q.front().first <= t - la) q.pop_front();
                float held = q.front().second;
                // média móvel do mínimo: o ganho desce suavemente e chega ao alvo exatamente no pico
                boxSum[c] += held - box[c][pos % la];
                box[c][pos % la] = held;
                float smooth = std::min(1.f, (float)(boxSum[c] / la));
                g[c] = smooth < g[c] ? smooth : cr * g[c] + (1 - cr) * smooth;
                dl[c][pos % N] = x[c];
            }
            int rd = (pos - la - truePkDelay(truePk) + N * 4) % N;
            float yl = dl[0][rd] * g[0], yr = dl[1][rd] * g[1];
            // segurança final (só atua em casos extremos)
            L[i] = clampv(yl, -ceil, ceil);
            R[i] = clampv(yr, -ceil, ceil);
            minG = std::min(minG, std::min(g[0], g[1]));
            ++pos; ++t;
        }
        gr = -linToDb(minG);
    }
    float gainReductionDb() const override { return gr; }
    int latency() const override { return la + truePkDelay(p.size() > 3 && p[3] > 0.5f); }

private:
    int truePkDelay(bool on) const { return on ? 8 : 0; }
    void setLookahead() {
        laMs = p.size() > 4 ? p[4] : 1.5f;
        la = clampv((int)(sr_ * laMs * 0.001), 1, maxLa);
        for (int c = 0; c < 2; ++c) { std::fill(box[c].begin(), box[c].end(), 1.f); boxSum[c] = la; minQ[c].clear(); }
    }
    std::vector<float> dl[2], hist[2], box[2];
    std::deque<std::pair<long long, float>> minQ[2];
    double boxSum[2] = {};
    float tp[3][16] = {};
    float g[2] = {1, 1}, gr = 0, laMs = -1;
    int la = 72, maxLa = 250, hpos = 0;
    long long pos = 0, t = 0;
};

// ---------------------------------------------------------------------------
class TremoloEffect : public Effect {
public:
    std::string typeId() const override { return "tremolo"; }
    std::string name() const override { return "Tremolo / Auto-pan"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            P("Modo", 0, 1, 0, "", PF_INT, {"Tremolo", "Auto-pan"}),
            P("Sincronizar", 0, 1, 1, "", PF_TOGGLE),
            P("Divisão", 0, 11, 3, "", PF_INT, kDivisionNames),
            P("Velocidade", 0.1f, 20, 4, "Hz", PF_LOG), P("Profundidade", 0, 1, 0.5f),
            P("Forma", 0, 2, 0, "", PF_INT, {"Seno", "Triângulo", "Quadrada"})};
        return ps;
    }
    void process(float* L, float* R, int n, const ProcessContext& ctx) override {
        bool sync = p[1] > 0.5f;
        double divB = divisionToBeats((int)p[2]);
        double inc = sync ? (ctx.bpm / 60.0 / divB) / sr_ : p[3] / sr_;
        if (sync && ctx.playing) ph = std::fmod(ctx.beat / divB, 1.0);
        float depth = p[4];
        int shape = (int)p[5];
        bool pan = p[0] > 0.5f;
        for (int i = 0; i < n; ++i) {
            ph += inc; if (ph >= 1) ph -= 1;
            float l;
            if (shape == 0) l = std::sin((float)(TWO_PI * ph));
            else if (shape == 1) l = (float)(ph < 0.5 ? 4 * ph - 1 : 3 - 4 * ph);
            else l = ph < 0.5 ? 1.f : -1.f;
            if (pan) {
                float a = (l * depth + 1) * (float)PI / 4;
                L[i] *= std::cos(a) * 1.4142f; R[i] *= std::sin(a) * 1.4142f;
            } else {
                float g = 1 - depth * (0.5f - 0.5f * l);
                L[i] *= g; R[i] *= g;
            }
        }
    }

private:
    double ph = 0;
};

// ---------------------------------------------------------------------------
class AutoFilterEffect : public Effect {
public:
    std::string typeId() const override { return "autofilter"; }
    std::string name() const override { return "Filtro Automático"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            P("Tipo", 0, 2, 0, "", PF_INT, {"Passa-baixas", "Passa-altas", "Passa-banda"}),
            P("Corte", 20, 20000, 1000, "Hz", PF_LOG), P("Ressonância", 0, 1, 0.3f),
            P("LFO velocidade", 0.05f, 10, 0.5f, "Hz", PF_LOG), P("LFO profundidade", 0, 1, 0),
            P("Seguidor de envelope", 0, 1, 0), P("Mix", 0, 1, 1)};
        return ps;
    }
    void reset() override { f[0].reset(); f[1].reset(); env = 0; }
    void process(float* L, float* R, int n, const ProcessContext&) override {
        int mode = (int)p[0];
        float inc = (float)(p[3] / sr_), mix = p[6];
        for (int i = 0; i < n; ++i) {
            ph += inc; if (ph >= 1) ph -= 1;
            float x = std::max(std::fabs(L[i]), std::fabs(R[i]));
            env = x > env ? env + (x - env) * 0.01f : env * 0.9995f;
            if ((i & 15) == 0) {
                float oct = p[4] * 4.f * std::sin((float)TWO_PI * ph) + p[5] * 6.f * std::min(1.f, env * 2.f);
                double fc = p[1] * std::pow(2.0, oct);
                f[0].set(sr_, fc, p[2]);
                f[1].set(sr_, fc, p[2]);
            }
            float l = f[0].proc(L[i], mode), r = f[1].proc(R[i], mode);
            L[i] = L[i] * (1 - mix) + l * mix;
            R[i] = R[i] * (1 - mix) + r * mix;
        }
    }

private:
    Svf f[2];
    float ph = 0, env = 0;
};

// ---------------------------------------------------------------------------
class StereoEffect : public Effect {
public:
    std::string typeId() const override { return "stereo"; }
    std::string name() const override { return "Imagem Estéreo"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            P("Ganho", -24, 24, 0, "dB"), P("Largura", 0, 2, 1), P("Pan", -1, 1, 0),
            P("Mono", 0, 1, 0, "", PF_TOGGLE), P("Inverter E", 0, 1, 0, "", PF_TOGGLE),
            P("Inverter D", 0, 1, 0, "", PF_TOGGLE)};
        return ps;
    }
    void process(float* L, float* R, int n, const ProcessContext&) override {
        float g = dbToLin(p[0]), w = p[3] > 0.5f ? 0.f : p[1];
        float a = (p[2] + 1) * (float)PI / 4, gl = std::cos(a) * 1.4142f, gr = std::sin(a) * 1.4142f;
        float il = p[4] > 0.5f ? -1.f : 1.f, ir = p[5] > 0.5f ? -1.f : 1.f;
        for (int i = 0; i < n; ++i) {
            float m = (L[i] + R[i]) * 0.5f, s = (L[i] - R[i]) * 0.5f * w;
            L[i] = (m + s) * g * gl * il;
            R[i] = (m - s) * g * gr * ir;
        }
    }
};


// ---------------------------------------------------------------------------
// Deslocador de afinação granular (duas leituras com janelas complementares)
struct GrainShifter {
    DelayLine dl;
    float phase = 0;
    void init(int maxSamples) { dl.init(maxSamples); phase = 0; }
    inline float proc(float x, float ratio, float grainS) {
        dl.push(x);
        phase += (1.f - ratio) / grainS;
        phase -= std::floor(phase);
        float p2 = phase + 0.5f; if (p2 >= 1) p2 -= 1;
        float w1 = std::sin((float)PI * phase), w2 = std::sin((float)PI * p2);
        w1 *= w1; w2 *= w2;
        return dl.read(phase * grainS + 2) * w1 + dl.read(p2 * grainS + 2) * w2;
    }
};

class PitchShiftEffect : public Effect {
public:
    std::string typeId() const override { return "pitchshift"; }
    std::string name() const override { return "Pitch Shifter"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            P("Semitons", -12, 12, 0, "st", PF_INT), P("Cents", -100, 100, 0, "ct"),
            P("Grão", 15, 120, 50, "ms"), P("Mix", 0, 1, 1)};
        return ps;
    }
    void prepare(double sr, int mb) override { Effect::prepare(sr, mb); g[0].init((int)(sr * 0.25)); g[1].init((int)(sr * 0.25)); }
    void reset() override { g[0].dl.clear(); g[1].dl.clear(); }
    void process(float* L, float* R, int n, const ProcessContext&) override {
        float ratio = std::pow(2.f, (p[0] + p[1] / 100.f) / 12.f);
        float grain = p[2] * 0.001f * (float)sr_, mix = p[3];
        for (int i = 0; i < n; ++i) {
            float l = g[0].proc(L[i], ratio, grain), r = g[1].proc(R[i], ratio, grain);
            L[i] = L[i] * (1 - mix) + l * mix;
            R[i] = R[i] * (1 - mix) + r * mix;
        }
    }

private:
    GrainShifter g[2];
};

// Correção de afinação em tempo real (para vozes e instrumentos monofônicos)
class PitchCorrectEffect : public Effect {
public:
    std::string typeId() const override { return "pitchcorrect"; }
    std::string name() const override { return "Correção de Afinação"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<std::string> roots = {"Do projeto", "Dó", "Dó#", "Ré", "Mib", "Mi", "Fá", "Fá#", "Sol", "Láb", "Lá", "Sib", "Si"};
        static std::vector<std::string> scales;
        if (scales.empty()) { scales.push_back("Do projeto"); for (auto& x : scaleNames()) scales.push_back(x); }
        static std::vector<ParamInfo> ps = {
            P("Tônica", 0, 12, 0, "", PF_INT, roots), P("Escala", 0, (float)scales.size() - 1, 0, "", PF_INT, scales),
            P("Velocidade", 0, 1, 0.25f), P("Intensidade", 0, 1, 1),
            P("Tipo de voz", 0, 2, 1, "", PF_INT, {"Grave", "Média", "Aguda"}), P("Ajuste fino", -50, 50, 0, "ct")};
        return ps;
    }
    void prepare(double sr, int mb) override {
        Effect::prepare(sr, mb);
        g[0].init((int)(sr * 0.2)); g[1].init((int)(sr * 0.2));
        buf.assign(2048, 0.f); bw = 0; hopCount = 0; ratio = 1; target = 1; detected = 0;
    }
    void reset() override { g[0].dl.clear(); g[1].dl.clear(); std::fill(buf.begin(), buf.end(), 0.f); ratio = target = 1; }
    float detectedHz() const { return detected; }
    void process(float* L, float* R, int n, const ProcessContext& ctx) override {
        int root = p[0] < 0.5f ? ctx.keyRoot : (int)p[0] - 1;
        int scale = p[1] < 0.5f ? (ctx.keyMinor ? 1 : 0) : (int)p[1] - 1;
        static const float lo[] = {60, 80, 150}, hi[] = {400, 800, 1300};
        int vt = clampv((int)p[4], 0, 2);
        double srd = sr_ / 2;   // detecção em taxa reduzida
        float coef = std::exp(-1.f / (1.f + p[2] * 40.f));   // por salto de análise
        for (int i = 0; i < n; ++i) {
            if (i % 2 == 0) {
                buf[bw] = (L[i] + R[i]) * 0.5f;
                if (++bw >= (int)buf.size()) bw = 0;
                if (++hopCount >= 256) { hopCount = 0; analyze(srd, lo[vt], hi[vt], root, scale); }
            }
            ratio = ratio * coef + target * (1 - coef);
            float r = 1 + (ratio - 1) * p[3];
            float period = detected > 0 ? (float)(sr_ / detected) : (float)(sr_ * 0.01);
            float grain = clampv(period * 2.5f, (float)(sr_ * 0.012), (float)(sr_ * 0.05));
            L[i] = g[0].proc(L[i], r, grain);
            R[i] = g[1].proc(R[i], r, grain);
        }
    }

private:
    void analyze(double srd, float fmin, float fmax, int root, int scale) {
        const int W = 512;
        int N = (int)buf.size();
        float x[1024];
        for (int k = 0; k < 1024; ++k) x[k] = buf[(bw - 1024 + k + N) % N];
        float rms = 0;
        for (int k = 0; k < W; ++k) rms += x[k] * x[k];
        rms = std::sqrt(rms / W);
        int minLag = std::max(2, (int)(srd / fmax)), maxLag = std::min(1024 - W - 1, (int)(srd / fmin));
        if (rms < 0.01f || maxLag <= minLag) { target = 1; detected = 0; return; }
        float run = 0, prevD = 1;
        int best = -1;
        std::vector<float> dvals(maxLag + 2, 1.f);
        for (int tau = 1; tau <= maxLag; ++tau) {
            float s = 0;
            for (int k = 0; k < W; ++k) { float df = x[k] - x[k + tau]; s += df * df; }
            run += s;
            float d = run > 0 ? s * tau / run : 1.f;
            dvals[tau] = d;
            if (tau > minLag && best < 0 && prevD < 0.2f && d > prevD) { best = tau - 1; break; }
            prevD = d;
        }
        if (best < 0) { target = 1; detected = 0; return; }
        float a = dvals[best - 1], b = dvals[best], c = dvals[best + 1];
        float den = a - 2 * b + c, tf = (float)best;
        if (std::fabs(den) > 1e-9f) tf += 0.5f * (a - c) / den;
        float hz = (float)(srd / tf);
        detected = hz;
        float midi = 69 + 12 * std::log2(hz / 440.f) - p[5] / 100.f;
        int nearest = (int)std::lround(midi);
        int snapped = snapToScale(nearest, root, scale, 0);
        target = std::pow(2.f, (snapped - midi) / 12.f);
    }
    GrainShifter g[2];
    std::vector<float> buf;
    int bw = 0, hopCount = 0;
    float ratio = 1, target = 1, detected = 0;
};

// ---------------------------------------------------------------------------
static std::vector<EffectDesc> baseEffects() {
    return {
        {"eq", "EQ Paramétrico", "Equalização"},
        {"autofilter", "Filtro Automático", "Filtros"},
        {"comp", "Compressor", "Dinâmica"},
        {"limiter", "Limitador", "Dinâmica"},
        {"gate", "Porta de Ruído", "Dinâmica"},
        {"sat", "Saturação", "Distorção"},
        {"chorus", "Chorus / Flanger", "Modulação"},
        {"phaser", "Phaser", "Modulação"},
        {"tremolo", "Tremolo / Auto-pan", "Modulação"},
        {"delay", "Eco (Delay)", "Tempo"},
        {"reverb", "Espaço (Reverb)", "Tempo"},
        {"pitchcorrect", "Correção de Afinação", "Afinação"},
        {"pitchshift", "Pitch Shifter", "Afinação"},
        {"stereo", "Imagem Estéreo", "Utilitários"},
    };
}
std::vector<EffectDesc> builtinEffects() { auto v = baseEffects(); appendProEffects(v); return v; }

std::unique_ptr<Effect> createEffect(const std::string& id) {
    std::unique_ptr<Effect> e;
    if (id == "eq") e.reset(new EqEffect);
    else if (id == "comp") e.reset(new CompEffect);
    else if (id == "gate") e.reset(new GateEffect);
    else if (id == "sat") e.reset(new SaturationEffect);
    else if (id == "chorus") e.reset(new ChorusEffect);
    else if (id == "phaser") e.reset(new PhaserEffect);
    else if (id == "delay") e.reset(new DelayEffect);
    else if (id == "reverb") e.reset(new ReverbEffect);
    else if (id == "limiter") e.reset(new LimiterEffect);
    else if (id == "tremolo") e.reset(new TremoloEffect);
    else if (id == "autofilter") e.reset(new AutoFilterEffect);
    else if (id == "stereo") e.reset(new StereoEffect);
    else if (id == "pitchshift") e.reset(new PitchShiftEffect);
    else if (id == "pitchcorrect") e.reset(new PitchCorrectEffect);
    else if (auto pe = createProEffect(id)) return pe;
    else if (id.rfind("ladspa:", 0) == 0) return createLadspaEffect(id);
    else if (id.rfind("lv2:", 0) == 0) return createLv2Effect(id);
    else if (id.rfind("clap:", 0) == 0) return createClapEffect(id);
    else if (id.rfind("vst3:", 0) == 0) return createVst3Effect(id);
    if (e) e->initDefaults();
    return e;
}

}  // namespace sn
