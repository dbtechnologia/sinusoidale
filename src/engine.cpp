// Sinusoïdale — motor de áudio (miniaudio: ALSA, PulseAudio, JACK, OSS, sndio, audio(4))
#include "engine.h"
#include <chrono>
#include <cstring>
#include "miniaudio.h"
#include "midifx.h"

namespace sn {

namespace {

struct FloatRing {
    std::vector<float> buf;
    std::atomic<size_t> w{0}, r{0};
    void init(size_t n) { buf.assign(n, 0.f); w = 0; r = 0; }
    void push(const float* x, size_t n) {
        size_t cap = buf.size(), wp = w.load(std::memory_order_relaxed), rp = r.load(std::memory_order_acquire);
        size_t freeS = cap - 1 - ((wp + cap - rp) % cap);
        if (n > freeS) n = freeS;   // excesso é descartado (UI atrasada)
        for (size_t i = 0; i < n; ++i) { buf[wp] = x[i]; if (++wp == cap) wp = 0; }
        w.store(wp, std::memory_order_release);
    }
    size_t pop(std::vector<float>& dst) {
        size_t cap = buf.size(), rp = r.load(std::memory_order_relaxed), wp = w.load(std::memory_order_acquire);
        size_t n = (wp + cap - rp) % cap;
        dst.reserve(dst.size() + n);
        for (size_t i = 0; i < n; ++i) { dst.push_back(buf[rp]); if (++rp == cap) rp = 0; }
        r.store(rp, std::memory_order_release);
        return n;
    }
};

}  // namespace

struct Engine::Impl {
    VirtualSpeakers monSpk;
    Crossfeed monCross;
    ma_context ctx;
    bool ctxOk = false;
    ma_device dev;
    bool devOk = false;
    std::string backend, devName;
    std::vector<ma_device_info> outInfos, inInfos;

    std::mutex liveMtx;
    std::vector<LiveEvent> livePending, liveLocal;

    FloatRing recRing, tapRing;
    std::vector<RecEvent> recEvents;
    std::vector<MidiEv> sched;
    std::vector<float> outBuf, inBuf;

    // metrônomo
    double clickPhase = 0, clickFreq = 1000, clickEnv = 0;

    // pré-escuta
    std::mutex prevMtx;
    std::shared_ptr<Sample> prevNew, prev;
    bool prevStop = false;
    double prevPos = 0;

    // afinador
    std::vector<float> tunerRing;
    std::atomic<size_t> tunerW{0};

