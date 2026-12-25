#include <map>
// Sinusoïdale — modelo de projeto e serialização (JSON)
#include "project.h"
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include "nlohmann/json.hpp"
#include "soundbank.h"

namespace sn {
using json = nlohmann::json;
namespace fs = std::filesystem;

Project::Project() {
    master = std::make_unique<Track>();
    master->id = 0;
    master->name = "Saída principal";
    master->type = TrackType::Master;
}

Track* Project::findTrack(int id) {
    if (id == 0) return master.get();
    for (auto& t : tracks) if (t->id == id) return t.get();
    return nullptr;
}

Region* Project::findRegion(int id, Track** owner) {
    if (id <= 0) return nullptr;
    for (auto& t : tracks) {
        for (auto& r : t->regions)
            if (r.id == id) { if (owner) *owner = t.get(); return &r; }
        for (auto& r : t->cells)
            if (r.id == id) { if (owner) *owner = t.get(); return &r; }
    }
    return nullptr;
}

double Project::endBeat() const {
    double e = 0;
    for (auto& t : tracks) for (auto& r : t->regions) e = std::max(e, r.start + r.length);
    return e;
}

double Project::tempoAt(double beat) const {
    double t = bpm;
    for (auto& p : tempoMap) { if (p.beat <= beat + 1e-9) t = p.bpm; else break; }
    return t;
}

double Project::nextTempoChange(double beat) const {
    for (auto& p : tempoMap) if (p.beat > beat + 1e-9) return p.beat;
    return 1e18;
}

double Project::beatToSec(double beat) const {
    if (beat <= 0 || tempoMap.empty()) return beat * 60.0 / bpm;
    double sec = 0, pos = 0, cur = bpm;
    for (auto& p : tempoMap) {
        if (p.beat >= beat) break;
        sec += (p.beat - pos) * 60.0 / cur;
        pos = p.beat;
        cur = p.bpm;
    }
    return sec + (beat - pos) * 60.0 / cur;
}

double Project::secToBeat(double secIn) const {
    if (secIn <= 0 || tempoMap.empty()) return secIn * bpm / 60.0;
    double sec = 0, pos = 0, cur = bpm;
    for (auto& p : tempoMap) {
        double segSec = (p.beat - pos) * 60.0 / cur;
        if (sec + segSec >= secIn) break;
        sec += segSec;
        pos = p.beat;
        cur = p.bpm;
    }
    return pos + (secIn - sec) * cur / 60.0;
}

void Project::sigAtBar(int bar, int& num, int& den) const {
    num = tsNum; den = tsDen;
    for (auto& s : sigChanges) { if (s.bar <= bar) { num = s.num; den = s.den; } else break; }
}

double Project::barToBeat(int bar) const {
    double beat = 0;
    int b = 0, num = tsNum, den = tsDen;
    for (auto& s : sigChanges) {
        if (s.bar >= bar) break;
        beat += (s.bar - b) * num * 4.0 / den;
        b = s.bar; num = s.num; den = s.den;
    }
    return beat + (bar - b) * num * 4.0 / den;
}

void Project::beatToBar(double beat, int& bar, double& inBar, int& num, int& den) const {
    double pos = 0;
    int b = 0;
    num = tsNum; den = tsDen;
    for (auto& s : sigChanges) {
        double segBeats = (s.bar - b) * num * 4.0 / den;
        if (pos + segBeats > beat) break;
        pos += segBeats;
        b = s.bar; num = s.num; den = s.den;
    }
    double bl = num * 4.0 / den;
    if (beat < pos) { bar = (int)std::floor(beat / bl); inBar = beat - bar * bl; return; }
    int k = (int)std::floor((beat - pos) / bl + 1e-9);
    bar = b + k;
    inBar = beat - pos - k * bl;
}

double Project::barLengthAt(double beat) const {
    int bar, num, den;
    double in;
    beatToBar(beat, bar, in, num, den);
    return num * 4.0 / den;
}

std::string Project::projectDir() const {
    if (!path.empty()) return fs::path(path).parent_path().string();
    const char* home = std::getenv("HOME");
    return std::string(home ? home : "/tmp") + "/Sinusoidale";
}

std::string Project::audioDir() const {
    std::string d = projectDir() + "/Audio";
    std::error_code ec;
    fs::create_directories(d, ec);
    return d;
}

std::unique_ptr<Track> makeTrack(Project& p, TrackType type, const std::string& instId) {
    auto t = std::make_unique<Track>();
    t->id = p.newId();
    t->type = type;
    int n = 1;
    for (auto& x : p.tracks) if (x->type == type) ++n;
    switch (type) {
        case TrackType::Audio: t->name = "Áudio " + std::to_string(n); break;
        case TrackType::Bus: t->name = "Bus " + std::to_string(n); break;
        case TrackType::Stack: t->name = "Pilha " + std::to_string(n); break;
        default: {
            t->instId = instId.empty() ? "synth" : instId;
            t->inst = createInstrument(t->instId);
            if (!t->inst) { t->instId = "synth"; t->inst = createInstrument("synth"); }
            if (t->instId == "drums") t->name = "Bateria " + std::to_string(n);
            else if (t->instId == "sampler") t->name = "Sampler " + std::to_string(n);
            else if (t->instId == "synth") t->name = "Sintetizador " + std::to_string(n);
            else {
                static const std::map<std::string, std::string> nm = {{"organ", "Órgão"}, {"epiano", "Piano Elétrico"}, {"wavetable", "Tabelas de Onda"},
                    {"modeled", "Modelagem Física"}, {"vocoder", "Vocoder"}, {"bank", "Banco de Timbres"}, {"padkit", "Pads"}};
                auto it = nm.find(t->instId);
                t->name = (it != nm.end() ? it->second : t->inst->name()) + " " + std::to_string(n);
            }
        }
    }
    t->color = (t->id * 5 + 3) % 12;
    return t;
}

void prepareTrack(Track& t, double sr, int maxBlock) {
    t.bufL.assign(maxBlock, 0.f);
    t.bufR.assign(maxBlock, 0.f);
    t.scL.assign(maxBlock, 0.f);
    t.scR.assign(maxBlock, 0.f);
    if (t.inst) t.inst->prepare(sr);
    for (auto& e : t.fx) if (e) {
        e->prepare(sr, maxBlock); e->reset();
        if (e->twin) { e->twin->prepare(sr, maxBlock); e->twin->reset(); }
    }
    for (auto& b : t.bin) b.prepare(sr);
}

void prepareProject(Project& p, double sr, int maxBlock) {
    for (auto& t : p.tracks) prepareTrack(*t, sr, maxBlock);
    prepareTrack(*p.master, sr, maxBlock);
}

float evalAutomation(const std::vector<AutoPoint>& pts, double beat, float def) {
    if (pts.empty()) return def;
    if (beat <= pts.front().beat) return pts.front().value;
    if (beat >= pts.back().beat) return pts.back().value;
    auto it = std::upper_bound(pts.begin(), pts.end(), beat, [](double b, const AutoPoint& a) { return b < a.beat; });
    const AutoPoint& b = *it;
    const AutoPoint& a = *(it - 1);
    double t = (beat - a.beat) / std::max(1e-9, b.beat - a.beat);
    return (float)(a.value + (b.value - a.value) * t);
}

AutoLane* Track::lane(const std::string& target, bool create) {
    for (auto& l : lanes) if (l.target == target) return &l;
    if (!create) return nullptr;
    lanes.push_back(AutoLane{target, {}, false});
    return &lanes.back();
}

static bool parseFx(const std::string& t, int& slot, int& param) {
    return sscanf(t.c_str(), "fx:%d:%d", &slot, &param) == 2;
}

LaneInfo laneInfo(Track& t, const std::string& target) {
    LaneInfo li;
    int a = 0, b = 0;
    if (target == "vol") { li = {"Volume", -60, 6, t.volDb, false, true}; }
    else if (target == "pan") { li = {t.chanFormat == 1 ? "Pan esquerdo" : (t.chanFormat == 3 ? "Rotação (±90°)" : "Pan"), -1, 1, t.pan, false, true}; }
    else if (target == "panR") { li = {"Pan direito", -1, 1, t.panR, false, true}; }
    else if (target == "width") { li = {"Largura estéreo", 0, 1, t.width, false, true}; }
    else if (target == "az") { li = {"Azimute (3D)", -180, 180, t.az, false, true}; }
    else if (target == "el") { li = {"Elevação (3D)", -45, 90, t.el, false, true}; }
    else if (target == "dist") { li = {"Distância (3D)", 0.2f, 20, t.dist, true, true}; }
    else if (target == "spread") { li = {"Abertura (3D)", 0, 180, t.spread, false, true}; }
    else if (sscanf(target.c_str(), "send:%d", &a) == 1 && a >= 0 && a < 4) {
        li = {"Envio " + std::to_string(a + 1), 0, 1, t.sends[a].level, false, true};
    } else if (parseFx(target, a, b)) {
        if (a >= 0 && a < (int)t.fx.size() && t.fx[a] && b >= 0 && b < (int)t.fx[a]->params().size()) {
            const ParamInfo& pi = t.fx[a]->params()[b];
            li = {t.fx[a]->name() + " › " + pi.name, pi.min, pi.max, t.fx[a]->p[b], (pi.flags & PF_LOG) != 0, true};
        }
    } else if (sscanf(target.c_str(), "inst:%d", &a) == 1) {
        if (t.inst && a >= 0 && a < (int)t.inst->params().size()) {
            const ParamInfo& pi = t.inst->params()[a];
            std::string g = pi.group.empty() ? "" : pi.group + " ";
            li = {t.inst->name() + " › " + g + pi.name, pi.min, pi.max, t.inst->p[a], (pi.flags & PF_LOG) != 0, true};
        }
    }
    return li;
}

float* laneValuePtr(Track& t, const std::string& target) {
    int a = 0, b = 0;
    if (target == "vol") return &t.volDb;
    if (target == "pan") return &t.pan;
    if (target == "panR") return &t.panR;
    if (target == "width") return &t.width;
    if (target == "az") return &t.az;
    if (target == "el") return &t.el;
    if (target == "dist") return &t.dist;
    if (target == "spread") return &t.spread;
    if (sscanf(target.c_str(), "send:%d", &a) == 1) return (a >= 0 && a < 4) ? &t.sends[a].level : nullptr;
    if (parseFx(target, a, b)) {
        if (a >= 0 && a < (int)t.fx.size() && t.fx[a] && b >= 0 && b < (int)t.fx[a]->p.size()) return &t.fx[a]->p[b];
        return nullptr;
    }
    if (sscanf(target.c_str(), "inst:%d", &a) == 1) return (t.inst && a >= 0 && a < (int)t.inst->p.size()) ? &t.inst->p[a] : nullptr;
    return nullptr;
}

void fxSlotRemoved(Track& t, int slot) {
    std::vector<AutoLane> keep;
    for (auto& l : t.lanes) {
        int a, b;
        if (parseFx(l.target, a, b)) {
            if (a == slot) continue;
            if (a > slot) l.target = "fx:" + std::to_string(a - 1) + ":" + std::to_string(b);
        }
        keep.push_back(l);
    }
    t.lanes = keep;
    t.autoLane = clampv(t.autoLane, 0, std::max(0, (int)t.lanes.size() - 1));
}

void fxSlotsSwapped(Track& t, int x, int y) {
    for (auto& l : t.lanes) {
        int a, b;
        if (!parseFx(l.target, a, b)) continue;
        if (a == x) l.target = "fx:" + std::to_string(y) + ":" + std::to_string(b);
        else if (a == y) l.target = "fx:" + std::to_string(x) + ":" + std::to_string(b);
    }
}

void recordAutomation(Track& t, const std::string& target, double beat, float value) {
    AutoLane* l = t.lane(target, true);
    auto& v = l->pts;
    // substitui os pontos próximos (escrita contínua sem acumular milhares de pontos)
    v.erase(std::remove_if(v.begin(), v.end(), [&](const AutoPoint& p) { return std::fabs(p.beat - beat) < 0.06; }), v.end());
    auto it = std::upper_bound(v.begin(), v.end(), beat, [](double b, const AutoPoint& a) { return b < a.beat; });
    v.insert(it, AutoPoint{beat, value});
}

double regionTimeRatio(const Region& r, double bpm) {
    double ratio = r.stretch;
    if (r.followTempo && r.sourceBpm > 1) ratio *= r.sourceBpm / bpm;
    return ratio;
}

bool hasPitchEdits(const Region& r) {
    for (auto& p : r.pitchNotes) if (std::fabs(p.shift) > 1e-3) return true;
    return false;
}

std::string regionRenderKey(const Region& r, double bpm) {
    double ratio = regionTimeRatio(r, bpm);
    bool pe = hasPitchEdits(r);
    if (std::fabs(ratio - 1.0) < 1e-4 && std::fabs(r.transpose) < 1e-3 && !pe) return "";
    // assinatura das edições de afinação e do comp
    uint32_t h = 2166136261u;
    auto mix = [&](double v) { int64_t q = (int64_t)std::llround(v * 1000); for (int i = 0; i < 8; ++i) { h ^= (uint8_t)(q >> (8 * i)); h *= 16777619u; } };
    for (auto& p : r.pitchNotes) { mix(p.start); mix(p.end); mix(p.shift); }
    for (auto& c : r.comp) { mix(c.start); mix(c.end); mix(c.take); }
    char b[600];
    snprintf(b, sizeof b, "%s|%.5f|%.3f|%08x|%s", r.samplePath.c_str(), ratio, r.transpose, h, r.sample ? r.sample->path.c_str() : "");
    return b;
}

void buildComp(Region& r) {
    if (r.takes.empty()) return;
    int act = clampv(r.activeTake, 0, (int)r.takes.size() - 1);
    if (r.comp.empty()) { r.sample = r.takes[act].sample; r.samplePath = r.takes[act].samplePath; return; }
    size_t frames = 0;
    int sr = 48000;
    for (auto& t : r.takes) if (t.sample) { frames = std::max(frames, t.sample->frames); sr = t.sample->sampleRate; }
    std::vector<int> assign(frames, act);
    for (auto& c : r.comp) {
        size_t a = (size_t)std::max(0.0, c.start * sr), b = std::min(frames, (size_t)std::max(0.0, c.end * sr));
        for (size_t i = a; i < b; ++i) assign[i] = clampv(c.take, 0, (int)r.takes.size() - 1);
    }
    auto at = [&](int take, size_t i, int ch) -> float {
        const auto& s = r.takes[take].sample;
        return (s && i < s->frames) ? s->data[i * 2 + ch] : 0.f;
    };
    std::vector<float> out(frames * 2);
    for (size_t i = 0; i < frames; ++i) { out[i * 2] = at(assign[i], i, 0); out[i * 2 + 1] = at(assign[i], i, 1); }
    // transições suaves (6 ms) em cada troca de take
    long h = (long)(0.006 * sr);
    for (size_t i = 1; i < frames; ++i) {
        if (assign[i] == assign[i - 1]) continue;
        int A = assign[i - 1], B = assign[i];
        for (long k = -h; k < h; ++k) {
            long j = (long)i + k;
            if (j < 0 || (size_t)j >= frames) continue;
            float m = (float)(k + h) / (2 * h);
            for (int ch = 0; ch < 2; ++ch) out[j * 2 + ch] = at(A, j, ch) * (1 - m) + at(B, j, ch) * m;
        }
    }
    auto s = std::make_shared<Sample>();
    s->path = "comp:" + r.takes[0].samplePath + ":" + std::to_string(r.comp.size());
    s->sampleRate = sr;
    s->data = std::move(out);
    s->frames = frames;
    s->buildPeaks();
    r.sample = s;
    r.samplePath = r.takes[act].samplePath;
}

void regenerateRegion(Region& r, const Project& p, std::string* err) {
    if (r.gen == 1) r.notes = generateDrums(r.dp, r.length, p.tsNum, p.tsDen);
    else if (r.gen == 2) {
        std::string e;
        auto n = generateSession(r.sp, r.length, &e);
        if (e.empty()) r.notes = std::move(n);
        if (err) *err = e;
    }
}

// ---------------------------------------------------------------------------
static json effectToJson(const Effect& e) {
    json j{{"type", e.typeId()}, {"bypass", e.bypass}, {"params", e.p}};
    if (!e.tag.empty()) j["tag"] = e.tag;
    return j;
}

static std::string relPath(const std::string& file, const std::string& base) {
    if (file.empty() || base.empty()) return file;
    std::error_code ec;
    fs::path rel = fs::relative(file, base, ec);
    if (ec || rel.empty() || rel.string().rfind("..", 0) == 0) return file;
    return rel.string();
}

static std::string absPath(const std::string& file, const std::string& base) {
    if (file.empty() || fs::path(file).is_absolute() || base.empty()) return file;
    return (fs::path(base) / file).lexically_normal().string();
}

static json regionToJson(const Region& r, const std::string& base) {
    json jr{{"id", r.id}, {"name", r.name}, {"start", r.start}, {"length", r.length}, {"midi", r.midi},
            {"muted", r.muted}, {"color", r.color}, {"gain", r.gainDb}, {"gen", r.gen}};
    if (r.midi) {
        json ns = json::array();
        for (auto& n : r.notes) ns.push_back({n.start, n.length, n.pitch, n.vel});
        jr["notes"] = ns;
    } else {
        jr["sample"] = relPath(r.samplePath, base);
        jr["offset"] = r.offsetSec; jr["fadeIn"] = r.fadeIn; jr["fadeOut"] = r.fadeOut;
        jr["stretch"] = r.stretch; jr["transpose"] = r.transpose; jr["followTempo"] = r.followTempo; jr["sourceBpm"] = r.sourceBpm;
        if (!r.takes.empty()) {
            json tk = json::array();
            for (auto& x : r.takes) tk.push_back(relPath(x.samplePath, base));
            jr["takes"] = tk;
            jr["activeTake"] = r.activeTake;
        }
    }
    if (r.gen == 1) {
        const auto& d = r.dp;
        jr["drummer"] = {{"genre", d.genre}, {"complexity", d.complexity}, {"loudness", d.loudness},
                         {"fills", d.fills}, {"swing", d.swing}, {"seed", d.seed}, {"kick", d.kick},
                         {"snare", d.snare}, {"hats", d.hats}, {"cymbals", d.cymbals}, {"toms", d.toms},
                         {"perc", d.perc}, {"ride", d.ride}};
    } else if (r.gen == 2) {
        const auto& s = r.sp;
        jr["session"] = {{"chords", s.chords}, {"style", s.style}, {"beatsPerChord", s.beatsPerChord},
                         {"octave", s.octave}, {"complexity", s.complexity}, {"intensity", s.intensity},
                         {"seed", s.seed}};
    }
    return jr;
}

static json trackToJson(const Track& t, const std::string& base) {
    json j;
    j["id"] = t.id; j["name"] = t.name; j["type"] = (int)t.type; j["color"] = t.color;
    j["fmt"] = t.chanFormat; j["spMode"] = t.stereoPan; j["panR"] = t.panR; j["width"] = t.width;
    j["az"] = t.az; j["el"] = t.el; j["dist"] = t.dist; j["spread"] = t.spread; j["room"] = t.room;
    j["vol"] = t.volDb; j["pan"] = t.pan; j["mute"] = t.mute; j["solo"] = t.solo; j["arm"] = t.arm;
    j["monitor"] = t.monitor; j["input"] = t.inputChannel; j["height"] = t.height;
    j["autoMode"] = t.autoMode;
    j["parent"] = t.parent; j["collapsed"] = t.collapsed; j["showAuto"] = t.showAuto; j["autoLane"] = t.autoLane;
    if (t.inst) {
        json ji{{"type", t.instId}, {"params", t.inst->p}, {"preset", t.inst->presetIndex}};
        if (t.inst->sidechain >= 0) ji["sc"] = t.inst->sidechain;
        if (auto b = bankGet(t.inst.get())) ji["file"] = relPath(b->path, base);
        if (t.inst->sampleSlots() > 0) {
            json sl = json::array();
            for (int i = 0; i < t.inst->sampleSlots(); ++i) {
                auto s = t.inst->slotSample(i);
                sl.push_back(s ? relPath(s->path, base) : std::string());
            }
            ji["samples"] = sl;
        }
        j["instrument"] = ji;
    }
    json fx = json::array();
    for (auto& e : t.fx) if (e) {
        json je = effectToJson(*e);
        if (!e->filePath().empty()) je["file"] = relPath(e->filePath(), base);
        if (e->sidechain >= 0) je["sc"] = e->sidechain;
        if (e->chanMode) je["cm"] = e->chanMode;
        if (e->chanMode == 2 && !e->linkDual && e->twin) { je["link"] = false; je["twin"] = e->twin->p; }
        fx.push_back(je);
    }
    j["fx"] = fx;
    json mfx = json::array();
    for (auto& e : t.midifx) if (e) mfx.push_back(json{{"type", e->typeId()}, {"bypass", e->bypass}, {"params", e->p}});
    j["midifx"] = mfx;
    json sends = json::array();
    for (auto& s : t.sends) sends.push_back({{"bus", s.bus}, {"level", s.level}});
    j["sends"] = sends;
    auto pts = [](const std::vector<AutoPoint>& v) {
        json a = json::array();
        for (auto& p : v) a.push_back({p.beat, p.value});
        return a;
    };
    json lanes = json::array();
    for (auto& l : t.lanes) lanes.push_back({{"target", l.target}, {"points", pts(l.pts)}});
    j["lanes"] = lanes;
    json regs = json::array();
    for (auto& r : t.regions) regs.push_back(regionToJson(r, base));
    j["regions"] = regs;
    json cells = json::array();
    for (auto& r : t.cells) cells.push_back(r.id ? regionToJson(r, base) : json());
    j["cells"] = cells;
    return j;
}

std::string serializeProject(const Project& p) {
    std::string base = p.path.empty() ? "" : p.projectDir();
    json j;
    j["format"] = "sinusoidale-project";
    j["version"] = 1;
    j["name"] = p.name; j["panLaw"] = p.panLaw; j["bpm"] = p.bpm; j["tsNum"] = p.tsNum; j["tsDen"] = p.tsDen;
    j["keyRoot"] = p.keyRoot; j["keyMinor"] = p.keyMinor;
    j["loopOn"] = p.loopOn; j["loopStart"] = p.loopStart; j["loopEnd"] = p.loopEnd;
    j["nextId"] = p.nextId;
    j["scenes"] = p.scenes; j["liveQuant"] = p.liveQuant;
    json tm = json::array();
    for (auto& t : p.tempoMap) tm.push_back({t.beat, t.bpm});
    j["tempoMap"] = tm;
    json sc = json::array();
    for (auto& x : p.sigChanges) sc.push_back({x.bar, x.num, x.den});
    j["sigChanges"] = sc;
    json mk = json::array();
    for (auto& m : p.markers) mk.push_back({{"beat", m.beat}, {"name", m.name}});
    j["markers"] = mk;
    json tr = json::array();
    for (auto& t : p.tracks) tr.push_back(trackToJson(*t, base));
    j["tracks"] = tr;
    j["master"] = trackToJson(*p.master, base);
    return j.dump(1);
}

template <class T> static T jget(const json& j, const char* k, T def) {
    auto it = j.find(k);
    if (it == j.end() || it->is_null()) return def;
    try { return it->get<T>(); } catch (...) { return def; }
}

static Region regionFromJson(const json& jr, const std::string& base) {
    Region r;
    r.id = jget(jr, "id", 0); r.name = jget<std::string>(jr, "name", "");
    r.start = jget(jr, "start", 0.0); r.length = jget(jr, "length", 4.0);
    r.midi = jget(jr, "midi", true); r.muted = jget(jr, "muted", false);
    r.color = jget(jr, "color", -1); r.gainDb = jget(jr, "gain", 0.f); r.gen = jget(jr, "gen", 0);
    if (r.midi) {
        if (jr.contains("notes"))
            for (const auto& n : jr["notes"])
                if (n.is_array() && n.size() >= 4) {
                    Note x;
                    x.start = n[0].get<double>(); x.length = n[1].get<double>();
                    x.pitch = n[2].get<int>(); x.vel = n[3].get<float>();
                    r.notes.push_back(x);
                }
    } else {
        r.samplePath = absPath(jget<std::string>(jr, "sample", ""), base);
        r.offsetSec = jget(jr, "offset", 0.0);
        r.fadeIn = jget(jr, "fadeIn", 0.005); r.fadeOut = jget(jr, "fadeOut", 0.005);
        r.stretch = jget(jr, "stretch", 1.0); r.transpose = jget(jr, "transpose", 0.f);
        r.followTempo = jget(jr, "followTempo", false); r.sourceBpm = jget(jr, "sourceBpm", 0.0);
        r.sample = loadSample(r.samplePath);
        for (auto& tp : jget<std::vector<std::string>>(jr, "takes", {})) {
            Region::Take tk;
            tk.samplePath = absPath(tp, base);
            tk.sample = loadSample(tk.samplePath);
            r.takes.push_back(tk);
        }
        r.activeTake = jget(jr, "activeTake", r.takes.empty() ? -1 : 0);
        if (jr.contains("comp"))
            for (const auto& c : jr["comp"]) if (c.is_array() && c.size() >= 3) r.comp.push_back({c[0].get<double>(), c[1].get<double>(), c[2].get<int>()});
        if (jr.contains("pitchNotes"))
            for (const auto& p : jr["pitchNotes"])
                if (p.is_array() && p.size() >= 4) r.pitchNotes.push_back({p[0].get<double>(), p[1].get<double>(), p[2].get<float>(), p[3].get<float>()});
        if (!r.comp.empty()) buildComp(r);
    }
    if (jr.contains("drummer")) {
        const json& d = jr["drummer"];
        auto& p = r.dp;
        p.genre = jget(d, "genre", 0); p.complexity = jget(d, "complexity", 0.5f);
        p.loudness = jget(d, "loudness", 0.6f); p.fills = jget(d, "fills", 0.5f);
        p.swing = jget(d, "swing", 0.f); p.seed = jget(d, "seed", 1);
        p.kick = jget(d, "kick", true); p.snare = jget(d, "snare", true); p.hats = jget(d, "hats", true);
        p.cymbals = jget(d, "cymbals", true); p.toms = jget(d, "toms", true);
        p.perc = jget(d, "perc", false); p.ride = jget(d, "ride", false);
    }
    if (jr.contains("session")) {
        const json& s = jr["session"];
        auto& p = r.sp;
        p.chords = jget<std::string>(s, "chords", "C Am F G"); p.style = jget(s, "style", 0);
        p.beatsPerChord = jget(s, "beatsPerChord", 4.0); p.octave = jget(s, "octave", 0);
        p.complexity = jget(s, "complexity", 0.5f); p.intensity = jget(s, "intensity", 0.6f);
        p.seed = jget(s, "seed", 1);
    }
    return r;
}

static void trackFromJson(const json& j, Track& t, const std::string& base) {
    t.id = jget(j, "id", 0);
    t.name = jget<std::string>(j, "name", "Trilha");
    t.type = (TrackType)jget(j, "type", 0);
    t.color = jget(j, "color", 0);
    t.volDb = jget(j, "vol", 0.f); t.pan = jget(j, "pan", 0.f);
    t.chanFormat = clampv(jget(j, "fmt", 2), 0, 3); t.stereoPan = jget(j, "spMode", 0);
    t.panR = jget(j, "panR", 1.f); t.width = jget(j, "width", 1.f);
    t.az = jget(j, "az", 0.f); t.el = jget(j, "el", 0.f); t.dist = jget(j, "dist", 1.5f);
    t.spread = jget(j, "spread", 60.f); t.room = jget(j, "room", 0.3f);
    t.mute = jget(j, "mute", false); t.solo = jget(j, "solo", false); t.arm = jget(j, "arm", false);
    t.monitor = jget(j, "monitor", false); t.inputChannel = jget(j, "input", 2); t.height = jget(j, "height", 64.f);
    t.autoMode = jget(j, "autoMode", jget(j, "autoRead", true) ? 1 : 0);
    t.parent = jget(j, "parent", -1); t.collapsed = jget(j, "collapsed", false); t.showAuto = jget(j, "showAuto", false); t.autoLane = jget(j, "autoLane", 0);
    if (j.contains("instrument")) {
        const json& ji = j["instrument"];
        t.instId = jget<std::string>(ji, "type", "synth");
        t.inst = createInstrument(t.instId);
        if (t.inst) {
            auto ps = jget<std::vector<float>>(ji, "params", {});
            for (size_t i = 0; i < ps.size() && i < t.inst->p.size(); ++i) t.inst->p[i] = ps[i];
            t.inst->presetIndex = jget(ji, "preset", -1);
            t.inst->sidechain = jget(ji, "sc", -1);
            std::string sp = absPath(jget<std::string>(ji, "sample", ""), base);
            if (!sp.empty()) samplerSetSample(t.inst.get(), loadSample(sp));
            std::string bf = absPath(jget<std::string>(ji, "file", ""), base);
            if (!bf.empty()) bankSet(t.inst.get(), loadSoundBank(bf));
            auto sl = jget<std::vector<std::string>>(ji, "samples", {});
            for (size_t i = 0; i < sl.size() && (int)i < t.inst->sampleSlots(); ++i)
                if (!sl[i].empty()) t.inst->setSlotSample((int)i, loadSample(absPath(sl[i], base)));
        }
    }
    if (j.contains("fx"))
        for (const auto& je : j["fx"]) {
            auto e = createEffect(jget<std::string>(je, "type", ""));
            if (!e) continue;
            e->bypass = jget(je, "bypass", false);
            e->tag = jget<std::string>(je, "tag", "");
            auto ps = jget<std::vector<float>>(je, "params", {});
            for (size_t i = 0; i < ps.size() && i < e->p.size(); ++i) e->p[i] = ps[i];
            e->sidechain = jget(je, "sc", -1);
            e->chanMode = jget(je, "cm", 0);
            e->linkDual = jget(je, "link", true);
            if (e->chanMode == 2) {
                e->twin = createEffect(e->typeId());
                if (e->twin) {
                    e->twin->p = e->p;
                    if (je.contains("twin")) { auto tp = je["twin"].get<std::vector<float>>(); for (size_t i = 0; i < tp.size() && i < e->twin->p.size(); ++i) e->twin->p[i] = tp[i]; }
                }
            }
            std::string ef = absPath(jget<std::string>(je, "file", ""), base);
            if (!ef.empty() && e->acceptsFile()) {
                float keepType = e->p.empty() ? 0 : e->p[0];
                e->loadFile(ef);
                if (!e->p.empty()) e->p[0] = keepType;
            }
            t.fx.push_back(std::move(e));
        }
    if (j.contains("midifx"))
        for (const auto& je : j["midifx"]) {
            auto e = createMidiEffect(jget<std::string>(je, "type", ""));
            if (!e) continue;
            e->bypass = jget(je, "bypass", false);
            auto ps = jget<std::vector<float>>(je, "params", {});
            for (size_t i = 0; i < ps.size() && i < e->p.size(); ++i) e->p[i] = ps[i];
            t.midifx.push_back(std::move(e));
        }
    if (j.contains("sends")) {
        int k = 0;
        for (const auto& s : j["sends"]) {
            if (k >= 4) break;
            t.sends[k].bus = jget(s, "bus", -1);
            t.sends[k].level = jget(s, "level", 0.f);
            ++k;
        }
    }
    auto pts = [](const json& arr, std::vector<AutoPoint>& v) {
        for (const auto& a : arr)
            if (a.is_array() && a.size() >= 2) v.push_back({a[0].get<double>(), a[1].get<float>()});
    };
    if (j.contains("lanes"))
        for (const auto& jl : j["lanes"]) {
            AutoLane l;
            l.target = jget<std::string>(jl, "target", "vol");
            if (jl.contains("points")) pts(jl["points"], l.pts);
            t.lanes.push_back(l);
        }
    // formato antigo (1.0)
    if (j.contains("autoVol") && !j["autoVol"].empty()) { AutoLane l; l.target = "vol"; pts(j["autoVol"], l.pts); t.lanes.push_back(l); }
    if (j.contains("autoPan") && !j["autoPan"].empty()) { AutoLane l; l.target = "pan"; pts(j["autoPan"], l.pts); t.lanes.push_back(l); }
    if (j.contains("regions"))
        for (const auto& jr : j["regions"]) t.regions.push_back(regionFromJson(jr, base));
    if (j.contains("cells"))
        for (const auto& jr : j["cells"]) t.cells.push_back(jr.is_null() ? Region() : regionFromJson(jr, base));
}

bool deserializeProject(const std::string& text, Project& p, std::string& err) {
    json j;
    try {
        j = json::parse(text);
    } catch (const std::exception& e) {
        err = std::string("Arquivo de projeto inválido: ") + e.what();
        return false;
    }
    if (jget<std::string>(j, "format", "") != "sinusoidale-project") {
        err = "Este arquivo não é um projeto do Sinusoïdale.";
        return false;
    }
    std::string base = p.path.empty() ? "" : p.projectDir();
    p.name = jget<std::string>(j, "name", "Sem título");
    p.bpm = clampv(jget(j, "bpm", 120.0), 20.0, 400.0);
    p.panLaw = clampv(jget(j, "panLaw", 0), 0, 4);
    p.tsNum = clampv(jget(j, "tsNum", 4), 1, 32); p.tsDen = jget(j, "tsDen", 4);
    if (p.tsDen != 2 && p.tsDen != 4 && p.tsDen != 8 && p.tsDen != 16) p.tsDen = 4;
    p.keyRoot = jget(j, "keyRoot", 0); p.keyMinor = jget(j, "keyMinor", false);
    p.loopOn = jget(j, "loopOn", false); p.loopStart = jget(j, "loopStart", 0.0); p.loopEnd = jget(j, "loopEnd", 16.0);
    p.nextId = jget(j, "nextId", 1);
    p.scenes = clampv(jget(j, "scenes", 8), 1, 64); p.liveQuant = jget(j, "liveQuant", 2);
    p.tempoMap.clear();
    if (j.contains("tempoMap"))
        for (const auto& t : j["tempoMap"])
            if (t.is_array() && t.size() >= 2) p.tempoMap.push_back({t[0].get<double>(), clampv(t[1].get<double>(), 20.0, 400.0)});
    std::sort(p.tempoMap.begin(), p.tempoMap.end(), [](const TempoPoint& a, const TempoPoint& b) { return a.beat < b.beat; });
    p.sigChanges.clear();
    if (j.contains("sigChanges"))
        for (const auto& x : j["sigChanges"])
            if (x.is_array() && x.size() >= 3) p.sigChanges.push_back({x[0].get<int>(), clampv(x[1].get<int>(), 1, 32), x[2].get<int>()});
    std::sort(p.sigChanges.begin(), p.sigChanges.end(), [](const SigChange& a, const SigChange& b) { return a.bar < b.bar; });
    p.markers.clear();
    if (j.contains("markers"))
        for (const auto& m : j["markers"]) p.markers.push_back({jget(m, "beat", 0.0), jget<std::string>(m, "name", "")});
    p.tracks.clear();
    if (j.contains("tracks"))
        for (const auto& jt : j["tracks"]) {
            auto t = std::make_unique<Track>();
            trackFromJson(jt, *t, base);
            p.nextId = std::max(p.nextId, t->id + 1);
            for (auto& r : t->regions) p.nextId = std::max(p.nextId, r.id + 1);
            for (auto& r : t->cells) p.nextId = std::max(p.nextId, r.id + 1);
            p.tracks.push_back(std::move(t));
        }
    p.master = std::make_unique<Track>();
    if (j.contains("master")) trackFromJson(j["master"], *p.master, base);
    p.master->id = 0;
    p.master->type = TrackType::Master;
    p.master->name = "Saída principal";
    return true;
}

bool saveProjectFile(const Project& p, const std::string& path, std::string& err) {
    std::ofstream f(path, std::ios::binary);
    if (!f) { err = "Não foi possível gravar " + path; return false; }
    f << serializeProject(p);
    return (bool)f;
}

bool loadProjectFile(const std::string& path, Project& p, std::string& err) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { err = "Não foi possível abrir " + path; return false; }
    std::stringstream ss;
    ss << f.rdbuf();
    p.path = path;
    return deserializeProject(ss.str(), p, err);
}

}  // namespace sn
