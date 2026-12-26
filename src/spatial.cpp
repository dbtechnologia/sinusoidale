// Sinusoïdale — panorama e áudio espacial
#include "spatial.h"
#include <cmath>

namespace sn {

const char* chanFormatName(int f) {
    static const char* n[] = {"Mono", "Dual mono", "Estéreo", "Binaural (3D)"};
    return n[clampv(f, 0, 3)];
}
const char* chanFormatShort(int f) {
    static const char* n[] = {"M", "MM", "ST", "3D"};
    return n[clampv(f, 0, 3)];
}

const std::vector<std::string>& panLawNames() {
    static std::vector<std::string> v = {"-3 dB compensada (centro 0 dB)", "-3 dB (potência constante)", "-4,5 dB", "-6 dB (linear)", "0 dB (balanço)"};
    return v;
}

void panGains(float pan, int law, float& gl, float& gr) {
    pan = clampv(pan, -1.f, 1.f);
    float a = (pan + 1) * (float)PI / 4;
    float cl = std::cos(a), cr = std::sin(a);          // potência constante (-3 dB no centro)
    float ll = (1 - pan) * 0.5f, lr = (1 + pan) * 0.5f; // linear (-6 dB no centro)
    switch (law) {
        case 1: gl = cl; gr = cr; break;
        case 2: gl = std::sqrt(cl * ll); gr = std::sqrt(cr * lr); break;   // média geométrica: -4,5 dB
        case 3: gl = ll; gr = lr; break;
        case 4: gl = std::min(1.f, 1 - pan); gr = std::min(1.f, 1 + pan); break;
        default: gl = cl * 1.41421356f; gr = cr * 1.41421356f;
    }
}

// ---------------------------------------------------------------------------
static const float kRho[5] = {0.5f, -1.f, 0.5f, -0.25f, 0.25f};
static const float kA[5] = {1, 5, 5, 5, 5};
static const float kB[5] = {2, 4, 7, 11, 13};
static const float kD[5] = {1, 0.5f, 0.5f, 0.5f, 0.5f};
static const float kRoomTapsL[6] = {7.1f, 11.3f, 17.9f, 23.3f, 31.1f, 41.9f};
static const float kRoomTapsR[6] = {8.3f, 13.7f, 19.1f, 27.5f, 33.7f, 44.3f};

void BinauralPanner::prepare(double sr) {
    sr_ = sr;
    int need = (int)(sr * 0.064) + 8, sz = 1;
    while (sz < need) sz <<= 1;
    line_.assign(sz, 0.f);
    w_ = 0;
    first_ = true;
    reset();
}

void BinauralPanner::reset() {
    std::fill(line_.begin(), line_.end(), 0.f);
    for (auto& e : ear_) { e.x1 = e.y1 = 0; e.shLp = 0; e.rearLp = 0; }
    airS_[0] = airS_[1] = 0;
    roomLp_[0] = roomLp_[1] = 0;
}

void BinauralPanner::earTarget(Ear& e, float theta, float az, float el, bool right) {
    const double a = 0.0875, c = 343.0;
    double w0 = c / a, T = 1.0 / (2 * w0), K = 2 * sr_;
    // sombra da cabeça (Brown & Duda): α de 2 (ouvido voltado para a fonte) a 0,1 (sombra)
    double alpha = 1.05 + 0.95 * std::cos(std::min(180.0, (double)theta) / 150.0 * PI);
    alpha = std::max(0.1, alpha);
    double den = 1 + T * K;
    e.tb0 = (float)((1 + alpha * T * K) / den);
    e.tb1 = (float)((1 - alpha * T * K) / den);
    e.ta1 = (float)((1 - T * K) / den);
    // diferença de tempo (Woodworth), sempre positiva
    double th = theta * PI / 180.0, itdSec;
    if (th < PI / 2) itdSec = a / c * (1 - std::cos(th));
    else itdSec = a / c * (1 + th - PI / 2);
    e.titd = (float)(itdSec * sr_) + 1.f;
    // ecos do pavilhão (Brown & Duda), em amostras a 44,1 kHz, escalados para a taxa atual
    float azF = az;
    if (azF > 90) azF = 180 - azF;
    if (azF < -90) azF = -180 - azF;
    float side = right ? azF : -azF;                 // ângulo do lado deste ouvido
    double scale = sr_ / 44100.0;
    for (int k = 0; k < 5; ++k) {
        double tau = kA[k] * std::cos(side * PI / 360.0) * std::sin(kD[k] * (90.0 - el) * PI / 180.0) + kB[k];
        e.tpinD[k] = (float)(std::max(1.0, tau) * scale);
    }
    // eco do ombro
    double thA = std::fabs(az);
    double sh = 1.2 * (180 - thA) / 180.0 * (1 - 0.00004 * std::pow((el - 80) * 180.0 / (180 + thA), 2));
    e.tshD = (float)(std::max(0.2, sh) * 0.001 * sr_);
    e.tshG = el > 60 ? 0.f : 0.18f * (1 - std::max(0.f, el) / 60.f);
    // difração da cabeça em médias frequências: cerca de +2 dB no ouvido voltado à fonte e −3 dB no oposto
    e.tild = 1.f + 0.26f * (float)std::cos(theta * PI / 180.0) - 0.04f;
    // sombreamento traseiro do pavilhão
    e.trear = std::fabs(az) > 90 ? (std::fabs(az) - 90) / 90.f : 0.f;
}

void BinauralPanner::setTarget(float az, float el, float dist, float room) {
    while (az > 180) az -= 360;
    while (az < -180) az += 360;
    el = clampv(el, -45.f, 90.f);
    dist = clampv(dist, 0.2f, 50.f);
    double ra = az * PI / 180.0, re = el * PI / 180.0;
    double x = std::cos(re) * std::sin(ra);   // +x = direita
    float thR = (float)(std::acos(clampv(x, -1.0, 1.0)) * 180.0 / PI);
    float thL = (float)(std::acos(clampv(-x, -1.0, 1.0)) * 180.0 / PI);
    earTarget(ear_[0], thL, az, el, false);
    earTarget(ear_[1], thR, az, el, true);
    tgain_ = std::min(2.f, 1.f / std::max(0.5f, dist));
    tair_ = std::min(0.9f, dist * 0.012f);       // absorção do ar (mais escuro ao longe)
    troom_ = room * (0.35f + 0.12f * std::min(dist, 6.f));
    if (first_) {
        for (auto& e : ear_) {
            e.b0 = e.tb0; e.b1 = e.tb1; e.a1 = e.ta1; e.itd = e.titd;
            for (int k = 0; k < 5; ++k) e.pinD[k] = e.tpinD[k];
            e.shD = e.tshD; e.shG = e.tshG; e.rear = e.trear; e.ild = e.tild;
        }
        gain_ = tgain_; air_ = tair_; room_ = troom_;
        first_ = false;
    }
}

float BinauralPanner::read(float d) const {
    // interpolação cúbica (Hermite) para atrasos fracionários sem perda de agudos
    int N = (int)line_.size(), m = N - 1;
    float rp = (float)w_ - d;
    int i = (int)std::floor(rp);
    float f = rp - i;
    float y0 = line_[(i - 1) & m], y1 = line_[i & m], y2 = line_[(i + 1) & m], y3 = line_[(i + 2) & m];
    float c1 = 0.5f * (y2 - y0), c2 = y0 - 2.5f * y1 + 2 * y2 - 0.5f * y3, c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
    (void)N;
    return ((c3 * f + c2) * f + c1) * f + y1;
}

void BinauralPanner::process(const float* in, float* L, float* R, int n, bool add) {
    if (line_.empty()) return;
    const float k = (float)std::exp(-1.0 / (sr_ * 0.025));   // suavização de 25 ms
    const float pinScale = 0.55f;                            // intensidade dos ecos do pavilhão
    int m = (int)line_.size() - 1;
    float rearC = (float)std::exp(-TWO_PI * 3500.0 / sr_), shC = (float)std::exp(-TWO_PI * 2500.0 / sr_);
    float roomC = (float)std::exp(-TWO_PI * 4500.0 / sr_);
    for (int i = 0; i < n; ++i) {
        line_[w_] = in[i];
        gain_ = tgain_ + (gain_ - tgain_) * k;
        air_ = tair_ + (air_ - tair_) * k;
        room_ = troom_ + (room_ - troom_) * k;
        float out[2];
        for (int c = 0; c < 2; ++c) {
            Ear& e = ear_[c];
            e.b0 = e.tb0 + (e.b0 - e.tb0) * k; e.b1 = e.tb1 + (e.b1 - e.tb1) * k; e.a1 = e.ta1 + (e.a1 - e.ta1) * k;
            e.itd = e.titd + (e.itd - e.titd) * k;
            e.shD = e.tshD + (e.shD - e.tshD) * k; e.shG = e.tshG + (e.shG - e.tshG) * k;
            e.rear = e.trear + (e.rear - e.trear) * k;
            e.ild = e.tild + (e.ild - e.tild) * k;
            float s = read(e.itd);
            for (int p = 0; p < 5; ++p) {
                e.pinD[p] = e.tpinD[p] + (e.pinD[p] - e.tpinD[p]) * k;
                s += kRho[p] * pinScale * read(e.itd + e.pinD[p]);
            }
            float sh = read(e.itd + e.shD);
            e.shLp = sh + (e.shLp - sh) * shC;
            s += e.shLp * e.shG;
            // sombra da cabeça
            float y = e.b0 * s + e.b1 * e.x1 - e.a1 * e.y1;
            e.x1 = s; e.y1 = y;
            // costas: menos agudos
            e.rearLp = y + (e.rearLp - y) * rearC;
            y = y * (1 - 0.55f * e.rear) + e.rearLp * 0.55f * e.rear;
            // ar
            airS_[c] = y + (airS_[c] - y) * air_;
            out[c] = airS_[c] * gain_ * e.ild;
        }
        // sala virtual (reflexões iniciais descorrelacionadas)
        if (room_ > 1e-4f) {
            float rl = 0, rr = 0, g = 1;
            for (int t = 0; t < 6; ++t, g *= 0.72f) {
                rl += line_[(w_ - (int)(kRoomTapsL[t] * 0.001 * sr_)) & m] * g * ((t & 1) ? -1.f : 1.f);
                rr += line_[(w_ - (int)(kRoomTapsR[t] * 0.001 * sr_)) & m] * g * ((t & 1) ? 1.f : -1.f);
            }
            roomLp_[0] = rl + (roomLp_[0] - rl) * roomC;
            roomLp_[1] = rr + (roomLp_[1] - rr) * roomC;
            out[0] += roomLp_[0] * room_ * 0.35f;
            out[1] += roomLp_[1] * room_ * 0.35f;
        }
        if (add) { L[i] += out[0]; R[i] += out[1]; }
        else { L[i] = out[0]; R[i] = out[1]; }
        w_ = (w_ + 1) & m;
    }
}

// ---------------------------------------------------------------------------
void VirtualSpeakers::prepare(double sr) {
    for (int c = 0; c < 2; ++c) {
        spk_[c].prepare(sr);
        spk_[c].setTarget(c ? 30.f : -30.f, 0, 1.2f, 0.45f);
    }
    tmpL_.assign(MAX_CHUNK, 0.f); tmpR_.assign(MAX_CHUNK, 0.f);
    outL_.assign(MAX_CHUNK, 0.f); outR_.assign(MAX_CHUNK, 0.f);
}

void VirtualSpeakers::process(float* L, float* R, int n) {
    for (int off = 0; off < n; off += MAX_CHUNK) {
        int m = std::min(MAX_CHUNK, n - off);
        std::fill(outL_.begin(), outL_.begin() + m, 0.f);
        std::fill(outR_.begin(), outR_.begin() + m, 0.f);
        spk_[0].process(L + off, outL_.data(), outR_.data(), m, true);
        spk_[1].process(R + off, outL_.data(), outR_.data(), m, true);
        for (int i = 0; i < m; ++i) { L[off + i] = outL_[i]; R[off + i] = outR_[i]; }
    }
}

// ---------------------------------------------------------------------------
void Crossfeed::prepare(double sr) {
    sr_ = sr;
    d_ = std::max(1, (int)(sr * 0.00027));
    dl_[0].assign(64, 0.f); dl_[1].assign(64, 0.f);
    w_ = 0;
    setAmount(amt_, cut_);
}

void Crossfeed::setAmount(float amt, float cutHz) {
    amt_ = clampv(amt, 0.f, 1.f);
    cut_ = cutHz;
    a_ = (float)std::exp(-TWO_PI * cutHz / sr_);
}

void Crossfeed::process(float* L, float* R, int n) {
    float g = amt_ * 0.6f, norm = 1.f / (1 + g);
    for (int i = 0; i < n; ++i) {
        dl_[0][w_] = L[i]; dl_[1][w_] = R[i];
        float dlv = dl_[0][(w_ - d_) & 63], drv = dl_[1][(w_ - d_) & 63];
        lpL_ = dlv + (lpL_ - dlv) * a_;
        lpR_ = drv + (lpR_ - drv) * a_;
        float l = L[i], r = R[i];
        L[i] = (l + lpR_ * g) * norm;
        R[i] = (r + lpL_ * g) * norm;
        w_ = (w_ + 1) & 63;
    }
}

}  // namespace sn
