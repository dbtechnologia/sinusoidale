// Sinusoïdale — aplicação e interface gráfica (Dear ImGui)
#pragma once
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>
#include "engine.h"
#include "imgui.h"
#include "analysis.h"
#include "midiin.h"
#include "project.h"
#include "pouos.h"

struct SDL_Window;

namespace sn {

struct Settings {
    AudioSettings audio;
    float uiScale = 1.0f;
    std::vector<std::string> midiDevices;
    std::string lastDir;
    std::vector<std::string> recent;
    bool countIn = true;
    bool autosave = true;
    bool showWelcome = true;
    bool pouStudio = true;   // pouOS: Governador em potência máxima enquanto toca ou grava
    float recLatencyMs = -1;   // -1 = automático (estimado pelo dispositivo)
    float inspectorW = 260, browserW = 290, bottomH = 330;   // tamanhos dos painéis (pixels sem escala)
    bool pdc = true;
    int monitorMode = 0;   // modo de monitoração da saída (ver Engine::monitorMode)
    int theme = 0;
    void load();
    void save() const;
    static std::string configDir();
};

class FileDialog {
public:
    enum Mode { Open, Save, Folder };
    void open(const std::string& title, Mode mode, const std::vector<std::string>& exts, const std::string& startDir,
              std::function<void(const std::string&)> cb, const std::string& defaultName = "");
    void draw();
    bool isOpen() const { return open_; }
    std::string currentDir() const { return dir_; }

private:
    void refresh();
    bool open_ = false, needOpen_ = false;
    std::string title_, dir_, name_, filter_;
    Mode mode_ = Open;
    std::vector<std::string> exts_;
    std::vector<std::pair<std::string, bool>> entries_;
    std::function<void(const std::string&)> cb_;
    int selected_ = -1;
};

class App {
public:
    App();
    ~App();
    bool init(SDL_Window* win);
    void frame();               // desenha uma tela inteira
    bool wantsQuit() const { return quit_; }
    // pouOS: a tela precisa ser redesenhada continuamente (transporte tocando ou gravando)
    bool animating() const { return engine_.isPlaying() || engine_.isRecording(); }
    void requestQuit();
    void openFileFromArgs(const std::string& path);
    void loadDemo();
    void showMixer() { showBottom_ = true; bottomTab_ = 1; }
    // abre a janela do instrumento da trilha n e as janelas de efeito dela (para capturas e testes de interface)
    void showPluginsOf(int n) {
        if (!proj_ || n < 0 || n >= (int)proj_->tracks.size()) return;
        Track& t = *proj_->tracks[n];
        if (t.inst) instWinTrack_ = t.id;
        for (int i = 0; i < (int)t.fx.size(); ++i) { FxWin w; w.track = t.id; w.slot = i; w.open = true; fxWins_.push_back(w); }
    }

private:
    // ----- projeto / edição
    void newProject(bool withTemplate);
    bool openProject(const std::string& path);
    bool saveProject(const std::string& path);
    void saveOrAsk();
    void installProject(std::unique_ptr<Project> p);
    void commit(const char* what);
    void undo();
    void redo();
    void restoreState(const std::string& s);
    Track* selTrack();
    Region* editRegion(Track** owner = nullptr);
    Track* addTrack(TrackType type, const std::string& inst = "", bool select = true);
    void deleteTrack(int id);
    void createStack();
    void dissolveStack(int id);
    void duplicateTrack(int id);
    void addEffect(Track* t, const std::string& id);
    void importAudio(const std::string& path, Track* target, double beat);
    void importMidi(const std::string& path);
    void exportMidi(const std::string& path);
    void doExport();
    void createDrummerRegion(Track* t, double beat, double bars);
    void createSessionRegion(Track* t, double beat, double bars);
    void deleteSelectedRegions();
    void duplicateSelectedRegions();
    void splitAtPlayhead();
    void copyRegions();
    void pasteRegions();
    void selectAllRegions();
    void joinSelectedRegions();
    void bounceTrackInPlace(Track* t);
    void setStatus(const std::string& s, bool error = false);

