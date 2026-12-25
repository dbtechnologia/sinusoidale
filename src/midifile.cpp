// Sinusoïdale — SMF tipo 1 (escrita) e tipos 0/1 (leitura)
#include "midifile.h"
#include <cstdio>
#include <fstream>
#include <map>

namespace sn {

static const int PPQ = 480;

static void putVar(std::vector<uint8_t>& v, uint32_t x) {
    uint8_t tmp[5];
    int n = 0;
    tmp[n++] = x & 0x7F;
    while (x >>= 7) tmp[n++] = 0x80 | (x & 0x7F);
    while (n) v.push_back(tmp[--n]);
}
static void put32be(std::vector<uint8_t>& v, uint32_t x) {
    for (int i = 3; i >= 0; --i) v.push_back((uint8_t)(x >> (8 * i)));
}

bool writeMidiFile(const std::string& path, const Project& p, std::string& err) {
    struct Ev { uint32_t tick; uint8_t a, b, c; };
    std::vector<std::vector<uint8_t>> chunks;
    // trilha de tempo
    {
        std::vector<uint8_t> d;
        uint32_t us = (uint32_t)(60000000.0 / p.bpm);
        putVar(d, 0); d.insert(d.end(), {0xFF, 0x51, 0x03, (uint8_t)(us >> 16), (uint8_t)(us >> 8), (uint8_t)us});
        int dd = 0, den = p.tsDen; while (den > 1) { den >>= 1; ++dd; }
        putVar(d, 0); d.insert(d.end(), {0xFF, 0x58, 0x04, (uint8_t)p.tsNum, (uint8_t)dd, 24, 8});
        // mudanças de andamento e de fórmula de compasso
        struct Meta { uint32_t tick; std::vector<uint8_t> bytes; };
        std::vector<Meta> metas;
        for (auto& tp : p.tempoMap) {
            uint32_t u = (uint32_t)(60000000.0 / tp.bpm);
            metas.push_back({(uint32_t)std::lround(tp.beat * PPQ), {0xFF, 0x51, 0x03, (uint8_t)(u >> 16), (uint8_t)(u >> 8), (uint8_t)u}});
        }
        for (auto& sc : p.sigChanges) {
            int e = 0, dv = sc.den; while (dv > 1) { dv >>= 1; ++e; }
            metas.push_back({(uint32_t)std::lround(p.barToBeat(sc.bar) * PPQ), {0xFF, 0x58, 0x04, (uint8_t)sc.num, (uint8_t)e, 24, 8}});
        }
        std::sort(metas.begin(), metas.end(), [](const Meta& a, const Meta& b) { return a.tick < b.tick; });
        uint32_t lastT = 0;
        for (auto& m : metas) { putVar(d, m.tick - lastT); lastT = m.tick; d.insert(d.end(), m.bytes.begin(), m.bytes.end()); }
        putVar(d, 0); d.insert(d.end(), {0xFF, 0x2F, 0x00});
        chunks.push_back(d);
    }
    int chan = 0;
    for (auto& t : p.tracks) {
        if (t->type != TrackType::Instrument) continue;
        bool drums = t->instId == "drums";
        uint8_t ch = drums ? 9 : (uint8_t)(chan++ % 16);
        if (!drums && ch == 9) ch = (uint8_t)(chan++ % 16);
        std::vector<Ev> evs;
        for (auto& r : t->regions) {
            if (r.muted || !r.midi) continue;
            for (auto& n : r.notes) {
                if (n.start < 0 || n.start >= r.length) continue;
                double s = r.start + n.start, e = r.start + std::min(n.start + n.length, r.length);
                uint8_t v = (uint8_t)clampv((int)std::lround(n.vel * 127), 1, 127);
                evs.push_back({(uint32_t)std::lround(s * PPQ), (uint8_t)(0x90 | ch), (uint8_t)n.pitch, v});
                evs.push_back({(uint32_t)std::lround(e * PPQ), (uint8_t)(0x80 | ch), (uint8_t)n.pitch, 0});
            }
        }
        std::stable_sort(evs.begin(), evs.end(), [](const Ev& a, const Ev& b) {
            if (a.tick != b.tick) return a.tick < b.tick;
            return (a.a & 0xF0) < (b.a & 0xF0);   // note-off antes de note-on
        });
        std::vector<uint8_t> d;
        putVar(d, 0); d.push_back(0xFF); d.push_back(0x03); putVar(d, (uint32_t)t->name.size());
        d.insert(d.end(), t->name.begin(), t->name.end());
        uint32_t last = 0;
        for (auto& e : evs) {
            putVar(d, e.tick - last); last = e.tick;
            d.push_back(e.a); d.push_back(e.b); d.push_back(e.c);
        }
        putVar(d, 0); d.insert(d.end(), {0xFF, 0x2F, 0x00});
        chunks.push_back(d);
    }
    std::vector<uint8_t> out = {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 1};
    out.push_back((uint8_t)(chunks.size() >> 8)); out.push_back((uint8_t)chunks.size());
    out.push_back(PPQ >> 8); out.push_back(PPQ & 0xFF);
    for (auto& c : chunks) {
        out.insert(out.end(), {'M', 'T', 'r', 'k'});
        put32be(out, (uint32_t)c.size());
        out.insert(out.end(), c.begin(), c.end());
    }
    std::ofstream f(path, std::ios::binary);
    if (!f) { err = "Não foi possível gravar " + path; return false; }
    f.write((const char*)out.data(), out.size());
    return (bool)f;
}

bool readMidiFile(const std::string& path, std::vector<MidiImportTrack>& out, double& bpm, std::string& err,
                  std::vector<std::pair<double, double>>* tempos) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { err = "Não foi possível abrir " + path; return false; }
    std::vector<uint8_t> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    size_t pos = 0;
    auto rd32 = [&]() -> uint32_t {
        if (pos + 4 > d.size()) return 0;
        uint32_t v = (d[pos] << 24) | (d[pos + 1] << 16) | (d[pos + 2] << 8) | d[pos + 3];
        pos += 4; return v;
    };
    auto rd16 = [&]() -> uint16_t {
        if (pos + 2 > d.size()) return 0;
        uint16_t v = (uint16_t)((d[pos] << 8) | d[pos + 1]);
        pos += 2; return v;
    };
    if (d.size() < 14 || std::string(d.begin(), d.begin() + 4) != "MThd") { err = "Arquivo MIDI inválido."; return false; }
    pos = 4;
    uint32_t hl = rd32();
    rd16();
    int ntr = rd16();
    int div = rd16();
    if (div & 0x8000) { err = "Arquivos MIDI com divisão SMPTE não são suportados."; return false; }
    pos = 8 + hl;
    bpm = 0;
    for (int tr = 0; tr < ntr && pos + 8 <= d.size(); ++tr) {
        if (std::string(d.begin() + pos, d.begin() + pos + 4) != "MTrk") break;
        pos += 4;
        uint32_t len = rd32();
        size_t end = std::min(d.size(), pos + len);
        uint32_t tick = 0;
        uint8_t status = 0;
        std::map<int, std::pair<uint32_t, float>> open[16];
        MidiImportTrack mt;
        std::vector<MidiImportTrack> perChan(16);
        auto var = [&]() {
            uint32_t v = 0;
            while (pos < end) { uint8_t b = d[pos++]; v = (v << 7) | (b & 0x7F); if (!(b & 0x80)) break; }
            return v;
        };
        while (pos < end) {
            tick += var();
            if (pos >= end) break;
            uint8_t b = d[pos];
            if (b & 0x80) { status = b; ++pos; }
            if (status == 0xFF) {
                if (pos >= end) break;
                uint8_t type = d[pos++];
                uint32_t l = var();
                if (type == 0x51 && l == 3 && pos + 3 <= end) {
                    uint32_t us = (d[pos] << 16) | (d[pos + 1] << 8) | d[pos + 2];
                    if (us && bpm == 0 && tick == 0) bpm = 60000000.0 / us;
                    else if (us && tempos) tempos->push_back({(double)tick / div, 60000000.0 / us});
                    if (us && bpm == 0) bpm = 60000000.0 / us;
                } else if (type == 0x03 && pos + l <= end) {
                    mt.name.assign(d.begin() + pos, d.begin() + pos + l);
                }
                pos += l;
                status = 0;
                continue;
            }
            if (status == 0xF0 || status == 0xF7) { uint32_t l = var(); pos += l; status = 0; continue; }
            int hi = status & 0xF0, ch = status & 0x0F;
            int nbytes = (hi == 0xC0 || hi == 0xD0) ? 1 : 2;
            if (pos + nbytes > end) break;
            uint8_t a = d[pos], c = nbytes == 2 ? d[pos + 1] : 0;
            pos += nbytes;
            if (hi == 0x90 && c > 0) {
                open[ch][a] = {tick, c / 127.f};
            } else if (hi == 0x80 || (hi == 0x90 && c == 0)) {
                auto it = open[ch].find(a);
                if (it != open[ch].end()) {
                    Note n;
                    n.start = (double)it->second.first / div;
                    n.length = std::max(1.0 / 64, (double)(tick - it->second.first) / div);
                    n.pitch = a; n.vel = it->second.second;
                    perChan[ch].notes.push_back(n);
                    open[ch].erase(it);
                }
            }
        }
        pos = end;
        for (int ch = 0; ch < 16; ++ch) {
            if (perChan[ch].notes.empty()) continue;
            MidiImportTrack t = perChan[ch];
            t.drums = ch == 9;
            t.name = mt.name.empty() ? ("MIDI " + std::to_string(out.size() + 1)) : mt.name;
            out.push_back(std::move(t));
        }
    }
    if (bpm <= 0) bpm = 120;
    if (out.empty()) { err = "Nenhuma nota encontrada no arquivo MIDI."; return false; }
    return true;
}

}  // namespace sn
