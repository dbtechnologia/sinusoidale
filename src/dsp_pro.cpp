// Sinusoïdale — efeitos profissionais: reverb por convolução, EQ de canal com analisador,
// compressor multibanda, de-esser, expansor, amplificador + caixa, caixa rotativa,
// eco de fita, lo-fi e excitador. Todos originais, processados em tempo real.
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>
#include "audiofile.h"
#include "dsp.h"
#include "fft.h"

namespace sn {

static ParamInfo PG(const char* g, const char* n, float mn, float mx, float d, const char* u = "", int f = PF_NONE,
                    std::vector<std::string> ch = {}) {
    ParamInfo p;
    p.group = g; p.name = n; p.min = mn; p.max = mx; p.def = d; p.unit = u; p.flags = f; p.choices = std::move(ch);
    if (!p.choices.empty()) { p.min = 0; p.max = (float)p.choices.size() - 1; p.flags |= PF_INT; }
    return p;
}
static inline float coefMs(float ms, double sr) { return (float)std::exp(-1.0 / (std::max(0.01f, ms) * 0.001 * sr)); }
static inline float fastTanh(float x) {
    x = clampv(x, -4.5f, 4.5f);
    float x2 = x * x;
    return x * (27.f + x2) / (27.f + 9.f * x2);
}

// filtro Linkwitz-Riley de 4ª ordem (dois Butterworth em cascata), estéreo
struct LR4 {
    Biquad a, b;
    void set(bool hp, double sr, double f) {
        a.set(hp ? Biquad::HP : Biquad::LP, sr, f, 0.70710678, 0);
        b.set(hp ? Biquad::HP : Biquad::LP, sr, f, 0.70710678, 0);
    }
    inline float proc(float x, int c) { return b.proc(a.proc(x, c), c); }
    void reset() { a.reset(); b.reset(); }
};

// ===========================================================================
// Reverb por convolução (respostas sintetizadas ou carregadas de arquivo)
// Convolução particionada em dois níveis: cabeça com blocos de 256 e cauda com blocos de 4096,
// cuja soma é distribuída ao longo dos blocos para não gerar picos de processamento.
namespace {
constexpr int HB = 256;              // bloco da cabeça
constexpr int HN = HB * 2;           // FFT da cabeça
constexpr int HEADP = 16;            // partições da cabeça (cobrem 4096 amostras)
constexpr int TB = HB * HEADP;       // bloco da cauda (4096)
constexpr int TN = TB * 2;           // FFT da cauda
constexpr int OUTRING = 32768;

struct ConvKernel {
    int len = 0;
    int nTail = 0;                           // partições da cauda (k = 1..nTail)
    std::vector<Cpx> head[2];                // HEADP * (HN/2+1)
    std::vector<Cpx> tail[2];                // nTail * (TN/2+1)
};

struct IrSettings {
    float type = 3, decay = 2.2f, predelay = 20, early = 0.5f, damp = 7000, reverse = 0;
    bool operator==(const IrSettings& o) const {
        return type == o.type && decay == o.decay && predelay == o.predelay && early == o.early && damp == o.damp && reverse == o.reverse;
    }
};

const std::vector<std::string>& irTypes() {
    static std::vector<std::string> v = {"Sala pequena", "Estúdio", "Câmara", "Salão de concertos", "Catedral", "Placa", "Mola", "Arquivo (IR)"};
    return v;
}

// sintetiza uma resposta ao impulso estéreo
void synthIr(const IrSettings& s, double sr, std::vector<float>& L, std::vector<float>& R) {
    struct Model { int erCount; float erSpanMs, erLevel, dampMul, attackMs, lowMul; } models[] = {
        {10, 18, 0.9f, 0.8f, 2, 1.0f},    // sala pequena
        {14, 30, 0.7f, 1.0f, 4, 1.1f},    // estúdio
        {18, 45, 0.6f, 0.9f, 6, 1.2f},    // câmara
        {24, 80, 0.5f, 0.85f, 12, 1.35f}, // salão
        {30, 120, 0.4f, 0.7f, 25, 1.5f},  // catedral
        {0, 0, 0.0f, 1.6f, 1, 0.9f},      // placa
        {4, 25, 0.3f, 1.1f, 3, 0.8f},     // mola
    };
    int ti = clampv((int)s.type, 0, 6);
    const Model& m = models[ti];
    double T60 = s.decay;
    int pre = (int)(s.predelay * 0.001 * sr);
    int len = std::min((int)(sr * 12), pre + (int)(sr * (T60 * 1.25 + m.erSpanMs * 0.001)) + 64);
    L.assign(len, 0.f);
    R.assign(len, 0.f);
    for (int c = 0; c < 2; ++c) {
        std::vector<float>& h = c ? R : L;
        Rng rng(c ? 0x51ED270Bu : 0x2545F491u);
        // reflexões iniciais
        for (int k = 0; k < m.erCount; ++k) {
            float t = m.erSpanMs * 0.001f * std::pow(rng.uni(), 0.7f);
            int idx = pre + (int)(t * sr);
            if (idx >= len) continue;
            float a = s.early * m.erLevel * std::pow(0.82f, (float)k) * (rng.uni() < 0.5f ? -1.f : 1.f);
            h[idx] += a;
            if (idx + 1 < len) h[idx + 1] += a * 0.35f;
        }
        // cauda: ruído com decaimento exponencial e escurecimento progressivo
        int tailStart = pre + (int)(m.erSpanMs * 0.0003 * sr);
        double k60 = 6.907755 / (T60 * sr), kLow = 6.907755 / (T60 * m.lowMul * sr);
        double damp = std::max(500.0, (double)s.damp * m.dampMul);
        float lp = 0, lpLow = 0, hfState = 0;
        float atk = std::max(1.f, m.attackMs * 0.001f * (float)sr);
        float lowCoef = (float)std::exp(-TWO_PI * 250.0 / sr);
        float lpCoef = 0;
        for (int i = tailStart; i < len; ++i) {
            int t = i - tailStart;
            if ((t & 63) == 0) {
                double fc = 18000.0 * std::exp(-t * std::log(18000.0 / damp) / (0.5 * T60 * sr));
                fc = std::max(damp * 0.12, std::min(18000.0, fc));
                lpCoef = (float)std::exp(-TWO_PI * fc / sr);
            }
            float n = rng.bi();
            lp = lp * lpCoef + n * (1 - lpCoef);
            lpLow = lpLow * lowCoef + lp * (1 - lowCoef);
            float hi = lp - lpLow;
            float env = (float)std::exp(-k60 * t), envLow = (float)std::exp(-kLow * t);
            float build = 1.f - std::exp(-t / atk);
            h[i] += (hi * env + lpLow * envLow * 1.6f) * build;
            (void)hfState;
        }
        if (ti == 6) {   // mola: dispersão por cadeia de passa-tudo e banda limitada
            std::vector<float> z(60, 0.f);
            for (int i = pre; i < len; ++i) {
                float x = h[i];
                for (int a = 0; a < 60; ++a) {
                    float y = -0.62f * x + z[a];
                    z[a] = x + 0.62f * y;
                    x = y;
                }
                h[i] = x;
            }
            Biquad bp; bp.set(Biquad::BP, sr, 1800, 0.6, 0);
            for (int i = 0; i < len; ++i) h[i] = bp.proc(h[i], 0) * 2.f + h[i] * 0.3f;
        }
    }
}

std::shared_ptr<ConvKernel> buildKernel(std::vector<float> L, std::vector<float> R, const IrSettings& s, bool fromFile, double sr) {
    if (fromFile) {
        int pre = (int)(s.predelay * 0.001 * sr);
        int maxLen = (int)(std::max(0.2f, s.decay) * 1.5f * sr);
        if ((int)L.size() > maxLen) {   // corta e suaviza o fim
            int fade = std::max(64, maxLen / 10);
            for (int i = maxLen - fade; i < maxLen; ++i) {
                float g = 0.5f + 0.5f * std::cos((float)PI * (i - (maxLen - fade)) / fade);
                L[i] *= g; R[i] *= g;
            }
            L.resize(maxLen); R.resize(maxLen);
        }
        if (s.damp < 19000) {   // amortecimento: passa-baixas que fecha ao longo do tempo
            for (int c = 0; c < 2; ++c) {
                std::vector<float>& h = c ? R : L;
                float lp = 0, coef = 0;
                for (size_t i = 0; i < h.size(); ++i) {
                    if ((i & 63) == 0) {
                        double fc = 18000.0 * std::exp(-(double)i / sr * std::log(18000.0 / s.damp) / std::max(0.1, h.size() / sr * 0.5));
                        coef = (float)std::exp(-TWO_PI * std::max((double)s.damp * 0.2, fc) / sr);
                    }
                    lp = lp * coef + h[i] * (1 - coef);
                    h[i] = lp;
                }
            }
        }
        L.insert(L.begin(), pre, 0.f);
        R.insert(R.begin(), pre, 0.f);
    }
    if (s.reverse >= 0.5f) {
        int pre = (int)(s.predelay * 0.001 * sr);
        if ((int)L.size() > pre) { std::reverse(L.begin() + pre, L.end()); std::reverse(R.begin() + pre, R.end()); }
    }
    // normalização por energia (ruído branco entra e sai com potência semelhante)
    double e = 0;
    for (size_t i = 0; i < L.size(); ++i) e += L[i] * L[i] + R[i] * R[i];
    float g = e > 1e-12 ? (float)(1.0 / std::sqrt(e * 0.5)) : 0.f;
    for (auto& v : L) v *= g;
    for (auto& v : R) v *= g;

    auto k = std::make_shared<ConvKernel>();
    k->len = (int)L.size();
    k->nTail = std::max(0, (k->len - TB + TB - 1) / TB);
    Fft fh, ft;
    fh.init(HN);
    ft.init(TN);
    std::vector<Cpx> buf;
    for (int c = 0; c < 2; ++c) {
        const std::vector<float>& h = c ? R : L;
        k->head[c].assign((size_t)HEADP * (HN / 2 + 1), Cpx{});
        for (int p = 0; p < HEADP; ++p) {
            buf.assign(HN, Cpx{});
            for (int i = 0; i < HB; ++i) { int idx = p * HB + i; if (idx < k->len) buf[i].re = h[idx]; }
            fh.forward(buf.data());
            std::copy(buf.begin(), buf.begin() + HN / 2 + 1, k->head[c].begin() + (size_t)p * (HN / 2 + 1));
        }
        k->tail[c].assign((size_t)k->nTail * (TN / 2 + 1), Cpx{});
        for (int p = 0; p < k->nTail; ++p) {
            buf.assign(TN, Cpx{});
            for (int i = 0; i < TB; ++i) { int idx = (p + 1) * TB + i; if (idx < k->len) buf[i].re = h[idx]; }
            ft.forward(buf.data());
            std::copy(buf.begin(), buf.begin() + TN / 2 + 1, k->tail[c].begin() + (size_t)p * (TN / 2 + 1));
        }
    }
    return k;
}
}  // namespace

class ConvReverbEffect : public Effect {
public:
    enum { TYPE, DECAY, PRE, EARLY, DAMP, REV, LOCUT, HICUT, WIDTH, DRY, WET };
    ConvReverbEffect() { worker_ = std::thread([this] { workerLoop(); }); }
    ~ConvReverbEffect() override {
        { std::lock_guard<std::mutex> lk(reqMtx_); stop_ = true; }
        cv_.notify_one();
        if (worker_.joinable()) worker_.join();
    }
    std::string typeId() const override { return "convrev"; }
    std::string name() const override { return "Espaço Convolutivo"; }
    bool groupedParams() const override { return true; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            PG("Resposta ao impulso", "Fonte", 0, 7, 3, "", PF_INT, irTypes()),
            PG("Resposta ao impulso", "Decaimento", 0.2f, 12, 2.2f, "s", PF_LOG),
            PG("Resposta ao impulso", "Pré-atraso", 0, 250, 20, "ms"),
            PG("Resposta ao impulso", "Reflexões iniciais", 0, 1, 0.5f),
            PG("Resposta ao impulso", "Amortecimento", 1000, 20000, 7000, "Hz", PF_LOG),
            PG("Resposta ao impulso", "Reverso", 0, 1, 0, "", PF_TOGGLE | PF_INT),
            PG("Saída", "Corte graves", 20, 1000, 80, "Hz", PF_LOG),
            PG("Saída", "Corte agudos", 1000, 20000, 16000, "Hz", PF_LOG),
            PG("Saída", "Largura", 0, 1.5f, 1),
            PG("Saída", "Seco", 0, 1, 1),
            PG("Saída", "Molhado", 0, 1, 0.35f)};
        return ps;
    }
    bool acceptsFile() const override { return true; }
    std::string filePath() const override { std::lock_guard<std::mutex> lk(reqMtx_); return irPath_; }
    bool loadFile(const std::string& path, std::string* err) override {
        auto s = loadSample(path, err);
        if (!s || s->frames == 0) return false;
        {
            std::lock_guard<std::mutex> lk(reqMtx_);
            irFile_ = s;
            irPath_ = path;
            reqSettings_ = currentSettings();
            reqSettings_.type = 7;
            reqPending_ = true;
        }
        cv_.notify_one();
        if (!p.empty()) p[TYPE] = 7;
        return true;
    }
    void prepare(double sr, int mb) override {
        Effect::prepare(sr, mb);
        IrSettings s = currentSettings();
        kernel_ = makeKernel(s);
        std::atomic_store(&pending_, std::shared_ptr<ConvKernel>());
        lastSettings_ = s;
        resetState();
        updateFilters();
    }
    void reset() override { resetState(); }
    int latency() const override { return HB; }
    void process(float* L, float* R, int n, const ProcessContext&) override {
        IrSettings s = currentSettings();
        if (!(s == lastSettings_)) {
            std::unique_lock<std::mutex> lk(reqMtx_, std::try_to_lock);
            if (lk.owns_lock()) {
                reqSettings_ = s;
                reqPending_ = true;
                lastSettings_ = s;
                lk.unlock();
                cv_.notify_one();
            }
        }
        if (filtCache_[0] != p[LOCUT] || filtCache_[1] != p[HICUT]) updateFilters();
        float dry = p[DRY], wet = p[WET], width = p[WIDTH];
        for (int i = 0; i < n; ++i) {
            float xl = L[i], xr = R[i];
            for (int c = 0; c < 2; ++c) {
                float x = c ? xr : xl;
                hIn_[c][HB + hPos_] = x;
                tIn_[c][TB + tPos_] = x;
            }
            // seco atrasado para alinhar com o molhado
            float dl = dryRing_[0][dryPos_], dr = dryRing_[1][dryPos_];
            dryRing_[0][dryPos_] = xl; dryRing_[1][dryPos_] = xr;
            if (++dryPos_ >= HB) dryPos_ = 0;
            ++hPos_; ++tPos_;
            if (hPos_ == HB) headBlock();
            if (tPos_ == TB) tailBlock();
            float wl = outRing_[0][outPos_], wr = outRing_[1][outPos_];
            outRing_[0][outPos_] = outRing_[1][outPos_] = 0.f;
            if (++outPos_ >= OUTRING) outPos_ = 0;
            wl = hc_.proc(lc_.proc(wl, 0), 0);
            wr = hc_.proc(lc_.proc(wr, 1), 1);
            float mid = (wl + wr) * 0.5f, side = (wl - wr) * 0.5f * width;
            wl = mid + side; wr = mid - side;
            L[i] = dl * dry + wl * wet;
            R[i] = dr * dry + wr * wet;
        }
    }
    // espera a resposta pendente ficar pronta (testes e renderização offline)
    void waitIdle() {
        for (int i = 0; i < 400; ++i) {
            { std::lock_guard<std::mutex> lk(reqMtx_); if (!reqPending_ && !building_) break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }

private:
    IrSettings currentSettings() const {
        IrSettings s;
        if (p.size() < 11) return s;
        s.type = std::round(p[TYPE]); s.decay = p[DECAY]; s.predelay = p[PRE]; s.early = p[EARLY]; s.damp = p[DAMP]; s.reverse = p[REV];
        return s;
    }
    std::shared_ptr<ConvKernel> makeKernel(const IrSettings& s) {
        std::vector<float> L, R;
        std::shared_ptr<Sample> file;
        { std::lock_guard<std::mutex> lk(reqMtx_); file = irFile_; }
        bool fromFile = (int)s.type == 7 && file;
        if (fromFile) {
            double ratio = (double)file->sampleRate / sr_;
            size_t outN = (size_t)(file->frames / ratio);
            L.resize(outN); R.resize(outN);
            for (size_t i = 0; i < outN; ++i) {
                double pos = i * ratio;
                size_t a = (size_t)pos;
                float fr = (float)(pos - a);
                size_t b = std::min(a + 1, file->frames - 1);
                L[i] = file->data[a * 2] + (file->data[b * 2] - file->data[a * 2]) * fr;
                R[i] = file->data[a * 2 + 1] + (file->data[b * 2 + 1] - file->data[a * 2 + 1]) * fr;
            }
        } else {
            IrSettings t = s;
            if ((int)t.type == 7) t.type = 3;
            synthIr(t, sr_, L, R);
        }
        return buildKernel(std::move(L), std::move(R), s, fromFile, sr_);
    }
    void workerLoop() {
        std::unique_lock<std::mutex> lk(reqMtx_);
        while (!stop_) {
            cv_.wait_for(lk, std::chrono::milliseconds(100));
            if (stop_) break;
            if (!reqPending_) continue;
            IrSettings s = reqSettings_;
            reqPending_ = false;
            building_ = true;
            lk.unlock();
            auto k = makeKernel(s);
            std::atomic_store(&pending_, k);
            retired_.reset();   // libera a resposta antiga fora da linha de áudio
            lk.lock();
            building_ = false;
        }
    }
    void resetState() {
        for (int c = 0; c < 2; ++c) {
            hIn_[c].assign(HN, 0.f);
            tIn_[c].assign(TN, 0.f);
            hFdl_[c].assign((size_t)HEADP * (HN / 2 + 1), Cpx{});
            outRing_[c].assign(OUTRING, 0.f);
            dryRing_[c].assign(HB, 0.f);
            int nt = kernel_ ? kernel_->nTail : 0;
            tFdl_[c].assign((size_t)std::max(1, nt) * (TN / 2 + 1), Cpx{});
            tAcc_[c].assign(TN / 2 + 1, Cpx{});
        }
        hBuf_.assign(HN, Cpx{});
        tBuf_.assign(TN, Cpx{});
        fh_.init(HN);
        ft_.init(TN);
        hPos_ = tPos_ = 0;
        hIdx_ = tIdx_ = 0;
        outPos_ = dryPos_ = 0;
        tNext_ = 2;
        hc_.reset(); lc_.reset();
    }
    void updateFilters() {
        filtCache_[0] = p[LOCUT]; filtCache_[1] = p[HICUT];
        lc_.set(Biquad::HP, sr_, p[LOCUT], 0.707, 0);
        hc_.set(Biquad::LP, sr_, p[HICUT], 0.707, 0);
    }
    void swapKernelIfReady() {
        auto k = std::atomic_load(&pending_);
        if (!k) return;
        std::atomic_store(&pending_, std::shared_ptr<ConvKernel>());
        retired_ = kernel_;
        kernel_ = k;
        int nt = kernel_->nTail;
        for (int c = 0; c < 2; ++c) {
            if ((int)(tFdl_[c].size() / (TN / 2 + 1)) < std::max(1, nt)) tFdl_[c].assign((size_t)std::max(1, nt) * (TN / 2 + 1), Cpx{});
            std::fill(tAcc_[c].begin(), tAcc_[c].end(), Cpx{});
        }
        tNext_ = 2;
    }
    void headBlock() {
        hPos_ = 0;
        const int bins = HN / 2 + 1;
        int slot = hIdx_;
        for (int c = 0; c < 2; ++c) {
            for (int i = 0; i < HN; ++i) hBuf_[i] = {hIn_[c][i], 0.f};
            fh_.forward(hBuf_.data());
            std::copy(hBuf_.begin(), hBuf_.begin() + bins, hFdl_[c].begin() + (size_t)slot * bins);
            std::fill(hBuf_.begin(), hBuf_.end(), Cpx{});
            if (kernel_)
                for (int k = 0; k < HEADP; ++k) {
                    int xi = (slot - k + HEADP) % HEADP;
                    cmacHalf(hBuf_.data(), &hFdl_[c][(size_t)xi * bins], &kernel_->head[c][(size_t)k * bins], bins);
                }
            mirrorHalf(hBuf_.data(), HN);
            fh_.inverse(hBuf_.data());
            int w = outPos_ + 1;   // amostra seguinte já é a primeira saída (latência de um bloco)
            for (int i = 0; i < HB; ++i) {
                int idx = (w + i) % OUTRING;
                outRing_[c][idx] += hBuf_[HB + i].re;
            }
            std::memmove(hIn_[c].data(), hIn_[c].data() + HB, HB * sizeof(float));
        }
        hIdx_ = (hIdx_ + 1) % HEADP;
        // distribui o pré-cálculo da cauda pelos blocos da cabeça
        if (kernel_ && kernel_->nTail > 1) {
            int per = (kernel_->nTail - 1 + HEADP - 1) / HEADP;
            tailPartial(per);
        }
    }
    void tailPartial(int count) {
        if (!kernel_) return;
        const int bins = TN / 2 + 1;
        int nt = kernel_->nTail;
        int fdlN = (int)(tFdl_[0].size() / bins);
        for (int q = 0; q < count && tNext_ <= nt; ++q, ++tNext_) {
            int k = tNext_;
            // alvo: bloco m+2 (m = último bloco completo, guardado em tIdx_-1)
            int xi = ((tIdx_ - 1) - (k - 2)) % fdlN;
            if (xi < 0) xi += fdlN;
            for (int c = 0; c < 2; ++c)
                cmacHalf(tAcc_[c].data(), &tFdl_[c][(size_t)xi * bins], &kernel_->tail[c][(size_t)(k - 1) * bins], bins);
        }
    }
    void tailBlock() {
        tPos_ = 0;
        if (kernel_) tailPartial(1 << 20);   // conclui o que faltar
        const int bins = TN / 2 + 1;
        int nt = kernel_ ? kernel_->nTail : 0;
        int fdlN = (int)(tFdl_[0].size() / bins);
        int slot = tIdx_ % fdlN;
        for (int c = 0; c < 2; ++c) {
            for (int i = 0; i < TN; ++i) tBuf_[i] = {tIn_[c][i], 0.f};
            ft_.forward(tBuf_.data());
            std::copy(tBuf_.begin(), tBuf_.begin() + bins, tFdl_[c].begin() + (size_t)slot * bins);
            if (nt >= 1) {
                std::copy(tAcc_[c].begin(), tAcc_[c].end(), tBuf_.begin());
                cmacHalf(tBuf_.data(), &tFdl_[c][(size_t)slot * bins], &kernel_->tail[c][0], bins);
                mirrorHalf(tBuf_.data(), TN);
                ft_.inverse(tBuf_.data());
                // bloco m+1 começa daqui a uma amostra, mais a latência da cabeça
                int w = outPos_ + 1 + HB;
                for (int i = 0; i < TB; ++i) outRing_[c][(w + i) % OUTRING] += tBuf_[TB + i].re;
            }
            std::fill(tAcc_[c].begin(), tAcc_[c].end(), Cpx{});
            std::memmove(tIn_[c].data(), tIn_[c].data() + TB, TB * sizeof(float));
        }
        tIdx_ = (tIdx_ + 1) % fdlN;
        tNext_ = 2;
        swapKernelIfReady();
    }

    std::shared_ptr<ConvKernel> kernel_, retired_, pending_;
    std::vector<float> hIn_[2], tIn_[2], outRing_[2], dryRing_[2];
    std::vector<Cpx> hFdl_[2], tFdl_[2], tAcc_[2], hBuf_, tBuf_;
    Fft fh_, ft_;
    int hPos_ = 0, tPos_ = 0, hIdx_ = 0, tIdx_ = 0, outPos_ = 0, dryPos_ = 0, tNext_ = 2;
    Biquad lc_, hc_;
    float filtCache_[2] = {-1, -1};
    IrSettings lastSettings_;
    // linha de trabalho que reconstrói a resposta ao impulso
    mutable std::mutex reqMtx_;
    std::condition_variable cv_;
    std::thread worker_;
    IrSettings reqSettings_;
    bool reqPending_ = false, building_ = false, stop_ = false;
    std::shared_ptr<Sample> irFile_;
    std::string irPath_;
};

void convReverbWait(Effect* e) {
    if (auto* c = dynamic_cast<ConvReverbEffect*>(e)) c->waitIdle();
}

// ===========================================================================
// EQ de canal: 8 bandas com inclinações selecionáveis e analisador de espectro
class ChannelEqEffect : public Effect {
public:
    enum { HPF, HPS, LSF, LSG, P1F, P1G, P1Q, P2F, P2G, P2Q, P3F, P3G, P3Q, P4F, P4G, P4Q, HSF, HSG, LPF, LPS, OUT, COUNT };
    std::string typeId() const override { return "channeleq"; }
    std::string name() const override { return "EQ de Canal"; }
    bool groupedParams() const override { return true; }
    const std::vector<ParamInfo>& params() const override {
        static const std::vector<std::string> slopes = {"12 dB/oit", "24 dB/oit", "36 dB/oit", "48 dB/oit"};
        static std::vector<ParamInfo> ps = {
            PG("Passa-altas", "Freq.", 10, 1000, 10, "Hz", PF_LOG), PG("Passa-altas", "Inclinação", 0, 3, 1, "", PF_INT, slopes),
            PG("Prateleira grave", "Freq.", 20, 600, 90, "Hz", PF_LOG), PG("Prateleira grave", "Ganho", -24, 24, 0, "dB"),
            PG("Banda 1", "Freq.", 30, 2000, 200, "Hz", PF_LOG), PG("Banda 1", "Ganho", -24, 24, 0, "dB"), PG("Banda 1", "Q", 0.1f, 18, 1, "", PF_LOG),
            PG("Banda 2", "Freq.", 80, 6000, 700, "Hz", PF_LOG), PG("Banda 2", "Ganho", -24, 24, 0, "dB"), PG("Banda 2", "Q", 0.1f, 18, 1, "", PF_LOG),
            PG("Banda 3", "Freq.", 300, 12000, 2500, "Hz", PF_LOG), PG("Banda 3", "Ganho", -24, 24, 0, "dB"), PG("Banda 3", "Q", 0.1f, 18, 1, "", PF_LOG),
            PG("Banda 4", "Freq.", 1000, 18000, 6000, "Hz", PF_LOG), PG("Banda 4", "Ganho", -24, 24, 0, "dB"), PG("Banda 4", "Q", 0.1f, 18, 1, "", PF_LOG),
            PG("Prateleira aguda", "Freq.", 1500, 20000, 10000, "Hz", PF_LOG), PG("Prateleira aguda", "Ganho", -24, 24, 0, "dB"),
            PG("Passa-baixas", "Freq.", 1000, 22000, 22000, "Hz", PF_LOG), PG("Passa-baixas", "Inclinação", 0, 3, 1, "", PF_INT, slopes),
            PG("Saída", "Ganho", -24, 24, 0, "dB")};
        return ps;
    }
    void prepare(double sr, int mb) override { Effect::prepare(sr, mb); cache_.clear(); }
    void reset() override { for (auto& b : hp_) b.reset(); for (auto& b : lp_) b.reset(); for (auto& b : bq_) b.reset(); }
    void update() {
        if (cache_ == p) return;
        cache_ = p;
        static const double q4[4][4] = {{0.7071, 0, 0, 0}, {0.5412, 1.3066, 0, 0}, {0.5176, 0.7071, 1.9319, 0}, {0.5098, 0.6013, 0.9000, 2.5629}};
        nHp_ = (int)std::lround(p[HPS]) + 1; nLp_ = (int)std::lround(p[LPS]) + 1;
        hpOn_ = p[HPF] > 10.5f; lpOn_ = p[LPF] < 21500;
        for (int i = 0; i < nHp_; ++i) hp_[i].set(Biquad::HP, sr_, p[HPF], q4[nHp_ - 1][i], 0);
        for (int i = 0; i < nLp_; ++i) lp_[i].set(Biquad::LP, sr_, p[LPF], q4[nLp_ - 1][i], 0);
        bq_[0].set(Biquad::LOWSHELF, sr_, p[LSF], 0.707, p[LSG]);
        bq_[1].set(Biquad::PEAK, sr_, p[P1F], p[P1Q], p[P1G]);
        bq_[2].set(Biquad::PEAK, sr_, p[P2F], p[P2Q], p[P2G]);
        bq_[3].set(Biquad::PEAK, sr_, p[P3F], p[P3Q], p[P3G]);
        bq_[4].set(Biquad::PEAK, sr_, p[P4F], p[P4Q], p[P4G]);
        bq_[5].set(Biquad::HIGHSHELF, sr_, p[HSF], 0.707, p[HSG]);
        on_[0] = std::fabs(p[LSG]) > 0.01f; on_[1] = std::fabs(p[P1G]) > 0.01f; on_[2] = std::fabs(p[P2G]) > 0.01f;
        on_[3] = std::fabs(p[P3G]) > 0.01f; on_[4] = std::fabs(p[P4G]) > 0.01f; on_[5] = std::fabs(p[HSG]) > 0.01f;
        out_ = dbToLin(p[OUT]);
    }
    void process(float* L, float* R, int n, const ProcessContext&) override {
        update();
        for (int i = 0; i < n; ++i) {
            float x[2] = {L[i], R[i]};
            for (int c = 0; c < 2; ++c) {
                float v = x[c];
                if (hpOn_) for (int k = 0; k < nHp_; ++k) v = hp_[k].proc(v, c);
                for (int k = 0; k < 6; ++k) if (on_[k]) v = bq_[k].proc(v, c);
                if (lpOn_) for (int k = 0; k < nLp_; ++k) v = lp_[k].proc(v, c);
                x[c] = v * out_;
            }
            L[i] = x[0]; R[i] = x[1];
            int w = ringPos_.load(std::memory_order_relaxed);
            ring_[w].store((x[0] + x[1]) * 0.5f, std::memory_order_relaxed);
            ringPos_.store((w + 1) & (RING - 1), std::memory_order_relaxed);
        }
    }
    bool response(const std::vector<double>& f, std::vector<double>& out) const override {
        const_cast<ChannelEqEffect*>(this)->update();
        out.assign(f.size(), p.empty() ? 0.0 : p[OUT]);
        for (size_t i = 0; i < f.size(); ++i) {
            if (hpOn_) for (int k = 0; k < nHp_; ++k) out[i] += hp_[k].magnitudeDb(f[i], sr_);
            if (lpOn_) for (int k = 0; k < nLp_; ++k) out[i] += lp_[k].magnitudeDb(f[i], sr_);
            for (int k = 0; k < 6; ++k) if (on_[k]) out[i] += bq_[k].magnitudeDb(f[i], sr_);
        }
        return true;
    }
    bool spectrum(std::vector<float>& out) const override {
        out.resize(RING);
        int w = ringPos_.load(std::memory_order_relaxed);
        for (int i = 0; i < RING; ++i) out[i] = ring_[(w + i) & (RING - 1)].load(std::memory_order_relaxed);
        return true;
    }

private:
    static constexpr int RING = 4096;
    std::vector<float> cache_;
    Biquad hp_[4], lp_[4], bq_[6];
    int nHp_ = 2, nLp_ = 2;
    bool hpOn_ = false, lpOn_ = false, on_[6] = {};
    float out_ = 1;
    std::atomic<float> ring_[RING] = {};
    std::atomic<int> ringPos_{0};
};

// ===========================================================================
// Compressor multibanda (4 bandas, cruzamentos Linkwitz-Riley com fase alinhada)
class MultibandCompEffect : public Effect {
public:
    std::string typeId() const override { return "multicomp"; }
    std::string name() const override { return "Compressor Multibanda"; }
    bool groupedParams() const override { return true; }
    bool showsGainReduction() const override { return true; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = [] {
            std::vector<ParamInfo> v = {PG("Cruzamentos", "Grave/Médio-grave", 40, 600, 150, "Hz", PF_LOG),
                                        PG("Cruzamentos", "Médio-grave/Médio-agudo", 300, 5000, 1200, "Hz", PF_LOG),
                                        PG("Cruzamentos", "Médio-agudo/Agudo", 2000, 16000, 6000, "Hz", PF_LOG)};
            const char* names[4] = {"Banda grave", "Banda médio-grave", "Banda médio-aguda", "Banda aguda"};
            for (int b = 0; b < 4; ++b) {
                v.push_back(PG(names[b], "Limiar", -60, 0, -20, "dB"));
                v.push_back(PG(names[b], "Razão", 1, 20, 3, ":1", PF_LOG));
                v.push_back(PG(names[b], "Ganho", -24, 24, 0, "dB"));
                v.push_back(PG(names[b], "Solo", 0, 1, 0, "", PF_TOGGLE | PF_INT));
                v.push_back(PG(names[b], "Desligar", 0, 1, 0, "", PF_TOGGLE | PF_INT));
            }
            v.push_back(PG("Geral", "Ataque", 0.1f, 200, 10, "ms", PF_LOG));
            v.push_back(PG("Geral", "Liberação", 10, 2000, 150, "ms", PF_LOG));
            v.push_back(PG("Geral", "Joelho", 0, 24, 6, "dB"));
            v.push_back(PG("Geral", "Saída", -24, 24, 0, "dB"));
            return v;
        }();
        return ps;
    }
    void reset() override { for (auto& f : flt_) f.reset(); for (auto& e : env_) e = 0; }
    void process(float* L, float* R, int n, const ProcessContext&) override {
        if (cache_[0] != p[0] || cache_[1] != p[1] || cache_[2] != p[2]) {
            for (int i = 0; i < 3; ++i) cache_[i] = p[i];
            double f1 = p[0], f2 = std::max(p[1], p[0] * 1.2f), f3 = std::max(p[2], (float)f2 * 1.2f);
            flt_[0].set(false, sr_, f2); flt_[1].set(true, sr_, f2);
            flt_[2].set(false, sr_, f1); flt_[3].set(true, sr_, f1);
            flt_[4].set(false, sr_, f3); flt_[5].set(true, sr_, f3);
            flt_[6].set(false, sr_, f3); flt_[7].set(true, sr_, f3);   // passa-tudo f3 na metade grave
            flt_[8].set(false, sr_, f1); flt_[9].set(true, sr_, f1);   // passa-tudo f1 na metade aguda
        }
        float ca = coefMs(p[23], sr_), cr = coefMs(p[24], sr_), knee = p[25], out = dbToLin(p[26]);
        bool anySolo = false;
        for (int b = 0; b < 4; ++b) if (p[3 + b * 5 + 3] > 0.5f) anySolo = true;
        float maxGr = 0;
        for (int i = 0; i < n; ++i) {
            float band[4][2];
            for (int c = 0; c < 2; ++c) {
                float x = c ? R[i] : L[i];
                float lo = flt_[0].proc(x, c), hi = flt_[1].proc(x, c);
                float loAp = flt_[6].proc(lo, c) + flt_[7].proc(lo, c);
                float hiAp = flt_[8].proc(hi, c) + flt_[9].proc(hi, c);
                band[0][c] = flt_[2].proc(loAp, c); band[1][c] = flt_[3].proc(loAp, c);
                band[2][c] = flt_[4].proc(hiAp, c); band[3][c] = flt_[5].proc(hiAp, c);
            }
            float yl = 0, yr = 0;
            for (int b = 0; b < 4; ++b) {
                const float* bp = &p[3 + b * 5];
                bool solo = bp[3] > 0.5f, off = bp[4] > 0.5f;
                if (anySolo && !solo) continue;
                float g = dbToLin(bp[2]);
                if (!off) {
                    float xd = linToDb(std::max(std::fabs(band[b][0]), std::fabs(band[b][1])));
                    float over = xd - bp[0], red = 0, ratio = bp[1];
                    if (knee > 0 && std::fabs(over) < knee / 2) { float t = over + knee / 2; red = (1 - 1 / ratio) * t * t / (2 * knee); }
                    else if (over > 0) red = (1 - 1 / ratio) * over;
                    env_[b] = red > env_[b] ? ca * env_[b] + (1 - ca) * red : cr * env_[b] + (1 - cr) * red;
                    g *= dbToLin(-env_[b]);
                    maxGr = std::max(maxGr, env_[b]);
                }
                yl += band[b][0] * g; yr += band[b][1] * g;
            }
            L[i] = yl * out; R[i] = yr * out;
        }
        gr_ = maxGr;
    }
    float gainReductionDb() const override { return gr_; }

private:
    LR4 flt_[10];
    float cache_[3] = {-1, -1, -1}, env_[4] = {}, gr_ = 0;
};

// ===========================================================================
// De-esser: detecta sibilância numa banda e reduz só a região aguda (ou o sinal todo)
class DeEsserEffect : public Effect {
public:
    std::string typeId() const override { return "deesser"; }
    std::string name() const override { return "De-esser"; }
    bool showsGainReduction() const override { return true; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            PG("", "Frequência", 2000, 12000, 6000, "Hz", PF_LOG), PG("", "Limiar", -60, 0, -28, "dB"),
            PG("", "Redução máx.", 0, 24, 10, "dB"), PG("", "Modo", 0, 1, 0, "", PF_INT, {"Só agudos", "Sinal inteiro"}),
            PG("", "Liberação", 10, 300, 60, "ms", PF_LOG), PG("", "Ouvir detector", 0, 1, 0, "", PF_TOGGLE | PF_INT)};
        return ps;
    }
    void reset() override { det_.reset(); lo_.reset(); hi_.reset(); env_ = 0; }
    void process(float* L, float* R, int n, const ProcessContext&) override {
        if (cacheF_ != p[0]) {
            cacheF_ = p[0];
            det_.set(Biquad::BP, sr_, p[0], 1.4, 0);
            lo_.set(false, sr_, p[0] * 0.7); hi_.set(true, sr_, p[0] * 0.7);
        }
        float th = p[1], maxR = p[2], cr = coefMs(p[4], sr_), ca = coefMs(0.5f, sr_);
        bool split = p[3] < 0.5f, listen = p[5] > 0.5f;
        float maxGr = 0;
        for (int i = 0; i < n; ++i) {
            float dl = det_.proc(L[i], 0), dr = det_.proc(R[i], 1);
            float lvl = linToDb(std::max(std::fabs(dl), std::fabs(dr)));
            float red = clampv((lvl - th) * 0.75f, 0.f, maxR);
            env_ = red > env_ ? ca * env_ + (1 - ca) * red : cr * env_ + (1 - cr) * red;
            maxGr = std::max(maxGr, env_);
            if (listen) { L[i] = dl; R[i] = dr; continue; }
            float g = dbToLin(-env_);
            if (split) {
                for (int c = 0; c < 2; ++c) {
                    float x = c ? R[i] : L[i];
                    float h = hi_.proc(x, c), l = lo_.proc(x, c);
                    (c ? R[i] : L[i]) = l + h * g;
                }
            } else { L[i] *= g; R[i] *= g; }
        }
        gr_ = maxGr;
    }
    float gainReductionDb() const override { return gr_; }

private:
    Biquad det_;
    LR4 lo_, hi_;
    float cacheF_ = -1, env_ = 0, gr_ = 0;
};

// ===========================================================================
// Expansor descendente (com entrada lateral opcional)
class ExpanderEffect : public Effect {
public:
    std::string typeId() const override { return "expander"; }
    std::string name() const override { return "Expansor"; }
    bool usesSidechain() const override { return true; }
    bool showsGainReduction() const override { return true; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            PG("", "Limiar", -80, 0, -40, "dB"), PG("", "Razão", 1, 10, 2, "1:", PF_LOG), PG("", "Faixa", -80, 0, -40, "dB"),
            PG("", "Joelho", 0, 24, 6, "dB"), PG("", "Ataque", 0.1f, 100, 2, "ms", PF_LOG), PG("", "Liberação", 10, 2000, 120, "ms", PF_LOG)};
        return ps;
    }
    void reset() override { env_ = 0; }
    void process(float* L, float* R, int n, const ProcessContext& ctx) override {
        float th = p[0], ratio = p[1], range = -p[2], knee = p[3];
        float ca = coefMs(p[4], sr_), cr = coefMs(p[5], sr_);
        float maxGr = 0;
        for (int i = 0; i < n; ++i) {
            float x = ctx.scL ? std::max(std::fabs(ctx.scL[i]), std::fabs(ctx.scR[i])) : std::max(std::fabs(L[i]), std::fabs(R[i]));
            float under = th - linToDb(x), red = 0;
            if (knee > 0 && std::fabs(under) < knee / 2) { float t = under + knee / 2; red = (ratio - 1) * t * t / (2 * knee); }
            else if (under > 0) red = (ratio - 1) * under;
            red = std::min(red, range);
            env_ = red > env_ ? cr * env_ + (1 - cr) * red : ca * env_ + (1 - ca) * red;
            float g = dbToLin(-env_);
            L[i] *= g; R[i] *= g;
            maxGr = std::max(maxGr, env_);
        }
        gr_ = maxGr;
    }
    float gainReductionDb() const override { return gr_; }

private:
    float env_ = 0, gr_ = 0;
};

