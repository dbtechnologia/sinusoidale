// Sinusoïdale — blocos de DSP e efeitos internos
#pragma once
#include <memory>
#include "common.h"

namespace sn {

struct Biquad {
    enum Type { LP, HP, BP, PEAK, LOWSHELF, HIGHSHELF, NOTCH };
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    float z1[2] = {0, 0}, z2[2] = {0, 0};
    Type type = PEAK;
    void set(Type t, double sr, double f, double q, double gainDb);
    inline float proc(float x, int c) {
        float y = b0 * x + z1[c];
        z1[c] = b1 * x - a1 * y + z2[c];
        z2[c] = b2 * x - a2 * y;
        return y;
    }
    double magnitudeDb(double f, double sr) const;
    void reset() { z1[0] = z1[1] = z2[0] = z2[1] = 0; }
};

// Filtro de variáveis de estado (trapezoidal), estável com modulação rápida
struct Svf {
    float ic1 = 0, ic2 = 0, a1 = 0, a2 = 0, a3 = 0, k = 1;
    void set(double sr, double fc, double res) {
        fc = clampv(fc, 10.0, sr * 0.45);
        double g = std::tan(PI * fc / sr);
        k = (float)(2.0 - 1.96 * clampv(res, 0.0, 1.0));
        a1 = (float)(1.0 / (1.0 + g * (g + k)));
        a2 = (float)(g * a1);
        a3 = (float)(g * a2);
    }
    // mode: 0 passa-baixas, 1 passa-altas, 2 passa-banda
    inline float proc(float v0, int mode) {
        float v3 = v0 - ic2;
        float v1 = a1 * ic1 + a2 * v3;
        float v2 = ic2 + a2 * ic1 + a3 * v3;
        ic1 = 2 * v1 - ic1;
        ic2 = 2 * v2 - ic2;
        if (mode == 0) return v2;
        if (mode == 1) return v0 - k * v1 - v2;
        return v1;
    }
    void reset() { ic1 = ic2 = 0; }
};

struct DelayLine {
    std::vector<float> buf;
    int w = 0;
    void init(int n) { buf.assign(std::max(4, n), 0.f); w = 0; }
    inline void push(float x) { buf[w] = x; if (++w >= (int)buf.size()) w = 0; }
    // lê a amostra escrita há 'd' amostras (d >= 1), com interpolação linear
    inline float read(float d) const {
        int n = (int)buf.size();
        float rp = (float)w - d;
        while (rp < 0) rp += n;
        int i0 = (int)rp;
        float fr = rp - i0;
        if (i0 >= n) i0 -= n;
        int i1 = i0 + 1; if (i1 >= n) i1 = 0;
        return buf[i0] + (buf[i1] - buf[i0]) * fr;
    }
    void clear() { std::fill(buf.begin(), buf.end(), 0.f); }
};

class Effect {
public:
    virtual ~Effect() = default;
    virtual std::string typeId() const = 0;
    virtual std::string name() const = 0;
    virtual const std::vector<ParamInfo>& params() const = 0;
    virtual void prepare(double sr, int maxBlock) { sr_ = sr; maxBlock_ = maxBlock; }
    virtual void reset() {}
    virtual void process(float* L, float* R, int n, const ProcessContext& ctx) = 0;
    virtual float gainReductionDb() const { return 0; }
    virtual int latency() const { return 0; }   // atraso introduzido (amostras), usado pela compensação automática
    // curva de resposta (para o editor do EQ); retorna false se não aplicável
    virtual bool response(const std::vector<double>&, std::vector<double>&) const { return false; }
    // arquivo associado (resposta ao impulso da reverb por convolução)
    virtual bool acceptsFile() const { return false; }
    virtual bool loadFile(const std::string&, std::string* /*err*/ = nullptr) { return false; }
    virtual std::string filePath() const { return {}; }
    virtual bool usesSidechain() const { return false; }      // aceita entrada lateral (ctx.scL/scR)
    virtual bool spectrum(std::vector<float>&) const { return false; }   // últimas amostras (analisador)
    virtual bool groupedParams() const { return false; }      // editor agrupa os controles por seção
    virtual bool showsGainReduction() const { return false; }
    void initDefaults() {
        const auto& ps = params();
        p.resize(ps.size());
        for (size_t i = 0; i < ps.size(); ++i) p[i] = ps[i].def;
    }
    std::vector<float> p;
    bool bypass = false;
    std::string tag;   // marca efeitos criados por assistentes (p.ex. masterização)
    int sidechain = -1;   // trilha usada como entrada lateral (-1 = nenhuma)
    // modo de canais do insert: 0 estéreo, 1 mono (soma), 2 dual mono, 3 meio/lado, 4 só esquerdo, 5 só direito
    int chanMode = 0;
    bool linkDual = true;            // dual mono: parâmetros iguais nos dois canais
    std::unique_ptr<Effect> twin;    // dual mono: segunda instância (canal direito)
    std::vector<float> lastP;        // últimos valores aplicados (suavização de parâmetros)

protected:
    double sr_ = 48000;
    int maxBlock_ = MAX_CHUNK;
};

// atraso inteiro estéreo para compensação de latência
// sobreamostragem 2× ou 4× com filtros FIR meia-banda de fase linear (63 pontos, Kaiser β=8, ~80 dB)
class Oversampler {
public:
    void prepare(int factor);                     // 2 ou 4
    int factor() const { return factor_; }
    float latency() const;                        // atraso total (amostras da taxa base), subida + descida
    void up(float x, int ch, float* out);         // gera factor_ amostras
    float down(const float* in, int ch);          // recebe factor_ amostras
    void reset();
private:
    struct Stage {
        // histórico por canal: entrada (subida) e pares par/ímpar (descida)
        std::vector<float> upHist[2], dnEven[2], dnOdd[2];
        int upPos[2] = {}, dnPos[2] = {};
        void reset();
        void up(float x, int c, float& a, float& b);
        float down(float a, float b, int c);
    };
    int factor_ = 2;
    Stage st_[2];
    float hold_[2][2] = {};   // 4×: atraso de 2 amostras (taxa alta) para a latência total ser inteira
};

struct IntDelay {
    std::vector<float> b;
    int w = 0;
    void process(float* L, float* R, int n, int d) {
        if (d <= 0) return;
        if ((int)b.size() < (d + 1) * 2) { b.assign((d + 1) * 2 + 2048, 0.f); w = 0; }
        int N = (int)b.size() / 2;
        for (int i = 0; i < n; ++i) {
            int r = w - d; if (r < 0) r += N;
            float l = b[r * 2], rr = b[r * 2 + 1];
            b[w * 2] = L[i]; b[w * 2 + 1] = R[i];
            if (++w >= N) w = 0;
            L[i] = l; R[i] = rr;
        }
    }
};

struct EffectDesc {
    std::string id, name, category;
};

std::vector<EffectDesc> builtinEffects();
// efeitos profissionais (dsp_pro.cpp)
void appendProEffects(std::vector<EffectDesc>& v);
std::unique_ptr<Effect> createProEffect(const std::string& typeId);
void appendProEffects2(std::vector<EffectDesc>& v);
std::unique_ptr<Effect> createProEffect2(const std::string& typeId);
void convReverbWait(Effect* e);
const std::vector<std::string>& chanModeNames();
// processa um insert respeitando o modo de canais (usa buffers temporários internos)
void processInsert(Effect& e, float* L, float* R, int n, const ProcessContext& ctx);   // aguarda a reconstrução da resposta ao impulso (testes/offline)
// typeId interno ou "ladspa:<arquivo>:<rótulo>"
std::unique_ptr<Effect> createEffect(const std::string& typeId);

double divisionToBeats(int idx);   // tabela de divisões rítmicas usada por delay/tremolo
extern const std::vector<std::string> kDivisionNames;

}  // namespace sn
