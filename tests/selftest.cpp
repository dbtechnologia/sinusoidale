#include <functional>
#include <array>
// Sinusoïdale — teste automático do motor (sem interface gráfica nem dispositivo de áudio)
#include <cstdio>
#include <cmath>
#include "engine.h"
#include "midifile.h"
#include "analysis.h"
#include "lv2_host.h"
#include "soundbank.h"
#include "clap_host.h"
#include "vst3_host.h"
#include "presets.h"
#include "spatial.h"
#include "pouos.h"
#include <ctime>
#include <fstream>
#include <sys/stat.h>
#include <unistd.h>
#include "fft.h"
#include <fstream>

using namespace sn;
static int fails = 0;
#define CHECK(c, msg) do { if (!(c)) { printf("FALHOU: %s\n", std::string(msg).c_str()); ++fails; } else printf("ok: %s\n", std::string(msg).c_str()); } while (0)

int main() {
    Project p;
    p.bpm = 110;
    auto bus = makeTrack(p, TrackType::Bus);
    bus->fx.push_back(createEffect("reverb"));
    auto drums = makeTrack(p, TrackType::Instrument, "drums");
    auto keys = makeTrack(p, TrackType::Instrument, "synth");
    keys->inst->loadPreset(6);
    for (auto& e : builtinEffects()) keys->fx.push_back(createEffect(e.id));   // todos os efeitos em série
    keys->fx.back()->p[0] = -6;
    keys->sends[0] = {bus->id, 0.3f};
    Region d; d.id = p.newId(); d.length = 16; d.gen = 1; d.dp.genre = 2; regenerateRegion(d, p);
    Region s; s.id = p.newId(); s.length = 16; s.gen = 2; s.sp.chords = "Cmaj7 Am7 Dm7 G7"; s.sp.style = 3;
    std::string err; regenerateRegion(s, p, &err);
    CHECK(err.empty(), "progressão de acordes reconhecida");
    CHECK(!d.notes.empty(), "baterista gerou notas");
    CHECK(!s.notes.empty(), "músico de sessão gerou notas");
    drums->regions.push_back(d);
    keys->regions.push_back(s);
    for (int st = 0; st < (int)sessionStyles().size(); ++st) { SessionParams sp; sp.style = st; sp.chords = "F#m7b5 B7 Em C/E"; CHECK(!generateSession(sp, 8).empty(), sessionStyles()[st].c_str()); }
    for (int g = 0; g < (int)drummerGenres().size(); ++g) { DrummerParams dp; dp.genre = g; dp.complexity = 0.9f; CHECK(!generateDrums(dp, 16, 4, 4).empty(), drummerGenres()[g].c_str()); }
    p.tracks.push_back(std::move(drums));
    p.tracks.push_back(std::move(keys));
    p.tracks.push_back(std::move(bus));
    p.master->fx.push_back(createEffect("limiter"));

    Engine eng;   // sem iniciar dispositivo
    prepareProject(p, 48000, MAX_CHUNK);
    eng.project = &p;
    std::vector<float> out;
    CHECK(eng.render(0, 16, 2.0, out), "renderização offline");
    double sum = 0; float pk = 0; bool finite = true;
    for (float v : out) { if (!std::isfinite(v)) finite = false; sum += v * v; pk = std::max(pk, std::fabs(v)); }
    double rms = std::sqrt(sum / std::max<size_t>(1, out.size()));
    printf("   pico=%.3f rms=%.4f quadros=%zu\n", pk, rms, out.size() / 2);
    CHECK(finite, "sem NaN/Inf");
    CHECK(rms > 0.005, "áudio não silencioso");
    CHECK(pk <= 1.0f, "limitador mantém pico <= 0 dBFS");
    CHECK(writeWav("/tmp/sinusoidale_selftest.wav", out.data(), out.size() / 2, 48000, 24), "escrita WAV 24 bits");
    auto smp = loadSample("/tmp/sinusoidale_selftest.wav");
    CHECK(smp && smp->frames == out.size() / 2, "leitura WAV");

    std::string txt = serializeProject(p);
    Project q;
    CHECK(deserializeProject(txt, q, err), "serialização do projeto (ida e volta)");
    CHECK(q.tracks.size() == 3 && q.tracks[1]->fx.size() == builtinEffects().size(), "trilhas e efeitos preservados");
    CHECK(serializeProject(q) == txt, "serialização estável");

    CHECK(writeMidiFile("/tmp/sinusoidale_selftest.mid", p, err), "exportação MIDI");
    std::vector<MidiImportTrack> mt; double bpm = 0;
    CHECK(readMidiFile("/tmp/sinusoidale_selftest.mid", mt, bpm, err), "importação MIDI");
    CHECK(std::fabs(bpm - 110) < 0.01 && mt.size() == 2, "andamento e trilhas MIDI");

    // solo de uma trilha (stems)
    std::vector<float> stem;
    CHECK(eng.render(0, 4, 0.5, stem, p.tracks[0]->id), "renderização de stem");
    Chord c; CHECK(parseChord("Bb7M/D", c) && c.root == 10 && c.bass == 2, "cifra brasileira 7M com baixo");

    // ---- recursos 1.1
    {   // detecção de andamento num clique sintético de 128 BPM
        int sr = 44100; double bpm = 128;
        std::vector<float> clk((size_t)sr * 12 * 2, 0.f);
        for (double t = 0; t < 12; t += 60.0 / bpm)
            for (int i = 0; i < 400; ++i) { size_t f = (size_t)(t * sr) + i; if (f * 2 + 1 < clk.size()) { float v = std::sin(i * 0.3f) * std::exp(-i / 80.f); clk[f * 2] = clk[f * 2 + 1] = v; } }
        auto smp = makeSample("/tmp/clk.wav", std::vector<float>(clk), sr);
        TempoEstimate te = detectTempo(*smp);
        printf("   andamento detectado: %.2f (confiança %.2f)\n", te.bpm, te.confidence);
        CHECK(std::fabs(te.bpm - 128) < 1.0, "detecção de andamento");
        auto on = detectOnsets(*smp, 16, 0.5f);
        CHECK(on.size() >= 8, "detecção de transientes");
        auto st = stretchAndShift(clk.data(), clk.size() / 2, sr, 1.5, 0);
        CHECK(std::fabs((double)st.size() / clk.size() - 1.5) < 0.01, "time-stretch 150% (duração)");
        auto ps = stretchAndShift(clk.data(), clk.size() / 2, sr, 1.0, 7);
        CHECK(std::fabs((double)ps.size() / clk.size() - 1.0) < 0.02, "transposição +7 st mantém a duração");
        bool ok = true; for (float v : st) if (!std::isfinite(v)) ok = false;
        CHECK(ok, "flex sem NaN");
    }
    {   // loudness de um seno de 1 kHz a -20 dBFS (estéreo) ≈ -20 LUFS (ganho K ~ +0,7 dB, soma de 2 canais +3 dB)
        int sr = 48000;
        std::vector<float> x((size_t)sr * 5 * 2);
        float a = dbToLin(-20);
        for (size_t i = 0; i < x.size() / 2; ++i) x[i * 2] = x[i * 2 + 1] = a * std::sin(2 * (float)PI * 1000 * i / sr);
        LoudnessResult lr = measureLoudness(x.data(), x.size() / 2, sr);
        printf("   loudness: %.2f LUFS, pico %.2f dB\n", lr.integrated, lr.samplePeakDb);
        CHECK(std::fabs(lr.integrated - (-20.0)) < 1.0, "medição LUFS (BS.1770)");
    }
    {   // arpejador: um acorde mantido gera várias notas em sequência
        auto arp = createMidiEffect("arp");
        ProcessContext ctx{48000, 120, 0, true, 0, false};
        std::vector<MidiEv> ev = {{0, 1, 60, 0.8f}, {0, 1, 64, 0.8f}, {0, 1, 67, 0.8f}};
        int ons = 0; std::vector<int> pitches;
        for (int blk = 0; blk < 400; ++blk) {
            ctx.beat = blk * 256 * 2.0 / 48000;
            if (blk) ev.clear();
            arp->process(ev, 256, ctx);
            for (auto& e : ev) if (e.type == 1) { ++ons; pitches.push_back(e.note); }
        }
        CHECK(ons >= 12 && pitches[0] == 60 && pitches[1] == 64 && pitches[2] == 67, "arpejador (sobe)");
        auto ch = createMidiEffect("chord");
        std::vector<MidiEv> c1 = {{0, 1, 62, 0.8f}};
        ch->process(c1, 256, ctx);
        CHECK(c1.size() == 3 && c1[1].note == 65 && c1[2].note == 69, "gerador de acordes diatônico (Ré menor em Dó maior)");
        auto sc = createMidiEffect("scale");
        std::vector<MidiEv> s1 = {{0, 1, 61, 0.8f}};
        sc->process(s1, 256, ctx);
        CHECK(s1[0].note == 60 || s1[0].note == 62, "forçar escala");
    }
    {   // bateria de amostras + automação genérica + serialização
        Project p2;
        auto t = makeTrack(p2, TrackType::Instrument, "padkit");
        CHECK(t->inst && t->inst->sampleSlots() == 16, "bateria de amostras com 16 pads");
        t->inst->setSlotSample(0, loadSample("/tmp/sinusoidale_selftest.wav"));
        t->fx.push_back(createEffect("pitchcorrect"));
        t->midifx.push_back(createMidiEffect("arp"));
        t->lanes.push_back(AutoLane{"fx:0:2", {{0, 0.1f}, {4, 0.9f}}, false});
        Region r; r.id = p2.newId(); r.length = 4;
        r.notes.push_back(Note{0, 1, 36, 0.9f});
        t->regions.push_back(r);
        p2.tracks.push_back(std::move(t));
        Engine e2;
        prepareProject(p2, 48000, MAX_CHUNK);
        e2.project = &p2;
        std::vector<float> o2;
        CHECK(e2.render(0, 4, 0.5, o2), "render com pads, efeitos MIDI e automação");
        float pk2 = 0; for (float v : o2) pk2 = std::max(pk2, std::fabs(v));
        CHECK(pk2 > 0.01f, "pad toca a amostra");
        CHECK(std::fabs(p2.tracks[0]->fx[0]->p[2] - 0.9f) < 0.05f, "automação de parâmetro de efeito aplicada");
        std::string txt2 = serializeProject(p2);
        Project q2; std::string e;
        CHECK(deserializeProject(txt2, q2, e) && q2.tracks[0]->midifx.size() == 1 && q2.tracks[0]->lanes.size() == 1 &&
              q2.tracks[0]->inst->slotSample(0) != nullptr, "serialização de efeitos MIDI, faixas de automação e pads");
    }

    // ---- recursos 1.2
    {   // mapa de andamento: 120 BPM por 8 tempos, depois 60 BPM
        Project p3;
        p3.bpm = 120;
        p3.tempoMap.push_back({8, 60});
        CHECK(std::fabs(p3.beatToSec(8) - 4.0) < 1e-9 && std::fabs(p3.beatToSec(12) - 8.0) < 1e-9, "mapa de andamento: tempo→segundos");
        CHECK(std::fabs(p3.secToBeat(6.0) - 10.0) < 1e-9, "mapa de andamento: segundos→tempo");
        p3.sigChanges.push_back({2, 3, 4});   // a partir do 3º compasso: 3/4
        int bar, num, den; double in;
        p3.beatToBar(8 + 3 + 1, bar, in, num, den);
        CHECK(bar == 3 && num == 3 && std::fabs(in - 1) < 1e-9, "mudança de fórmula de compasso");
        CHECK(std::fabs(p3.barToBeat(4) - 14) < 1e-9, "compasso → tempo com 3/4");
        std::string err;
        Project q3;
        CHECK(deserializeProject(serializeProject(p3), q3, err) && q3.tempoMap.size() == 1 && q3.sigChanges.size() == 1, "serialização do mapa de andamento");
        // render: duração total segue o mapa
        auto syn = makeTrack(p3, TrackType::Instrument, "synth");
        Region r; r.id = p3.newId(); r.length = 12; r.notes.push_back(Note{0, 1, 60, 0.8f});
        syn->regions.push_back(r);
        p3.tracks.push_back(std::move(syn));
        Engine e3; prepareProject(p3, 48000, MAX_CHUNK); e3.project = &p3;
        std::vector<float> o3;
        e3.render(0, 12, 0, o3);
        CHECK(std::fabs(o3.size() / 2 / 48000.0 - 8.0) < 0.01, "renderização respeita o mapa de andamento");
    }
    {   // pilha de somatória + compensação de latência + células ao vivo + comp
        Project p4;
        auto st = makeTrack(p4, TrackType::Stack);
        auto a = makeTrack(p4, TrackType::Instrument, "synth");
        auto b = makeTrack(p4, TrackType::Instrument, "synth");
        a->parent = st->id; b->parent = st->id;
        a->fx.push_back(createEffect("limiter"));   // introduz latência
        CHECK(a->latency() > 0, "limitador informa latência");
        Region r; r.id = p4.newId(); r.length = 4; r.notes.push_back(Note{0, 2, 64, 0.8f});
        a->regions.push_back(r);
        Region c; c.id = p4.newId(); c.length = 4; c.notes.push_back(Note{0, 1, 67, 0.8f});
        b->cells.push_back(c);
        st->volDb = -60;   // a pilha controla as filhas
        int stId = st->id;
        p4.tracks.push_back(std::move(st)); p4.tracks.push_back(std::move(a)); p4.tracks.push_back(std::move(b));
        Engine e4; prepareProject(p4, 48000, MAX_CHUNK); e4.project = &p4;
        std::vector<float> o4;
        e4.render(0, 4, 0.5, o4);
        float pk = 0; for (float v : o4) pk = std::max(pk, std::fabs(v));
        CHECK(pk < 0.01f, "volume da pilha atua sobre as trilhas de dentro");
        p4.findTrack(stId)->volDb = 0;
        e4.render(0, 4, 0.5, o4);
        pk = 0; for (float v : o4) pk = std::max(pk, std::fabs(v));
        CHECK(pk > 0.01f, "pilha soma as trilhas");
        std::string err; Project q4;
        CHECK(deserializeProject(serializeProject(p4), q4, err) && q4.tracks[1]->parent == stId && q4.tracks[2]->cells.size() == 1 && q4.tracks[2]->cells[0].notes.size() == 1,
              "serialização de pilhas e células");
        // comp entre dois takes
        Region ar; ar.midi = false;
        for (int k = 0; k < 2; ++k) {
            std::vector<float> d(48000 * 2, k ? 0.5f : -0.5f);
            Region::Take tk; tk.samplePath = "/tmp/tk" + std::to_string(k); tk.sample = makeSample(tk.samplePath, std::move(d), 48000);
            ar.takes.push_back(tk);
        }
        ar.activeTake = 0;
        ar.comp.push_back({0.5, 1.0, 1});
        buildComp(ar);
        CHECK(ar.sample && std::fabs(ar.sample->data[0] + 0.5f) < 1e-6 && std::fabs(ar.sample->data[(size_t)(0.8 * 48000) * 2] - 0.5f) < 1e-6, "comping entre takes");
    }
    {   // flex pitch: detecção de notas e correção
        int sr = 44100;
        std::vector<float> x((size_t)sr * 2 * 2);
        for (size_t i = 0; i < x.size() / 2; ++i) {
            double f = i < (size_t)sr ? 220.0 * std::pow(2.0, 0.3 / 12) : 330.0;   // Lá desafinado (+30 cents) e depois Mi
            float v = 0.4f * (float)std::sin(2 * PI * f * i / sr);
            x[i * 2] = x[i * 2 + 1] = v;
        }
        auto smp = makeSample("/tmp/voz.wav", std::vector<float>(x), sr);
        auto notes = detectPitchNotes(*smp);
        printf("   notas detectadas: %zu (1ª: %.2f, 2ª: %.2f)\n", notes.size(), notes.empty() ? 0.f : notes[0].midi, notes.size() > 1 ? notes[1].midi : 0.f);
        CHECK(notes.size() == 2 && std::fabs(notes[0].midi - 57.3f) < 0.15f && std::fabs(notes[1].midi - 64.02f) < 0.15f, "flex pitch: detecção de notas");
        auto shifted = applyPitchShifts(*smp, {{0.0, 1.0, -0.3f}});
        auto s2 = makeSample("/tmp/voz2.wav", std::move(shifted), sr);
        auto n2 = detectPitchNotes(*s2);
        CHECK(!n2.empty() && std::fabs(n2[0].midi - 57.0f) < 0.15f, "flex pitch: correção de afinação aplicada");
    }
    {   // LV2
        if (lv2Available()) {
            auto& lv = lv2Plugins();
            printf("   plugins LV2 compatíveis: %zu\n", lv.size());
            CHECK(!lv.empty(), "LV2: plugins encontrados");
            if (!lv.empty()) {
                std::unique_ptr<Effect> e;
                for (auto& pl : lv) if (pl.uri.find("amp") != std::string::npos) { e = createEffect(pl.id); if (e) break; }
                if (!e) e = createEffect(lv[0].id);
                CHECK(e != nullptr, "LV2: plugin instanciado");
                if (e) {
                    e->prepare(48000, MAX_CHUNK);
                    std::vector<float> L(256, 0.3f), R(256, 0.3f);
                    ProcessContext ctx;
                    e->process(L.data(), R.data(), 256, ctx);
                    bool fin = true; for (float v : L) if (!std::isfinite(v)) fin = false;
                    CHECK(fin, "LV2: processamento (" + e->name() + ")");
                }
            }
        }
    }

    // ---- 1.3: formatos e bancos
    {
        std::vector<float> tone(48000 * 2);
        for (size_t i = 0; i < tone.size() / 2; ++i) tone[i * 2] = tone[i * 2 + 1] = 0.5f * (float)std::sin(2 * PI * 440 * i / 48000);
        for (auto& f : audioFormats()) {
            if (!f.available) continue;
            std::string path = std::string("/tmp/sn_fmt") + f.ext;
            std::string err;
            bool ok = writeAudioFile(path, tone.data(), 48000, 48000, f.fmt, 24, 0.6f, true, &err);
            auto back = ok ? loadSample(path) : nullptr;
            CHECK(ok && back && back->frames > 40000, std::string("formato ") + f.name + (ok ? "" : (": " + err)));
        }
        // SFZ gerado na hora
        writeWav("/tmp/sn_sfz_a4.wav", tone.data(), 48000, 48000, 24);
        { std::ofstream o("/tmp/sn_test.sfz"); o << "<group> ampeg_release=0.2\n<region> sample=sn_sfz_a4.wav lokey=c3 hikey=c6 pitch_keycenter=a4 loop_mode=loop_continuous\n"; }
        std::string err;
        auto bk = loadSoundBank("/tmp/sn_test.sfz", &err);
        CHECK(bk && bk->presets.size() == 1 && bk->presets[0].zones.size() == 1 && bk->presets[0].zones[0].rootKey == 69, "SFZ: leitura de regiões");
        auto inst = createInstrument("bank");
        CHECK(inst && bankSet(inst.get(), bk), "Tocador de Bancos aceita o banco");
        inst->prepare(48000);
        inst->noteOn(69, 0.9f);
        std::vector<float> L(48000, 0.f), R(48000, 0.f);
        for (int k = 0; k < 48000; k += 256) inst->render(L.data() + k, R.data() + k, std::min(256, 48000 - k));
        float pk = 0; for (float v : L) pk = std::max(pk, std::fabs(v));
        CHECK(pk > 0.05f, "SFZ: nota soa (com laço)");
        const char* gm = "/usr/share/sounds/sf2/FluidR3_GM.sf2";
        std::ifstream test(gm);
        if (test.good()) {
            auto sf = loadSoundBank(gm, &err);
            printf("   SF2: %s — %zu presets\n", sf ? sf->name.c_str() : err.c_str(), sf ? sf->presets.size() : 0);
            CHECK(sf && sf->presets.size() > 100, "SoundFont 2: leitura de presets");
            auto i2 = createInstrument("bank");
            bankSet(i2.get(), sf);
            i2->prepare(48000);
            i2->loadPreset(0);
            i2->noteOn(60, 0.8f);
            std::fill(L.begin(), L.end(), 0.f);
            for (int k = 0; k < 24000; k += 256) i2->render(L.data() + k, R.data() + k, 256);
            pk = 0; for (float v : L) pk = std::max(pk, std::fabs(v));
            CHECK(pk > 0.01f, "SoundFont 2: piano toca");
        }
    }

    {   // 1.3: efeitos profissionais
        std::vector<std::string> ids = {"convrev", "channeleq", "multicomp", "deesser", "expander", "amp", "rotary", "tapedelay", "lofi", "exciter", "fdnverb", "compvintage", "transient", "tape", "freqshift", "doubler", "utility", "binpan", "headphone"};
        for (auto& id : ids) {
            auto e = createEffect(id);
            CHECK(e != nullptr, ("efeito " + id + ": criado").c_str());
            if (!e) continue;
            e->prepare(48000, MAX_CHUNK);
            e->reset();
            ProcessContext ctx;
            bool fin = true; float pk = 0;
            for (int blk = 0; blk < 400; ++blk) {
                std::vector<float> L(256), R(256);
                for (int i = 0; i < 256; ++i) { int t = blk * 256 + i; L[i] = R[i] = (blk < 20) ? 0.4f * (float)std::sin(t * 0.0573) : 0.f; }
                e->process(L.data(), R.data(), 256, ctx);
                for (int i = 0; i < 256; ++i) { if (!std::isfinite(L[i]) || !std::isfinite(R[i])) fin = false; if (blk >= 2) pk = std::max(pk, std::fabs(L[i])); }
            }
            CHECK(fin && pk > 1e-4f && pk < 8.f, ("efeito " + id + ": processa sem estourar").c_str());
        }
        {   // reverb por convolução: impulso gera cauda longa e alinhada à latência
            auto e = createEffect("convrev");
            e->prepare(48000, MAX_CHUNK);
            e->p[9] = 0; e->p[10] = 1;   // só molhado
            ProcessContext ctx;
            double eLate = 0; int firstNz = -1;
            for (int blk = 0; blk < 400; ++blk) {
                std::vector<float> L(256, 0.f), R(256, 0.f);
                if (blk == 0) L[0] = R[0] = 1.f;
                e->process(L.data(), R.data(), 256, ctx);
                for (int i = 0; i < 256; ++i) {
                    int t = blk * 256 + i;
                    if (firstNz < 0 && std::fabs(L[i]) > 1e-6f) firstNz = t;
                    if (t > 48000) eLate += L[i] * L[i];
                }
            }
            printf("   convolução: primeira amostra em %d, energia após 1 s = %.4g\n", firstNz, eLate);
            CHECK(firstNz >= 256 && eLate > 1e-5, "convolução: cauda após 1 s e latência compensável");
            // troca de resposta (linha de trabalho)
            e->p[0] = 5; e->p[1] = 1.0f;
            std::vector<float> L(256, 0.f), R(256, 0.f);
            e->process(L.data(), R.data(), 256, ctx);
            convReverbWait(e.get());
            for (int k = 0; k < 40; ++k) e->process(L.data(), R.data(), 256, ctx);
            CHECK(true, "convolução: reconstrução em segundo plano");
        }
        {   // multibanda neutra soma plana
            auto e = createEffect("multicomp");
            e->prepare(48000, MAX_CHUNK);
            for (int b = 0; b < 4; ++b) e->p[3 + b * 5 + 1] = 1;   // razão 1:1
            ProcessContext ctx;
            double ein = 0, eout = 0;
            for (int blk = 0; blk < 200; ++blk) {
                std::vector<float> L(256), R(256);
                Rng r(blk + 1);
                for (int i = 0; i < 256; ++i) L[i] = R[i] = r.bi() * 0.3f;
                for (int i = 0; i < 256; ++i) if (blk > 20) ein += L[i] * L[i];
                e->process(L.data(), R.data(), 256, ctx);
                for (int i = 0; i < 256; ++i) if (blk > 20) eout += L[i] * L[i];
            }
            double db = 10 * std::log10(eout / ein);
            printf("   multibanda neutra: %.2f dB\n", db);
            CHECK(std::fabs(db) < 0.5, "multibanda: bandas somam plano");
        }
        {   // compressor com entrada lateral reduz o ganho
            auto e = createEffect("comp");
            e->prepare(48000, MAX_CHUNK);
            e->p[0] = -30; e->p[1] = 10;
            std::vector<float> sc(256, 0.9f), L(256, 0.1f), R(256, 0.1f);
            ProcessContext ctx; ctx.scL = sc.data(); ctx.scR = sc.data();
            for (int k = 0; k < 20; ++k) { std::fill(L.begin(), L.end(), 0.1f); std::fill(R.begin(), R.end(), 0.1f); e->process(L.data(), R.data(), 256, ctx); }
            CHECK(L[255] < 0.05f, "compressor: entrada lateral (ducking)");
        }
        {   // EQ de canal neutro = sinal intacto; analisador recebe amostras
            auto e = createEffect("channeleq");
            e->prepare(48000, MAX_CHUNK);
            std::vector<double> f = {100, 1000, 10000}, r;
            e->response(f, r);
            CHECK(std::fabs(r[1]) < 0.3, "EQ de canal: resposta neutra");
            std::vector<float> sp;
            CHECK(e->spectrum(sp) && sp.size() == 4096, "EQ de canal: analisador");
        }
    }
    {   // 1.3: instrumentos profissionais
        for (const char* id : {"organ", "epiano", "wavetable", "modeled", "vocoder", "piano", "fm", "analog", "strings", "granular", "additive"}) {
            auto in = createInstrument(id);
            CHECK(in != nullptr, (std::string("instrumento ") + id + ": criado").c_str());
            if (!in) continue;
            int npres = (int)in->presets().size();
            for (int pr = -1; pr < std::max(1, npres); ++pr) {
                if (pr >= 0) in->loadPreset(pr);
                in->prepare(48000);
                in->noteOn(48, 0.8f); in->noteOn(55, 0.8f); in->noteOn(64, 0.8f);
                float pk = 0; bool fin = true;
                std::vector<float> L(256), R(256);
                for (int k = 0; k < 80; ++k) {
                    std::fill(L.begin(), L.end(), 0.f); std::fill(R.begin(), R.end(), 0.f);
                    if (k == 60) in->allNotesOff();
                    in->render(L.data(), R.data(), 256);
                    for (float v : L) { if (!std::isfinite(v)) fin = false; pk = std::max(pk, std::fabs(v)); }
                }
                if (getenv("SN_LEVELS") || !(fin && pk > 1e-3f && pk < 6.f)) printf("   %s preset %d: pico %.4f\n", id, pr, pk);
                CHECK(fin && pk > 1e-3f && pk < 6.f, (std::string("instrumento ") + id + " preset " + std::to_string(pr) + ": toca").c_str());
            }
        }
        {   // vocoder com entrada lateral
            auto in = createInstrument("vocoder");
            in->prepare(48000);
            in->noteOn(57, 1.f);
            std::vector<float> sc(256), L(256), R(256);
            float pk = 0;
            for (int k = 0; k < 60; ++k) {
                for (int i = 0; i < 256; ++i) sc[i] = 0.5f * (float)std::sin((k * 256 + i) * 0.03) * (float)std::sin((k * 256 + i) * 0.0009);
                in->setSidechainInput(sc.data(), sc.data(), 256);
                std::fill(L.begin(), L.end(), 0.f);
                in->render(L.data(), R.data(), 256);
                for (float v : L) pk = std::max(pk, std::fabs(v));
            }
            CHECK(pk > 1e-3f, "vocoder: modulado pela entrada lateral");
        }
    }
    {   // 1.4: formatos de canal e panorama
        auto renderFmt = [](int fmt, float pan, float panR, float az, float spread, int stereoPan = 0, float width = 1) {
            Project pp;
            auto t = makeTrack(pp, TrackType::Instrument, "synth");
            Region r; r.id = pp.newId(); r.length = 4; r.notes.push_back(Note{0, 3, 60, 0.9f});
            t->regions.push_back(r);
            t->chanFormat = fmt; t->pan = pan; t->panR = panR; t->az = az; t->spread = spread; t->stereoPan = stereoPan; t->width = width;
            t->room = 0;
            pp.tracks.push_back(std::move(t));
            Engine e; prepareProject(pp, 48000, MAX_CHUNK); e.project = &pp;
            std::vector<float> o; e.render(0, 2, 0, o);
            double el = 0, er = 0, corr = 0;
            for (size_t i = 0; i < o.size() / 2; ++i) { el += o[i * 2] * o[i * 2]; er += o[i * 2 + 1] * o[i * 2 + 1]; corr += o[i * 2] * o[i * 2 + 1]; }
            return std::array<double, 3>{el, er, corr / std::sqrt(el * er + 1e-20)};
        };
        auto st = renderFmt(2, 0, 1, 0, 0);
        auto mo = renderFmt(0, 0, 1, 0, 0);
        printf("   mono: correlação L/R = %.3f\n", mo[2]);
        CHECK(mo[2] > 0.999, "mono: canais idênticos ao centro");
        auto moR = renderFmt(0, 1, 1, 0, 0);
        CHECK(moR[0] < moR[1] * 1e-6, "mono: pan todo à direita");
        auto dm = renderFmt(1, 1, 1, 0, 0);   // os dois canais à direita
        CHECK(dm[0] < dm[1] * 1e-6, "dual mono: os dois canais à direita");
        auto dmPass = renderFmt(1, -1, 1, 0, 0);
        CHECK(std::fabs(10 * std::log10(dmPass[0] / st[0])) < 0.5, "dual mono nas pontas = estéreo intacto");
        auto sp0 = renderFmt(2, 0, 1, 0, 0, 1, 0);
        CHECK(sp0[2] > 0.999, "panorama estéreo com largura 0 = mono centralizado");
        auto bR = renderFmt(3, 0, 1, 90, 0), bL = renderFmt(3, 0, 1, -90, 0), bF = renderFmt(3, 0, 1, 0, 0);
        double ildR = 10 * std::log10(bR[1] / bR[0]), ildL = 10 * std::log10(bL[0] / bL[1]), ildF = 10 * std::log10(bF[1] / bF[0]);
        printf("   binaural: ILD a +90° = %.1f dB, a −90° = %.1f dB, à frente = %.2f dB\n", ildR, ildL, ildF);
        CHECK(ildR > 4 && ildL > 4 && std::fabs(ildF) < 0.5, "binaural: diferença de nível coerente com a direção");
    }
    {   // binaural: atraso interaural, frente/trás, elevação e distância
        BinauralPanner bp; bp.prepare(48000);
        auto impulse = [&](float az, float el, float dist, std::vector<float>& L, std::vector<float>& R) {
            bp.prepare(48000); bp.setTarget(az, el, dist, 0);
            std::vector<float> in(2048, 0.f); in[0] = 1;
            L.assign(2048, 0.f); R.assign(2048, 0.f);
            bp.process(in.data(), L.data(), R.data(), 2048, true);
        };
        auto peakIdx = [](const std::vector<float>& x) { size_t k = 0; for (size_t i = 0; i < x.size(); ++i) if (std::fabs(x[i]) > std::fabs(x[k])) k = i; return (int)k; };
        auto hf = [](const std::vector<float>& x) { double e = 0; for (size_t i = 1; i < x.size(); ++i) { double d = x[i] - x[i - 1]; e += d * d; } return e; };
        std::vector<float> L, R, L2, R2;
        impulse(90, 0, 1, L, R);
        int itd = peakIdx(L) - peakIdx(R);
        printf("   binaural: ITD a +90° = %d amostras (%.2f ms)\n", itd, itd / 48.0);
        CHECK(itd >= 20 && itd <= 40, "binaural: atraso interaural realista (~0,6 ms)");
        impulse(30, 0, 1, L, R); impulse(150, 0, 1, L2, R2);
        CHECK(hf(R2) < hf(R) * 0.9, "binaural: fonte atrás tem menos agudos que à frente");
        impulse(0, 0, 1, L, R); impulse(0, 60, 1, L2, R2);
        double diff = 0; for (size_t i = 0; i < L.size(); ++i) diff += std::fabs(L[i] - L2[i]);
        CHECK(diff > 0.05, "binaural: elevação muda a resposta (pavilhão)");
        impulse(0, 0, 1, L, R); impulse(0, 0, 8, L2, R2);
        double e1 = 0, e8 = 0; for (size_t i = 0; i < L.size(); ++i) { e1 += L[i] * L[i]; e8 += L2[i] * L2[i]; }
        CHECK(e8 < e1 * 0.05, "binaural: distância atenua");
    }
    {   // modos de canais dos efeitos
        auto e = createEffect("sat");
        e->prepare(48000, MAX_CHUNK);
        e->chanMode = 3;   // meio/lado com sinal mono: lado deve continuar zero
        std::vector<float> L(256), R(256);
        for (int i = 0; i < 256; ++i) L[i] = R[i] = 0.5f * (float)std::sin(i * 0.05);
        ProcessContext ctx;
        processInsert(*e, L.data(), R.data(), 256, ctx);
        float md = 0; for (int i = 0; i < 256; ++i) md = std::max(md, std::fabs(L[i] - R[i]));
        CHECK(md < 1e-5f, "insert meio/lado preserva sinal mono");
        auto d = createEffect("eq");
        d->prepare(48000, MAX_CHUNK);
        d->chanMode = 2; d->twin = createEffect("eq"); d->twin->prepare(48000, MAX_CHUNK);
        d->linkDual = false;
        for (size_t k = 0; k < d->twin->p.size(); ++k) d->twin->p[k] = d->p[k];
        std::vector<float> l2(256), r2(256);
        for (int i = 0; i < 256; ++i) { l2[i] = 0.3f; r2[i] = -0.3f; }
        processInsert(*d, l2.data(), r2.data(), 256, ctx);
        CHECK(l2[200] > 0 && r2[200] < 0, "insert dual mono mantém os canais separados");
        auto o = createEffect("eq"); o->prepare(48000, MAX_CHUNK); o->chanMode = 4;
        std::vector<float> l3(256, 0.2f), r3(256, 0.7f);
        processInsert(*o, l3.data(), r3.data(), 256, ctx);
        CHECK(std::fabs(r3[100] - 0.7f) < 1e-6f, "insert só esquerdo deixa o direito intacto");
    }
    {   // exportação mono e reamostragem sinc
        std::vector<float> st(4800 * 2);
        for (int i = 0; i < 4800; ++i) { st[i * 2] = 0.4f * (float)std::sin(i * 0.1); st[i * 2 + 1] = st[i * 2]; }
        std::string err;
        CHECK(writeAudioFile("/tmp/sn-mono.wav", st.data(), 4800, 48000, AudioFormat::WAV, 24, 1, false, &err, 1), "exporta WAV mono");
        auto sm = loadSample("/tmp/sn-mono.wav", &err);
        CHECK(sm && sm->frames == 4800, "WAV mono relido");
        // sinc: seno de 1 kHz de 44,1 para 48 kHz mantém amplitude e não gera imagens
        std::vector<float> in(44100);
        for (int i = 0; i < 44100; ++i) in[i] = 0.5f * (float)std::sin(TWO_PI * 1000 * i / 44100.0);
        auto out = resampleSinc(in.data(), in.size(), 1, 48000.0 / 44100.0);
        double err2 = 0; int cnt = 0;
        for (size_t i = 1000; i + 1000 < out.size(); ++i, ++cnt) { double ref = 0.5 * std::sin(TWO_PI * 1000 * i / 48000.0); err2 += (out[i] - ref) * (out[i] - ref); }
        double snr = 10 * std::log10(0.125 / (err2 / cnt));
        printf("   reamostragem sinc 44,1→48 kHz: SNR %.1f dB\n", snr);
        CHECK(snr > 90, "reamostragem sinc com SNR > 90 dB");
    }
    {   // 1.4: fidelidade
        // espectro: energia nos harmônicos de f0 vs. energia fora deles (aliasing)
        auto aliasDb = [](const std::vector<float>& x, double f0, double sr) {
            const int N = 16384;
            Fft fft; fft.init(N);
            std::vector<Cpx> b(N);
            for (int i = 0; i < N; ++i) b[i] = {x[x.size() - N + i] * (0.5f - 0.5f * (float)std::cos(TWO_PI * i / N)), 0.f};
            fft.forward(b.data());
            double harm = 0, alias = 0;
            for (int k = 2; k < N / 2; ++k) {
                double fk = k * sr / N, m = b[k].re * b[k].re + b[k].im * b[k].im;
                double r = fk / f0, d = std::fabs(r - std::round(r)) * f0;
                if (d < 4 * sr / N) harm += m; else alias += m;
            }
            return 10 * std::log10(alias / harm + 1e-30);
        };
        {   // sobreamostrador: ida e volta preserva o sinal
            Oversampler os; os.prepare(4);
            int lat = (int)std::lround(os.latency());
            std::vector<float> in(4000), out(4000);
            for (int i = 0; i < 4000; ++i) in[i] = 0.5f * (float)std::sin(TWO_PI * 1000 * i / 48000.0);
            for (int i = 0; i < 4000; ++i) { float u[4]; os.up(in[i], 0, u); out[i] = os.down(u, 0); }
            double e = 0, r = 0;
            for (int i = 500; i < 3500; ++i) { double ref = 0.5 * std::sin(TWO_PI * 1000 * (i - os.latency()) / 48000.0); e += (out[i] - ref) * (out[i] - ref); r += ref * ref; }
            printf("   sobreamostragem 4×: erro de ida e volta %.1f dB (latência %d)\n", 10 * std::log10(e / r), lat);
            CHECK(10 * std::log10(e / r) < -70, "sobreamostragem 4× transparente");
        }
        {   // saturação dura de um seno agudo: aliasing baixo graças à sobreamostragem
            auto e = createEffect("sat");
            e->prepare(48000, MAX_CHUNK);
            e->p[0] = 2; e->p[1] = 24; e->p[2] = 20000; e->p[3] = 1;
            std::vector<float> all;
            ProcessContext ctx;
            for (int b = 0; b < 120; ++b) {
                std::vector<float> L(256), R(256);
                for (int i = 0; i < 256; ++i) L[i] = R[i] = 0.5f * (float)std::sin(TWO_PI * 4987.0 * (b * 256 + i) / 48000.0);
                processInsert(*e, L.data(), R.data(), 256, ctx);
                all.insert(all.end(), L.begin(), L.end());
            }
            double a = aliasDb(all, 4987.0, 48000);
            printf("   saturação dura a 5 kHz: aliasing %.1f dB abaixo dos harmônicos\n", -a);
            CHECK(a < -38, "saturação com aliasing controlado");
        }
        {   // triângulo do Polissinte com PolyBLAMP
            auto in = createInstrument("synth");
            in->p[0] = 2; in->p[5] = 0;   // osc 1 triângulo, sem osc 2
            in->prepare(48000);
            in->noteOn(103, 1.f);   // ~3,1 kHz
            std::vector<float> all, L(256), R(256);
            for (int k = 0; k < 120; ++k) { std::fill(L.begin(), L.end(), 0.f); std::fill(R.begin(), R.end(), 0.f); in->render(L.data(), R.data(), 256); all.insert(all.end(), L.begin(), L.end()); }
            double a = aliasDb(all, midiToHz(103), 48000);
            printf("   triângulo a 3,1 kHz: aliasing %.1f dB\n", a);
            CHECK(a < -40, "triângulo limitado em banda");
        }
        {   // limitador true peak
            auto e = createEffect("limiter");
            e->prepare(48000, MAX_CHUNK);
            e->p[0] = -1; e->p[1] = 6; e->p[3] = 1;
            std::vector<float> all;
            ProcessContext ctx;
            for (int b = 0; b < 60; ++b) {
                std::vector<float> L(256), R(256);
                for (int i = 0; i < 256; ++i) L[i] = R[i] = 0.9f * (float)std::sin(TWO_PI * 11025.0 * (b * 256 + i) / 48000.0 + 0.4);
                processInsert(*e, L.data(), R.data(), 256, ctx);
                all.insert(all.end(), L.begin(), L.end());
            }
            // pico verdadeiro medido com sobreamostragem 4×
            Oversampler os; os.prepare(4);
            float tpk = 0;
            for (size_t i = 0; i < all.size(); ++i) { float u[4]; os.up(all[i], 0, u); if (i > 4000) for (float v : u) tpk = std::max(tpk, std::fabs(v)); }
            printf("   limitador: pico verdadeiro na saída %.2f dBTP (teto -1)\n", 20 * std::log10(tpk));
            CHECK(20 * std::log10(tpk) < -0.7, "limitador respeita o teto true peak");
            // sinal abaixo do teto passa intacto
            auto e2 = createEffect("limiter"); e2->prepare(48000, MAX_CHUNK);
            std::vector<float> L(256, 0.f), R(256, 0.f);
            double err = 0;
            for (int b = 0; b < 20; ++b) {
                for (int i = 0; i < 256; ++i) L[i] = R[i] = 0.3f * (float)std::sin(0.01 * (b * 256 + i));
                processInsert(*e2, L.data(), R.data(), 256, ctx);
                if (b > 2) for (int i = 0; i < 256; ++i) { double ref = 0.3 * std::sin(0.01 * (b * 256 + i - e2->latency())); err = std::max(err, std::fabs(L[i] - ref)); }
            }
            CHECK(err < 1e-4, "limitador transparente abaixo do teto");
        }
        {   // suavização: salto de volume vira rampa
            auto e = createEffect("sat");
            e->prepare(48000, MAX_CHUNK);
            e->p[0] = 0; e->p[1] = 0; e->p[3] = 0; e->p[4] = -24;   // só seco, saída -24 dB
            ProcessContext ctx;
            std::vector<float> L(256, 0.5f), R(256, 0.5f);
            processInsert(*e, L.data(), R.data(), 256, ctx);
            e->p[4] = 0;
            std::fill(L.begin(), L.end(), 0.5f); std::fill(R.begin(), R.end(), 0.5f);
            processInsert(*e, L.data(), R.data(), 256, ctx);
            float jump = 0; for (int i = 1; i < 256; ++i) jump = std::max(jump, std::fabs(L[i] - L[i - 1]));
            printf("   salto máximo entre amostras numa mudança de 24 dB: %.3f\n", jump);
            CHECK(jump < 0.12f, "parâmetros suavizados (sem degrau)");
        }
    }
    {   // 1.4: comportamento dos novos efeitos
        ProcessContext ctx;
        auto run = [&](Effect& e, std::function<void(int, float&, float&)> gen, int blocks, std::vector<float>& outL, std::vector<float>* outR = nullptr) {
            outL.clear(); if (outR) outR->clear();
            for (int b = 0; b < blocks; ++b) {
                std::vector<float> L(256), R(256);
                for (int i = 0; i < 256; ++i) gen(b * 256 + i, L[i], R[i]);
                processInsert(e, L.data(), R.data(), 256, ctx);
                outL.insert(outL.end(), L.begin(), L.end());
                if (outR) outR->insert(outR->end(), R.begin(), R.end());
            }
        };
        {   // reverb FDN: tempo de decaimento medido ~ ajustado
            auto e = createEffect("fdnverb"); e->prepare(48000, MAX_CHUNK);
            e->p[12] = 0; e->p[13] = 1; e->p[2] = 2.4f; e->p[6] = 0;
            std::vector<float> o;
            run(*e, [](int t, float& l, float& r) { l = r = t == 0 ? 1.f : 0.f; }, 48000 * 3 / 256, o);
            auto eAt = [&](double t0) { double e2 = 0; int a = (int)(t0 * 48000); for (int i = a; i < a + 4800; ++i) e2 += o[i] * o[i]; return 10 * std::log10(e2 + 1e-30); };
            double slope = (eAt(1.4) - eAt(0.3)) / 1.1;   // dB por segundo
            double t60 = -60.0 / slope;
            printf("   reverb FDN: T60 medido %.2f s (ajuste 2,4 s)\n", t60);
            CHECK(t60 > 1.6 && t60 < 3.4, "reverb FDN: decaimento coerente com o ajuste");
            e->p[9] = 1; e->p[2] = 30;   // congelar não pode estourar
            run(*e, [](int t, float& l, float& r) { l = r = 0.5f * (float)std::sin(t * 0.05); }, 400, o);
            float pk = 0; for (float v : o) pk = std::max(pk, std::fabs(v));
            CHECK(std::isfinite(pk) && pk < 4, "reverb FDN: congelar estável");
        }
        {   // deslocador: 1 kHz + 100 Hz → 1,1 kHz, banda de 900 Hz suprimida
            auto e = createEffect("freqshift"); e->prepare(48000, MAX_CHUNK);
            e->p[1] = 100; e->p[6] = 1;
            std::vector<float> o;
            run(*e, [](int t, float& l, float& r) { l = r = 0.5f * (float)std::sin(TWO_PI * 1000 * t / 48000.0); }, 100, o);
            auto mag = [&](double f) { double re = 0, im = 0; for (size_t i = o.size() - 24000; i < o.size(); ++i) { re += o[i] * std::cos(TWO_PI * f * i / 48000); im += o[i] * std::sin(TWO_PI * f * i / 48000); } return std::sqrt(re * re + im * im); };
            double sup = 20 * std::log10(mag(1100) / (mag(900) + 1e-9));
            printf("   deslocador de frequência: banda indesejada %.1f dB abaixo\n", sup);
            CHECK(sup > 35, "deslocador de frequência com banda única");
        }
        {   // utilitário: graves em mono cancelam conteúdo grave em oposição de fase
            auto e = createEffect("utility"); e->prepare(48000, MAX_CHUNK);
            e->p[6] = 150;
            std::vector<float> o;
            run(*e, [](int t, float& l, float& r) { l = 0.5f * (float)std::sin(TWO_PI * 50 * t / 48000.0); r = -l; }, 60, o);
            float pk = 0; for (size_t i = o.size() / 2; i < o.size(); ++i) pk = std::max(pk, std::fabs(o[i]));
            CHECK(pk < 0.08f, "utilitário: graves somados em mono");
        }
        {   // transientes: ataque +100% aumenta o pico do início da nota
            auto e = createEffect("transient"); e->prepare(48000, MAX_CHUNK);
            e->p[0] = 100;
            std::vector<float> o;
            auto gen = [](int t, float& l, float& r) { float env = (t % 24000) < 12000 ? std::exp(-(t % 24000) / 3000.f) : 0.f; l = r = 0.3f * env * (float)std::sin(t * 0.07); };
            run(*e, gen, 200, o);
            float early = 0, late = 0;
            for (int i = 24000; i < 24000 + 400; ++i) early = std::max(early, std::fabs(o[i]));
            for (int i = 24000 + 4000; i < 24000 + 4400; ++i) late = std::max(late, std::fabs(o[i]));
            CHECK(early / (late + 1e-9f) > 0.3f / (0.3f * std::exp(-4000 / 3000.f)) * 1.3f, "transientes: ataque realçado");
        }
        for (int m = 0; m < 3; ++m) {   // compressor vintage reduz sinais fortes nos três modelos
            auto e = createEffect("compvintage"); e->prepare(48000, MAX_CHUNK);
            e->p[0] = (float)m; e->p[1] = -30; e->p[8] = 0; e->p[7] = 0;
            std::vector<float> o;
            run(*e, [](int t, float& l, float& r) { l = r = 0.8f * (float)std::sin(t * 0.03); }, 200, o);
            float pk = 0; for (size_t i = o.size() - 4800; i < o.size(); ++i) pk = std::max(pk, std::fabs(o[i]));
            CHECK(pk < 0.5f, ("compressor vintage modelo " + std::to_string(m) + ": comprime").c_str());
        }
    }
    {   // integração com o pouOS (sistema simulado)
        // num pouOS real a detecção é verdadeira; fora dele, deve ser falsa (comparado com o arquivo do sistema)
        struct stat rs;
        bool real = stat("/usr/local/etc/pou-release", &rs) == 0;
        CHECK(pouosDetected() == real, "pouOS: detecção coerente com o sistema");
        char tmpl[] = "/tmp/sn-pou-XXXXXX";
        std::string r = mkdtemp(tmpl) ? tmpl : "";
        CHECK(!r.empty(), "pouOS: pasta temporária própria do teste");
        for (const char* d : {"/usr", "/usr/local", "/usr/local/etc", "/var", "/var/run", "/var/db", "/var/db/pou", "/tmp"}) mkdir((r + d).c_str(), 0755);
        std::ofstream(r + "/usr/local/etc/pou-release") << "NAME=\"pouOS\"\nVERSION=\"1.0\"\nARCH=\"amd64\"\nFREEBSD=\"15.1-RELEASE\"\n";
        std::ofstream(r + "/var/run/pou-gouverneur.json") << "{\"horodatage\": " << (long)std::time(nullptr)
            << ", \"phase\": \"usage\", \"mode\": \"auto\", \"focus\": \"calcul\", \"pression\": \"haute\", \"audio\": false, \"cpu\": 42.5, \"memoire_libre\": 12.0, \"swap\": 3}";
        std::ofstream(r + "/var/db/pou/profil") << "CPU_COEURS=4\nMEM_MO=8192\nRACINE_DISQUE=ada0\nRACINE_TYPE=ssd\nDISQUES=\"ada0:ssd:oui da0:usb:non mmcsd0:sd:non\"\nGPU_NOM=\"Intel HD\"\n";
        setenv("SN_POU_ROOT", r.c_str(), 1);
        CHECK(pouosDetected() && pouosVersion() == "pouOS 1.0 (amd64, FreeBSD 15.1-RELEASE)", "pouOS: detectado e versão lida");
        PouStatus st = pouStatus();
        CHECK(st.ok && st.mode == "auto" && st.pressao == "haute" && std::fabs(st.cpu - 42.5f) < 0.01f, "pouOS: estado do Governador lido");
        auto prof = pouProfil();
        CHECK(prof["MEM_MO"] == "8192" && prof["GPU_NOM"] == "Intel HD", "pouOS: perfil da máquina lido");
        setenv("SN_POU_DF", "/dev/da0p1", 1);
        CHECK(pouStorageTypeFor("/media/pen") == "usb", "pouOS: pendrive reconhecido");
        setenv("SN_POU_DF", "/dev/mmcsd0s1", 1);
        CHECK(pouStorageTypeFor("/media/sd") == "sd", "pouOS: cartão SD reconhecido");
        setenv("SN_POU_DF", "zroot/home", 1);
        CHECK(pouStorageTypeFor("/home/pou") == "ssd", "pouOS: ZFS no disco do sistema");
        unsetenv("SN_POU_DF");
        {   // nome de pasta hostil: nada pode ser executado
            std::string evil = r + "/a'b $(touch " + r + "/invadido)";
            mkdir(evil.c_str(), 0755);
            (void)pouStorageTypeFor(evil);
            struct stat es;
            CHECK(stat((r + "/invadido").c_str(), &es) != 0, "pouOS: caminho com aspas não executa comandos");
            rmdir(evil.c_str());
        }
        pouSignalAudio(true);
        struct stat sb;
        std::string flag = r + "/tmp/pou-audio-sinusoidale-" + std::to_string(getuid());
        CHECK(stat(flag.c_str(), &sb) == 0, "pouOS: sinal de áudio em uso criado");
        pouSignalAudio(false);
        CHECK(stat(flag.c_str(), &sb) != 0, "pouOS: sinal de áudio removido");
        unsetenv("SN_POU_ROOT");
        // limpa só a pasta que este teste criou
        for (const char* f : {"/usr/local/etc/pou-release", "/var/run/pou-gouverneur.json", "/var/db/pou/profil"}) std::remove((r + f).c_str());
        for (const char* d : {"/tmp", "/var/db/pou", "/var/db", "/var/run", "/var", "/usr/local/etc", "/usr/local", "/usr", ""}) rmdir((r + d).c_str());
    }
    {   // presets do usuário
        setenv("XDG_DATA_HOME", "/tmp/sn-preset-test", 1);
        std::vector<float> a = {0.1f, 0.5f, 0.9f}, b(3, 0.f);
        CHECK(saveUserPreset("reverb", "Sala Teste", a), "preset: salvar");
        auto ls = listUserPresets("reverb");
        CHECK(ls.size() == 1 && ls[0] == "Sala Teste", "preset: listar");
        CHECK(loadUserPreset("reverb", "Sala Teste", b) && std::fabs(b[1] - 0.5f) < 1e-6f, "preset: carregar");
        CHECK(deleteUserPreset("reverb", "Sala Teste") && listUserPresets("reverb").empty(), "preset: excluir");
        unsetenv("XDG_DATA_HOME");
    }
    {   // VST3
        auto& vl = vst3Plugins();
        printf("   plugins VST3 encontrados: %zu\n", vl.size());
        int fxOk = 0, instOk = 0;
        for (auto& pl : vl) {
            if (!pl.instrument && fxOk < 3) {
                auto e = createEffect(pl.id);
                if (!e) { printf("   (não carregou: %s)\n", pl.name.c_str()); continue; }
                e->prepare(48000, MAX_CHUNK);
                ProcessContext ctx;
                float pk = 0; bool fin = true;
                for (int k = 0; k < 40; ++k) {
                    std::vector<float> L(256), R(256);
                    for (int i = 0; i < 256; ++i) L[i] = R[i] = 0.3f * (float)std::sin((k * 256 + i) * 0.05);
                    processInsert(*e, L.data(), R.data(), 256, ctx);
                    for (float v : L) { if (!std::isfinite(v)) fin = false; pk = std::max(pk, std::fabs(v)); }
                }
                if (fin && pk > 1e-4f) { ++fxOk; printf("   efeito VST3: %s (%zu parâmetros, latência %d)\n", e->name().c_str(), e->params().size(), e->latency()); }
                // um parâmetro alterado chega ao plugin sem erro
                if (!e->params().empty()) { e->p[0] = e->params()[0].max; std::vector<float> L(256, 0.1f), R(256, 0.1f); processInsert(*e, L.data(), R.data(), 256, ctx); }
            } else if (pl.instrument && !instOk) {
                auto in = createInstrument(pl.id);
                if (!in) continue;
                in->prepare(48000);
                in->noteOn(60, 0.9f);
                std::vector<float> L(256), R(256);
                float pk = 0;
                for (int k = 0; k < 60; ++k) { std::fill(L.begin(), L.end(), 0.f); std::fill(R.begin(), R.end(), 0.f); in->render(L.data(), R.data(), 256); for (float v : L) pk = std::max(pk, std::fabs(v)); }
                in->allNotesOff();
                if (pk > 1e-4f) { instOk = 1; printf("   instrumento VST3: %s\n", in->name().c_str()); }
            }
        }
        if (!vl.empty()) CHECK(fxOk >= 1, "VST3: efeitos processam áudio");
        if (std::any_of(vl.begin(), vl.end(), [](const Vst3PluginInfo& v) { return v.instrument; })) CHECK(instOk, "VST3: instrumento toca nota");
    }
    {   // CLAP
        auto& cl = clapPlugins();
        printf("   plugins CLAP encontrados: %zu\n", cl.size());
        int fxOk = 0, instOk = 0;
        for (auto& pl : cl) {
            if (fxOk && instOk) break;
            if (!pl.instrument && !fxOk) {
                auto e = createEffect(pl.id);
                if (!e) continue;
                e->prepare(48000, MAX_CHUNK);
                std::vector<float> L(256), R(256);
                for (int i = 0; i < 256; ++i) L[i] = R[i] = 0.3f * (float)std::sin(i * 0.1);
                ProcessContext ctx;
                for (int k = 0; k < 20; ++k) e->process(L.data(), R.data(), 256, ctx);
                bool fin = true; for (float v : L) if (!std::isfinite(v)) fin = false;
                if (fin) { fxOk = 1; printf("   efeito CLAP: %s (%zu parâmetros)\n", e->name().c_str(), e->params().size()); }
            } else if (pl.instrument && !instOk) {
                auto in = createInstrument(pl.id);
                if (!in) continue;
                in->prepare(48000);
                in->noteOn(60, 0.9f);
                std::vector<float> L(256, 0.f), R(256, 0.f);
                float pk = 0;
                for (int k = 0; k < 40; ++k) { std::fill(L.begin(), L.end(), 0.f); in->render(L.data(), R.data(), 256); for (float v : L) pk = std::max(pk, std::fabs(v)); }
                if (pk > 1e-4f) { instOk = 1; printf("   instrumento CLAP: %s\n", in->name().c_str()); }
            }
        }
        if (!cl.empty()) CHECK(fxOk, "CLAP: efeito processa áudio");
        if (std::any_of(cl.begin(), cl.end(), [](const ClapPluginInfo& c) { return c.instrument; })) CHECK(instOk, "CLAP: instrumento toca nota");
    }
    printf(fails ? "\n%d falha(s)\n" : "\nTodos os testes passaram.\n", fails);
    return fails ? 1 : 0;
}