// ===========================================================================
// Amplificador + caixa: pré valvulado (sobreamostrado 4×), pilha de tons, caixa e microfone
class AmpEffect : public Effect {
public:
    enum { MODEL, GAIN, BASS, MID, TREBLE, PRES, MASTER, CAB, MIC, ROOM, OUT };
    std::string typeId() const override { return "amp"; }
    std::string name() const override { return "Amplificador e Caixa"; }
    bool groupedParams() const override { return true; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            PG("Amplificador", "Modelo", 0, 5, 1, "", PF_INT, {"Limpo brilhante", "Crocante britânico", "Alto ganho moderno", "Vintage valvulado", "Baixo valvulado", "Fuzz de garagem"}),
            PG("Amplificador", "Ganho", 0, 10, 5), PG("Amplificador", "Graves", 0, 10, 5), PG("Amplificador", "Médios", 0, 10, 5),
            PG("Amplificador", "Agudos", 0, 10, 5), PG("Amplificador", "Presença", 0, 10, 5), PG("Amplificador", "Master", 0, 10, 5),
            PG("Caixa e microfone", "Caixa", 0, 5, 2, "", PF_INT, {"Sem caixa", "1×12 aberta", "2×12 aberta", "4×12 fechada", "1×15 baixo", "8×10 baixo"}),
            PG("Caixa e microfone", "Microfone", 0, 2, 0, "", PF_INT, {"Centro (brilhante)", "Borda (escuro)", "Distante"}),
            PG("Caixa e microfone", "Ambiente", 0, 1, 0.1f), PG("Saída", "Volume", -30, 12, -6, "dB")};
        return ps;
    }
    void prepare(double sr, int mb) override { Effect::prepare(sr, mb); cache_.clear(); room_.init((int)(sr * 0.05)); os_.prepare(4); }
    int latency() const override { return (int)std::lround(os_.latency()); }
    void reset() override {
        os_.reset();
        for (auto& b : tone_) b.reset();
        for (auto& b : cab_) b.reset();
        pre_.reset(); dc_[0] = dc_[1] = dcx_[0] = dcx_[1] = 0;
    }
    void update() {
        if (cache_ == p) return;
        cache_ = p;
        int m = (int)p[MODEL];
        static const float preHp[6] = {120, 300, 450, 90, 40, 200};
        pre_.set(Biquad::HP, sr_ * 4, preHp[m], 0.7, 0);
        auto knob = [&](int i) { return (p[i] - 5) / 5.f; };
        float midF = m == 2 ? 650 : (m == 4 || m == 5 ? 500 : 800);
        tone_[0].set(Biquad::LOWSHELF, sr_, m >= 4 ? 80 : 120, 0.7, knob(BASS) * 12);
        tone_[1].set(Biquad::PEAK, sr_, midF, 0.8, knob(MID) * 10 + (m == 2 ? -4 : 0));
        tone_[2].set(Biquad::HIGHSHELF, sr_, 2500, 0.7, knob(TREBLE) * 12);
        tone_[3].set(Biquad::PEAK, sr_, 4500, 0.9, knob(PRES) * 8);
        int c = (int)p[CAB], mic = (int)p[MIC];
        cabOn_ = c != 0;
        static const float lpF[6] = {20000, 5200, 4800, 4200, 3500, 3800}, resF[6] = {0, 110, 100, 90, 70, 80}, hpF[6] = {10, 75, 70, 60, 35, 40};
        float lp = lpF[c] * (mic == 1 ? 0.72f : 1.f) * (mic == 2 ? 0.85f : 1.f);
        cab_[0].set(Biquad::HP, sr_, hpF[c], 0.8, 0);
        cab_[1].set(Biquad::PEAK, sr_, resF[c] > 0 ? resF[c] : 100, 1.6, resF[c] > 0 ? 5 : 0);
        cab_[2].set(Biquad::PEAK, sr_, c >= 4 ? 700 : 2300, 1.5, mic == 0 ? 4 : 1);
        cab_[3].set(Biquad::LP, sr_, lp, 0.8, 0);
        cab_[4].set(Biquad::LP, sr_, lp * 1.1, 0.6, 0);
        cab_[5].set(Biquad::PEAK, sr_, 400, 1.0, c == 3 ? 2.5f : (c == 1 ? -2 : 0));
        static const float drive[6] = {3, 14, 60, 9, 6, 120};
        drive_ = drive[m] * std::pow(10.f, (p[GAIN] - 5) / 5.f * 1.2f);
        asym_ = (m == 3 || m == 4) ? 0.25f : (m == 5 ? 0.4f : 0.1f);
        master_ = 0.4f + p[MASTER] / 10.f * 1.4f;
        outG_ = dbToLin(p[OUT]);
    }
    void process(float* L, float* R, int n, const ProcessContext&) override {
        update();
        float roomMix = p[ROOM] * (p[MIC] > 1.5f ? 1.f : 0.6f);
        for (int i = 0; i < n; ++i) {
            float x[2] = {L[i], R[i]};
            for (int c = 0; c < 2; ++c) {
                // sobreamostragem 4× (FIR meia-banda de fase linear) em volta dos estágios não lineares
                float up[4];
                os_.up(x[c], c, up);
                for (int k = 0; k < 4; ++k) {
                    float s = pre_.proc(up[k], c) * drive_;
                    float a = fastTanh(s + asym_) - fastTanh(asym_);         // primeiro estágio
                    up[k] = fastTanh(a * 1.8f * master_) * 0.8f;               // estágio de potência
                }
                float acc = os_.down(up, c);
                float y = acc;
                dc_[c] = y - dcx_[c] + 0.995f * dc_[c]; dcx_[c] = y; y = dc_[c];
                for (auto& b : tone_) y = b.proc(y, c);
                if (cabOn_) for (auto& b : cab_) y = b.proc(y, c);
                x[c] = y;
            }
            float mono = (x[0] + x[1]) * 0.5f;
            room_.push(mono);
            float rl = room_.read((float)(sr_ * 0.011)) * 0.6f + room_.read((float)(sr_ * 0.023)) * 0.4f;
            float rr = room_.read((float)(sr_ * 0.017)) * 0.6f + room_.read((float)(sr_ * 0.031)) * 0.4f;
            L[i] = (x[0] * (1 - roomMix * 0.5f) + rl * roomMix) * outG_;
            R[i] = (x[1] * (1 - roomMix * 0.5f) + rr * roomMix) * outG_;
        }
    }