    // ----- transporte
    void togglePlay();
    void toggleRecord();
    void finishRecording();
    void goToStart();
    void pollRecording();

    // ----- desenho
    void applyTheme();
    void drawMenuBar();
    void drawTransport();
    void drawInspector(float w, float h);
    void drawArrange(float w, float h);
    void drawBrowser(float w, float h);
    void drawBottom(float w, float h);
    void drawMixer(float h);
    void drawChannelStrip(Track& t, float h, bool master);
    void drawPianoRoll(Region& r, Track& t, float w, float h);
    void drawStepSequencer(Region& r, Track& t, float w, float h);
    void drawAudioEditor(Region& r, Track& t, float w, float h);
    void drawDrummerEditor(Region& r, Track& t, float w);
    void drawSessionEditor(Region& r, Track& t, float w);
    void drawPluginWindows();
    void drawInstrumentWindow();
    void drawParamKnobs(std::vector<float>& vals, const std::vector<ParamInfo>& ps, const char* idPrefix,
                        bool grouped, bool* changed, Track* autoTrack = nullptr, const char* autoPrefix = nullptr,
                        int indexOffset = 0);
    void drawPreferences();
    void drawExportDialog();
    void drawTuner();
    void drawKeyboardWindow();
    void drawShortcuts();
    void drawAbout();
    void drawEffectMenu(Track* t);
    // --- recursos da versão 1.1
    void scheduleRender(Region& r);
    void refreshFlex();
    void pollRenderJobs();
    double audioMaxBeats(const Region& r) const;
    void setRegionStretch(Region& r, double newStretch);
    void autoTouch(Track& t, const std::string& target, bool active, float value);
    void drawAutomationTargetMenu(Track& t);
    void addMidiEffect(Track* t, const std::string& id);
    void drawMidiEffectMenu(Track* t);
    void runMasteringAssistant();
    void drawMasteringWindow();
    void drawLoudnessWindow();
    void sliceToPads(Track* t, const std::string& path);
    void drawPadKit(Track& t);
    void drawDrawbars(Track& t);
    // integração com o pouOS
    void pollPouOS();
    void leavePouStudio(bool wait = false);
    std::string pouStorageCached(const std::string& path);
    void drawPouPanel();
    // formato de canal e panorama
    void setChanFormat(Track& t, int fmt);
    void setEffectChanMode(Effect& e, int mode);
    void drawPanner(Track& t, bool compact);
    void drawChanFormatMenu(Track& t);
    // barra de presets: fábrica (opcional) + usuário, salvar, excluir, copiar/colar e comparação A/B
    void drawPresetBar(const std::string& typeId, std::vector<float>& vals, Instrument* factory, const char* id);
    void drawWelcome();
    void newFromTemplate(int which);
    void help(const char* text);
    void drawQuickHelp();
    void selectTake(Region& r, int idx);
    void drawLiveGrid(float w, float h);
    void launchCell(Track& t, int scene);
    void launchScene(int scene);
    void drawScore(Region& r, Track& t, float w, float h);
    void handleShortcuts();
    void handleMusicalTyping();
    void handleMidiMessage(const MidiMessage& m);

    // utilidades de tempo
    double snapBeat(double b) const;
    double gridBeats() const;
    std::string positionString(double beat) const;
    ImU32 trackColor(const Track& t, float alpha = 1.f) const;
    ImU32 regionColor(const Region& r, const Track& t, float alpha = 1.f) const;

    SDL_Window* win_ = nullptr;
    Engine engine_;
    MidiInput midi_;
    Settings settings_;
    std::unique_ptr<Project> proj_;
    bool quit_ = false, confirmQuit_ = false, dirty_ = false;

    // desfazer
    std::vector<std::string> undoStack_;
    int undoIdx_ = -1;