    int soloOverride = -1;
    bool offline = false;
};

static void maCallback(ma_device* dev, void* out, const void* in, ma_uint32 frames) {
    Engine* e = (Engine*)dev->pUserData;
    e->processCallback((float*)out, (const float*)in, (int)frames);
}

static bool initContext(Engine::Impl& d, const std::string& backendName) {
    if (d.ctxOk) { ma_context_uninit(&d.ctx); d.ctxOk = false; }
    ma_backend list[MA_BACKEND_COUNT];
    size_t count = 0;
    if (!backendName.empty()) {
        ma_backend all[MA_BACKEND_COUNT];
        size_t n = 0;
        ma_get_enabled_backends(all, MA_BACKEND_COUNT, &n);
        for (size_t i = 0; i < n; ++i)
            if (backendName == ma_get_backend_name(all[i])) list[count++] = all[i];
    }
    ma_context_config cc = ma_context_config_init();
    cc.jack.pClientName = "sinusoidale";
    cc.pulse.pApplicationName = "Sinusoidale";
    if (ma_context_init(count ? list : nullptr, (ma_uint32)count, &cc, &d.ctx) != MA_SUCCESS) return false;
    d.ctxOk = true;
    ma_device_info *po = nullptr, *pi = nullptr;
    ma_uint32 no = 0, ni = 0;
    d.outInfos.clear(); d.inInfos.clear();
    if (ma_context_get_devices(&d.ctx, &po, &no, &pi, &ni) == MA_SUCCESS) {
        d.outInfos.assign(po, po + no);
        d.inInfos.assign(pi, pi + ni);
    }
    d.backend = ma_get_backend_name(d.ctx.backend);
    return true;
}

Engine::Engine() : d(new Impl) {
    d->recRing.init(48000 * 2 * 30);
    d->tapRing.init(48000 * 2);
    d->recEvents.resize(65536);
    d->sched.reserve(1024);
    d->livePending.reserve(1024);
    d->liveLocal.reserve(1024);
    d->tunerRing.assign(8192, 0.f);
}

Engine::~Engine() { shutdown(); if (d->ctxOk) ma_context_uninit(&d->ctx); }

std::vector<std::string> Engine::backends() const {
    ma_backend all[MA_BACKEND_COUNT];
    size_t n = 0;
    ma_get_enabled_backends(all, MA_BACKEND_COUNT, &n);
    std::vector<std::string> r;
    for (size_t i = 0; i < n; ++i)
        if (all[i] != ma_backend_null) r.push_back(ma_get_backend_name(all[i]));
    return r;
}

std::vector<std::string> Engine::outputDevices(const std::string& backend) {
    std::vector<std::string> r;
    if (!d->devOk || backend != d->backend) {
        Impl tmp;
        if (initContext(tmp, backend)) {
            for (auto& i : tmp.outInfos) r.push_back(i.name);
            ma_context_uninit(&tmp.ctx);
        }
        return r;
    }
    for (auto& i : d->outInfos) r.push_back(i.name);
    return r;
}

std::vector<std::string> Engine::inputDevices(const std::string& backend) {
    std::vector<std::string> r;
    if (!d->devOk || backend != d->backend) {
        Impl tmp;
        if (initContext(tmp, backend)) {
            for (auto& i : tmp.inInfos) r.push_back(i.name);
            ma_context_uninit(&tmp.ctx);
        }
        return r;
    }
    for (auto& i : d->inInfos) r.push_back(i.name);
    return r;
}

std::string Engine::backendName() const { return d->backend; }
int Engine::roundTripLatency() const {
    if (!d->devOk) return block_ * 2;
    int out = (int)(d->dev.playback.internalPeriodSizeInFrames * std::max<ma_uint32>(1, d->dev.playback.internalPeriods));
    int in = hasInput_ ? (int)(d->dev.capture.internalPeriodSizeInFrames * std::max<ma_uint32>(1, d->dev.capture.internalPeriods)) : 0;
    return out + in;
}
std::string Engine::deviceName() const { return d->devName; }
bool Engine::running() const { return d->devOk; }

bool Engine::start(const AudioSettings& s) {
    shutdown();
    if (!initContext(*d, s.backend)) { lastError = "Não foi possível iniciar o subsistema de áudio."; return false; }
    for (int attempt = 0; attempt < 2; ++attempt) {
        bool duplex = s.enableInput && attempt == 0 && !d->inInfos.empty();
        ma_device_config dc = ma_device_config_init(duplex ? ma_device_type_duplex : ma_device_type_playback);
        dc.sampleRate = (ma_uint32)s.sampleRate;
        dc.periodSizeInFrames = (ma_uint32)s.bufferSize;
        dc.playback.format = ma_format_f32;
        dc.playback.channels = 2;
        dc.capture.format = ma_format_f32;
        dc.capture.channels = 2;
        dc.dataCallback = maCallback;
        dc.pUserData = this;
        dc.noPreSilencedOutputBuffer = MA_TRUE;
        dc.performanceProfile = ma_performance_profile_low_latency;
        if (s.outputDevice >= 0 && s.outputDevice < (int)d->outInfos.size()) dc.playback.pDeviceID = &d->outInfos[s.outputDevice].id;
        if (duplex && s.inputDevice >= 0 && s.inputDevice < (int)d->inInfos.size()) dc.capture.pDeviceID = &d->inInfos[s.inputDevice].id;
        if (ma_device_init(&d->ctx, &dc, &d->dev) != MA_SUCCESS) continue;
        hasInput_ = duplex;
        sr_ = d->dev.sampleRate;
        block_ = std::max<int>(MAX_CHUNK, (int)d->dev.playback.internalPeriodSizeInFrames);
        d->outBuf.assign(MAX_CHUNK * 2, 0.f);
        d->inBuf.assign(MAX_CHUNK * 2, 0.f);
        d->recRing.init((size_t)sr_ * 2 * 30);
        d->tapRing.init((size_t)sr_ * 2);
        d->devName = d->dev.playback.name;
        {
            std::lock_guard<std::mutex> lk(mtx);
            if (project) prepareProject(*project, sr_, MAX_CHUNK);
            d->monSpk.prepare(sr_);
            d->monCross.prepare(sr_);
            d->monCross.setAmount(0.45f, 700);
        }
        if (ma_device_start(&d->dev) != MA_SUCCESS) {
            ma_device_uninit(&d->dev);
            continue;
        }
        d->devOk = true;
        lastError.clear();
        return true;
    }
    lastError = "Não foi possível abrir o dispositivo de áudio (" + d->backend + ").";
    return false;
}

void Engine::shutdown() {
    if (d->devOk) {
        ma_device_uninit(&d->dev);
        d->devOk = false;
    }
}

void Engine::play() {
    if (playing_) return;
    playing_ = true;
}

void Engine::stopTransport() {
    std::lock_guard<std::mutex> lk(mtx);
    playing_ = false;
    recording_ = false;
    allNotesOff();
}

void Engine::setPosition(double beat) {
    std::lock_guard<std::mutex> lk(mtx);
    pos_ = std::max(0.0, beat);
    allNotesOff();
}

bool Engine::startRecording(bool countIn) {
    std::lock_guard<std::mutex> lk(mtx);
    if (!project) return false;
    recStart_ = pos_.load();
    if (countIn) pos_ = recStart_ - project->barLengthAt(std::max(0.0, recStart_));
    recEvCount_ = 0;
    recPass_ = 0;
    recActive_ = false;
    std::vector<float> junk;
    d->recRing.pop(junk);
    recording_ = true;
    playing_ = true;
    return true;
}

void Engine::sendLive(const LiveEvent& e) {
    std::lock_guard<std::mutex> lk(d->liveMtx);
    if (d->livePending.size() < 4096) d->livePending.push_back(e);
}

size_t Engine::drainRecordedAudio(std::vector<float>& dst) { return d->recRing.pop(dst); }
size_t Engine::drainMasterTap(std::vector<float>& dst) { return d->tapRing.pop(dst); }

std::vector<RecEvent> Engine::takeRecordedMidi() {
    int n = recEvCount_.load();
    return std::vector<RecEvent>(d->recEvents.begin(), d->recEvents.begin() + n);
}

void Engine::preview(std::shared_ptr<Sample> s) {
    std::lock_guard<std::mutex> lk(d->prevMtx);
    d->prevNew = std::move(s);
    d->prevStop = false;
}

void Engine::stopPreview() {
    std::lock_guard<std::mutex> lk(d->prevMtx);
    d->prevNew.reset();
    d->prevStop = true;
}

void Engine::inputSnapshot(std::vector<float>& out) {
    size_t n = d->tunerRing.size(), w = d->tunerW.load();
    out.resize(n);
    for (size_t i = 0; i < n; ++i) out[i] = d->tunerRing[(w + i) % n];
}

void Engine::allNotesOff() {
    if (!project) return;
    for (auto& t : project->tracks)
        if (t->inst) t->inst->allNotesOff();
}

void Engine::processCallback(float* out, const float* in, int frames) {
    auto t0 = std::chrono::steady_clock::now();
    std::unique_lock<std::mutex> lk(mtx, std::try_to_lock);
    if (!lk.owns_lock() || !project) {
        std::memset(out, 0, sizeof(float) * frames * 2);
        return;
    }
    int done = 0;
    while (done < frames) {
        int n = std::min(frames - done, MAX_CHUNK);
        if (playing_ && !project->tempoMap.empty()) {
            // divide o bloco exatamente nas mudanças de andamento
            double p0 = pos_.load();
            double bpf0 = project->tempoAt(p0) / 60.0 / sr_;
            double toChange = (project->nextTempoChange(p0) - p0) / bpf0;
            if (toChange > 0 && toChange < n) n = std::max(1, (int)std::ceil(toChange));
        }
        if (playing_ && project->loopOn && project->loopEnd > project->loopStart + 0.01) {
            double bpf = project->tempoAt(pos_.load()) / 60.0 / sr_;
            double pos = pos_.load();
            if (pos >= project->loopEnd || pos < project->loopStart - 1e-9) {
                if (pos >= project->loopEnd) { pos_ = project->loopStart; allNotesOff(); if (recording_ && recActive_) ++recPass_; }
            }
            double framesToEnd = (project->loopEnd - pos_.load()) / bpf;
            if (framesToEnd > 0 && framesToEnd < n) n = std::max(1, (int)std::ceil(framesToEnd));
        }
        processChunk(out + done * 2, in ? in + done * 2 : nullptr, n, false);
        done += n;
    }
    double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    float load = (float)(el / (frames / sr_));
    cpu_ = cpu_.load() * 0.9f + load * 0.1f;
}

// t0: tempo (s) dentro da região no primeiro quadro do bloco, já somado ao deslocamento da amostra
static inline void addRegionAudio(const Region& r, const Sample& s, float* L, float* R, int i0, int i1, double t0,
                                  double regStartSecInBlock, double regLenSec, double sr) {
    float g = dbToLin(r.gainDb);
    double inv = 1.0 / sr;
    for (int i = i0; i < i1; ++i) {
        double regT = regStartSecInBlock + i * inv;   // tempo desde o início da região
        double t = t0 + i * inv;
        double sp = t * s.sampleRate;
        if (sp < 0) continue;
        size_t k = (size_t)sp;
        if (k + 1 >= s.frames) break;
        float l = hermiteAt(s.data.data(), s.frames, 2, 0, sp);
        float rr = hermiteAt(s.data.data(), s.frames, 2, 1, sp);
        float gg = g;
        if (r.fadeIn > 0 && regT < r.fadeIn) gg *= (float)std::max(0.0, regT / r.fadeIn);
        double rem = regLenSec - regT;
        if (r.fadeOut > 0 && rem < r.fadeOut) gg *= (float)std::max(0.0, rem / r.fadeOut);
        L[i] += l * gg;
        R[i] += rr * gg;
    }
}

// áudio de uma célula da grade ao vivo, tocada em laço
static void addCellAudio(const Region& r, const Sample& s, float* L, float* R, int i0, int n, double b0, double bpf,
                         double start, double bpm) {
    double len = std::max(0.25, r.length);
    float g = dbToLin(r.gainDb);
    double spb = 60.0 / bpm;
    double edge = 0.003;
    double lenSec = len * spb;
    for (int i = i0; i < n; ++i) {
        double local = std::fmod(b0 + i * bpf - start, len);
        if (local < 0) local += len;
        double regT = local * spb;
        double sp = (regT + r.offsetSec) * s.sampleRate;
        size_t k = (size_t)sp;
        if (sp < 0 || k + 1 >= s.frames) continue;
        float gg = g;
        if (regT < edge) gg *= (float)(regT / edge);
        if (lenSec - regT < edge) gg *= (float)((lenSec - regT) / edge);
        L[i] += (hermiteAt(s.data.data(), s.frames, 2, 0, sp)) * gg;
        R[i] += (hermiteAt(s.data.data(), s.frames, 2, 1, sp)) * gg;
    }
}

void Engine::processChunk(float* out, const float* in, int n, bool offline) {
    enableFlushToZero();
    Project& P = *project;
    bool playing = playing_.load();
    double b0 = pos_.load();
    double curBpm = P.tempoAt(b0);
    double bpf = playing ? curBpm / 60.0 / sr_ : 0.0;
    double b1 = b0 + n * bpf;
    bool rec = recording_.load();
    ProcessContext ctx{sr_, curBpm, b0, playing, P.keyRoot, P.keyMinor};
    double secB0 = P.beatToSec(b0);

    // eventos ao vivo
    if (!offline) {
        {
            std::unique_lock<std::mutex> lk(d->liveMtx, std::try_to_lock);
            if (lk.owns_lock()) { d->liveLocal.swap(d->livePending); d->livePending.clear(); }
        }
        for (LiveEvent& e : d->liveLocal) {
            if (e.track < 0) e.track = liveTrack.load();
            Track* t = P.findTrack(e.track);
            if (!t || !t->inst) continue;
            if (rec && playing && recActive_ && e.type <= 2) {
                int c = recEvCount_.load();
                if (c < (int)d->recEvents.size()) {
                    d->recEvents[c] = {b0, t->id, e.type, e.note, e.vel, recPass_.load()};
                    recEvCount_ = c + 1;
                }
            }
        }
    }

    bool anySolo = false;
    for (auto& t : P.tracks) if (t->solo) anySolo = true;
    int soloOv = offline ? d->soloOverride : -1;

    Track& M = *P.master;
    std::fill(M.bufL.begin(), M.bufL.begin() + n, 0.f);
    std::fill(M.bufR.begin(), M.bufR.begin() + n, 0.f);
    for (auto& t : P.tracks)
        if (t->isBus() || t->isStack()) { std::fill(t->bufL.begin(), t->bufL.begin() + n, 0.f); std::fill(t->bufR.begin(), t->bufR.begin() + n, 0.f); }

    // compensação de latência: alinha todas as trilhas pela de maior atraso, e os buses entre si
    int latTracks = 0, latBuses = 0;
    bool pdcOn = pdcEnabled.load();
    if (pdcOn) {
        for (auto& t : P.tracks) {
            if (t->isBus() || t->isStack()) latBuses = std::max(latBuses, t->latency());
            else latTracks = std::max(latTracks, t->latency());
        }
    }
    pdcTotal_ = latTracks + latBuses + (pdcOn ? P.master->latency() : 0);
    auto applyAutomation = [&](Track& t) {
        if (!playing || t.autoMode == 0) return;
        for (auto& l : t.lanes) {
            if (l.pts.empty() || l.touching || l.target == "vol" || l.target == "pan") continue;
            if (float* v = laneValuePtr(t, l.target)) *v = evalAutomation(l.pts, b0, *v);
        }
    };
    auto finishTrack = [&](Track& t, bool muted) {
        // formato mono: os dois canais viram um só antes dos efeitos
        if (t.chanFormat == 0)
            for (int i = 0; i < n; ++i) t.bufL[i] = t.bufR[i] = (t.bufL[i] + t.bufR[i]) * 0.5f;
        for (auto& e : t.fx) {
            if (!e || e->bypass) continue;
            ProcessContext c2 = ctx;
            if (e->sidechain >= 0 && e->sidechain != t.id) {
                Track* s = P.findTrack(e->sidechain);
                if (s && (int)s->scL.size() >= n) { c2.scL = s->scL.data(); c2.scR = s->scR.data(); }
            }
            processInsert(*e, t.bufL.data(), t.bufR.data(), n, c2);
        }
        if (pdcOn && t.type != TrackType::Master) {
            int comp = ((t.isBus() || t.isStack()) ? latBuses : latTracks) - t.latency();
            t.pdc.process(t.bufL.data(), t.bufR.data(), n, comp);
        }
        float vol = t.volDb, pan = t.pan;
        if (playing && t.autoMode != 0) {
            for (auto& l : t.lanes) {
                if (l.pts.empty() || l.touching) continue;
                if (l.target == "vol") vol = evalAutomation(l.pts, b0, vol);
                else if (l.target == "pan") pan = evalAutomation(l.pts, b0, pan);
            }
        }
        float g = muted ? 0.f : dbToLin(vol);
        float pl = 0, pr = 0;
        if (t.chanFormat == 3) {
            // binaural: uma fonte (centro) ou duas (L e R abertas em ±abertura/2)
            float az = t.az + pan * 90.f;   // o botão de pan gira a fonte (±90°)
            thread_local std::vector<float> sl, sr2, ol, orr;
            if ((int)sl.size() < n) { sl.resize(n); sr2.resize(n); ol.resize(n); orr.resize(n); }
            std::fill(ol.begin(), ol.begin() + n, 0.f);
            std::fill(orr.begin(), orr.begin() + n, 0.f);
            if (t.spread < 1.f) {
                for (int i = 0; i < n; ++i) sl[i] = (t.bufL[i] + t.bufR[i]) * 0.5f;
                t.bin[0].setTarget(az, t.el, t.dist, t.room);
                t.bin[0].process(sl.data(), ol.data(), orr.data(), n, true);
            } else {
                t.bin[0].setTarget(az - t.spread * 0.5f, t.el, t.dist, t.room);
                t.bin[1].setTarget(az + t.spread * 0.5f, t.el, t.dist, t.room);
                t.bin[0].process(t.bufL.data(), ol.data(), orr.data(), n, true);
                t.bin[1].process(t.bufR.data(), ol.data(), orr.data(), n, true);
                for (int i = 0; i < n; ++i) { ol[i] *= 0.7071f; orr[i] *= 0.7071f; }
            }
            float tg[4] = {g, 0, 0, g};
            for (int i = 0; i < n; ++i) {
                float f = (i + 1) / (float)n;
                float gl = t.mat[0] + (tg[0] - t.mat[0]) * f, gr = t.mat[3] + (tg[3] - t.mat[3]) * f;
                t.bufL[i] = ol[i] * gl; t.bufR[i] = orr[i] * gr;
                pl = std::max(pl, std::fabs(t.bufL[i])); pr = std::max(pr, std::fabs(t.bufR[i]));
            }
            for (int k = 0; k < 4; ++k) t.mat[k] = tg[k];
        } else {
            // matriz 2×2: [L→L, L→R, R→L, R→R]
            float tg[4];
            int law = P.panLaw;
            if (t.chanFormat == 1 || (t.chanFormat == 2 && t.stereoPan == 1)) {
                float pL = pan, pR = t.panR;
                if (t.chanFormat == 2) { pL = clampv(pan - t.width, -1.f, 1.f); pR = clampv(pan + t.width, -1.f, 1.f); }
                // cada canal é uma fonte mono posicionada; nas pontas (−1 e +1) o sinal passa intacto
                int lw = law == 0 ? 1 : law;
                float a, b, c, d2;
                panGains(pL, lw, a, b);
                panGains(pR, lw, c, d2);
                tg[0] = a * g; tg[1] = b * g; tg[2] = c * g; tg[3] = d2 * g;
            } else {
                float gl, gr;
                panGains(pan, law, gl, gr);
                tg[0] = gl * g; tg[1] = 0; tg[2] = 0; tg[3] = gr * g;
            }
            for (int i = 0; i < n; ++i) {
                float f = (i + 1) / (float)n;
                float m0 = t.mat[0] + (tg[0] - t.mat[0]) * f, m1 = t.mat[1] + (tg[1] - t.mat[1]) * f;
                float m2 = t.mat[2] + (tg[2] - t.mat[2]) * f, m3 = t.mat[3] + (tg[3] - t.mat[3]) * f;
                float l = t.bufL[i], r = t.bufR[i];
                t.bufL[i] = l * m0 + r * m2;
                t.bufR[i] = l * m1 + r * m3;
                pl = std::max(pl, std::fabs(t.bufL[i])); pr = std::max(pr, std::fabs(t.bufR[i]));
            }
            for (int k = 0; k < 4; ++k) t.mat[k] = tg[k];
        }
        t.lastGL = t.mat[0]; t.lastGR = t.mat[3];
        if ((int)t.scL.size() >= n) { std::copy(t.bufL.begin(), t.bufL.begin() + n, t.scL.begin()); std::copy(t.bufR.begin(), t.bufR.begin() + n, t.scR.begin()); }
        if (pl > t.peakL.load()) t.peakL = pl;
        if (pr > t.peakR.load()) t.peakR = pr;
    };

    for (auto& tp : P.tracks) {
        Track& t = *tp;
        if (t.isBus() || t.isStack()) continue;
        float* L = t.bufL.data();
        float* R = t.bufR.data();
        std::fill(L, L + n, 0.f);
        std::fill(R, R + n, 0.f);
        applyAutomation(t);
        // grade ao vivo: lançamentos quantizados
        if (!offline) {
            int qc = t.queuedCell.load();
            if (qc != -1) {
                if (!playing) {
                    t.playingCell = qc == -2 ? -1 : qc;
                    t.cellStartBeat = b0;
                    t.cellPendingBeat = -1;
                    t.queuedCell = -1;
                } else {
                    if (t.cellPendingBeat < 0) {
                        int bar, num, den;
                        double inBar;
                        P.beatToBar(b0, bar, inBar, num, den);
                        double target = b0;
                        if (t.playingCell.load() >= 0 || qc >= 0) {
                            if (P.liveQuant == 2) target = inBar < 1e-6 ? b0 : P.barToBeat(bar + 1);
                            else if (P.liveQuant == 1) { double bl = 4.0 / den; target = std::ceil(b0 / bl - 1e-9) * bl; }
                        }
                        t.cellPendingBeat = target;
                    }
                    if (b1 > t.cellPendingBeat - 1e-9) {
                        t.playingCell = qc == -2 ? -1 : qc;
                        t.cellStartBeat = t.cellPendingBeat;
                        t.cellPendingBeat = -1;
                        t.queuedCell = -1;
                        if (t.inst) t.inst->allNotesOff();
                    }
                }
            }
        }
        Region* cellR = offline ? nullptr : t.cell(t.playingCell.load());
        if (t.type == TrackType::Instrument && t.inst) {
            d->sched.clear();
            if (!offline)
                for (const LiveEvent& e : d->liveLocal) {
                    if (e.track != t.id) continue;
                    float v = e.type == 3 ? (e.vel - 64) / 64.f * 2.f : e.vel / 127.f;
                    d->sched.push_back({0, e.type, e.note, v});
                }
            if (playing && cellR && cellR->midi) {
                double len = std::max(0.25, cellR->length);
                double s0 = std::max(b0, t.cellStartBeat);
                for (double k = std::floor((s0 - t.cellStartBeat) / len);; k += 1) {
                    double base = t.cellStartBeat + k * len;
                    if (base >= b1) break;
                    for (const Note& no : cellR->notes) {
                        if (no.start < 0 || no.start >= len) continue;
                        double ns = base + no.start, ne = base + std::min(no.start + no.length, len);
                        if (ns >= s0 && ns < b1) d->sched.push_back({(int)((ns - b0) / bpf), (uint8_t)1, no.pitch, no.vel});
                        if (ne >= s0 && ne < b1) d->sched.push_back({(int)((ne - b0) / bpf), (uint8_t)0, no.pitch, 0.f});
                    }
                }
            } else if (playing && !cellR) {
                for (const Region& r : t.regions) {
                    if (r.muted || !r.midi) continue;
                    double rs = r.start, re = r.start + r.length;
                    if (re < b0 || rs >= b1) continue;
                    for (const Note& no : r.notes) {
                        if (no.start < 0 || no.start >= r.length) continue;
                        double ns = rs + no.start, ne = rs + std::min(no.start + no.length, r.length);
                        if (ns >= b0 && ns < b1) d->sched.push_back({(int)((ns - b0) / bpf), (uint8_t)1, no.pitch, no.vel});
                        if (ne >= b0 && ne < b1) d->sched.push_back({(int)((ne - b0) / bpf), (uint8_t)0, no.pitch, 0.f});
                    }
                }
            }
            std::stable_sort(d->sched.begin(), d->sched.end(), [](const MidiEv& a, const MidiEv& b) {
                return a.off != b.off ? a.off < b.off : (a.type == 0) > (b.type == 0);
            });
            for (auto& mf : t.midifx)
                if (mf && !mf->bypass) mf->process(d->sched, n, ctx);
            if (t.inst->sidechain >= 0 && t.inst->usesSidechain()) {
                Track* s = P.findTrack(t.inst->sidechain);
                if (s && s != &t && (int)s->scL.size() >= n) t.inst->setSidechainInput(s->scL.data(), s->scR.data(), n);
                else t.inst->setSidechainInput(nullptr, nullptr, n);
            }
            int cur = 0;
            for (const MidiEv& e : d->sched) {
                int off = clampv(e.off, 0, n - 1);
                if (off > cur) { t.inst->render(L + cur, R + cur, off - cur); cur = off; }
                switch (e.type) {
                    case 0: t.inst->noteOff(e.note); break;
                    case 1: t.inst->noteOn(e.note, e.vel); break;
                    case 2: t.inst->sustain(e.vel >= 0.5f); break;
                    case 3: t.inst->pitchBend(e.vel); break;
                    default: t.inst->allNotesOff();
                }
            }
            if (cur < n) t.inst->render(L + cur, R + cur, n - cur);
            // bloqueio de DC (passa-altas de 5 Hz, inaudível), como o capacitor de saída de um instrumento real
            const float rc = 1.f - (float)(TWO_PI * 5.0 / sr_);
            for (int i = 0; i < n; ++i) {
                float yl = L[i] - t.dcX[0] + rc * t.dcY[0]; t.dcX[0] = L[i]; t.dcY[0] = yl; L[i] = yl;
                float yr = R[i] - t.dcX[1] + rc * t.dcY[1]; t.dcX[1] = R[i]; t.dcY[1] = yr; R[i] = yr;
            }
        } else if (t.type == TrackType::Audio) {
            if (playing && cellR && !cellR->midi && playSample(*cellR)) {
                double s0 = std::max(b0, t.cellStartBeat);
                int i0 = clampv((int)std::ceil((s0 - b0) / std::max(1e-12, bpf)), 0, n);
                addCellAudio(*cellR, *playSample(*cellR), L, R, i0, n, b0, bpf, t.cellStartBeat, curBpm);
            } else if (playing && !cellR) {
                for (const Region& r : t.regions) {
                    const Sample* smp = playSample(r);
                    if (r.muted || r.midi || !smp) continue;
                    double rs = r.start, re = r.start + r.length;
                    if (re <= b0 || rs >= b1) continue;
                    int i0 = std::max(0, (int)std::ceil((rs - b0) / bpf));
                    int i1 = std::min(n, (int)std::ceil((re - b0) / bpf));
                    double rsSec = P.beatToSec(rs);
                    double inReg = secB0 - rsSec;
                    addRegionAudio(r, *smp, L, R, i0, i1, inReg + r.offsetSec, inReg, P.beatToSec(re) - rsSec, sr_);
                }
            }
            if (in && !offline && t.monitor) {
                for (int i = 0; i < n; ++i) {
                    float l = in[i * 2], r = in[i * 2 + 1];
                    if (t.inputChannel == 0) r = l;
                    else if (t.inputChannel == 1) l = r;
                    L[i] += l; R[i] += r;
                }
            }
        }
        Track* stack = t.parent >= 0 ? P.findTrack(t.parent) : nullptr;
        if (stack && !stack->isStack()) stack = nullptr;
        bool soloed = t.solo || (stack && stack->solo);
        bool muted = soloOv >= 0 ? (t.id != soloOv && !(stack && stack->id == soloOv)) : (t.mute || (anySolo && !soloed));
        finishTrack(t, muted);
        for (const Send& s : t.sends) {
            if (s.bus < 0 || s.level <= 0) continue;
            Track* b = P.findTrack(s.bus);
            if (!b || !b->isBus()) continue;
            for (int i = 0; i < n; ++i) { b->bufL[i] += L[i] * s.level; b->bufR[i] += R[i] * s.level; }
        }
        if (stack) {   // trilha dentro de uma pilha: soma no canal da pilha
            for (int i = 0; i < n; ++i) { stack->bufL[i] += L[i]; stack->bufR[i] += R[i]; }
            continue;
        }
        if (pdcOn && latBuses > 0) t.pdcOut.process(L, R, n, latBuses);
        for (int i = 0; i < n; ++i) { M.bufL[i] += L[i]; M.bufR[i] += R[i]; }
    }
    // pilhas de somatória: processadas como um canal (efeitos, volume, envios) e enviadas à saída
    for (auto& tp : P.tracks) {
        Track& t = *tp;
        if (!t.isStack()) continue;
        bool muted = soloOv >= 0 ? false : t.mute;
        finishTrack(t, muted);
        for (const Send& sd : t.sends) {
            if (sd.bus < 0 || sd.level <= 0) continue;
            Track* b = P.findTrack(sd.bus);
            if (!b || !b->isBus()) continue;
            for (int i = 0; i < n; ++i) { b->bufL[i] += t.bufL[i] * sd.level; b->bufR[i] += t.bufR[i] * sd.level; }
        }
        for (int i = 0; i < n; ++i) { M.bufL[i] += t.bufL[i]; M.bufR[i] += t.bufR[i]; }
    }
    for (auto& tp : P.tracks) {
        Track& t = *tp;
        if (!t.isBus()) continue;
        bool muted = soloOv >= 0 ? false : t.mute;
        finishTrack(t, muted);
        for (int i = 0; i < n; ++i) { M.bufL[i] += t.bufL[i]; M.bufR[i] += t.bufR[i]; }
    }
    applyAutomation(M);
    finishTrack(M, M.mute);
    for (int i = 0; i < n; ++i) {
        out[i * 2] = M.bufL[i];
        out[i * 2 + 1] = M.bufR[i];
    }
    if (!offline) {
        d->liveLocal.clear();
        if (masterTap.load()) d->tapRing.push(out, (size_t)n * 2);
        // monitoração (só na escuta, nunca na exportação)
        int mm = monitorMode.load();
        if (mm != 0) {
            thread_local std::vector<float> ml, mr;
            if ((int)ml.size() < n) { ml.resize(n); mr.resize(n); }
            for (int i = 0; i < n; ++i) { ml[i] = out[i * 2]; mr[i] = out[i * 2 + 1]; }
            switch (mm) {
                case 1: for (int i = 0; i < n; ++i) ml[i] = mr[i] = (ml[i] + mr[i]) * 0.5f; break;
                case 2: for (int i = 0; i < n; ++i) mr[i] = ml[i]; break;
                case 3: for (int i = 0; i < n; ++i) ml[i] = mr[i]; break;
                case 4: for (int i = 0; i < n; ++i) std::swap(ml[i], mr[i]); break;
                case 5: for (int i = 0; i < n; ++i) { float s = (ml[i] - mr[i]) * 0.5f; ml[i] = mr[i] = s; } break;
                case 6: d->monCross.process(ml.data(), mr.data(), n); break;
                case 7: d->monSpk.process(ml.data(), mr.data(), n); break;
                default: break;
            }
            for (int i = 0; i < n; ++i) { out[i * 2] = ml[i]; out[i * 2 + 1] = mr[i]; }
        }
    }

    if (!offline) {
        for (int i = 0; i < n; ++i) {
            out[i * 2] = clampv(out[i * 2], -1.f, 1.f);
            out[i * 2 + 1] = clampv(out[i * 2 + 1], -1.f, 1.f);
        }
        // metrônomo (sempre durante a contagem)
        bool countIn = rec && b0 < recStart_;
        if (playing && (metronome || countIn)) {
            for (int i = 0; i < n; ++i) {
                double b = b0 + i * bpf, bn = b + bpf;
                int bar, num, den;
                double inBar;
                P.beatToBar(b, bar, inBar, num, den);
                double beatLen = 4.0 / den;
                double kb = b - inBar + std::ceil(inBar / beatLen - 1e-9) * beatLen;
                if (kb >= b && kb < bn) {
                    int bar2, n2, d2;
                    double in2;
                    P.beatToBar(kb + 1e-7, bar2, in2, n2, d2);
                    d->clickFreq = in2 < 1e-4 ? 1600 : 1000;
                    d->clickEnv = 1;
                    d->clickPhase = 0;
                }
                if (d->clickEnv > 1e-3) {
                    float s = (float)(std::sin(TWO_PI * d->clickPhase) * d->clickEnv) * metroVol.load() * 0.5f;
                    d->clickPhase += d->clickFreq / sr_;
                    d->clickEnv *= std::exp(-1.0 / (0.012 * sr_));
                    out[i * 2] += s; out[i * 2 + 1] += s;
                }
            }
        }
        // pré-escuta
        {
            std::unique_lock<std::mutex> lk(d->prevMtx, std::try_to_lock);
            if (lk.owns_lock()) {
                if (d->prevNew) { d->prev = std::move(d->prevNew); d->prevPos = 0; }
                if (d->prevStop) { d->prev.reset(); d->prevStop = false; }
            }
        }
        if (d->prev) {
            const Sample& s = *d->prev;
            double ratio = s.sampleRate / sr_;
            for (int i = 0; i < n; ++i) {
                size_t k = (size_t)d->prevPos;
                if (k + 1 >= s.frames) { d->prev.reset(); break; }
                out[i * 2] += s.data[k * 2] * 0.8f;
                out[i * 2 + 1] += s.data[k * 2 + 1] * 0.8f;
                d->prevPos += ratio;
            }
        }
        // entrada: medidor, afinador e gravação
        if (in) {
            float pk = 0;
            size_t w = d->tunerW.load(), tn = d->tunerRing.size();
            for (int i = 0; i < n; ++i) {
                float m = (in[i * 2] + in[i * 2 + 1]) * 0.5f;
                pk = std::max(pk, std::max(std::fabs(in[i * 2]), std::fabs(in[i * 2 + 1])));
                d->tunerRing[w] = m;
                if (++w >= tn) w = 0;
            }
            d->tunerW = w;
            if (pk > inPeak.load()) inPeak = pk;
        }
        if (rec && playing && (recActive_ || b1 > recStart_)) {
            int i0 = recActive_ || b0 >= recStart_ ? 0 : clampv((int)std::ceil((recStart_ - b0) / bpf), 0, n);
            recActive_ = true;
            static float zeros[MAX_CHUNK * 2] = {};
            if (i0 < n) d->recRing.push(in ? in + i0 * 2 : zeros, (size_t)(n - i0) * 2);
        }
    }

    if (playing) {
        double np = b1;
        if (P.loopOn && P.loopEnd > P.loopStart + 0.01 && np >= P.loopEnd - 1e-9 && b0 < P.loopEnd) {
            np = P.loopStart + (np - P.loopEnd);
            allNotesOff();
            if (rec && recActive_) ++recPass_;
        }
        pos_ = np;
    }
}

bool Engine::render(double startBeat, double endBeat, double tailSec, std::vector<float>& out, int soloTrack) {
    std::lock_guard<std::mutex> lk(mtx);
    if (!project || endBeat <= startBeat) return false;
    bool wasPlaying = playing_, wasRec = recording_;
    double oldPos = pos_;
    bool oldLoop = project->loopOn;
    project->loopOn = false;
    allNotesOff();
    for (auto& t : project->tracks) {
        for (auto& e : t->fx) if (e) e->reset();
        if (t->inst) t->inst->prepare(sr_);
    }
    for (auto& e : project->master->fx) if (e) e->reset();
    d->soloOverride = soloTrack;
    playing_ = true;
    recording_ = false;
    pos_ = startBeat;
    double totalSec = project->beatToSec(endBeat) - project->beatToSec(startBeat) + tailSec;
    size_t frames = (size_t)(totalSec * sr_);
    out.assign(frames * 2, 0.f);
    size_t done = 0;
    bool stopped = false;
    while (done < frames) {
        int n = (int)std::min<size_t>(MAX_CHUNK, frames - done);
        if (!stopped && pos_ >= endBeat) {   // após o fim: libera as notas e deixa a cauda soar
            allNotesOff();
            playing_ = false;
            stopped = true;
        }
        processChunk(out.data() + done * 2, nullptr, n, true);
        done += n;
    }
    d->soloOverride = -1;
    project->loopOn = oldLoop;
    playing_ = wasPlaying;
    recording_ = wasRec;
    pos_ = oldPos;
    allNotesOff();
    return true;
}

}  // namespace sn
