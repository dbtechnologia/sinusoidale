// Sinusoïdale — arpejador, gerador de acordes, forçar escala e processador de velocidade
#include "midifx.h"
#include <map>

namespace sn {

const std::vector<std::string>& scaleNames() {
    static std::vector<std::string> n = {"Maior", "Menor natural", "Menor harmônica", "Menor melódica", "Dórico", "Frígio",
                                         "Lídio", "Mixolídio", "Pentatônica maior", "Pentatônica menor", "Blues", "Cromática"};
    return n;
}

const std::vector<int>& scaleIntervals(int s) {
    static std::vector<std::vector<int>> t = {
        {0, 2, 4, 5, 7, 9, 11}, {0, 2, 3, 5, 7, 8, 10}, {0, 2, 3, 5, 7, 8, 11}, {0, 2, 3, 5, 7, 9, 11},
        {0, 2, 3, 5, 7, 9, 10}, {0, 1, 3, 5, 7, 8, 10}, {0, 2, 4, 6, 7, 9, 11}, {0, 2, 4, 5, 7, 9, 10},
        {0, 2, 4, 7, 9}, {0, 3, 5, 7, 10}, {0, 3, 5, 6, 7, 10}, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}};
    return t[clampv(s, 0, (int)t.size() - 1)];
}

int snapToScale(int note, int root, int scale, int mode) {
    const auto& iv = scaleIntervals(scale);
    auto in = [&](int n) {
        int d = ((n - root) % 12 + 12) % 12;
        return std::find(iv.begin(), iv.end(), d) != iv.end();
    };
    if (in(note)) return note;
    for (int k = 1; k < 12; ++k) {
        if (mode != 2 && in(note + k)) return clampv(note + k, 0, 127);
        if (mode != 1 && in(note - k)) return clampv(note - k, 0, 127);
    }
    return note;
}

static ParamInfo P(const char* n, float mn, float mx, float d, const char* u = "", int f = PF_NONE, std::vector<std::string> ch = {}) {
    ParamInfo p;
    p.name = n; p.min = mn; p.max = mx; p.def = d; p.unit = u; p.flags = f; p.choices = std::move(ch);
    if (!p.choices.empty()) { p.min = 0; p.max = (float)p.choices.size() - 1; p.flags |= PF_INT; }
    return p;
}

static void sortEvs(std::vector<MidiEv>& v) {
    std::stable_sort(v.begin(), v.end(), [](const MidiEv& a, const MidiEv& b) { return a.off < b.off; });
}

