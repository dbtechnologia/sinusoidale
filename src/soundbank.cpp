// Sinusoïdale — leitura de SoundFont 2 / SFZ e o instrumento "Tocador de Bancos"
#include "soundbank.h"
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include "instruments.h"

namespace sn {
namespace fs = std::filesystem;

static std::string lowerStr(std::string s) {
    for (auto& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

bool isSoundBankFile(const std::string& p) {
    std::string e = lowerStr(fs::path(p).extension().string());
    return e == ".sf2" || e == ".sfz";
}

// ===========================================================================
// SFZ
static int sfzNote(const std::string& v) {
    if (v.empty()) return -1;
    if (std::isdigit((unsigned char)v[0]) || v[0] == '-') return std::atoi(v.c_str());
    static const int base[] = {9, 11, 0, 2, 4, 5, 7};
    char c = (char)std::tolower((unsigned char)v[0]);
    if (c < 'a' || c > 'g') return -1;
    int n = base[c - 'a'];
    size_t i = 1;
    while (i < v.size() && (v[i] == '#' || v[i] == 'b')) { n += v[i] == '#' ? 1 : -1; ++i; }
    int oct = std::atoi(v.c_str() + i);
    return clampv((oct + 1) * 12 + n, 0, 127);
}

static void applySfzOpcode(BankZone& z, std::string& sample, const std::string& k, const std::string& v) {
    float f = (float)std::atof(v.c_str());
    if (k == "sample") sample = v;
    else if (k == "lokey") z.loKey = sfzNote(v);
    else if (k == "hikey") z.hiKey = sfzNote(v);
    else if (k == "key") { z.loKey = z.hiKey = z.rootKey = sfzNote(v); }
    else if (k == "pitch_keycenter") z.rootKey = sfzNote(v);
    else if (k == "lovel") z.loVel = (int)f;
    else if (k == "hivel") z.hiVel = (int)f;
    else if (k == "tune") z.tune += f;
    else if (k == "transpose") z.tune += f * 100;
    else if (k == "pitch_keytrack") z.keytrack = f;
    else if (k == "volume") z.gainDb += f;
    else if (k == "amplitude") z.gainDb += linToDb(f / 100.f);
    else if (k == "pan") z.pan = clampv(f / 100.f, -1.f, 1.f);
    else if (k == "loop_mode" || k == "loopmode") {
        z.loopMode = v == "loop_continuous" ? 1 : v == "loop_sustain" ? 2 : v == "one_shot" ? 3 : 0;
    } else if (k == "loop_start" || k == "loopstart") z.loopStart = (size_t)f;
    else if (k == "loop_end" || k == "loopend") z.loopEnd = (size_t)f;
    else if (k == "offset") z.offset = (size_t)f;
    else if (k == "end") z.end = (size_t)f;
    else if (k == "ampeg_attack") z.attack = std::max(0.0005f, f);
    else if (k == "ampeg_hold") z.hold = f;
    else if (k == "ampeg_decay") z.decay = std::max(0.0005f, f);
    else if (k == "ampeg_sustain") z.sustain = clampv(f / 100.f, 0.f, 1.f);
    else if (k == "ampeg_release") z.release = std::max(0.002f, f);
    else if (k == "amp_veltrack") z.velTrack = clampv(f / 100.f, 0.f, 1.f);
    else if (k == "group") z.group = (int)f;
    else if (k == "off_by") z.offBy = (int)f;
}

static std::shared_ptr<SoundBank> loadSfz(const std::string& path, std::string* err) {
    std::ifstream in(path);
    if (!in) { if (err) *err = "Não foi possível abrir " + path; return nullptr; }
    std::stringstream ss;
    ss << in.rdbuf();
    std::string text = ss.str();
    // remove comentários
    std::string clean;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '/' && i + 1 < text.size() && text[i + 1] == '/') { while (i < text.size() && text[i] != '\n') ++i; clean += '\n'; continue; }
        if (text[i] == '/' && i + 1 < text.size() && text[i + 1] == '*') { i += 2; while (i + 1 < text.size() && !(text[i] == '*' && text[i + 1] == '/')) ++i; ++i; continue; }
        clean += text[i] == '\r' ? '\n' : text[i];
    }
    auto bank = std::make_shared<SoundBank>();
    bank->path = path;
    bank->format = "SFZ";
    bank->name = fs::path(path).stem().string();
    BankPreset preset;
    preset.name = bank->name;
    std::string baseDir = fs::path(path).parent_path().string(), defaultPath;
    BankZone global, groupZ, cur;
    std::string gSample, grSample, curSample;
    std::string header;
    bool inRegion = false;
    std::map<std::string, std::shared_ptr<Sample>> cache;
    auto flush = [&]() {
        if (!inRegion) return;
        std::string sp = curSample;
        if (!sp.empty()) {
            for (auto& c : sp) if (c == '\\') c = '/';
            fs::path full = fs::path(baseDir) / (defaultPath + sp);
            std::string key = full.lexically_normal().string();
            auto it = cache.find(key);
            std::shared_ptr<Sample> smp = it != cache.end() ? it->second : loadSample(key);
            cache[key] = smp;
            if (smp) {
                cur.sample = smp;
                if (cur.loopMode != 0 && cur.loopEnd == 0) cur.loopEnd = smp->frames;
                preset.zones.push_back(cur);
            }
        }
        inRegion = false;
    };
    size_t i = 0;
    while (i < clean.size()) {
        if (std::isspace((unsigned char)clean[i])) { ++i; continue; }
        if (clean[i] == '<') {
            size_t e = clean.find('>', i);
            if (e == std::string::npos) break;
            flush();
            header = clean.substr(i + 1, e - i - 1);
            i = e + 1;
            if (header == "group" || header == "master") { groupZ = global; grSample = gSample; }
            else if (header == "global") { global = BankZone(); gSample.clear(); groupZ = global; grSample.clear(); }
            else if (header == "region") { cur = groupZ; curSample = grSample; inRegion = true; }
            continue;
        }
        if (clean[i] == '#') { while (i < clean.size() && clean[i] != '\n') ++i; continue; }
        size_t eq = clean.find('=', i);
        if (eq == std::string::npos) break;
        std::string key = clean.substr(i, eq - i);
        while (!key.empty() && std::isspace((unsigned char)key.back())) key.pop_back();
        size_t vs = eq + 1, ve = vs;
        // o valor vai até o próximo "nome=" ou cabeçalho (nomes de arquivo podem ter espaços)
        while (ve < clean.size() && clean[ve] != '\n' && clean[ve] != '<') {
            if (std::isspace((unsigned char)clean[ve])) {
                size_t nx = ve;
                while (nx < clean.size() && clean[nx] == ' ') ++nx;
                size_t eq2 = clean.find('=', nx), sp2 = clean.find_first_of(" \t\n<", nx);
                if (eq2 != std::string::npos && (sp2 == std::string::npos || eq2 < sp2) && key != "sample") break;
                if (key == "sample" && eq2 != std::string::npos && (sp2 == std::string::npos || eq2 < sp2)) break;
            }
            ++ve;
        }
        std::string val = clean.substr(vs, ve - vs);
        while (!val.empty() && std::isspace((unsigned char)val.back())) val.pop_back();
        i = ve;
        if (header == "control") { if (key == "default_path") { defaultPath = val; for (auto& c : defaultPath) if (c == '\\') c = '/'; } continue; }
        if (header == "global") applySfzOpcode(global, gSample, key, val);
        else if (header == "group" || header == "master") applySfzOpcode(groupZ, grSample, key, val);
        else if (header == "region") applySfzOpcode(cur, curSample, key, val);
    }
    flush();
    if (preset.zones.empty()) { if (err) *err = "Nenhuma região com amostra válida no SFZ."; return nullptr; }
    bank->presets.push_back(std::move(preset));
    return bank;
}

// ===========================================================================
// SoundFont 2
namespace {
struct Rd {
    const uint8_t* p;
    size_t n;
    uint32_t u32(size_t o) const { return o + 4 <= n ? (uint32_t)(p[o] | p[o + 1] << 8 | p[o + 2] << 16 | (uint32_t)p[o + 3] << 24) : 0; }
    uint16_t u16(size_t o) const { return o + 2 <= n ? (uint16_t)(p[o] | p[o + 1] << 8) : 0; }
    int16_t s16(size_t o) const { return (int16_t)u16(o); }
};
struct Gen { uint16_t op; int16_t amount; };
struct ShHdr { std::string name; uint32_t start, end, sloop, eloop, rate; uint8_t pitch; int8_t corr; };
float tc2sec(int tc) { return std::pow(2.f, tc / 1200.f); }
}  // namespace

static std::shared_ptr<SoundBank> loadSf2(const std::string& path, std::string* err) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { if (err) *err = "Não foi possível abrir " + path; return nullptr; }
    std::vector<uint8_t> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    Rd r{d.data(), d.size()};
    if (d.size() < 12 || memcmp(d.data(), "RIFF", 4) || memcmp(d.data() + 8, "sfbk", 4)) { if (err) *err = "Arquivo SF2 inválido."; return nullptr; }
    size_t smplOff = 0, smplLen = 0;
    std::map<std::string, std::pair<size_t, size_t>> pd;   // sub-blocos de pdta
    std::string bankName;
    // percorre os blocos LIST
    size_t pos = 12;
    while (pos + 8 <= d.size()) {
        std::string id((const char*)&d[pos], 4);
        uint32_t len = r.u32(pos + 4);
        if (id == "LIST" && pos + 12 <= d.size()) {
            std::string type((const char*)&d[pos + 8], 4);
            size_t q = pos + 12, end = std::min(d.size(), (size_t)pos + 8 + len);
            while (q + 8 <= end) {
                std::string sid((const char*)&d[q], 4);
                uint32_t sl = r.u32(q + 4);
                if (type == "INFO" && sid == "INAM") bankName.assign((const char*)&d[q + 8], strnlen((const char*)&d[q + 8], sl));
                if (type == "sdta" && sid == "smpl") { smplOff = q + 8; smplLen = sl; }
                if (type == "pdta") pd[sid] = {q + 8, sl};
                q += 8 + sl + (sl & 1);
            }
        }
        pos += 8 + len + (len & 1);
    }
    if (!smplOff || !pd.count("phdr") || !pd.count("shdr")) { if (err) *err = "SF2 sem dados de amostras ou cabeçalhos."; return nullptr; }
    auto bank = std::make_shared<SoundBank>();
    bank->path = path;
    bank->format = "SoundFont 2";
    bank->name = bankName.empty() ? fs::path(path).stem().string() : bankName;
    // cabeçalhos de amostra
    std::vector<ShHdr> sh;
    for (size_t o = pd["shdr"].first; o + 46 <= pd["shdr"].first + pd["shdr"].second; o += 46) {
        ShHdr h;
        h.name.assign((const char*)&d[o], strnlen((const char*)&d[o], 20));
        h.start = r.u32(o + 20); h.end = r.u32(o + 24); h.sloop = r.u32(o + 28); h.eloop = r.u32(o + 32);
        h.rate = r.u32(o + 36); h.pitch = d[o + 40]; h.corr = (int8_t)d[o + 41];
        sh.push_back(h);
    }
    size_t totalSmpl = smplLen / 2;
    std::map<int, std::shared_ptr<Sample>> smpCache;
    auto getSample = [&](int idx) -> std::shared_ptr<Sample> {
        auto it = smpCache.find(idx);
        if (it != smpCache.end()) return it->second;
        if (idx < 0 || idx >= (int)sh.size()) return nullptr;
        const ShHdr& h = sh[idx];
        if (h.end <= h.start || h.end > totalSmpl) return nullptr;
        auto s = std::make_shared<Sample>();
        s->path = path + "#" + h.name;
        s->sampleRate = h.rate ? (int)h.rate : 44100;
        size_t n = h.end - h.start;
        s->data.resize(n * 2);
        for (size_t k = 0; k < n; ++k) {
            float v = r.s16(smplOff + (h.start + k) * 2) / 32768.f;
            s->data[k * 2] = s->data[k * 2 + 1] = v;
        }
        s->frames = n;
        s->buildPeaks();
        smpCache[idx] = s;
        return s;
    };
    auto readGens = [&](const char* bagName, const char* genName, int bagFirst, int bagLast) {
        std::vector<std::vector<Gen>> zones;
        auto& bag = pd[bagName];
        auto& gen = pd[genName];
        for (int b = bagFirst; b < bagLast; ++b) {
            size_t bo = bag.first + b * 4;
            if (bo + 8 > bag.first + bag.second) break;
            int g0 = r.u16(bo), g1 = r.u16(bo + 4);
            std::vector<Gen> gs;
            for (int g = g0; g < g1; ++g) {
                size_t go = gen.first + g * 4;
                if (go + 4 > gen.first + gen.second) break;
                gs.push_back({r.u16(go), r.s16(go + 2)});
            }
            zones.push_back(gs);
        }
        return zones;
    };
    // instrumentos
    struct InstZone { std::vector<Gen> gens; };
    std::vector<std::vector<std::vector<Gen>>> insts;   // por instrumento: zonas (a primeira pode ser global)
    {
        auto& in = pd["inst"];
        int count = (int)(in.second / 22);
        for (int k = 0; k + 1 < count; ++k) {
            int b0 = r.u16(in.first + k * 22 + 20), b1 = r.u16(in.first + (k + 1) * 22 + 20);
            insts.push_back(readGens("ibag", "igen", b0, b1));
        }
    }
    auto& ph = pd["phdr"];
    int pcount = (int)(ph.second / 38);
    for (int k = 0; k + 1 < pcount; ++k) {
        size_t o = ph.first + k * 38;
        BankPreset bp;
        bp.name.assign((const char*)&d[o], strnlen((const char*)&d[o], 20));
        bp.program = r.u16(o + 20);
        bp.bank = r.u16(o + 22);
        int b0 = r.u16(o + 24), b1 = r.u16(ph.first + (k + 1) * 38 + 24);
        auto pzones = readGens("pbag", "pgen", b0, b1);
        std::vector<Gen> pglobal;
        for (size_t zi = 0; zi < pzones.size(); ++zi) {
            auto& pz = pzones[zi];
            int instIdx = -1;
            for (auto& g : pz) if (g.op == 41) instIdx = g.amount;
            if (instIdx < 0) { if (zi == 0) pglobal = pz; continue; }
            if (instIdx >= (int)insts.size()) continue;
            std::vector<Gen> pg = pglobal;
            for (auto& g : pz) pg.push_back(g);
            auto& izones = insts[instIdx];
            std::vector<Gen> iglobal;
            for (size_t ii = 0; ii < izones.size(); ++ii) {
                int sid = -1;
                for (auto& g : izones[ii]) if (g.op == 53) sid = g.amount;
                if (sid < 0) { if (ii == 0) iglobal = izones[ii]; continue; }
                std::map<int, int> ig;
                for (auto& g : iglobal) ig[g.op] = g.amount;
                for (auto& g : izones[ii]) ig[g.op] = g.amount;
                std::map<int, int> pgm;
                for (auto& g : pg) pgm[g.op] = g.amount;
                auto smp = getSample(sid);
                if (!smp) continue;
                const ShHdr& h = sh[sid];
                BankZone z;
                z.sample = smp;
                auto range = [&](std::map<int, int>& m, int op, int& lo, int& hi) {
                    auto it = m.find(op);
                    if (it == m.end()) return;
                    int a = it->second & 0xFF, b = (it->second >> 8) & 0xFF;
                    lo = std::max(lo, a); hi = std::min(hi, b);
                };
                range(ig, 43, z.loKey, z.hiKey); range(pgm, 43, z.loKey, z.hiKey);
                range(ig, 44, z.loVel, z.hiVel); range(pgm, 44, z.loVel, z.hiVel);
                if (z.loKey > z.hiKey || z.loVel > z.hiVel) continue;
                auto get = [&](std::map<int, int>& m, int op, int def) { auto it = m.find(op); return it == m.end() ? def : it->second; };
                int root = get(ig, 58, -1);
                z.rootKey = root >= 0 ? root : h.pitch;
                z.tune = (float)(get(ig, 51, 0) + get(pgm, 51, 0)) * 100 + get(ig, 52, 0) + get(pgm, 52, 0) + h.corr;
                z.keytrack = (float)get(ig, 56, 100);
                z.gainDb = -(get(ig, 48, 0) + get(pgm, 48, 0)) / 10.f * 0.4f;   // centibéis (escala usual ~0,4)
                z.pan = clampv((get(ig, 17, 0) + get(pgm, 17, 0)) / 500.f, -1.f, 1.f);
                int modes = get(ig, 54, 0);
                z.loopMode = modes == 1 ? 1 : (modes == 3 ? 2 : 0);
                long ls = (long)h.sloop - h.start + get(ig, 2, 0) + get(ig, 45, 0) * 32768;
                long le = (long)h.eloop - h.start + get(ig, 3, 0) + get(ig, 50, 0) * 32768;
                z.loopStart = (size_t)std::max(0L, ls);
                z.loopEnd = (size_t)std::max(0L, std::min((long)smp->frames, le));
                if (z.loopEnd <= z.loopStart + 4) z.loopMode = 0;
                z.offset = (size_t)std::max(0, get(ig, 0, 0) + get(ig, 4, 0) * 32768);
                z.attack = tc2sec(get(ig, 34, -12000) + get(pgm, 34, 0));
                z.hold = tc2sec(get(ig, 35, -12000) + get(pgm, 35, 0));
                z.decay = tc2sec(get(ig, 36, -12000) + get(pgm, 36, 0));
                z.sustain = clampv(std::pow(10.f, -(get(ig, 37, 0) + get(pgm, 37, 0)) / 200.f), 0.f, 1.f);
                z.release = std::max(0.005f, tc2sec(get(ig, 38, -12000) + get(pgm, 38, 0)));
                z.group = get(ig, 57, 0);
                z.offBy = z.group;
                bp.zones.push_back(z);
            }
        }
        if (!bp.zones.empty()) bank->presets.push_back(std::move(bp));
    }
    std::sort(bank->presets.begin(), bank->presets.end(), [](const BankPreset& a, const BankPreset& b) {
        return a.bank != b.bank ? a.bank < b.bank : a.program < b.program;
    });
    if (bank->presets.empty()) { if (err) *err = "Nenhum preset utilizável no SF2."; return nullptr; }
    return bank;
}

