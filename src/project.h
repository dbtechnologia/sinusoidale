// Sinusoïdale — modelo de dados do projeto
#pragma once
#include <atomic>
#include <memory>
#include "audiofile.h"
#include "dsp.h"
#include "spatial.h"
#include "generators.h"
#include "instruments.h"
#include "midifx.h"

namespace sn {

enum class TrackType { Audio = 0, Instrument = 1, Bus = 2, Master = 3, Stack = 4 };

struct AutoPoint {
    double beat = 0;
    float value = 0;
};

struct Region {
    int id = 0;
    std::string name;
    double start = 0, length = 4;   // tempos
    bool midi = true;
    std::vector<Note> notes;
    // áudio
    std::string samplePath;
    std::shared_ptr<Sample> sample;
    double offsetSec = 0, fadeIn = 0.005, fadeOut = 0.005;
    float gainDb = 0;
    bool muted = false;
    int color = -1;      // -1: cor da trilha
    // flex (áudio): esticar/transpor sem alterar a outra grandeza
    double stretch = 1.0;       // multiplicador de duração escolhido pelo usuário
    float transpose = 0;        // semitons
    bool followTempo = false;   // acompanha o andamento do projeto
    double sourceBpm = 0;       // andamento original detectado/informado
    std::shared_ptr<Sample> rendered;   // versão processada (gerada em segundo plano)
    std::string renderedKey;
    // pasta de takes (gravação em ciclo)
    struct Take {
        std::string samplePath;
        std::shared_ptr<Sample> sample;
    };
    std::vector<Take> takes;
    int activeTake = -1;
    // comping: trechos (segundos no arquivo dos takes) e o take escolhido para cada um
    struct CompSeg {
        double start, end;
        int take;
    };
    std::vector<CompSeg> comp;
    // flex pitch: notas detectadas no áudio e o deslocamento (semitons) aplicado a cada uma
    struct PitchNote {
        double start, end;   // segundos no arquivo
        float midi;          // altura detectada (mediana)
        float shift;         // correção aplicada
    };
    std::vector<PitchNote> pitchNotes;
    // geradores: 0 nenhum, 1 baterista, 2 músico de sessão
    int gen = 0;
    DrummerParams dp;
    SessionParams sp;
};

struct AutoLane {
    std::string target;   // "vol", "pan", "send:<n>", "fx:<slot>:<param>", "inst:<param>"
    std::vector<AutoPoint> pts;
    bool touching = false;   // usuário está mexendo no controle (modo toque)
};

struct Send {
    int bus = -1;       // id da trilha de bus
    float level = 0;    // linear 0..1
};

struct Track {
    int id = 0;
    std::string name;
    TrackType type = TrackType::Audio;
    int color = 0;
    float volDb = 0, pan = 0;
    // formato de canal e panorama
    int chanFormat = 2;        // 0 mono, 1 dual mono, 2 estéreo, 3 binaural (3D)
    int stereoPan = 0;         // estéreo: 0 balanço, 1 panorama estéreo (posição + largura)
    float panR = 1;            // dual mono: posição do canal direito (pan = canal esquerdo)
    float width = 1;           // panorama estéreo: largura 0..1
    float az = 0, el = 0, dist = 1.5f, spread = 60, room = 0.3f;   // binaural
    BinauralPanner bin[2];
    float dcX[2] = {}, dcY[2] = {};   // bloqueio de DC da saída do instrumento
    float mat[4] = {0, 0, 0, 0};   // matriz de ganho aplicada (suavizada; começa em silêncio)
    bool mute = false, solo = false, arm = false, monitor = false;
    int inputChannel = 2;   // 0 esquerdo, 1 direito, 2 estéreo
    std::vector<Region> regions;
    std::string instId;
    std::unique_ptr<Instrument> inst;
    std::vector<std::unique_ptr<MidiEffect>> midifx;
    std::vector<std::unique_ptr<Effect>> fx;
    Send sends[4];
    std::vector<AutoLane> lanes;
    int autoMode = 1;   // 0 desligada, 1 ler, 2 toque (grava enquanto você mexe)
    bool showAuto = false;
    int autoLane = 0;   // faixa exibida (índice em lanes)
    AutoLane* lane(const std::string& target, bool create = false);
    float height = 64;
    // estado de execução (motor de áudio)
    std::vector<float> bufL, bufR;
    std::vector<float> scL, scR;   // última saída (fonte de entrada lateral para outras trilhas)
    float lastGL = 0, lastGR = 0;
    IntDelay pdc, pdcOut;   // compensação de latência (após os efeitos / caminho para a saída)
    int latency() const { int l = 0; for (auto& e : fx) if (e && !e->bypass) l += e->latency(); return l; }
    std::atomic<float> peakL{0}, peakR{0};
    bool isBus() const { return type == TrackType::Bus; }
    bool isStack() const { return type == TrackType::Stack; }
    int parent = -1;          // id da pilha (trilha de somatória) que contém esta trilha
    // grade ao vivo: uma célula por cena (id 0 = vazia)
    std::vector<Region> cells;
    std::atomic<int> queuedCell{-1};    // -1 nada pendente, -2 parar, >=0 célula a lançar
    std::atomic<int> playingCell{-1};
    double cellStartBeat = 0, cellPendingBeat = -1;
    Region* cell(int scene) { return scene >= 0 && scene < (int)cells.size() && cells[scene].id ? &cells[scene] : nullptr; }
    bool collapsed = false;   // pilha recolhida na área de arranjo
};

struct TempoPoint {
    double beat = 0;
    double bpm = 120;
};

struct SigChange {
    int bar = 0;          // compasso (0 = primeiro)
    int num = 4, den = 4;
};

struct Marker {
    double beat = 0;
    std::string name;
};

struct Project {
    std::string name = "Sem título";
    std::string path;   // arquivo .sinus
    double bpm = 120;
    int tsNum = 4, tsDen = 4;
    int keyRoot = 0;
    bool keyMinor = false;
    int panLaw = 0;   // ver panLawNames()
    std::vector<std::unique_ptr<Track>> tracks;
    std::unique_ptr<Track> master;
    bool loopOn = false;
    double loopStart = 0, loopEnd = 16;
    std::vector<Marker> markers;
    std::vector<TempoPoint> tempoMap;   // mudanças de andamento depois do início (o 'bpm' vale a partir do tempo 0)
    std::vector<SigChange> sigChanges;  // mudanças de fórmula de compasso (tsNum/tsDen valem a partir do compasso 1)
    int scenes = 8;       // linhas da grade ao vivo
    int liveQuant = 2;    // quantização de lançamento: 0 imediato, 1 tempo, 2 compasso
    int nextId = 1;