private:
    std::vector<float> cache_;
    Oversampler os_;
    Biquad pre_, tone_[4], cab_[6];
    DelayLine room_;
    float drive_ = 1, asym_ = 0, master_ = 1, outG_ = 1, dc_[2] = {}, dcx_[2] = {};
    bool cabOn_ = true;
};

// ===========================================================================
// Caixa rotativa: corneta e tambor com velocidades independentes, aceleração, Doppler
class RotaryEffect : public Effect {
public:
    enum { SPEED, HSLOW, HFAST, DSLOW, DFAST, ACCEL, BAL, DIST, DRIVE, MIX };
    std::string typeId() const override { return "rotary"; }
    std::string name() const override { return "Caixa Rotativa"; }
    bool groupedParams() const override { return true; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            PG("Rotação", "Velocidade", 0, 2, 0, "", PF_INT, {"Lenta", "Rápida", "Freio"}),
            PG("Rotação", "Corneta lenta", 0.3f, 2, 0.8f, "Hz"), PG("Rotação", "Corneta rápida", 4, 9, 6.8f, "Hz"),
            PG("Rotação", "Tambor lento", 0.2f, 2, 0.65f, "Hz"), PG("Rotação", "Tambor rápido", 3, 8, 5.9f, "Hz"),
            PG("Rotação", "Aceleração", 0.2f, 4, 1, "×"),
            PG("Som", "Corneta ↔ tambor", -1, 1, 0), PG("Som", "Distância mic.", 0, 1, 0.5f),
            PG("Som", "Saturação", 0, 1, 0.15f), PG("Som", "Mix", 0, 1, 1)};
        return ps;
    }
    void prepare(double sr, int mb) override {
        Effect::prepare(sr, mb);
        for (auto& d : dl_) d.init((int)(sr * 0.02));
        xo_[0].set(false, sr, 800); xo_[1].set(true, sr, 800);
    }
    void reset() override { for (auto& d : dl_) d.clear(); }
    void process(float* L, float* R, int n, const ProcessContext&) override {
        int sp = (int)p[SPEED];
        float tgtH = sp == 0 ? p[HSLOW] : (sp == 1 ? p[HFAST] : 0.f);
        float tgtD = sp == 0 ? p[DSLOW] : (sp == 1 ? p[DFAST] : 0.f);
        float accel = p[ACCEL];
        float kH = (float)std::exp(-1.0 / (sr_ * 0.6 / accel)), kD = (float)std::exp(-1.0 / (sr_ * 2.5 / accel));
        float hornG = std::min(1.f, 1 + p[BAL]), drumG = std::min(1.f, 1 - p[BAL]);
        float spread = 0.4f + p[DIST] * 0.6f, depthAm = 0.55f - p[DIST] * 0.3f;
        float drive = 1 + p[DRIVE] * 6, mix = p[MIX];
        float hd = (float)(sr_ * 0.00035), dd = (float)(sr_ * 0.00025);
        for (int i = 0; i < n; ++i) {
            hornHz_ = tgtH + (hornHz_ - tgtH) * kH;
            drumHz_ = tgtD + (drumHz_ - tgtD) * kD;
            hornPh_ += hornHz_ / (float)sr_; if (hornPh_ >= 1) hornPh_ -= 1;
            drumPh_ += drumHz_ / (float)sr_; if (drumPh_ >= 1) drumPh_ -= 1;
            float in = (L[i] + R[i]) * 0.5f;
            if (p[DRIVE] > 0.001f) in = fastTanh(in * drive) / fastTanh(drive);
            float lo = xo_[0].proc(in, 0), hi = xo_[1].proc(in, 0);
            float hs = std::sin((float)TWO_PI * hornPh_), hc = std::cos((float)TWO_PI * hornPh_);
            float ds = std::sin((float)TWO_PI * drumPh_), dc = std::cos((float)TWO_PI * drumPh_);
            dl_[0].push(hi); dl_[1].push(lo);
            // dois microfones (esq./dir.) a 90° de distância
            float hL = dl_[0].read(hd * (1.6f + hs)) * (1 - depthAm * 0.5f * (1 - hc));
            float hR = dl_[0].read(hd * (1.6f + hc)) * (1 - depthAm * 0.5f * (1 + hs));
            float dL = dl_[1].read(dd * (1.6f + ds)) * (1 - depthAm * 0.35f * (1 - dc));
            float dR = dl_[1].read(dd * (1.6f + dc)) * (1 - depthAm * 0.35f * (1 + ds));
            float ol = hornG * hL + drumG * dL, orr = hornG * hR + drumG * dR;
            float m = (ol + orr) * 0.5f, s = (ol - orr) * 0.5f * spread;
            L[i] = L[i] * (1 - mix) + (m + s) * mix;
            R[i] = R[i] * (1 - mix) + (m - s) * mix;
        }
    }