// ===========================================================================
class Arpeggiator : public MidiEffect {
public:
    Arpeggiator() { initDefaults(); }
    std::string typeId() const override { return "arp"; }
    std::string name() const override { return "Arpejador"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            P("Direção", 0, 5, 0, "", PF_INT, {"Sobe", "Desce", "Sobe e desce", "Aleatória", "Como tocado", "Acorde repetido"}),
            P("Divisão", 0, 5, 2, "", PF_INT, {"1/4", "1/8", "1/16", "1/32", "1/8 terc.", "1/16 terc."}),
            P("Oitavas", 1, 4, 1, "", PF_INT), P("Duração da nota", 0.05f, 1.f, 0.6f, "", PF_NONE),
            P("Trava (latch)", 0, 1, 0, "", PF_TOGGLE), P("Swing", 0, 1, 0), P("Acento a cada", 0, 8, 4, "", PF_INT)};
        return ps;
    }
    void reset() override { held_.clear(); order_.clear(); flushOff_ = true; step_ = 0; }
    void process(std::vector<MidiEv>& evs, int n, const ProcessContext& ctx) override {
        static const double divs[] = {1.0, 0.5, 0.25, 0.125, 1.0 / 3, 1.0 / 6};
        double div = divs[clampv((int)p[1], 0, 5)];
        double bpf = ctx.bpm / 60.0 / ctx.sampleRate;
        double b0 = ctx.playing ? ctx.beat : freeBeat_;
        double b1 = b0 + n * bpf;
        if (!ctx.playing) freeBeat_ = b1;
        bool latch = p[4] > 0.5f;
        std::vector<MidiEv> out;
        // entrada
        for (auto& e : evs) {
            if (e.type == 1) {
                if (latch && physical_ == 0) { held_.clear(); order_.clear(); }
                ++physical_;
                if (std::find(order_.begin(), order_.end(), e.note) == order_.end()) { order_.push_back(e.note); vel_[e.note] = e.vel; }
            } else if (e.type == 0) {
                physical_ = std::max(0, physical_ - 1);
                if (!latch) order_.erase(std::remove(order_.begin(), order_.end(), e.note), order_.end());
            } else if (e.type == 4) {
                order_.clear(); physical_ = 0;
                out.push_back(e);
            } else out.push_back(e);
        }
        // nota em curso que deve terminar dentro do bloco
        auto emitOff = [&](double beat) {
            if (curNote_ < 0) return;
            for (int nn : curNotes_) out.push_back({clampv((int)((beat - b0) / bpf), 0, n - 1), 0, nn, 0});
            curNotes_.clear();
            curNote_ = -1;
        };
        if (curNote_ >= 0 && (curOffBeat_ < b1 || order_.empty() || curOffBeat_ < b0)) emitOff(std::max(b0, std::min(curOffBeat_, b1)));
        if (order_.empty()) { step_ = 0; evs.swap(out); sortEvs(evs); return; }
        // passos que caem neste bloco
        double first = std::ceil(b0 / div - 1e-9) * div;
        for (double sb = first; sb < b1; sb += div) {
            long idx = (long)std::llround(sb / div);
            double t = sb;
            if (idx % 2 == 1) t += p[5] * div * 0.33;   // swing nos passos ímpares
            if (t >= b1) continue;
            if (curNote_ >= 0) emitOff(t);
            std::vector<int> seq = sequence();
            if (seq.empty()) break;
            int mode = (int)p[0];
            int off = clampv((int)((t - b0) / bpf), 0, n - 1);
            int accentEvery = (int)p[6];
            float accent = (accentEvery > 0 && step_ % accentEvery == 0) ? 1.15f : 1.f;
            if (mode == 5) {
                for (int nn : order_) { out.push_back({off, 1, nn, clampv(vel_[nn] * accent, 0.05f, 1.f)}); curNotes_.push_back(nn); }
                curNote_ = order_.front();
            } else {
                int nn;
                if (mode == 3) nn = seq[rng_.range(0, (int)seq.size() - 1)];
                else nn = seq[step_ % seq.size()];
                float v = 0.8f;
                for (int b = nn; b >= 0; b -= 12) {
                    auto it = vel_.find(b);
                    if (it != vel_.end()) { v = it->second; break; }
                }
                out.push_back({off, 1, nn, clampv(v * accent, 0.05f, 1.f)});
                curNotes_.push_back(nn);
                curNote_ = nn;
            }
            ++step_;
            curOffBeat_ = t + div * p[3];
            if (curOffBeat_ < b1) emitOff(curOffBeat_);
        }
        evs.swap(out);
        sortEvs(evs);
    }

private:
    std::vector<int> sequence() {
        std::vector<int> base = order_;
        int mode = (int)p[0];
        if (mode != 4) std::sort(base.begin(), base.end());
        int oct = clampv((int)p[2], 1, 4);
        std::vector<int> up;
        for (int o = 0; o < oct; ++o) for (int nn : base) if (nn + 12 * o <= 127) up.push_back(nn + 12 * o);
        if (mode == 1) std::reverse(up.begin(), up.end());
        if (mode == 2 && up.size() > 2) for (int k = (int)up.size() - 2; k > 0; --k) up.push_back(up[k]);
        return up;
    }
    std::vector<int> held_, order_, curNotes_;
    std::map<int, float> vel_;
    int physical_ = 0, curNote_ = -1;
    long step_ = 0;
    double curOffBeat_ = 0, freeBeat_ = 0;
    bool flushOff_ = false;
    Rng rng_{99};
};