    Project();
    int newId() { return nextId++; }
    Track* findTrack(int id);
    Region* findRegion(int id, Track** owner = nullptr);
    double beatsPerBar() const { return tsNum * 4.0 / tsDen; }
    double endBeat() const;
    double beatsToSec(double b) const { return b * 60.0 / bpm; }   // duração no andamento base
    double secToBeats(double s) const { return s * bpm / 60.0; }
    // mapa de andamento
    double tempoAt(double beat) const;
    double nextTempoChange(double beat) const;   // próximo ponto depois de 'beat' (ou 1e18)
    double beatToSec(double beat) const;         // posição absoluta em segundos
    double secToBeat(double sec) const;
    double durationSec(double startBeat, double beats) const { return beatToSec(startBeat + beats) - beatToSec(startBeat); }
    double beatsForDuration(double startBeat, double sec) const { return secToBeat(beatToSec(startBeat) + sec) - startBeat; }
    // compassos
    void sigAtBar(int bar, int& num, int& den) const;
    double barToBeat(int bar) const;
    void beatToBar(double beat, int& bar, double& beatInBar, int& num, int& den) const;
    double barLengthAt(double beat) const;
    std::string projectDir() const;
    std::string audioDir() const;   // cria se necessário
};

std::unique_ptr<Track> makeTrack(Project& p, TrackType type, const std::string& instId = "");
void prepareTrack(Track& t, double sr, int maxBlock);
void prepareProject(Project& p, double sr, int maxBlock);
float evalAutomation(const std::vector<AutoPoint>& pts, double beat, float def);
// nome, faixa e valor atual de um alvo de automação
struct LaneInfo {
    std::string name;
    float min = 0, max = 1, def = 0;
    bool log = false, valid = false;
};
LaneInfo laneInfo(Track& t, const std::string& target);
float* laneValuePtr(Track& t, const std::string& target);
void fxSlotRemoved(Track& t, int slot);
void fxSlotsSwapped(Track& t, int a, int b);
void recordAutomation(Track& t, const std::string& target, double beat, float value);
// amostra efetivamente tocada (processada pelo flex, se houver)
inline const Sample* playSample(const Region& r) { return r.rendered ? r.rendered.get() : r.sample.get(); }
double regionTimeRatio(const Region& r, double bpm);
std::string regionRenderKey(const Region& r, double bpm);
bool hasPitchEdits(const Region& r);
void buildComp(Region& r);   // monta a amostra "comp" a partir dos takes (ou volta ao take ativo)
void regenerateRegion(Region& r, const Project& p, std::string* err = nullptr);

std::string serializeProject(const Project& p);
bool deserializeProject(const std::string& text, Project& p, std::string& err);
bool saveProjectFile(const Project& p, const std::string& path, std::string& err);
bool loadProjectFile(const std::string& path, Project& p, std::string& err);

}  // namespace sn