    // seleção
    int selTrackId_ = -1;
    std::set<int> selTracks_;   // seleção múltipla de trilhas (Ctrl+clique)
    std::set<int> selRegions_;
    int editRegionId_ = -1;
    std::vector<std::pair<int, Region>> clipboard_;   // (tipo de trilha, região)

    // visualização
    float pxPerBeat_ = 28.f;
    float arrScrollX_ = 0;
    float vZoom_ = 1.f;          // zoom vertical do arranjo (multiplica a altura das trilhas)
    float arrScrollY_ = 0;
    float rollScrollY_ = -1;     // -1: centralizar nas notas
    float rollPxPerBeat_ = 80.f, rollScrollX_ = 0, rollRowH_ = 14.f;
    bool rollScrollToNotes_ = true;
    int snapIdx_ = 3;        // 1/16
    bool snapOn_ = true;
    bool showInspector_ = true, showBrowser_ = false, showBottom_ = true;
    int bottomTab_ = 0;      // 0 editor, 1 mixer
    float bottomH_ = 330.f;
    bool followPlayhead_ = true;
    bool pencil_ = false;
    float noteLen_ = 0.25f;
    int editorMode_ = 0;     // 0 piano roll, 1 sequenciador de passos (bateria)

    // interação na área de arranjo
    enum Drag { DragNone, DragMove, DragResizeR, DragResizeL, DragLoop, DragPlayhead, DragAuto, DragBox, DragNewRegion, DragTempo };
    int dragTempoIdx_ = -1;
    int sigBar_ = 0, sigNum_ = 4, sigDen_ = 4;
    Drag drag_ = DragNone;
    ImVec2 dragStart_;
    double dragBeat0_ = 0;
    int dragTrackRow0_ = 0;
    int dragAutoIdx_ = -1, dragAutoTrack_ = -1;
    std::map<int, std::pair<double, double>> dragOrig_;   // região -> (início, duração)
    double dragDeltaBeats_ = 0;
    int dragDeltaRows_ = 0;
    bool dragCopy_ = false;
    int renameTrackId_ = -1;
    char renameBuf_[128] = {};

    // interação no piano roll
    enum NoteDrag { NDNone, NDMove, NDResize, NDBox, NDVel, NDDraw };
    NoteDrag ndrag_ = NDNone;
    ImVec2 ndStart_, ndCur_;
    std::vector<Note> ndOrig_;
    int ndAnchor_ = -1;
    int previewNote_ = -1;

    // janelas
    struct FxWin { int track; int slot; bool open; bool midi = false; };
    std::vector<FxWin> fxWins_;
    int instWinTrack_ = -1;
    bool showPrefs_ = false, showExport_ = false, showTuner_ = false, showKeyboard_ = false;
    bool showShortcuts_ = false, showAbout_ = false;
    FileDialog fileDlg_;

    // exportação
    int expBits_ = 1;        // 0:16 1:24 2:32f
    int expFormat_ = 0;      // índice em audioFormats()
    float expQuality_ = 0.7f;
    bool expDither_ = true;
    int expChannels_ = 0;    // 0 estéreo, 1 mono, 2 dual mono (dois arquivos), 3 binaural para fones
    int expRange_ = 0;       // 0 projeto, 1 ciclo
    bool expNormalize_ = false, expStems_ = false;
    float expTail_ = 2.f;
    std::string expPath_;

    // gravação em curso
    std::vector<float> recAudio_;
    bool wasRecording_ = false;

    // teclado musical
    int kbOctave_ = 4;
    int kbVelocity_ = 100;
    std::map<int, int> kbHeld_;      // tecla ImGui -> nota
    bool sustainOn_ = false;

    // estado da interface
    std::string status_;
    bool statusErr_ = false;
    double statusTime_ = 0;
    std::vector<double> tunerHistory_;
    std::vector<float> tunerBuf_;
    float tunerHz_ = 0;
    double lastTunerUpdate_ = 0;
    double lastAutosave_ = 0;
    char chordBuf_[256] = {};
    int chordBufRegion_ = -1;
    std::vector<std::string> midiDevList_;