private:
    DelayLine dl_[2];
    LR4 xo_[2];
    float hornHz_ = 0.8f, drumHz_ = 0.65f, hornPh_ = 0, drumPh_ = 0.25f;
};

// ===========================================================================
// Eco de fita: oscilação (wow/flutter), saturação e filtros na realimentação
class TapeDelayEffect : public Effect {
public:
    enum { SYNC, DIV, TIME, FB, WOW, FLUT, SAT, LOCUT, HICUT, SPREAD, MIX };
    std::string typeId() const override { return "tapedelay"; }
    std::string name() const override { return "Eco de Fita"; }
    bool groupedParams() const override { return true; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            PG("Tempo", "Sincronizar", 0, 1, 1, "", PF_TOGGLE | PF_INT), PG("Tempo", "Divisão", 0, 11, 7, "", PF_INT, kDivisionNames),
            PG("Tempo", "Tempo livre", 10, 2000, 350, "ms", PF_LOG), PG("Tempo", "Realimentação", 0, 1.1f, 0.45f),
            PG("Fita", "Wow", 0, 1, 0.25f), PG("Fita", "Flutter", 0, 1, 0.2f), PG("Fita", "Saturação", 0, 1, 0.35f),
            PG("Fita", "Corte graves", 20, 1000, 120, "Hz", PF_LOG), PG("Fita", "Corte agudos", 1000, 16000, 4500, "Hz", PF_LOG),
            PG("Saída", "Pingue-pongue", 0, 1, 0.3f), PG("Saída", "Mix", 0, 1, 0.3f)};
        return ps;
    }
    void prepare(double sr, int mb) override { Effect::prepare(sr, mb); for (auto& d : dl_) d.init((int)(sr * 4.2)); cut_[0] = cut_[1] = -1; smooth_ = -1; }
    void reset() override { for (auto& d : dl_) d.clear(); for (auto& b : fl_) b.reset(); }
    void process(float* L, float* R, int n, const ProcessContext& ctx) override {
        if (cut_[0] != p[LOCUT] || cut_[1] != p[HICUT]) {
            cut_[0] = p[LOCUT]; cut_[1] = p[HICUT];
            fl_[0].set(Biquad::HP, sr_, p[LOCUT], 0.7, 0);
            fl_[1].set(Biquad::LP, sr_, p[HICUT], 0.7, 0);
        }
        double secs = p[SYNC] > 0.5f ? divisionToBeats((int)p[DIV]) * 60.0 / std::max(20.0, ctx.bpm) : p[TIME] * 0.001;
        float target = (float)clampv(secs * sr_, 4.0, sr_ * 4.0);
        if (smooth_ < 0) smooth_ = target;
        float fb = p[FB], sat = 1 + p[SAT] * 5, mix = p[MIX], spread = p[SPREAD];
        float wowD = p[WOW] * (float)sr_ * 0.0025f, flD = p[FLUT] * (float)sr_ * 0.0003f;
        float glide = (float)std::exp(-1.0 / (sr_ * 0.25));
        for (int i = 0; i < n; ++i) {
            smooth_ = target + (smooth_ - target) * glide;   // mudança de tempo soa como fita mudando de velocidade
            wowPh_ += 0.55f / (float)sr_; if (wowPh_ >= 1) wowPh_ -= 1;
            flPh_ += 7.3f / (float)sr_; if (flPh_ >= 1) flPh_ -= 1;
            float mod = wowD * std::sin((float)TWO_PI * wowPh_) + flD * std::sin((float)TWO_PI * flPh_) + rng_.bi() * flD * 0.15f;
            float d = std::max(2.f, smooth_ + mod);
            float wl = dl_[0].read(d), wr = dl_[1].read(d * (1 + spread * 0.002f));
            float in = (L[i] + R[i]) * 0.5f;
            float fbl = fl_[1].proc(fl_[0].proc(wl, 0), 0), fbr = fl_[1].proc(fl_[0].proc(wr, 1), 1);
            float tl = fastTanh((in * (1 - spread * 0.5f) + fbr * fb * spread + fbl * fb * (1 - spread)) * sat) / sat * 1.1f;
            float tr = fastTanh((in * (1 - spread * 0.5f) * (1 - spread) + fbl * fb * spread + fbr * fb * (1 - spread)) * sat) / sat * 1.1f;
            dl_[0].push(tl); dl_[1].push(tr);
            L[i] = L[i] * (1 - mix * 0.5f) + wl * mix;
            R[i] = R[i] * (1 - mix * 0.5f) + wr * mix;
        }
    }