// ===========================================================================
class ChordTrigger : public MidiEffect {
public:
    ChordTrigger() { initDefaults(); }
    std::string typeId() const override { return "chord"; }
    std::string name() const override { return "Gerador de Acordes"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            P("Tipo", 0, 9, 0, "", PF_INT,
              {"Diatônico (tonalidade do projeto)", "Maior", "Menor", "Sétima", "Sétima maior", "Menor com sétima", "Sus4", "Quinta (power)",
               "Oitavas", "Diatônico com sétima"}),
            P("Inversão", 0, 3, 0, "", PF_INT), P("Dedilhado", 0, 80, 0, "ms"), P("Abrir voicing", 0, 1, 0, "", PF_TOGGLE)};
        return ps;
    }
    void process(std::vector<MidiEv>& evs, int n, const ProcessContext& ctx) override {
        std::vector<MidiEv> out;
        int strum = (int)(p[2] * 0.001 * ctx.sampleRate);
        for (auto& e : evs) {
            if (e.type == 1) {
                std::vector<int> notes = build(e.note, ctx);
                map_[e.note] = notes;
                for (size_t k = 0; k < notes.size(); ++k) {
                    int off = e.off + (int)k * strum;
                    if (off >= n) { pending_.push_back({off - n, 1, notes[k], e.vel}); continue; }
                    out.push_back({off, 1, notes[k], e.vel * (k == 0 ? 1.f : 0.9f)});
                }
            } else if (e.type == 0) {
                auto it = map_.find(e.note);
                if (it != map_.end()) { for (int nn : it->second) out.push_back({e.off, 0, nn, 0}); map_.erase(it); }
                else out.push_back(e);
            } else out.push_back(e);
        }
        // notas dedilhadas que transbordaram do bloco anterior
        std::vector<MidiEv> keep;
        for (auto& pe : pendingPrev_) out.push_back(pe);
        for (auto& pe : pending_) {
            if (pe.off >= n) { pe.off -= n; keep.push_back(pe); }
            else out.push_back(pe);
        }
        pendingPrev_.clear();
        pending_ = keep;
        evs.swap(out);
        sortEvs(evs);
    }

private:
    std::vector<int> build(int root, const ProcessContext& ctx) {
        int type = (int)p[0];
        std::vector<int> iv;
        if (type == 0 || type == 9) {
            int scale = ctx.keyMinor ? 1 : 0;
            const auto& sc = scaleIntervals(scale);
            int r = snapToScale(root, ctx.keyRoot, scale, 0);
            int deg = 0, d = ((r - ctx.keyRoot) % 12 + 12) % 12;
            for (size_t k = 0; k < sc.size(); ++k) if (sc[k] == d) deg = (int)k;
            int base = r - d;
            auto tone = [&](int step) {
                int s = deg + step;
                return base + sc[s % 7] + 12 * (s / 7);
            };
            iv = {0, tone(2) - r, tone(4) - r};
            if (type == 9) iv.push_back(tone(6) - r);
            root = r;
        } else {
            static const std::vector<std::vector<int>> t = {{}, {0, 4, 7}, {0, 3, 7}, {0, 4, 7, 10}, {0, 4, 7, 11}, {0, 3, 7, 10}, {0, 5, 7}, {0, 7, 12}, {0, 12, 24}};
            iv = t[type];
        }
        std::vector<int> notes;
        for (int i : iv) notes.push_back(root + i);
        int inv = clampv((int)p[1], 0, (int)notes.size() - 1);
        for (int k = 0; k < inv; ++k) { notes.push_back(notes.front() + 12); notes.erase(notes.begin()); }
        if (p[3] > 0.5f && notes.size() >= 3) notes[1] += 12;
        for (auto& nn : notes) nn = clampv(nn, 0, 127);
        return notes;
    }
    std::map<int, std::vector<int>> map_;
    std::vector<MidiEv> pending_, pendingPrev_;
};