    // flex (renderização em segundo plano)
    struct RenderJob {
        int regionId;
        std::string key;
        std::future<std::shared_ptr<Sample>> fut;
    };
    std::vector<RenderJob> renderJobs_;
    std::map<std::string, std::shared_ptr<Sample>> renderCache_;
    // masterização e loudness
    bool showMastering_ = false, showLoudness_ = false;
    int masterTarget_ = 0, masterChar_ = 0;
    float masterAmount_ = 0.7f;
    bool masterDone_ = false, masterAB_ = false;
    LoudnessResult masterBefore_, masterAfter_;
    LoudnessMeter lmeter_;
    std::vector<float> tapBuf_;
    std::vector<float> lufsHistory_;
    double lastLufsSample_ = 0;
    // bateria de amostras
    int selPad_ = 0;
    // boas-vindas e ajuda
    bool showWelcome_ = false, quickHelp_ = false;
    bool pouos_ = false, pouStudioOn_ = false;
    PouStatus pouStatus_;
    std::string pouPrevMode_ = "auto";
    double pouPoll_ = -10, pouIdleSince_ = 0, pouWarnT_ = -100, pouStoreT_ = -100;
    std::string pouStorePath_, pouStoreType_;
    std::string helpText_;
    float swing_ = 0;
    std::vector<float> paramClipboard_;
    int dualEdit_ = 0;
    std::map<const void*, std::vector<float>> specSmooth_;
    std::string paramClipboardType_;
    std::map<std::string, std::vector<float>> abSlot_;
    char presetNameBuf_[96] = {};
    bool liveView_ = false;
    int audioEdMode_ = 0;   // 0 forma de onda, 1 comping, 2 flex pitch
    int compDragTake_ = -1;
    double compDragA_ = 0;
    int pitchDragIdx_ = -1;
    float pitchDragOrig_ = 0;
    std::map<int, std::vector<DetectedNote>> pitchCurves_;
    void drawCompEditor(Region& r, Track& t, float w, float h);
    void drawFlexPitch(Region& r, Track& t, float w, float h);
    int cellMenuTrack_ = -1, cellMenuScene_ = -1;
};

ImU32 trackPaletteColor(int idx);
ImU32 colorWithAlpha(ImU32 c, float a);

// widgets personalizados
namespace ui {
bool Knob(const char* id, float* v, float mn, float mx, float def, const char* fmt, bool log = false, float size = 38.f,
          const char* label = nullptr);
bool Fader(const char* id, float* db, float h, float w = 18.f);
bool SpatialPad(const char* id, float* az, float* dist, float spread, float size);
void Meter(float peakL, float peakR, float h, float w = 10.f);
bool ToggleButton(const char* label, bool* v, ImU32 onColor, ImVec2 size = ImVec2(0, 0));
// Barra de rolagem com zoom: arrastar o meio rola; arrastar as pontas estica/encolhe a área visível (zoom).
// scroll em pixels de conteúdo, zoom em pixels por unidade, content em unidades, viewPx = tamanho visível.
bool ZoomScrollbar(const char* id, float* scroll, float* zoom, double content, float viewPx, ImVec2 size, bool horizontal,
                   float minZoom, float maxZoom);
// Reduz o texto à largura disponível com reticências (respeita UTF-8)
std::string Ellipsize(const std::string& s, float maxWidth);
void TextEllipsis(const std::string& s, float maxWidth);
// Mantém o próximo item na mesma linha só se couber
void SameLineIfFits(float nextWidth, float spacing = -1.f);
// Rótulo à esquerda numa coluna proporcional; o próximo controle ocupa o resto da linha
void LabelRow(const char* label);
// Divisória arrastável (vertical = separa colunas)
bool Splitter(const char* id, bool vertical, float thickness, float length, float* value, float minV, float maxV, float sign = 1.f);
}  // namespace ui

}  // namespace sn