private:
    DelayLine dl_[2];
    Biquad fl_[2];
    float cut_[2] = {-1, -1}, smooth_ = -1, wowPh_ = 0, flPh_ = 0;
    Rng rng_{77};
};

// ===========================================================================
// Lo-fi: redução de bits e de taxa, ruído, crepitação de vinil e filtro
class LofiEffect : public Effect {
public:
    std::string typeId() const override { return "lofi"; }
    std::string name() const override { return "Lo-fi / Bitcrusher"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            PG("", "Bits", 1, 24, 12, "bits"), PG("", "Taxa", 500, 48000, 22050, "Hz", PF_LOG), PG("", "Drive", 0, 1, 0.2f),
            PG("", "Ruído", 0, 1, 0.05f), PG("", "Crepitação", 0, 1, 0.1f), PG("", "Tom", 500, 20000, 9000, "Hz", PF_LOG),
            PG("", "Mix", 0, 1, 1)};
        return ps;
    }
    void reset() override { tone_.reset(); hold_[0] = hold_[1] = 0; acc_ = 0; }
    void process(float* L, float* R, int n, const ProcessContext&) override {
        if (toneF_ != p[5]) { toneF_ = p[5]; tone_.set(Biquad::LP, sr_, p[5], 0.7, 0); }
        float levels = std::pow(2.f, p[0] - 1), step = std::min(1.f, p[1] / (float)sr_), drive = 1 + p[2] * 10;
        float noise = p[3] * 0.02f, crack = p[4], mix = p[6];
        for (int i = 0; i < n; ++i) {
            acc_ += step;
            if (acc_ >= 1) {
                acc_ -= 1;
                for (int c = 0; c < 2; ++c) {
                    float x = fastTanh((c ? R[i] : L[i]) * drive) / fastTanh(drive);
                    hold_[c] = std::round(x * levels) / levels;
                }
            }
            float cr = 0;
            if (crack > 0 && rng_.uni() < crack * 0.0006f) cr = rng_.bi() * 0.25f * crack;
            for (int c = 0; c < 2; ++c) {
                float y = tone_.proc(hold_[c] + rng_.bi() * noise + cr, c);
                float& o = c ? R[i] : L[i];
                o = o * (1 - mix) + y * mix;
            }
        }
    }

