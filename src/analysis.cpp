// Sinusoïdale — análise e processamento offline de áudio
#include "analysis.h"
#include <algorithm>
#include <cmath>
#include "common.h"

namespace sn {

// ---------------------------------------------------------------------------
// WSOLA: sobreposição e soma com busca de similaridade da forma de onda
static std::vector<float> wsola(const float* x, size_t frames, int sr, double ratio) {
    std::vector<float> out;
    if (frames < 16 || ratio <= 0) return out;
    int N = sr >= 88000 ? 4096 : 2048;           // tamanho do quadro (~43 ms)
    int Hs = N / 2;                               // salto de síntese (janela de Hann com 50% de sobreposição)
    double Ha = Hs / ratio;                       // salto de análise
    int delta = N / 4;                            // tolerância de busca
    size_t outFrames = (size_t)(frames * ratio) + N;
    out.assign(outFrames * 2, 0.f);
    std::vector<float> win(N);
    for (int i = 0; i < N; ++i) win[i] = 0.5f - 0.5f * std::cos((float)TWO_PI * i / N);
    // sinal mono decimado por 4 para a busca rápida
    const int D = 4;
    size_t nd = frames / D;
    std::vector<float> mono(nd);
    for (size_t i = 0; i < nd; ++i) {
        float s = 0;
        for (int k = 0; k < D; ++k) s += x[(i * D + k) * 2] + x[(i * D + k) * 2 + 1];
        mono[i] = s;
    }
    auto at = [&](long i, int c) -> float { return (i >= 0 && (size_t)i < frames) ? x[i * 2 + c] : 0.f; };
    long prevPos = 0;
    size_t k = 0;
    for (;; ++k) {
        size_t outPos = k * Hs;
        if (outPos + N > outFrames) break;
        double nominal = k * Ha;
        if (nominal > frames) break;
        long best = (long)nominal;
        if (k > 0) {
            long natural = prevPos + Hs;   // continuação natural do quadro anterior
            long lo = (long)nominal - delta, hi = (long)nominal + delta;
            double bestScore = -1e30;
            int L = N / D / 2;
            long nat = natural / D;
            for (long c = lo / D; c <= hi / D; ++c) {
                double s = 0;
                for (int i = 0; i < L; i += 2) {
                    long a = c + i, b = nat + i;
                    if (a < 0 || b < 0 || (size_t)a >= nd || (size_t)b >= nd) continue;
                    s += mono[a] * mono[b];
                }
                if (s > bestScore) { bestScore = s; best = c * D; }
            }
            // refinamento em resolução total
            long coarse = best;
            bestScore = -1e30;
            for (long c = coarse - D; c <= coarse + D; ++c) {
                double s = 0;
                for (int i = 0; i < N / 2; i += 4) s += (at(c + i, 0) + at(c + i, 1)) * (at(natural + i, 0) + at(natural + i, 1));
                if (s > bestScore) { bestScore = s; best = c; }
            }
        }
        for (int i = 0; i < N; ++i) {
            float w = win[i];
            out[(outPos + i) * 2] += at(best + i, 0) * w;
            out[(outPos + i) * 2 + 1] += at(best + i, 1) * w;
        }
        prevPos = best;
    }
    out.resize((size_t)(frames * ratio) * 2);
    return out;
}

static std::vector<float> resample(const std::vector<float>& x, double factor) {
    // factor > 1 acelera (encurta e sobe a afinação)
    size_t in = x.size() / 2;
    size_t n = (size_t)(in / factor);
    std::vector<float> out(n * 2);
    for (size_t i = 0; i < n; ++i) {
        double p = i * factor;
        size_t k = (size_t)p;
        float f = (float)(p - k);
        for (int c = 0; c < 2; ++c) {
            float a = k < in ? x[k * 2 + c] : 0.f, b = k + 1 < in ? x[(k + 1) * 2 + c] : a;
            out[i * 2 + c] = a + (b - a) * f;
        }
    }
    return out;
}

std::vector<float> stretchAndShift(const float* stereo, size_t frames, int sr, double timeRatio, double semitones) {
    double pitch = std::pow(2.0, semitones / 12.0);
    double r = timeRatio * pitch;
    std::vector<float> y;
    if (std::fabs(r - 1.0) < 1e-4) y.assign(stereo, stereo + frames * 2);
    else y = wsola(stereo, frames, sr, r);
    if (std::fabs(pitch - 1.0) > 1e-4) y = resample(y, pitch);
    return y;
}

// ---------------------------------------------------------------------------
static std::vector<float> onsetEnvelope(const Sample& s, int hop) {
    size_t nh = s.frames / hop;
    std::vector<float> env(nh, 0.f);
    // fluxo espectral simplificado: diferença positiva de energia em 3 bandas (filtros de 1ª ordem)
    float lpS = 0, hpPrev = 0, hpS = 0;
    float aL = std::exp(-TWO_PI * 200.0 / s.sampleRate), aH = std::exp(-TWO_PI * 3000.0 / s.sampleRate);
    std::vector<float> prev(3, 0.f);
    for (size_t h = 0; h < nh; ++h) {
        float e[3] = {0, 0, 0};
        for (int i = 0; i < hop; ++i) {
            size_t f = h * hop + i;
            float m = (s.data[f * 2] + s.data[f * 2 + 1]) * 0.5f;
            lpS = (float)(aL * lpS + (1 - aL) * m);
            float hp = (float)(aH * (hpS + m - hpPrev));
            hpPrev = m; hpS = hp;
            float mid = m - lpS - hp;
            e[0] += lpS * lpS; e[1] += mid * mid; e[2] += hp * hp;
        }
        float flux = 0;
        for (int b = 0; b < 3; ++b) {
            float lg = std::log(1e-9f + e[b]);
            flux += std::max(0.f, lg - prev[b]) * (b == 0 ? 1.2f : 1.f);
            prev[b] = lg;
        }
        env[h] = flux;
    }
    // remove a média móvel (realça picos)
    std::vector<float> out(nh);
    int W = 8;
    for (size_t h = 0; h < nh; ++h) {
        float m = 0; int c = 0;
        for (long k = (long)h - W; k <= (long)h + W; ++k) if (k >= 0 && (size_t)k < nh) { m += env[k]; ++c; }
        out[h] = std::max(0.f, env[h] - m / std::max(1, c));
    }
    return out;
}

TempoEstimate detectTempo(const Sample& s) {
    TempoEstimate r;
    if (s.frames < (size_t)s.sampleRate * 2) return r;
    const int hop = 512;
    auto env = onsetEnvelope(s, hop);
    double fps = (double)s.sampleRate / hop;
    int minLag = (int)(fps * 60.0 / 200.0), maxLag = (int)(fps * 60.0 / 55.0);
    if ((int)env.size() < maxLag * 3) return r;
    std::vector<double> ac(maxLag + 1, 0);
    double e0 = 0;
    for (float v : env) e0 += v * v;
    if (e0 <= 0) return r;
    for (int lag = minLag; lag <= maxLag; ++lag) {
        double sum = 0;
        for (size_t i = lag; i < env.size(); ++i) sum += env[i] * env[i - lag];
        ac[lag] = sum / e0;
    }
    int best = minLag;
    double bestScore = -1;
    for (int lag = minLag; lag <= maxLag; ++lag) {
        double bpm = 60.0 * fps / lag;
        // reforço por harmônicos (2x e 4x o período) e preferência suave por 90–140 BPM
        double sc = ac[lag];
        if (lag * 2 <= maxLag) sc += 0.5 * ac[lag * 2];
        if (lag / 2 >= minLag) sc += 0.25 * ac[lag / 2];
        double pref = std::exp(-std::pow(std::log2(bpm / 115.0), 2) * 1.5);
        sc *= 0.6 + 0.4 * pref;
        if (sc > bestScore) { bestScore = sc; best = lag; }
    }
    // interpolação parabólica do pico
    double lagF = best;
    if (best > minLag && best < maxLag) {
        double a = ac[best - 1], b = ac[best], c = ac[best + 1];
        double den = a - 2 * b + c;
        if (std::fabs(den) > 1e-12) lagF += 0.5 * (a - c) / den;
    }
    r.bpm = 60.0 * fps / lagF;
    // arredonda para 0,5 BPM se estiver muito perto (loops costumam ter andamento inteiro)
    double rounded = std::round(r.bpm * 2) / 2;
    if (std::fabs(rounded - r.bpm) < 0.3) r.bpm = rounded;
    double mean = 0;
    for (int lag = minLag; lag <= maxLag; ++lag) mean += ac[lag];
    mean /= (maxLag - minLag + 1);
    r.confidence = (float)clampv((ac[best] - mean) / std::max(1e-9, ac[best]) * 1.5, 0.0, 1.0);
    return r;
}

std::vector<size_t> detectOnsets(const Sample& s, int maxCount, float sensitivity) {
    const int hop = 256;
    auto env = onsetEnvelope(s, hop);
    std::vector<size_t> out;
    if (env.empty()) return out;
    float mx = *std::max_element(env.begin(), env.end());
    if (mx <= 0) return {0};
    float thr = mx * (0.5f - 0.42f * clampv(sensitivity, 0.f, 1.f));
    int minGap = (int)(0.06 * s.sampleRate / hop);
    std::vector<std::pair<float, size_t>> peaks;
    for (size_t h = 1; h + 1 < env.size(); ++h)
        if (env[h] > thr && env[h] >= env[h - 1] && env[h] >= env[h + 1]) peaks.push_back({env[h], h});
    std::sort(peaks.begin(), peaks.end(), [](auto& a, auto& b) { return a.first > b.first; });
    std::vector<size_t> chosen;
    for (auto& p : peaks) {
        bool ok = true;
        for (size_t c : chosen) if ((long)std::labs((long)c - (long)p.second) < minGap) { ok = false; break; }
        if (ok) chosen.push_back(p.second);
        if ((int)chosen.size() >= maxCount) break;
    }
    std::sort(chosen.begin(), chosen.end());
    for (size_t h : chosen) {
        // recua até o cruzamento por zero mais próximo para evitar cliques
        size_t f = h > 0 ? (h - 1) * hop : 0;
        while (f > 0 && f + 1 < s.frames && (s.data[f * 2] > 0) == (s.data[(f - 1) * 2] > 0) && h * hop - f < (size_t)hop) --f;
        out.push_back(f);
    }
    if (out.empty() || out.front() > (size_t)(0.03 * s.sampleRate)) out.insert(out.begin(), 0);
    if ((int)out.size() > maxCount) out.resize(maxCount);
    return out;
}

// ---------------------------------------------------------------------------
// Flex pitch
std::vector<DetectedNote> detectPitchNotes(const Sample& s) {
    std::vector<DetectedNote> notes;
    const int D = 4;                         // análise em taxa reduzida
    double srd = (double)s.sampleRate / D;
    size_t nd = s.frames / D;
    std::vector<float> x(nd);
    for (size_t i = 0; i < nd; ++i) {
        float v = 0;
        for (int k = 0; k < D; ++k) v += s.data[(i * D + k) * 2] + s.data[(i * D + k) * 2 + 1];
        x[i] = v / (2 * D);
    }
    const int W = 384, hop = (int)(srd * 0.01);
    int minLag = (int)(srd / 1000), maxLag = (int)(srd / 65);
    std::vector<float> track;   // altura MIDI por salto (0 = sem altura)
    std::vector<float> dv(maxLag + 2);
    for (size_t pos = 0; pos + W + maxLag + 1 < nd; pos += hop) {
        const float* f = &x[pos];
        float rms = 0;
        for (int k = 0; k < W; ++k) rms += f[k] * f[k];
        rms = std::sqrt(rms / W);
        float midi = 0;
        if (rms > 0.008f) {
            float run = 0;
            int best = -1;
            for (int tau = 1; tau <= maxLag; ++tau) {
                float sum = 0;
                for (int k = 0; k < W; ++k) { float d = f[k] - f[k + tau]; sum += d * d; }
                run += sum;
                dv[tau] = run > 0 ? sum * tau / run : 1.f;
                if (tau > minLag + 1 && dv[tau - 1] < 0.15f && dv[tau] > dv[tau - 1]) { best = tau - 1; break; }
            }
            if (best > 1) {
                float a = dv[best - 1], b = dv[best], c = dv[best + 1], den = a - 2 * b + c, tf = (float)best;
                if (std::fabs(den) > 1e-9f) tf += 0.5f * (a - c) / den;
                midi = 69 + 12 * std::log2((float)(srd / tf) / 440.f);
            }
        }
        track.push_back(midi);
    }
    double hopSec = (double)hop / srd;
    size_t i = 0;
    while (i < track.size()) {
        if (track[i] <= 0) { ++i; continue; }
        size_t j = i;
        std::vector<float> vals;
        float ref = track[i];
        while (j < track.size() && track[j] > 0 && std::fabs(track[j] - ref) < 0.75f) {
            vals.push_back(track[j]);
            // referência acompanha vibrato lento
            ref = ref * 0.9f + track[j] * 0.1f;
            ++j;
        }
        if (vals.size() * hopSec >= 0.06) {
            std::vector<float> sorted = vals;
            std::nth_element(sorted.begin(), sorted.begin() + sorted.size() / 2, sorted.end());
            DetectedNote dn;
            dn.start = i * hopSec;
            dn.end = j * hopSec;
            dn.midi = sorted[sorted.size() / 2];
            dn.curve = vals;
            notes.push_back(dn);
        }
        i = std::max(j, i + 1);
    }
    return notes;
}

std::vector<float> applyPitchShifts(const Sample& s, const std::vector<PitchShiftSeg>& segs) {
    // deslocador granular com razão variável no tempo (transições de 25 ms)
    std::vector<float> out(s.data.size());
    size_t n = s.frames;
    std::vector<float> ratio(n, 1.f);
    for (auto& g : segs) {
        size_t a = (size_t)std::max(0.0, g.start * s.sampleRate), b = std::min(n, (size_t)std::max(0.0, g.end * s.sampleRate));
        float r = std::pow(2.f, g.semis / 12.f);
        for (size_t i = a; i < b; ++i) ratio[i] = r;
    }
    float c = std::exp(-1.f / (0.025f * s.sampleRate));
    float cur = 1;
    for (size_t i = 0; i < n; ++i) { cur = cur * c + ratio[i] * (1 - c); ratio[i] = cur; }
    int N = (int)(s.sampleRate * 0.2);
    std::vector<float> buf[2] = {std::vector<float>(N, 0.f), std::vector<float>(N, 0.f)};
    int w = 0;
    float phase = 0, grain = (float)(s.sampleRate * 0.04);
    auto rd = [&](int ch, float d) {
        float rp = (float)w - d;
        while (rp < 0) rp += N;
        int i0 = (int)rp;
        float fr = rp - i0;
        int i1 = (i0 + 1) % N;
        return buf[ch][i0 % N] + (buf[ch][i1] - buf[ch][i0 % N]) * fr;
    };
    // atraso fixo do granulador compensado no fim (lê adiantado)
    int lat = (int)(grain * 0.5f) + 2;
    for (size_t i = 0; i < n + lat; ++i) {
        float r = ratio[std::min(i, n - 1)];
        for (int ch = 0; ch < 2; ++ch) buf[ch][w] = i < n ? s.data[i * 2 + ch] : 0.f;
        if (++w >= N) w = 0;
        float o[2];
        if (std::fabs(r - 1.f) < 1e-4f && std::fabs(phase) < 1e-6f) {
            for (int ch = 0; ch < 2; ++ch) o[ch] = rd(ch, (float)lat);
        } else {
            phase += (1.f - r) / grain;
            phase -= std::floor(phase);
            float p2 = phase + 0.5f; if (p2 >= 1) p2 -= 1;
            float w1 = std::sin((float)PI * phase), w2 = std::sin((float)PI * p2);
            w1 *= w1; w2 *= w2;
            for (int ch = 0; ch < 2; ++ch) o[ch] = rd(ch, phase * grain + 2) * w1 + rd(ch, p2 * grain + 2) * w2;
            if (std::fabs(r - 1.f) < 1e-4f) phase *= 0.999f;
        }
        if (i >= (size_t)lat) for (int ch = 0; ch < 2; ++ch) out[(i - lat) * 2 + ch] = o[ch];
    }
    return out;
}

// ---------------------------------------------------------------------------
// Filtro de ponderação K (pré-filtro de prateleira + passa-altas RLB), calculado para qualquer taxa
static void kCoeffs(int sr, double* s, double* h) {
    {
        double f0 = 1681.974450955533, G = 3.999843853973347, Q = 0.7071752369554196;
        double K = std::tan(PI * f0 / sr), Vh = std::pow(10.0, G / 20.0), Vb = std::pow(Vh, 0.4996667741545416);
        double a0 = 1.0 + K / Q + K * K;
        s[0] = (Vh + Vb * K / Q + K * K) / a0; s[1] = 2.0 * (K * K - Vh) / a0; s[2] = (Vh - Vb * K / Q + K * K) / a0;
        s[3] = 2.0 * (K * K - 1.0) / a0; s[4] = (1.0 - K / Q + K * K) / a0;
    }
    {
        double f0 = 38.13547087602444, Q = 0.5003270373238773;
        double K = std::tan(PI * f0 / sr);
        double a0 = 1.0 + K / Q + K * K;
        h[0] = 1.0; h[1] = -2.0; h[2] = 1.0;
        h[3] = 2.0 * (K * K - 1.0) / a0; h[4] = (1.0 - K / Q + K * K) / a0;
    }
}

static double powToLufs(double p) { return p <= 1e-12 ? -70.0 : -0.691 + 10.0 * std::log10(p); }

static double gatedIntegrated(const std::vector<double>& blocks) {
    std::vector<double> g1;
    for (double p : blocks) if (powToLufs(p) > -70) g1.push_back(p);
    if (g1.empty()) return -70;
    double m = 0;
    for (double p : g1) m += p;
    m /= g1.size();
    double rel = powToLufs(m) - 10;
    double m2 = 0; int n2 = 0;
    for (double p : g1) if (powToLufs(p) > rel) { m2 += p; ++n2; }
    return n2 ? powToLufs(m2 / n2) : -70;
}

LoudnessResult measureLoudness(const float* x, size_t frames, int sr) {
    LoudnessResult r;
    double s[5], h[5];
    kCoeffs(sr, s, h);
    std::vector<double> kw(frames, 0);   // soma de potência dos dois canais ponderados
    float peak = 0;
    // bandas para análise de equilíbrio tonal (filtros de 1ª ordem)
    double bandE[4] = {0, 0, 0, 0};
    double l1 = 0, l2 = 0, l3 = 0;
    double c1 = std::exp(-TWO_PI * 150.0 / sr), c2 = std::exp(-TWO_PI * 800.0 / sr), c3 = std::exp(-TWO_PI * 5000.0 / sr);
    for (int c = 0; c < 2; ++c) {
        double z1a = 0, z2a = 0, z1b = 0, z2b = 0;
        for (size_t i = 0; i < frames; ++i) {
            double v = x[i * 2 + c];
            peak = std::max(peak, (float)std::fabs(v));
            double y = s[0] * v + z1a;
            z1a = s[1] * v - s[3] * y + z2a; z2a = s[2] * v - s[4] * y;
            double w = h[0] * y + z1b;
            z1b = h[1] * y - h[3] * w + z2b; z2b = h[2] * y - h[4] * w;
            kw[i] += w * w;
            if (c == 0) {
                double m = (x[i * 2] + x[i * 2 + 1]) * 0.5;
                l1 = c1 * l1 + (1 - c1) * m; l2 = c2 * l2 + (1 - c2) * m; l3 = c3 * l3 + (1 - c3) * m;
                double b0 = l1, b1 = l2 - l1, b2 = l3 - l2, b3 = m - l3;
                bandE[0] += b0 * b0; bandE[1] += b1 * b1; bandE[2] += b2 * b2; bandE[3] += b3 * b3;
            }
        }
    }
    r.samplePeakDb = linToDb(peak);
    size_t bl = (size_t)(0.4 * sr), step = (size_t)(0.1 * sr);
    std::vector<double> blocks;
    std::vector<double> prefix(frames + 1, 0);
    for (size_t i = 0; i < frames; ++i) prefix[i + 1] = prefix[i] + kw[i];
    for (size_t st = 0; st + bl <= frames; st += step) blocks.push_back((prefix[st + bl] - prefix[st]) / bl);
    r.integrated = gatedIntegrated(blocks);
    // curto prazo (3 s) e faixa de loudness
    size_t sl = (size_t)(3 * sr);
    std::vector<double> st3;
    for (size_t st = 0; st + sl <= frames; st += step) {
        double l = powToLufs((prefix[st + sl] - prefix[st]) / sl);
        r.shortTermMax = std::max(r.shortTermMax, l);
        if (l > -70) st3.push_back(l);
    }
    if (st3.size() > 4) {
        double mean = 0;
        for (double l : st3) mean += std::pow(10.0, l / 10);
        double rel = 10 * std::log10(mean / st3.size()) - 20;
        std::vector<double> g;
        for (double l : st3) if (l > rel) g.push_back(l);
        std::sort(g.begin(), g.end());
        if (g.size() > 4) r.lra = g[(size_t)(g.size() * 0.95)] - g[(size_t)(g.size() * 0.10)];
    }
    double tot = bandE[0] + bandE[1] + bandE[2] + bandE[3];
    for (int b = 0; b < 4; ++b) r.bands[b] = 10 * std::log10(std::max(1e-12, bandE[b] / std::max(1e-12, tot)));
    return r;
}

// ---------------------------------------------------------------------------
void LoudnessMeter::reset(int sr) {
    sr_ = sr;
    double s[5], h[5];
    kCoeffs(sr, s, h);
    f1_ = {s[0], s[1], s[2], s[3], s[4], {0, 0}, {0, 0}};
    f2_ = {h[0], h[1], h[2], h[3], h[4], {0, 0}, {0, 0}};
    blockPow_.clear();
    gated_.clear();
    acc_ = 0; accN_ = 0;
    blockLen_ = (size_t)(sr * 0.1);
    mom_ = st_ = -70;
    peak_ = -120;
}

void LoudnessMeter::push(const float* x, size_t frames) {
    for (size_t i = 0; i < frames; ++i) {
        double p = 0;
        for (int c = 0; c < 2; ++c) {
            double v = x[i * 2 + c];
            peak_ = std::max(peak_, (double)linToDb((float)std::fabs(v)));
            double y = f1_.b0 * v + f1_.z1[c];
            f1_.z1[c] = f1_.b1 * v - f1_.a1 * y + f1_.z2[c]; f1_.z2[c] = f1_.b2 * v - f1_.a2 * y;
            double w = f2_.b0 * y + f2_.z1[c];
            f2_.z1[c] = f2_.b1 * y - f2_.a1 * w + f2_.z2[c]; f2_.z2[c] = f2_.b2 * y - f2_.a2 * w;
            p += w * w;
        }
        acc_ += p;
        if (++accN_ >= blockLen_) {
            blockPow_.push_back(acc_ / accN_);
            acc_ = 0; accN_ = 0;
            if (blockPow_.size() > 30) blockPow_.erase(blockPow_.begin());
            size_t n = blockPow_.size();
            if (n >= 4) {
                double m = 0;
                for (size_t k = n - 4; k < n; ++k) m += blockPow_[k];
                mom_ = powToLufs(m / 4);
                gated_.push_back(m / 4);
            }
            double m3 = 0;
            for (double v : blockPow_) m3 += v;
            st_ = powToLufs(m3 / n);
        }
    }
}

double LoudnessMeter::integrated() const { return gatedIntegrated(gated_); }

}  // namespace sn