// ===========================================================================
class ScaleQuantizer : public MidiEffect {
public:
    ScaleQuantizer() { initDefaults(); }
    std::string typeId() const override { return "scale"; }
    std::string name() const override { return "Forçar Escala"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<std::string> roots = {"Do projeto", "Dó", "Dó#", "Ré", "Mib", "Mi", "Fá", "Fá#", "Sol", "Láb", "Lá", "Sib", "Si"};
        static std::vector<std::string> scales;
        if (scales.empty()) { scales.push_back("Do projeto (maior/menor)"); for (auto& s : scaleNames()) scales.push_back(s); }
        static std::vector<ParamInfo> ps = {
            P("Tônica", 0, 12, 0, "", PF_INT, roots), P("Escala", 0, (float)scales.size() - 1, 0, "", PF_INT, scales),
            P("Ajuste", 0, 2, 0, "", PF_INT, {"Nota mais próxima", "Para cima", "Para baixo"}),
            P("Transpor", -24, 24, 0, "st", PF_INT)};
        return ps;
    }
    void process(std::vector<MidiEv>& evs, int, const ProcessContext& ctx) override {
        int root = p[0] < 0.5f ? ctx.keyRoot : (int)p[0] - 1;
        int scale = p[1] < 0.5f ? (ctx.keyMinor ? 1 : 0) : (int)p[1] - 1;
        for (auto& e : evs) {
            if (e.type == 1) {
                int m = clampv(snapToScale(e.note + (int)p[3], root, scale, (int)p[2]), 0, 127);
                map_[e.note] = m;
                e.note = m;
            } else if (e.type == 0) {
                auto it = map_.find(e.note);
                if (it != map_.end()) { e.note = it->second; map_.erase(it); }
            }
        }
    }

private:
    std::map<int, int> map_;
};

// ===========================================================================
class VelocityProcessor : public MidiEffect {
public:
    VelocityProcessor() { initDefaults(); }
    std::string typeId() const override { return "velocity"; }
    std::string name() const override { return "Velocidade e Humanização"; }
    const std::vector<ParamInfo>& params() const override {
        static std::vector<ParamInfo> ps = {
            P("Escala", 0, 200, 100, "%"), P("Deslocamento", -64, 64, 0, "", PF_INT), P("Mínima", 1, 127, 1, "", PF_INT),
            P("Máxima", 1, 127, 127, "", PF_INT), P("Aleatoriedade", 0, 40, 0, "", PF_INT),
            P("Velocidade fixa", 0, 1, 0, "", PF_TOGGLE), P("Valor fixo", 1, 127, 100, "", PF_INT)};
        return ps;
    }
    void process(std::vector<MidiEv>& evs, int, const ProcessContext&) override {
        for (auto& e : evs) {
            if (e.type != 1) continue;
            float v = e.vel * 127.f;
            if (p[5] > 0.5f) v = p[6];
            else v = v * p[0] / 100.f + p[1];
            if (p[4] > 0) v += rng_.bi() * p[4];
            v = clampv(v, p[2], std::max(p[2], p[3]));
            e.vel = v / 127.f;
        }
    }

private:
    Rng rng_{4242};
};

std::vector<MidiFxDesc> builtinMidiEffects() {
    return {{"arp", "Arpejador"}, {"chord", "Gerador de Acordes"}, {"scale", "Forçar Escala"}, {"velocity", "Velocidade e Humanização"}};
}

std::unique_ptr<MidiEffect> createMidiEffect(const std::string& id) {
    if (id == "arp") return std::unique_ptr<MidiEffect>(new Arpeggiator);
    if (id == "chord") return std::unique_ptr<MidiEffect>(new ChordTrigger);
    if (id == "scale") return std::unique_ptr<MidiEffect>(new ScaleQuantizer);
    if (id == "velocity") return std::unique_ptr<MidiEffect>(new VelocityProcessor);
    return nullptr;
}

}  // namespace sn