private:
    Biquad tone_;
    float toneF_ = -1, hold_[2] = {}, acc_ = 0;
    Rng rng_{1234};
};

// ===========================================================================
// Excitador harmônico: gera harmônicos acima de uma frequência
class ExciterEffect : public Effect {
public:
    std::string typeId() const override { return "exciter"; }
    std::string name() const override { return "Excitador"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            PG("", "Frequência", 1000, 12000, 3500, "Hz", PF_LOG), PG("", "Harmônicos", 0, 1, 0.4f),
            PG("", "Cor", 0, 1, 0.5f, ""), PG("", "Mix", 0, 1, 0.3f)};
        return ps;
    }
    void prepare(double sr, int mb) override {
        Effect::prepare(sr, mb);
        os_.prepare(2);
        lat_ = (int)os_.latency();
        for (auto& d : dry_) d.assign(lat_ + 1, 0.f);
        dpos_ = 0;
    }
    int latency() const override { return lat_; }
    void reset() override { hp_.reset(); post_.reset(); os_.reset(); for (auto& d : dry_) std::fill(d.begin(), d.end(), 0.f); }
    void process(float* L, float* R, int n, const ProcessContext&) override {
        if (f_ != p[0]) { f_ = p[0]; hp_.set(true, sr_, p[0]); post_.set(Biquad::HP, sr_, p[0], 0.7, 0); }
        float drive = 1 + p[1] * 12, even = p[2], mix = p[3];
        for (int i = 0; i < n; ++i) {
            for (int c = 0; c < 2; ++c) {
                float& x = c ? R[i] : L[i];
                float h = hp_.proc(x, c);
                float up[2];
                os_.up(h, c, up);
                for (int k = 0; k < 2; ++k) {   // harmônicos gerados a 2×: sem dobras de aliasing
                    float v = up[k] * drive;
                    float odd = fastTanh(v), ev = std::fabs(v) / (1 + std::fabs(v)) - 0.3f;
                    up[k] = odd * (1 - even) + ev * even;
                }
                float g = post_.proc(os_.down(up, c), c);
                float dv = dry_[c][dpos_];
                dry_[c][dpos_] = x;
                x = dv + g * mix;
            }
            if (++dpos_ > lat_) dpos_ = 0;
        }
    }

