// Sinusoïdale — leitura (via miniaudio) e escrita de WAV
#include "audiofile.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include "common.h"
#include <mutex>
#include "miniaudio.h"
#ifdef SN_HAVE_SNDFILE
#include <sndfile.h>
#endif
#include <random>

namespace sn {

static std::mutex g_cacheMtx;
static std::map<std::string, std::weak_ptr<Sample>> g_cache;

float Sample::peakAbs() const {
    float m = 0;
    for (float v : data) m = std::max(m, std::fabs(v));
    return m;
}

void Sample::buildPeaks() {
    size_t nb = (frames + PEAK_BLOCK - 1) / PEAK_BLOCK;
    peaks.assign(nb * 2, 0.f);
    for (size_t b = 0; b < nb; ++b) {
        float mn = 0, mx = 0;
        size_t e = std::min(frames, (b + 1) * PEAK_BLOCK);
        for (size_t f = b * PEAK_BLOCK; f < e; ++f) {
            float v = (data[f * 2] + data[f * 2 + 1]) * 0.5f;
            mn = std::min(mn, v); mx = std::max(mx, v);
        }
        peaks[b * 2] = mn; peaks[b * 2 + 1] = mx;
    }
}

static std::string lower(std::string s) {
    for (auto& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

bool isAudioFile(const std::string& p) {
    std::string s = lower(p);
    for (const char* e : {".wav", ".flac", ".mp3", ".aif", ".aiff", ".aifc", ".caf", ".ogg", ".oga", ".opus", ".w64", ".rf64", ".bwf", ".au", ".snd"})
        if (s.size() > strlen(e) && s.compare(s.size() - strlen(e), strlen(e), e) == 0) return true;
    return false;
}

bool isMidiFile(const std::string& p) {
    std::string s = lower(p);
    return (s.size() > 4 && s.compare(s.size() - 4, 4, ".mid") == 0) ||
           (s.size() > 5 && s.compare(s.size() - 5, 5, ".midi") == 0);
}

std::shared_ptr<Sample> loadSample(const std::string& path, std::string* err) {
    {
        std::lock_guard<std::mutex> lk(g_cacheMtx);
        auto it = g_cache.find(path);
        if (it != g_cache.end())
            if (auto sp = it->second.lock()) return sp;
    }
#ifdef SN_HAVE_SNDFILE
    {   // libsndfile: WAV/AIFF/CAF/FLAC/ALAC/Ogg/Opus/MP3/W64/RF64...
        SF_INFO info{};
        SNDFILE* sf = sf_open(path.c_str(), SFM_READ, &info);
        if (sf && info.channels > 0 && info.frames > 0) {
            auto s = std::make_shared<Sample>();
            s->path = path;
            s->sampleRate = info.samplerate;
            std::vector<float> chunk(4096 * info.channels);
            s->data.reserve((size_t)info.frames * 2);
            for (;;) {
                sf_count_t got = sf_readf_float(sf, chunk.data(), 4096);
                if (got <= 0) break;
                for (sf_count_t i = 0; i < got; ++i) {
                    float l = chunk[i * info.channels], r = info.channels > 1 ? chunk[i * info.channels + 1] : l;
                    if (info.channels > 2) {   // multicanal: mistura para estéreo (centro e surrounds rebaixados)
                        for (int c = 2; c < info.channels; ++c) { float v = chunk[i * info.channels + c] * 0.5f; l += v; r += v; }
                    }
                    s->data.push_back(l);
                    s->data.push_back(r);
                }
            }
            sf_close(sf);
            s->frames = s->data.size() / 2;
            if (s->frames > 0) {
                s->buildPeaks();
                std::lock_guard<std::mutex> lk(g_cacheMtx);
                g_cache[path] = s;
                return s;
            }
        } else if (sf) sf_close(sf);
    }
#endif
    ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 2, 0);
    ma_decoder dec;
    if (ma_decoder_init_file(path.c_str(), &cfg, &dec) != MA_SUCCESS) {
        if (err) *err = "Não foi possível abrir o arquivo de áudio: " + path;
        return nullptr;
    }
    auto s = std::make_shared<Sample>();
    s->path = path;
    s->sampleRate = (int)dec.outputSampleRate;
    std::vector<float> chunk(4096 * 2);
    for (;;) {
        ma_uint64 got = 0;
        ma_result r = ma_decoder_read_pcm_frames(&dec, chunk.data(), 4096, &got);
        if (got > 0) s->data.insert(s->data.end(), chunk.begin(), chunk.begin() + got * 2);
        if (r != MA_SUCCESS || got < 4096) break;
    }
    ma_decoder_uninit(&dec);
    s->frames = s->data.size() / 2;
    if (s->frames == 0) {
        if (err) *err = "Arquivo de áudio vazio: " + path;
        return nullptr;
    }
    s->buildPeaks();
    std::lock_guard<std::mutex> lk(g_cacheMtx);
    g_cache[path] = s;
    return s;
}

std::shared_ptr<Sample> makeSample(const std::string& path, std::vector<float>&& stereo, int sr) {
    auto s = std::make_shared<Sample>();
    s->path = path;
    s->sampleRate = sr;
    s->data = std::move(stereo);
    s->frames = s->data.size() / 2;
    s->buildPeaks();
    std::lock_guard<std::mutex> lk(g_cacheMtx);
    g_cache[path] = s;
    return s;
}

static void put16(FILE* f, uint16_t v) { uint8_t b[2] = {(uint8_t)v, (uint8_t)(v >> 8)}; fwrite(b, 1, 2, f); }
static void put32(FILE* f, uint32_t v) {
    uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
    fwrite(b, 1, 4, f);
}

bool writeWav(const std::string& path, const float* x, size_t frames, int sr, int bits, std::string* err, int channels) {
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) {
        if (err) *err = "Não foi possível criar " + path;
        return false;
    }
    if (bits != 16 && bits != 24 && bits != 32) bits = 24;
    int bps = bits / 8;
    int ch = channels == 1 ? 1 : 2;
    uint32_t dataBytes = (uint32_t)(frames * ch * bps);
    fwrite("RIFF", 1, 4, f); put32(f, 36 + dataBytes); fwrite("WAVE", 1, 4, f);
    fwrite("fmt ", 1, 4, f); put32(f, 16); put16(f, bits == 32 ? 3 : 1); put16(f, (uint16_t)ch);
    put32(f, sr); put32(f, sr * ch * bps); put16(f, (uint16_t)(ch * bps)); put16(f, bits);
    fwrite("data", 1, 4, f); put32(f, dataBytes);
    std::vector<uint8_t> buf;
    buf.reserve(8192 * bps);
    for (size_t i = 0; i < frames * ch; ++i) {
        float v = x[i];
        if (bits == 32) {
            uint32_t u; std::memcpy(&u, &v, 4);
            for (int k = 0; k < 4; ++k) buf.push_back((uint8_t)(u >> (8 * k)));
        } else {
            v = std::max(-1.f, std::min(1.f, v));
            if (bits == 16) {
                int32_t s = (int32_t)std::lrint(v * 32767.f);
                buf.push_back((uint8_t)s); buf.push_back((uint8_t)(s >> 8));
            } else {
                int32_t s = (int32_t)std::lrint(v * 8388607.f);
                buf.push_back((uint8_t)s); buf.push_back((uint8_t)(s >> 8)); buf.push_back((uint8_t)(s >> 16));
            }
        }
        if (buf.size() >= 8000) { fwrite(buf.data(), 1, buf.size(), f); buf.clear(); }
    }
    if (!buf.empty()) fwrite(buf.data(), 1, buf.size(), f);
    bool ok = !ferror(f);
    fclose(f);
    if (!ok && err) *err = "Erro de escrita em " + path;
    return ok;
}

std::vector<AudioFormatInfo> audioFormats() {
    std::vector<AudioFormatInfo> v = {
        {AudioFormat::WAV, "WAV (Broadcast/PCM)", ".wav", true, true},
        {AudioFormat::AIFF, "AIFF", ".aiff", true, false},
        {AudioFormat::CAF, "CAF (Core Audio Format)", ".caf", true, false},
        {AudioFormat::W64, "Wave64 (arquivos > 4 GB)", ".w64", true, false},
        {AudioFormat::RF64, "RF64 (WAV > 4 GB, EBU)", ".rf64", true, false},
        {AudioFormat::FLAC, "FLAC (sem perdas)", ".flac", true, false},
        {AudioFormat::ALAC, "ALAC em CAF (sem perdas)", ".caf", true, false},
        {AudioFormat::OGG, "Ogg Vorbis", ".ogg", false, false},
        {AudioFormat::OPUS, "Opus", ".opus", false, false},
        {AudioFormat::MP3, "MP3", ".mp3", false, false}};
#ifdef SN_HAVE_SNDFILE
    auto check = [](int format) {
        SF_INFO i{};
        i.channels = 2;
        i.samplerate = 48000;
        i.format = format;
        return sf_format_check(&i) != 0;
    };
    v[1].available = check(SF_FORMAT_AIFF | SF_FORMAT_PCM_24);
    v[2].available = check(SF_FORMAT_CAF | SF_FORMAT_PCM_24);
    v[3].available = check(SF_FORMAT_W64 | SF_FORMAT_PCM_24);
    v[4].available = check(SF_FORMAT_RF64 | SF_FORMAT_PCM_24);
    v[5].available = check(SF_FORMAT_FLAC | SF_FORMAT_PCM_24);
    v[6].available = check(SF_FORMAT_CAF | SF_FORMAT_ALAC_24);
    v[7].available = check(SF_FORMAT_OGG | SF_FORMAT_VORBIS);
#ifdef SF_FORMAT_OPUS
    { SF_INFO i{}; i.channels = 2; i.samplerate = 48000; i.format = SF_FORMAT_OGG | SF_FORMAT_OPUS; v[8].available = sf_format_check(&i) != 0; }
#endif
#ifdef SF_FORMAT_MPEG
    v[9].available = check(SF_FORMAT_MPEG | SF_FORMAT_MPEG_LAYER_III);
#endif
#endif
    return v;
}

std::string audioBackendInfo() {
#ifdef SN_HAVE_SNDFILE
    char b[128];
    sf_command(nullptr, SFC_GET_LIB_VERSION, b, sizeof b);
    return b;
#else
    return "miniaudio (WAV/FLAC/MP3 leitura; WAV escrita)";
#endif
}

// reamostragem por sinc janelado (Kaiser, 64 pontos), com filtro anti-imagem/anti-aliasing
std::vector<float> resampleSinc(const float* in, size_t frames, int ch, double ratio) {
    std::vector<float> out;
    if (frames == 0 || ratio <= 0) return out;
    size_t nOut = (size_t)std::llround(frames * ratio);
    out.assign(nOut * ch, 0.f);
    const int HALF = 32;
    double cutoff = std::min(1.0, ratio) * 0.97;       // corte abaixo do Nyquist menor
    const double beta = 8.6;
    auto bessel0 = [](double x) { double s = 1, t = 1; for (int k = 1; k < 30; ++k) { t *= (x / (2 * k)) * (x / (2 * k)); s += t; } return s; };
    double ib = 1.0 / bessel0(beta);
    // tabela do núcleo com 512 subfases
    const int PH = 512;
    std::vector<float> table((size_t)(PH + 1) * (2 * HALF));
    for (int ph = 0; ph <= PH; ++ph) {
        double frac = ph / (double)PH;
        for (int k = 0; k < 2 * HALF; ++k) {
            double x = (k - HALF + 1) - frac;
            double sinc = std::fabs(x) < 1e-9 ? 1.0 : std::sin(PI * x * cutoff) / (PI * x * cutoff);
            double w = std::fabs(x) >= HALF ? 0.0 : bessel0(beta * std::sqrt(1 - (x / HALF) * (x / HALF))) * ib;
            table[(size_t)ph * 2 * HALF + k] = (float)(sinc * w * cutoff);
        }
    }
    for (size_t i = 0; i < nOut; ++i) {
        double pos = i / ratio;
        long base = (long)std::floor(pos);
        double frac = pos - base;
        double pf = frac * PH;
        int p0 = (int)pf;
        float pfr = (float)(pf - p0);
        const float* t0 = &table[(size_t)p0 * 2 * HALF];
        const float* t1 = &table[(size_t)std::min(PH, p0 + 1) * 2 * HALF];
        for (int c = 0; c < ch; ++c) {
            float acc = 0;
            for (int k = 0; k < 2 * HALF; ++k) {
                long idx = base + k - HALF + 1;
                if (idx < 0 || idx >= (long)frames) continue;
                float w = t0[k] + (t1[k] - t0[k]) * pfr;
                acc += in[idx * ch + c] * w;
            }
            out[i * ch + c] = acc;
        }
    }
    return out;
}

bool writeAudioFile(const std::string& path, const float* x, size_t frames, int sr, AudioFormat fmt, int bits, float quality,
                    bool dither, std::string* err, int channels) {
    int ch = channels == 1 ? 1 : 2;
    std::vector<float> mono;
    if (ch == 1) {   // soma compatível em mono
        mono.resize(frames);
        for (size_t i = 0; i < frames; ++i) mono[i] = (x[i * 2] + x[i * 2 + 1]) * 0.5f;
        x = mono.data();
    }
    // dither TPDF ao reduzir para inteiro
    std::vector<float> tmp;
    const float* src = x;
    if (dither && bits < 32 && fmt != AudioFormat::OGG && fmt != AudioFormat::OPUS && fmt != AudioFormat::MP3) {
        tmp.assign(x, x + frames * ch);
        std::mt19937 rng(1234);
        std::uniform_real_distribution<float> u(-0.5f, 0.5f);
        float lsb = 1.f / (float)(1 << (bits - 1));
        for (auto& v : tmp) v += (u(rng) + u(rng)) * lsb;
        src = tmp.data();
    }
    if (fmt == AudioFormat::WAV) return writeWav(path, src, frames, sr, bits, err, ch);
#ifdef SN_HAVE_SNDFILE
    int sub = bits == 16 ? SF_FORMAT_PCM_16 : bits == 24 ? SF_FORMAT_PCM_24 : SF_FORMAT_FLOAT;
    int format = 0;
    switch (fmt) {
        case AudioFormat::AIFF: format = SF_FORMAT_AIFF | sub; break;
        case AudioFormat::CAF: format = SF_FORMAT_CAF | sub; break;
        case AudioFormat::W64: format = SF_FORMAT_W64 | sub; break;
        case AudioFormat::RF64: format = SF_FORMAT_RF64 | sub; break;
        case AudioFormat::FLAC: format = SF_FORMAT_FLAC | (bits == 16 ? SF_FORMAT_PCM_16 : SF_FORMAT_PCM_24); break;
        case AudioFormat::ALAC: format = SF_FORMAT_CAF | (bits == 16 ? SF_FORMAT_ALAC_16 : SF_FORMAT_ALAC_24); break;
        case AudioFormat::OGG: format = SF_FORMAT_OGG | SF_FORMAT_VORBIS; break;
#ifdef SF_FORMAT_OPUS
        case AudioFormat::OPUS: format = SF_FORMAT_OGG | SF_FORMAT_OPUS; break;
#endif
#ifdef SF_FORMAT_MPEG
        case AudioFormat::MP3: format = SF_FORMAT_MPEG | SF_FORMAT_MPEG_LAYER_III; break;
#endif
        default: break;
    }
    if (!format) { if (err) *err = "Formato não disponível nesta compilação."; return false; }
    SF_INFO info{};
    info.channels = ch;
    info.samplerate = fmt == AudioFormat::OPUS ? 48000 : sr;   // Opus trabalha a 48 kHz
    info.format = format;
    if (!sf_format_check(&info)) { if (err) *err = "Combinação de formato/taxa não suportada pela libsndfile."; return false; }
    SNDFILE* f = sf_open(path.c_str(), SFM_WRITE, &info);
    if (!f) { if (err) *err = std::string("Não foi possível criar o arquivo: ") + sf_strerror(nullptr); return false; }
    if (fmt == AudioFormat::OGG || fmt == AudioFormat::OPUS || fmt == AudioFormat::MP3) {
        double q = clampv((double)quality, 0.0, 1.0);
        sf_command(f, SFC_SET_VBR_ENCODING_QUALITY, &q, sizeof q);
    }
    if (fmt == AudioFormat::FLAC) { double c = 0.8; sf_command(f, SFC_SET_COMPRESSION_LEVEL, &c, sizeof c); }
    int clip = SF_TRUE;
    sf_command(f, SFC_SET_CLIPPING, &clip, sizeof clip);
    std::vector<float> rs;
    if (info.samplerate != sr) {   // Opus trabalha a 48 kHz: reamostragem sinc de alta qualidade
        rs = resampleSinc(src, frames, ch, (double)info.samplerate / sr);
        src = rs.data();
        frames = rs.size() / ch;
    }
    sf_count_t w = sf_writef_float(f, src, (sf_count_t)frames);
    sf_close(f);
    if ((size_t)w != frames) { if (err) *err = "Erro de escrita."; return false; }
    return true;
#else
    (void)quality;
    if (err) *err = "Este formato requer a biblioteca libsndfile (recompile com libsndfile1-dev).";
    return false;
#endif
}

}  // namespace sn
