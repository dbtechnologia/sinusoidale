// Sinusoïdale — panorama e áudio espacial: leis de pan, mono/dual mono/estéreo e binaural (3D)
#pragma once
#include <vector>
#include "common.h"

namespace sn {

// formato de canal de uma trilha (e do processamento de um efeito)
enum class ChanFormat { Mono = 0, DualMono = 1, Stereo = 2, Binaural = 3 };
const char* chanFormatName(int f);
const char* chanFormatShort(int f);

// lei de pan: ganhos para uma posição -1..+1
// 0: -3 dB compensada (centro 0 dB) · 1: -3 dB · 2: -4,5 dB · 3: -6 dB (linear) · 4: 0 dB (balanço)
void panGains(float pan, int law, float& gl, float& gr);
const std::vector<std::string>& panLawNames();

// Renderizador binaural por modelo estrutural de HRTF (cabeça esférica, pavilhão e torso):
// sombra da cabeça por ouvido, diferença interaural de tempo (Woodworth), cinco ecos do
// pavilhão dependentes da elevação, eco do ombro, sombreamento traseiro, distância com
// absorção do ar e uma pequena sala virtual que ajuda a "tirar o som de dentro da cabeça".
class BinauralPanner {
public:
    void prepare(double sr);
    void reset();
    // azimute em graus (0 frente, +90 direita, ±180 atrás), elevação -45..90, distância em metros
    void setTarget(float azDeg, float elDeg, float distM, float room);
    // soma (add) ou escreve a saída estéreo a partir de uma fonte mono
    void process(const float* in, float* L, float* R, int n, bool add = true);

private:
    struct Ear {
        // sombra da cabeça: filtro de 1ª ordem (polo/zero) com zero dependente do ângulo
        float b0 = 1, b1 = 0, a1 = 0, x1 = 0, y1 = 0;
        float tb0 = 1, tb1 = 0, ta1 = 0;
        float itd = 0, titd = 0;              // atraso em amostras
        float pinD[5] = {}, tpinD[5] = {};    // atrasos dos ecos do pavilhão
        float shD = 0, tshD = 0, shG = 0, tshG = 0, shLp = 0;
        float rear = 0, trear = 0, rearLp = 0;
        float ild = 1, tild = 1;              // diferença de nível de banda larga (difração da cabeça)
    };
    void earTarget(Ear& e, float angleToEarDeg, float azDeg, float elDeg, bool right);
    double sr_ = 48000;
    std::vector<float> line_;   // linha de atraso comum da fonte
    int w_ = 0;
    Ear ear_[2];
    float gain_ = 1, tgain_ = 1, air_ = 0, tair_ = 0, airS_[2] = {}, room_ = 0, troom_ = 0;
    float roomLp_[2] = {};
    bool first_ = true;
    float read(float delay) const;
};

// monitoração estéreo em fones: dois alto-falantes virtuais a ±30° com sala (binaural)
class VirtualSpeakers {
public:
    void prepare(double sr);
    void process(float* L, float* R, int n);
private:
    BinauralPanner spk_[2];
    std::vector<float> tmpL_, tmpR_, outL_, outR_;
};

// crossfeed para fones (estilo Bauer): mistura filtrada e atrasada entre os canais
class Crossfeed {
public:
    void prepare(double sr);
    void setAmount(float amt, float cutHz);
    void process(float* L, float* R, int n);
private:
    double sr_ = 48000;
    float amt_ = 0.3f, a_ = 0;
    float lpL_ = 0, lpR_ = 0;
    std::vector<float> dl_[2];
    int w_ = 0, d_ = 12;
    float cut_ = 700;
};

}  // namespace sn