private:
    LR4 hp_;
    Biquad post_;
    Oversampler os_;
    std::vector<float> dry_[2];
    int lat_ = 31, dpos_ = 0;
    float f_ = -1;
};

// ===========================================================================
void appendProEffects(std::vector<EffectDesc>& v) {
    v.push_back({"channeleq", "EQ de Canal (8 bandas + analisador)", "Equalização"});
    v.push_back({"multicomp", "Compressor Multibanda", "Dinâmica"});
    v.push_back({"deesser", "De-esser", "Dinâmica"});
    v.push_back({"expander", "Expansor", "Dinâmica"});
    v.push_back({"amp", "Amplificador e Caixa", "Distorção"});
    v.push_back({"lofi", "Lo-fi / Bitcrusher", "Distorção"});
    v.push_back({"exciter", "Excitador", "Distorção"});
    v.push_back({"rotary", "Caixa Rotativa", "Modulação"});
    v.push_back({"tapedelay", "Eco de Fita", "Tempo"});
    v.push_back({"convrev", "Espaço Convolutivo (reverb por convolução)", "Tempo"});
    appendProEffects2(v);
}

std::unique_ptr<Effect> createProEffect(const std::string& id) {
    std::unique_ptr<Effect> e;
    if (id == "convrev") e.reset(new ConvReverbEffect);
    else if (id == "channeleq") e.reset(new ChannelEqEffect);
    else if (id == "multicomp") e.reset(new MultibandCompEffect);
    else if (id == "deesser") e.reset(new DeEsserEffect);
    else if (id == "expander") e.reset(new ExpanderEffect);
    else if (id == "amp") e.reset(new AmpEffect);
    else if (id == "rotary") e.reset(new RotaryEffect);
    else if (id == "tapedelay") e.reset(new TapeDelayEffect);
    else if (id == "lofi") e.reset(new LofiEffect);
    else if (id == "exciter") e.reset(new ExciterEffect);
    else return createProEffect2(id);
    if (e) e->initDefaults();
    return e;
}

}  // namespace sn