std::shared_ptr<SoundBank> loadSoundBank(const std::string& path, std::string* err) {
    std::string e = lowerStr(fs::path(path).extension().string());
    if (e == ".sfz") return loadSfz(path, err);
    if (e == ".sf2") return loadSf2(path, err);
    if (err) *err = "Formato de banco não reconhecido (use .sf2 ou .sfz).";
    return nullptr;
}

// ===========================================================================
// Instrumento
namespace {
enum { BK_VOL, BK_TUNE, BK_TRANS, BK_ATT, BK_REL, BK_VELS, BK_CUT, BK_RES, BK_COUNT };

class BankInstrument : public Instrument {
public:
    static constexpr int NV = 96;
    BankInstrument() { initDefaults(); }
    std::string typeId() const override { return "bank"; }
    std::string name() const override { return "Tocador de Bancos (SF2/SFZ)"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = [] {
            auto P = [](const char* g, const char* n, float mn, float mx, float d, const char* u, int f) {
                ParamInfo p; p.group = g; p.name = n; p.min = mn; p.max = mx; p.def = d; p.unit = u; p.flags = f; return p;
            };
            return std::vector<ParamInfo>{
                P("Saída", "Volume", -36, 12, 0, "dB", PF_NONE), P("Afinação", "Afinação fina", -100, 100, 0, "ct", PF_NONE),
                P("Afinação", "Transpor", -24, 24, 0, "st", PF_INT), P("Envelope", "Ataque extra", 0, 2, 0, "s", PF_NONE),
                P("Envelope", "Liberação ×", 0.1f, 4, 1, "", PF_LOG), P("Envelope", "Sensib. velocidade", 0, 1, 1, "", PF_NONE),
                P("Filtro", "Corte", 100, 20000, 20000, "Hz", PF_LOG), P("Filtro", "Ressonância", 0, 0.9f, 0.1f, "", PF_NONE)};
        }();
        return ps;
    }
    std::vector<std::string> presets() const override {
        std::vector<std::string> v;
        if (bank_)
            for (auto& p : bank_->presets) {
                char b[160];
                if (bank_->format == "SFZ") snprintf(b, sizeof b, "%s", p.name.c_str());
                else snprintf(b, sizeof b, "%03d:%03d %s", p.bank, p.program + 1, p.name.c_str());
                v.push_back(b);
            }
        return v;
    }
    void loadPreset(int i) override {
        if (!bank_ || i < 0 || i >= (int)bank_->presets.size()) return;
        presetIndex = i;
        allNotesOff();
    }
    void prepare(double sr) override { sr_ = sr; for (auto& v : voices_) v.active = false; }
    void setBank(std::shared_ptr<SoundBank> b) {
        for (auto& v : voices_) v.active = false;
        bank_ = std::move(b);
        if (presetIndex < 0 || !bank_ || presetIndex >= (int)bank_->presets.size()) presetIndex = 0;
    }
    std::shared_ptr<SoundBank> bank() const { return bank_; }
    void noteOn(int note, float vel) override {
        if (!bank_ || presetIndex < 0 || presetIndex >= (int)bank_->presets.size()) return;
        int n2 = clampv(note + (int)p[BK_TRANS], 0, 127);
        int v127 = clampv((int)std::lround(vel * 127), 1, 127);
        for (const BankZone& z : bank_->presets[presetIndex].zones) {
            if (n2 < z.loKey || n2 > z.hiKey || v127 < z.loVel || v127 > z.hiVel || !z.sample) continue;
            if (z.group) for (auto& v : voices_) if (v.active && v.z->offBy == z.group && v.z->group == z.group && v.note != note) v.choke = true;
            Voice* v = nullptr;
            for (auto& x : voices_) if (!x.active) { v = &x; break; }
            if (!v) { v = &voices_[0]; for (auto& x : voices_) if (x.age < v->age) v = &x; }
            *v = Voice();
            v->active = true; v->note = note; v->z = &z; v->smp = z.sample; v->age = ++age_;
            v->pos = (double)z.offset;
            float vt = z.velTrack * p[BK_VELS];
            v->gain = dbToLin(z.gainDb) * ((1 - vt) + vt * vel * vel);
            v->pitch = n2;
            v->stage = 0;
        }
    }
    void noteOff(int note) override {
        for (auto& v : voices_)
            if (v.active && v.note == note && v.stage < 4 && v.z->loopMode != 3) { if (sus_) v.held = true; else v.stage = 4; }
    }
    void allNotesOff() override { sus_ = false; for (auto& v : voices_) if (v.active) v.stage = 4; }
    void sustain(bool on) override {
        sus_ = on;
        if (!on) for (auto& v : voices_) if (v.held) { v.held = false; v.stage = 4; }
    }
    void pitchBend(float s) override { bend_ = s; }
    void render(float* L, float* R, int n) override {
        float master = dbToLin(p[BK_VOL]) * 0.6f;
        bool filt = p[BK_CUT] < 19900;
        for (auto& v : voices_) {
            if (!v.active || !v.smp) continue;
            const BankZone& z = *v.z;
            const Sample& s = *v.smp;
            double ratio = std::pow(2.0, ((v.pitch - z.rootKey) * z.keytrack + z.tune + p[BK_TUNE] + bend_ * 100) / 1200.0) * s.sampleRate / sr_;
            float a = (float)std::cos((z.pan + 1) * PI / 4) * 1.4142f, b = (float)std::sin((z.pan + 1) * PI / 4) * 1.4142f;
            float attack = z.attack + p[BK_ATT], rel = z.release * p[BK_REL];
            float aInc = (float)(1.0 / std::max(1.0, attack * sr_));
            float dCoef = (float)std::exp(-4.6 / std::max(1.0, z.decay * sr_));
            float rCoef = (float)std::exp(-4.6 / std::max(1.0, rel * sr_));
            if (filt) { v.f[0].set(sr_, p[BK_CUT], p[BK_RES]); v.f[1].set(sr_, p[BK_CUT], p[BK_RES]); }
            size_t endF = z.end && z.end < s.frames ? z.end : s.frames;
            bool looping = (z.loopMode == 1 || (z.loopMode == 2 && v.stage < 4)) && z.loopEnd > z.loopStart + 4;
            for (int i = 0; i < n; ++i) {
                // envelope: 0 ataque, 1 retenção, 2 decaimento, 3 sustentação, 4 liberação
                switch (v.stage) {
                    case 0: v.env += aInc; if (v.env >= 1) { v.env = 1; v.stage = 1; v.t = 0; } break;
                    case 1: v.t += (float)(1.0 / sr_); if (v.t >= z.hold) v.stage = 2; break;
                    case 2: v.env = z.sustain + (v.env - z.sustain) * dCoef; if (std::fabs(v.env - z.sustain) < 1e-4f) v.stage = 3; break;
                    case 3: break;
                    default: v.env *= rCoef; if (v.env < 1e-4f) { v.active = false; } break;
                }
                if (v.choke) { v.env *= 0.995f; if (v.env < 1e-4f) v.active = false; }
                if (!v.active) break;
                if (looping && v.pos >= (double)z.loopEnd) v.pos -= (double)(z.loopEnd - z.loopStart);
                size_t k = (size_t)v.pos;
                if (k + 1 >= endF) { v.active = false; break; }
                float l = hermiteAt(s.data.data(), s.frames, 2, 0, v.pos);
                float r = hermiteAt(s.data.data(), s.frames, 2, 1, v.pos);
                if (filt) { l = v.f[0].proc(l, 0); r = v.f[1].proc(r, 0); }
                float g = v.env * v.gain * master;
                L[i] += l * g * a;
                R[i] += r * g * b;
                v.pos += ratio;
                looping = (z.loopMode == 1 || (z.loopMode == 2 && v.stage < 4)) && z.loopEnd > z.loopStart + 4;
            }
        }
    }

private:
    struct Voice {
        bool active = false, held = false, choke = false;
        int note = 0, pitch = 0, stage = 0;
        uint32_t age = 0;
        double pos = 0;
        float env = 0, gain = 1, t = 0;
        const BankZone* z = nullptr;
        std::shared_ptr<Sample> smp;
        Svf f[2];
    };
    std::shared_ptr<SoundBank> bank_;
    Voice voices_[NV];
    double sr_ = 48000;
    uint32_t age_ = 0;
    bool sus_ = false;
    float bend_ = 0;
};
}  // namespace

std::unique_ptr<Instrument> createBankInstrument() { return std::unique_ptr<Instrument>(new BankInstrument); }

bool bankSet(Instrument* inst, std::shared_ptr<SoundBank> b) {
    auto* bi = dynamic_cast<BankInstrument*>(inst);
    if (!bi) return false;
    bi->setBank(std::move(b));
    return true;
}

std::shared_ptr<SoundBank> bankGet(Instrument* inst) {
    auto* bi = dynamic_cast<BankInstrument*>(inst);
    return bi ? bi->bank() : nullptr;
}

}  // namespace sn
