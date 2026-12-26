// Sinusoïdale — geradores musicais
#include "generators.h"
#include <cstring>
#include <sstream>

namespace sn {

const std::vector<std::string>& drummerGenres() {
    static std::vector<std::string> g = {"Rock", "Pop", "Funk", "Hip-hop", "Eletrônico", "Bossa nova",
                                         "Samba", "Reggae", "Metal", "Balada", "Shuffle / Blues", "Baião"};
    return g;
}

const std::vector<std::string>& sessionStyles() {
    static std::vector<std::string> s = {"Baixo — tônica", "Baixo — groove", "Teclado — acordes em bloco",
                                         "Teclado — comping", "Arpejo ascendente", "Arpejo sobe-desce",
                                         "Pad sustentado", "Violão — batida"};
    return s;
}

namespace {

// Padrões em 16 passos. Legenda: X acento, x normal, g nota-fantasma/opcional, o chimbal aberto, . pausa
struct Groove {
    const char* kick;
    const char* snare;
    const char* hat;      // vazio => automático pela complexidade
    int snareNote;        // 38 caixa ou 37 aro
    int perc;             // nota de percussão extra (0 = nenhuma)
    const char* percPat;
};

const Groove kGrooves[] = {
    /* Rock      */ {"x.....x.x.....g.", "....X..g....X...", "", 38, 0, ""},
    /* Pop       */ {"x.....x.x.......", "....X.......X..g", "", 38, 54, "....x.......x..."},
    /* Funk      */ {"x..x...gx.gx....", "....X..g.g..X..g", "XxxxXxxxXxxxXxxx", 38, 0, ""},
    /* Hip-hop   */ {"x.........x..x..", "....X.......X...", "", 38, 0, ""},
    /* Eletrôn.  */ {"X...X...X...X...", "....X.......X...", "..o...o...o...o.", 39, 70, "xxxxxxxxxxxxxxxx"},
    /* Bossa     */ {"x..x....x..x....", "x..x..x...x..x..", "xxxxxxxxxxxxxxxx", 37, 0, ""},
    /* Samba     */ {"x.....X.x.....X.", "gxgXgxgXgxgXgxgX", "", 38, 70, "xxxxxxxxxxxxxxxx"},
    /* Reggae    */ {"........X.......", "........X.......", "x.x.x.x.x.x.x.x.", 37, 0, ""},
    /* Metal     */ {"xxxxxxxxxxxxxxxx", "....X.......X...", "X...X...X...X...", 38, 0, ""},
    /* Balada    */ {"x.......x.g.....", "....X.......X...", "", 38, 0, ""},
    /* Shuffle   */ {"x.......x.....g.", "....X.......X...", "x.xx.xx.xx.xx.x.", 38, 0, ""},
    /* Baião     */ {"x..x....x..x....", "....x.......X...", "", 38, 54, "x.xxx.xxx.xxx.xx"},
};

void addNote(std::vector<Note>& v, double start, int pitch, float vel, double len = 0.2) {
    Note n;
    n.start = start; n.length = len; n.pitch = pitch; n.vel = clampv(vel, 0.05f, 1.f);
    v.push_back(n);
}

}  // namespace

std::vector<Note> generateDrums(const DrummerParams& p, double lengthBeats, int tsNum, int tsDen) {
    std::vector<Note> out;
    Rng rng((uint32_t)(p.seed * 2654435761u + p.genre * 97 + 1));
    const Groove& g = kGrooves[clampv(p.genre, 0, (int)(sizeof kGrooves / sizeof kGrooves[0]) - 1)];
    double beatsPerBar = tsNum * 4.0 / tsDen;
    int stepsPerBar = std::max(4, (int)std::lround(beatsPerBar * 4));
    int bars = std::max(1, (int)std::ceil(lengthBeats / beatsPerBar - 1e-6));
    float baseVel = 0.35f + p.loudness * 0.6f;
    float cx = p.complexity;
    int fillEvery = p.fills < 0.05f ? 0 : (p.fills < 0.35f ? 8 : (p.fills < 0.7f ? 4 : 2));
    float swing = p.swing;
    if (p.genre == 10) swing = std::max(swing, 0.8f);   // shuffle sempre com balanço
    if (p.genre == 3) swing = std::max(swing, 0.25f);

    auto stepTime = [&](int bar, int step) {
        double t = bar * beatsPerBar + step * 0.25;
        int inBeat = step % 4;
        if (inBeat == 2) t += swing * (1.0 / 6.0);
        else if (inBeat == 1 || inBeat == 3) t += swing * (1.0 / 12.0);
        return t;
    };
    auto hum = [&](float v) { return v + rng.bi() * 0.05f; };

    for (int bar = 0; bar < bars; ++bar) {
        bool fillBar = fillEvery > 0 && ((bar + 1) % fillEvery == 0) && bar > 0;
        int fillSteps = fillBar ? (cx > 0.6f ? 8 : 4) : 0;
        if (fillSteps > stepsPerBar) fillSteps = stepsPerBar;
        int fillStart = stepsPerBar - fillSteps;
        bool crashHere = p.cymbals && (bar == 0 || (fillEvery > 0 && bar % fillEvery == 0));

        for (int s = 0; s < stepsPerBar; ++s) {
            double t = stepTime(bar, s);
            if (t >= lengthBeats - 1e-6) break;
            int ps = s % 16;
            bool inFill = fillBar && s >= fillStart;

            if (s == 0 && crashHere) addNote(out, t, 49, baseVel + 0.15f, 1.0);

            // bumbo
            if (p.kick) {
                char c = g.kick[ps];
                if (c == 'X' || c == 'x') {
                    if (!(p.genre == 8 && c == 'x' && cx < 0.5f && (ps % 2)))   // metal: bumbo duplo só em complexidade alta
                        addNote(out, t, 36, hum(baseVel + (c == 'X' ? 0.15f : 0.05f)));
                } else if (c == 'g' && rng.uni() < cx) addNote(out, t, 36, hum(baseVel - 0.1f));
                else if (cx > 0.8f && ps % 4 == 3 && rng.uni() < (cx - 0.8f)) addNote(out, t, 36, hum(baseVel - 0.15f));
            }
            if (inFill) {
                if (!p.toms && !p.snare) continue;
                int idx = s - fillStart;
                static const int seq[] = {50, 50, 47, 47, 43, 43, 38, 36};
                int note = p.toms ? seq[(idx * 8) / std::max(1, fillSteps)] : 38;
                if (cx < 0.3f && (idx % 2)) continue;
                addNote(out, t, note, hum(baseVel + 0.05f + idx * 0.02f));
                continue;
            }
            // caixa / aro
            if (p.snare) {
                char c = g.snare[ps];
                int sn = g.snareNote;
                if (p.genre == 9 && cx < 0.35f) sn = 37;
                if (c == 'X') addNote(out, t, sn, hum(baseVel + 0.2f));
                else if (c == 'x') addNote(out, t, sn, hum(baseVel));
                else if (c == 'g' && rng.uni() < cx * 0.9f) addNote(out, t, sn, hum(0.18f + 0.12f * p.loudness));
                else if (cx > 0.7f && c == '.' && rng.uni() < (cx - 0.7f) * 0.5f) addNote(out, t, sn, hum(0.15f));
            }
            // chimbal / condução
            if (p.hats) {
                int hatNote = p.ride ? 51 : 42;
                const char* hp = g.hat;
                if (hp[0]) {
                    char c = hp[ps];
                    if (c == 'X') addNote(out, t, hatNote, hum(baseVel));
                    else if (c == 'x') addNote(out, t, hatNote, hum(baseVel - 0.18f));
                    else if (c == 'o') addNote(out, t, p.ride ? 51 : 46, hum(baseVel - 0.05f));
                    if (p.genre == 4 && cx > 0.5f && c == '.' && ps % 2) addNote(out, t, 42, hum(baseVel - 0.3f));
                } else {
                    // densidade automática: semínimas, colcheias ou semicolcheias
                    int div = cx < 0.25f ? 4 : (cx < 0.75f ? 2 : 1);
                    if (ps % div == 0) {
                        float acc = (ps % 4 == 0) ? 0.f : -0.15f;
                        bool open = cx > 0.55f && ps == 14 && rng.uni() < 0.5f;
                        addNote(out, t, open && !p.ride ? 46 : hatNote, hum(baseVel - 0.1f + acc));
                    }
                }
            }
            // percussão
            if (p.perc && g.perc && g.percPat[0]) {
                char c = g.percPat[ps];
                if (c == 'x' || c == 'X') addNote(out, t, g.perc, hum(baseVel - 0.2f + (ps % 4 == 0 ? 0.1f : 0.f)));
            } else if (p.perc && !g.perc && ps % 2 == 0) {
                addNote(out, t, 70, hum(baseVel - 0.25f));
            }
        }
    }
    for (auto& n : out) if (n.start + n.length > lengthBeats) n.length = std::max(0.05, lengthBeats - n.start);
    std::sort(out.begin(), out.end(), [](const Note& a, const Note& b) { return a.start < b.start; });
    return out;
}

// ---------------------------------------------------------------------------
static int pitchClass(const std::string& s, size_t& i) {
    static const int base[] = {9, 11, 0, 2, 4, 5, 7};   // A B C D E F G
    if (i >= s.size()) return -1;
    char c = (char)std::toupper((unsigned char)s[i]);
    if (c < 'A' || c > 'G') return -1;
    int pc = base[c - 'A'];
    ++i;
    while (i < s.size() && (s[i] == '#' || s[i] == 'b')) { pc += s[i] == '#' ? 1 : -1; ++i; }
    return (pc + 12) % 12;
}

bool parseChord(const std::string& sym, Chord& out) {
    size_t i = 0;
    int root = pitchClass(sym, i);
    if (root < 0) return false;
    std::string rest = sym.substr(i), q = rest, bass;
    size_t sl = rest.find('/');
    if (sl != std::string::npos) { q = rest.substr(0, sl); bass = rest.substr(sl + 1); }
    struct Q { const char* n; std::vector<int> iv; };
    static const std::vector<Q> table = {
        {"", {0, 4, 7}}, {"M", {0, 4, 7}}, {"maj", {0, 4, 7}}, {"m", {0, 3, 7}}, {"min", {0, 3, 7}}, {"-", {0, 3, 7}},
        {"7", {0, 4, 7, 10}}, {"maj7", {0, 4, 7, 11}}, {"M7", {0, 4, 7, 11}}, {"7M", {0, 4, 7, 11}},
        {"m7", {0, 3, 7, 10}}, {"-7", {0, 3, 7, 10}}, {"m7M", {0, 3, 7, 11}}, {"mMaj7", {0, 3, 7, 11}},
        {"dim", {0, 3, 6}}, {"°", {0, 3, 6}}, {"dim7", {0, 3, 6, 9}}, {"°7", {0, 3, 6, 9}},
        {"m7b5", {0, 3, 6, 10}}, {"ø", {0, 3, 6, 10}}, {"aug", {0, 4, 8}}, {"+", {0, 4, 8}},
        {"sus2", {0, 2, 7}}, {"sus4", {0, 5, 7}}, {"sus", {0, 5, 7}}, {"7sus4", {0, 5, 7, 10}},
        {"6", {0, 4, 7, 9}}, {"m6", {0, 3, 7, 9}}, {"9", {0, 4, 7, 10, 14}}, {"maj9", {0, 4, 7, 11, 14}},
        {"m9", {0, 3, 7, 10, 14}}, {"add9", {0, 4, 7, 14}}, {"11", {0, 4, 7, 10, 14, 17}}, {"m11", {0, 3, 7, 10, 14, 17}},
        {"13", {0, 4, 7, 10, 14, 21}}, {"5", {0, 7}}};
    const Q* found = nullptr;
    for (const auto& e : table) if (q == e.n) { found = &e; break; }
    if (!found) return false;
    out.root = root;
    out.iv = found->iv;
    out.bass = root;
    if (!bass.empty()) {
        size_t j = 0;
        int b = pitchClass(bass, j);
        if (b < 0) return false;
        out.bass = b;
    }
    return true;
}

static std::vector<int> voiceChord(const Chord& c, int center, const std::vector<int>& prev) {
    std::vector<int> pcs;
    for (int iv : c.iv) pcs.push_back((c.root + iv) % 12);
    std::vector<int> best;
    double bestCost = 1e9;
    for (int inv = 0; inv < (int)pcs.size(); ++inv) {
        std::vector<int> v;
        int last = center - 7;
        for (size_t k = 0; k < pcs.size(); ++k) {
            int pc = pcs[(inv + k) % pcs.size()];
            int n = last + 1;
            while ((n % 12 + 12) % 12 != pc) ++n;
            v.push_back(n);
            last = n;
        }
        double avg = 0;
        for (int n : v) avg += n;
        avg /= v.size();
        double cost = std::fabs(avg - center);
        if (!prev.empty()) {
            double pa = 0;
            for (int n : prev) pa += n;
            pa /= prev.size();
            cost = cost * 0.5 + std::fabs(avg - pa);
        }
        if (cost < bestCost) { bestCost = cost; best = v; }
    }
    return best;
}

std::vector<Note> generateSession(const SessionParams& p, double lengthBeats, std::string* err) {
    std::vector<Note> out;
    std::vector<Chord> chords;
    std::string tok;
    std::istringstream ss(p.chords);
    while (ss >> tok) {
        if (tok == "|") continue;
        Chord c;
        if (!parseChord(tok, c)) {
            if (err) *err = "Acorde não reconhecido: " + tok;
            return out;
        }
        chords.push_back(c);
    }
    if (chords.empty()) {
        if (err) *err = "Digite uma progressão de acordes, por exemplo: C Am F G";
        return out;
    }
    if (err) err->clear();
    Rng rng((uint32_t)(p.seed * 40503u + p.style * 31 + 7));
    double bpc = std::max(0.5, p.beatsPerChord);
    float cx = p.complexity;
    float vel0 = 0.45f + 0.45f * p.intensity;
    auto vel = [&](float d = 0) { return clampv(vel0 + d + rng.bi() * 0.06f, 0.1f, 1.f); };
    int oct = p.octave * 12;
    std::vector<int> prev;
    int nChords = (int)std::ceil(lengthBeats / bpc - 1e-6);
    for (int ci = 0; ci < nChords; ++ci) {
        const Chord& c = chords[ci % chords.size()];
        const Chord& nx = chords[(ci + 1) % chords.size()];
        double t0 = ci * bpc, t1 = std::min(lengthBeats, t0 + bpc);
        double dur = t1 - t0;
        int bassNote = 36 + c.bass + oct;
        int nextBass = 36 + nx.bass + oct;
        if (nextBass - bassNote > 6) nextBass -= 12;
        if (bassNote - nextBass > 6) nextBass += 12;
        std::vector<int> voicing = voiceChord(c, 62 + oct, prev);
        prev = voicing;
        auto add = [&](double t, double len, int pitch, float v) {
            if (t >= t1 - 1e-6 || t >= lengthBeats) return;
            Note n;
            n.start = t; n.length = std::max(0.05, std::min(len, t1 - t)); n.pitch = clampv(pitch, 0, 127); n.vel = v;
            out.push_back(n);
        };
        switch (p.style) {
            case 0: {   // baixo na tônica, semínimas + aproximação
                for (double t = t0; t < t1 - 1e-6; t += 1.0) {
                    bool last = t + 1.0 >= t1 - 1e-6;
                    int n = bassNote;
                    if (last && cx > 0.4f && rng.uni() < cx) n = nextBass + (nextBass > bassNote ? -1 : 1);
                    else if (cx > 0.6f && rng.uni() < cx * 0.4f) n = bassNote + (rng.uni() < 0.5f ? 12 : 7);
                    add(t, 0.9, n, vel(std::fmod(t, 2.0) < 0.01 ? 0.08f : 0.f));
                }
                break;
            }
            case 1: {   // baixo groove sincopado
                static const char* pats[] = {"x..x..x.x..x.x..", "x.x..x.xx..x..x.", "x..xx..x.x.x..x."};
                const char* pat = pats[rng.range(0, 2)];
                for (int s = 0; s < (int)(dur * 4); ++s) {
                    if (pat[s % 16] != 'x') continue;
                    int n = bassNote;
                    float r = rng.uni();
                    if (s % 16 && r < cx * 0.3f) n = bassNote + 12;
                    else if (s % 16 && r < cx * 0.55f) n = bassNote + 7;
                    add(t0 + s * 0.25, 0.22, n, vel(s % 4 == 0 ? 0.1f : -0.05f));
                }
                break;
            }
            case 2: {   // acordes em bloco
                double step = p.intensity > 0.75f ? 1.0 : (p.intensity > 0.4f ? 2.0 : dur);
                for (double t = t0; t < t1 - 1e-6; t += step)
                    for (int n : voicing) add(t, step * 0.95, n, vel(t == t0 ? 0.05f : -0.05f));
                if (cx > 0.5f) add(t0, dur * 0.95, voicing.front() - 12, vel(-0.1f));
                break;
            }
            case 3: {   // comping sincopado
                static const double rh[][4] = {{0, 1.5, 2.5, -1}, {0.5, 2, 3.5, -1}, {0, 0.75, 2, 3}, {1, 2.5, -1, -1}};
                int k = rng.range(0, 3);
                for (double base = 0; base < dur - 1e-6; base += 4) {
                    for (int j = 0; j < 4; ++j) {
                        double off = rh[k][j];
                        if (off < 0 || base + off >= dur) continue;
                        double len = cx > 0.5f ? 0.4 : 0.9;
                        for (int n : voicing) add(t0 + base + off, len, n, vel(off == 0 ? 0.05f : -0.08f));
                    }
                }
                break;
            }
            case 4: case 5: {   // arpejos
                std::vector<int> tones = voicing;
                tones.push_back(voicing.front() + 12);
                if (cx > 0.6f) tones.push_back(voicing[std::min<size_t>(1, voicing.size() - 1)] + 12);
                std::vector<int> seq = tones;
                if (p.style == 5) for (int k = (int)tones.size() - 2; k > 0; --k) seq.push_back(tones[k]);
                double stepLen = cx > 0.35f ? 0.25 : 0.5;
                int idx = 0;
                for (double t = t0; t < t1 - 1e-6; t += stepLen, ++idx)
                    add(t, stepLen * 0.9, seq[idx % seq.size()], vel(idx % 4 == 0 ? 0.08f : -0.04f));
                break;
            }
            case 6: {   // pad
                for (int n : voicing) add(t0, dur, n, vel(-0.1f));
                add(t0, dur, voicing.front() - 12, vel(-0.15f));
                break;
            }
            default: {   // batida de violão: B = baixo, D = para baixo, U = para cima
                const char* pat = cx < 0.4f ? "D...D...D...D..." : (cx < 0.75f ? "D...D.U..UD.D.U." : "D.DU.UDUD.DU.UDU");
                std::vector<int> strings = {bassNote + 12};
                for (int n : voicing) strings.push_back(n);
                strings.push_back(voicing.front() + 12);
                for (int s = 0; s < (int)(dur * 4); ++s) {
                    char ch = pat[s % 16];
                    if (ch == '.') continue;
                    bool down = ch == 'D';
                    for (size_t k = 0; k < strings.size(); ++k) {
                        size_t idx = down ? k : strings.size() - 1 - k;
                        if (!down && idx == 0) continue;
                        add(t0 + s * 0.25 + k * 0.012, 0.45, strings[idx], vel(down ? 0.05f : -0.12f));
                    }
                }
            }
        }
    }
    std::sort(out.begin(), out.end(), [](const Note& a, const Note& b) { return a.start < b.start; });
    return out;
}

void quantizeNotes(std::vector<Note>& notes, double grid, float strength, bool onlySel, float swing) {
    if (grid <= 0) return;
    for (auto& n : notes) {
        if (onlySel && !n.sel) continue;
        long k = std::lround(n.start / grid);
        double q = k * grid + ((k % 2) ? swing * grid * 0.5 : 0.0);   // swing desloca as subdivisões ímpares
        n.start += (q - n.start) * strength;
        if (n.start < 0) n.start = 0;
    }
}

void humanizeNotes(std::vector<Note>& notes, double timing, float velocity, uint32_t seed, bool onlySel) {
    Rng r(seed);
    for (auto& n : notes) {
        if (onlySel && !n.sel) continue;
        n.start = std::max(0.0, n.start + r.bi() * timing);
        n.vel = clampv(n.vel + r.bi() * velocity, 0.05f, 1.f);
    }
}

}  // namespace sn