namespace sn {
const std::vector<std::string>& chanModeNames() {
    static std::vector<std::string> v = {"Estéreo", "Mono (soma L+R)", "Dual mono (L e R independentes)", "Meio/Lado (M/S)", "Só esquerdo", "Só direito"};
    return v;
}

static void processInsertRaw(Effect& e, float* L, float* R, int n, const ProcessContext& ctx);

// suavização genérica: quando um parâmetro contínuo muda (automação, botão), o bloco é dividido
// em 8 partes com valores interpolados — sem "degraus" audíveis (zipper noise).
void processInsert(Effect& e, float* L, float* R, int n, const ProcessContext& ctx) {
    const std::string id = e.typeId();
    bool external = id.rfind("clap:", 0) == 0 || id.rfind("lv2:", 0) == 0 || id.rfind("ladspa:", 0) == 0 || id.rfind("vst3:", 0) == 0;
    if (external || e.acceptsFile() || e.lastP.size() != e.p.size() || n < 16) {
        e.lastP = e.p;
        processInsertRaw(e, L, R, n, ctx);
        return;
    }
    const auto& ps = e.params();
    bool changed = false;
    for (size_t i = 0; i < e.p.size() && i < ps.size(); ++i)
        if (e.p[i] != e.lastP[i] && !(ps[i].flags & (PF_INT | PF_TOGGLE))) { changed = true; break; }
    if (!changed) { e.lastP = e.p; processInsertRaw(e, L, R, n, ctx); return; }
    thread_local std::vector<float> target;
    target = e.p;
    const int SEG = std::max(1, n / 16);
    int off = 0;
    for (int sgm = 0; sgm < SEG; ++sgm) {
        int len = (n * (sgm + 1)) / SEG - off;
        float f = (sgm + 1) / (float)SEG;
        for (size_t i = 0; i < e.p.size() && i < ps.size(); ++i) {
            if (ps[i].flags & (PF_INT | PF_TOGGLE)) { e.p[i] = target[i]; continue; }
            if (ps[i].flags & PF_LOG && e.lastP[i] > 0 && target[i] > 0)
                e.p[i] = e.lastP[i] * std::pow(target[i] / e.lastP[i], f);
            else
                e.p[i] = e.lastP[i] + (target[i] - e.lastP[i]) * f;
        }
        ProcessContext c2 = ctx;
        if (c2.scL) { c2.scL += off; c2.scR += off; }
        processInsertRaw(e, L + off, R + off, len, c2);
        off += len;
    }
    e.p = target;
    e.lastP = target;
}

static void processInsertRaw(Effect& e, float* L, float* R, int n, const ProcessContext& ctx) {
    thread_local std::vector<float> a, b, c, d;
    if ((int)a.size() < n) { a.resize(n); b.resize(n); c.resize(n); d.resize(n); }
    switch (e.chanMode) {
        case 1:   // mono: a soma entra nos dois lados; a saída pode ficar estéreo (efeito mono→estéreo)
            for (int i = 0; i < n; ++i) L[i] = R[i] = (L[i] + R[i]) * 0.5f;
            e.process(L, R, n, ctx);
            break;
        case 2:   // dual mono: duas instâncias, uma por canal
            if (!e.twin) { e.process(L, R, n, ctx); break; }
            if (e.linkDual && e.twin->p.size() == e.p.size()) std::copy(e.p.begin(), e.p.end(), e.twin->p.begin());
            e.twin->bypass = false;
            for (int i = 0; i < n; ++i) { a[i] = b[i] = L[i]; c[i] = d[i] = R[i]; }
            e.process(a.data(), b.data(), n, ctx);
            e.twin->process(c.data(), d.data(), n, ctx);
            for (int i = 0; i < n; ++i) { L[i] = a[i]; R[i] = c[i]; }
            break;
        case 3:   // meio/lado: o efeito processa M no lado esquerdo e S no direito
            for (int i = 0; i < n; ++i) { float m = (L[i] + R[i]) * 0.5f, s = (L[i] - R[i]) * 0.5f; L[i] = m; R[i] = s; }
            e.process(L, R, n, ctx);
            for (int i = 0; i < n; ++i) { float m = L[i], s = R[i]; L[i] = m + s; R[i] = m - s; }
            break;
        case 4:
        case 5: {   // um canal só; o outro passa intacto
            float* x = e.chanMode == 4 ? L : R;
            for (int i = 0; i < n; ++i) a[i] = b[i] = x[i];
            e.process(a.data(), b.data(), n, ctx);
            for (int i = 0; i < n; ++i) x[i] = a[i];
            break;
        }
        default: e.process(L, R, n, ctx);
    }
}
}  // namespace sn

// ===========================================================================
// sobreamostragem, proteção contra denormais
#if defined(__SSE__) || defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#endif
namespace sn {
void enableFlushToZero() {
#if defined(__SSE__) || defined(__x86_64__) || defined(_M_X64)
    _mm_setcsr(_mm_getcsr() | 0x8040);   // FTZ + DAZ
#endif
}

namespace {
constexpr int OS_H = 31;                 // meia-largura (ímpar); filtro de 2*OS_H+1 = 63 pontos
constexpr int OS_TAPS = OS_H + 1;        // coeficientes não nulos de índice par
const float* osCoefs() {                 // h[2i], i = 0..OS_H
    static float c[OS_TAPS];
    static bool done = false;
    if (!done) {
        auto bessel0 = [](double x) { double s = 1, t = 1; for (int k = 1; k < 30; ++k) { t *= (x / (2 * k)) * (x / (2 * k)); s += t; } return s; };
        const double beta = 8.0;
        double ib = 1.0 / bessel0(beta);
        for (int i = 0; i < OS_TAPS; ++i) {
            int k = 2 * i;
            double x = k - OS_H;                 // distância ao centro (ímpar)
            double sinc = std::sin(PI * x * 0.5) / (PI * x);
            double w = bessel0(beta * std::sqrt(1 - (x / (OS_H + 1)) * (x / (OS_H + 1)))) * ib;
            c[i] = (float)(sinc * w);
        }
        done = true;
    }
    return c;
}
}  // namespace

void Oversampler::Stage::reset() {
    for (int c = 0; c < 2; ++c) {
        upHist[c].assign(OS_TAPS * 2, 0.f); dnEven[c].assign(OS_TAPS * 2, 0.f); dnOdd[c].assign(OS_TAPS * 2, 0.f);
        upPos[c] = dnPos[c] = 0;
    }
}
// subida 2×: saída par = FIR dos coeficientes pares; saída ímpar = entrada atrasada (coeficiente central)
void Oversampler::Stage::up(float x, int c, float& a, float& b) {
    const float* h = osCoefs();
    std::vector<float>& hist = upHist[c];
    int& pos = upPos[c];
    pos = (pos + 1) % OS_TAPS;
    hist[pos] = hist[pos + OS_TAPS] = x;   // buffer espelhado: leitura contígua
    const float* v = &hist[pos + 1];        // v[OS_TAPS-1] = mais recente
    float acc = 0;
    for (int i = 0; i < OS_TAPS; ++i) acc += h[i] * v[OS_TAPS - 1 - i];
    a = acc * 2.f;
    b = v[OS_TAPS - 1 - (OS_H - 1) / 2];
}
float Oversampler::Stage::down(float a, float b, int c) {
    const float* h = osCoefs();
    int& pos = dnPos[c];
    pos = (pos + 1) % OS_TAPS;
    dnEven[c][pos] = dnEven[c][pos + OS_TAPS] = a;
    dnOdd[c][pos] = dnOdd[c][pos + OS_TAPS] = b;
    const float* e = &dnEven[c][pos + 1];
    const float* o = &dnOdd[c][pos + 1];
    float acc = 0;
    for (int i = 0; i < OS_TAPS; ++i) acc += h[i] * e[OS_TAPS - 1 - i];
    return acc + 0.5f * o[OS_TAPS - 1 - (OS_H + 1) / 2];
}

void Oversampler::prepare(int factor) { factor_ = factor >= 4 ? 4 : 2; reset(); }
void Oversampler::reset() { st_[0].reset(); st_[1].reset(); for (auto& h : hold_) h[0] = h[1] = 0; }
float Oversampler::latency() const { return factor_ == 2 ? (float)OS_H : (float)OS_H + OS_H * 0.5f + 0.5f; }
void Oversampler::up(float x, int ch, float* out) {
    float a, b;
    st_[0].up(x, ch, a, b);
    if (factor_ == 2) { out[0] = a; out[1] = b; return; }
    float u[4];
    st_[1].up(a, ch, u[0], u[1]);
    st_[1].up(b, ch, u[2], u[3]);
    out[0] = hold_[ch][0]; out[1] = hold_[ch][1]; out[2] = u[0]; out[3] = u[1];
    hold_[ch][0] = u[2]; hold_[ch][1] = u[3];
}
float Oversampler::down(const float* in, int ch) {
    if (factor_ == 2) return st_[0].down(in[0], in[1], ch);
    float a = st_[1].down(in[0], in[1], ch), b = st_[1].down(in[2], in[3], ch);
    return st_[0].down(a, b, ch);
}
}  // namespace sn
