// Sinusoïdale — núcleo da aplicação: projeto, desfazer, transporte, atalhos, layout
#include "app.h"
#include <SDL.h>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include "imgui_internal.h"
#include "midifile.h"
#include "soundbank.h"
#include "nlohmann/json.hpp"

namespace sn {
namespace fs = std::filesystem;
using json = nlohmann::json;

static const ImU32 kTrackColors[12] = {
    IM_COL32(64, 196, 186, 255), IM_COL32(92, 156, 236, 255), IM_COL32(150, 120, 230, 255), IM_COL32(214, 104, 196, 255),
    IM_COL32(232, 96, 112, 255), IM_COL32(240, 140, 72, 255), IM_COL32(236, 196, 80, 255), IM_COL32(168, 210, 84, 255),
    IM_COL32(84, 196, 120, 255), IM_COL32(120, 176, 196, 255), IM_COL32(196, 160, 132, 255), IM_COL32(160, 166, 180, 255)};

static ImU32 withAlpha(ImU32 c, float a) { return (c & 0x00FFFFFF) | ((ImU32)(a * 255) << 24); }
ImU32 trackPaletteColor(int i) { return kTrackColors[(i % 12 + 12) % 12]; }
ImU32 colorWithAlpha(ImU32 c, float a) { return withAlpha(c, a); }

// ---------------------------------------------------------------------------
std::string Settings::configDir() {
    const char* x = std::getenv("XDG_CONFIG_HOME");
    const char* h = std::getenv("HOME");
    std::string d = x && *x ? std::string(x) : std::string(h ? h : "/tmp") + "/.config";
    return d + "/sinusoidale";
}

void Settings::load() {
    std::ifstream f(configDir() + "/settings.json");
    if (!f) return;
    try {
        json j = json::parse(f);
        audio.backend = j.value("backend", "");
        audio.outputDevice = j.value("outputDevice", -1);
        audio.inputDevice = j.value("inputDevice", -1);
        audio.enableInput = j.value("enableInput", true);
        audio.sampleRate = j.value("sampleRate", 48000);
        audio.bufferSize = j.value("bufferSize", 256);
        uiScale = j.value("uiScale", 1.0f);
        midiDevices = j.value("midiDevices", std::vector<std::string>{});
        lastDir = j.value("lastDir", "");
        recent = j.value("recent", std::vector<std::string>{});
        countIn = j.value("countIn", true);
        autosave = j.value("autosave", true);
        showWelcome = j.value("showWelcome", true);
        pouStudio = j.value("pouStudio", true);
        recLatencyMs = j.value("recLatencyMs", -1.0f);
        pdc = j.value("pdc", true);
        inspectorW = j.value("inspectorW", 260.f);
        browserW = j.value("browserW", 290.f);
        bottomH = j.value("bottomH", 330.f);
        theme = j.value("theme", 0);
    } catch (...) {
    }
}

void Settings::save() const {
    std::error_code ec;
    fs::create_directories(configDir(), ec);
    json j{{"backend", audio.backend}, {"outputDevice", audio.outputDevice}, {"inputDevice", audio.inputDevice},
           {"enableInput", audio.enableInput}, {"sampleRate", audio.sampleRate}, {"bufferSize", audio.bufferSize},
           {"uiScale", uiScale}, {"midiDevices", midiDevices}, {"lastDir", lastDir}, {"recent", recent},
           {"countIn", countIn}, {"autosave", autosave}, {"theme", theme}, {"showWelcome", showWelcome}, {"pouStudio", pouStudio}, {"recLatencyMs", recLatencyMs}, {"pdc", pdc},
           {"inspectorW", inspectorW}, {"browserW", browserW}, {"bottomH", bottomH}};
    std::ofstream f(configDir() + "/settings.json");
    f << j.dump(2);
}

// ---------------------------------------------------------------------------
App::App() : proj_(new Project) {}

App::~App() {
    leavePouStudio(true);
    midi_.closeAll();
    engine_.shutdown();
    settings_.save();
}

bool App::init(SDL_Window* win) {
    win_ = win;
    settings_.load();
    applyTheme();
    {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        engine_.project = proj_.get();
    }
    if (!engine_.start(settings_.audio)) {
        AudioSettings def;
        if (!engine_.start(def)) {
            // sem dispositivo: usa o backend nulo para que o transporte e a edição continuem funcionando
            std::string err = engine_.lastError;
            def.backend = "Null";
            def.enableInput = false;
            engine_.start(def);
            setStatus(err + " Abra Preferências para escolher outro dispositivo.", true);
        }
    }
    midi_.onMessage = [this](const MidiMessage& m) { handleMidiMessage(m); };
    for (auto& d : settings_.midiDevices) { std::string e; midi_.open(d, e); }
    if (settings_.midiDevices.empty())   // abre automaticamente o primeiro controlador encontrado
        for (auto& d : MidiInput::listDevices()) { std::string e; if (midi_.open(d, e)) break; }
    newProject(true);
    showWelcome_ = settings_.showWelcome;
    engine_.pdcEnabled = settings_.pdc;
    engine_.monitorMode = settings_.monitorMode;
    pouos_ = pouosDetected();
    lmeter_.reset((int)engine_.sampleRate());
    return true;
}

void App::applyTheme() {
    ImGuiStyle& st = ImGui::GetStyle();
    st = ImGuiStyle();
    st.WindowRounding = 4; st.FrameRounding = 3; st.GrabRounding = 3; st.TabRounding = 3; st.PopupRounding = 4;
    st.ScrollbarRounding = 4; st.ChildRounding = 3;
    st.FramePadding = ImVec2(6, 3); st.ItemSpacing = ImVec2(6, 4); st.WindowPadding = ImVec2(8, 8);
    st.FontScaleMain = settings_.uiScale;
    ImVec4* c = st.Colors;
    bool light = settings_.theme == 1;
    auto rgb = [](int r, int g, int b, float a = 1.f) { return ImVec4(r / 255.f, g / 255.f, b / 255.f, a); };
    if (!light) {
        c[ImGuiCol_Text] = rgb(222, 226, 232);
        c[ImGuiCol_TextDisabled] = rgb(130, 136, 148);
        c[ImGuiCol_WindowBg] = rgb(30, 34, 42);
        c[ImGuiCol_ChildBg] = rgb(26, 29, 36);
        c[ImGuiCol_PopupBg] = rgb(34, 38, 47, 0.98f);
        c[ImGuiCol_Border] = rgb(52, 58, 70);
        c[ImGuiCol_FrameBg] = rgb(42, 47, 58);
        c[ImGuiCol_FrameBgHovered] = rgb(54, 60, 74);
        c[ImGuiCol_FrameBgActive] = rgb(62, 70, 86);
        c[ImGuiCol_TitleBg] = rgb(24, 27, 33);
        c[ImGuiCol_TitleBgActive] = rgb(36, 41, 51);
        c[ImGuiCol_MenuBarBg] = rgb(24, 27, 33);
        c[ImGuiCol_Button] = rgb(48, 54, 66);
        c[ImGuiCol_ButtonHovered] = rgb(62, 70, 86);
        c[ImGuiCol_ButtonActive] = rgb(76, 86, 104);
        c[ImGuiCol_Header] = rgb(52, 92, 104);
        c[ImGuiCol_HeaderHovered] = rgb(60, 112, 124);
        c[ImGuiCol_HeaderActive] = rgb(64, 132, 140);
        c[ImGuiCol_CheckMark] = rgb(64, 210, 196);
        c[ImGuiCol_SliderGrab] = rgb(64, 196, 186);
        c[ImGuiCol_SliderGrabActive] = rgb(255, 196, 92);
        c[ImGuiCol_Tab] = rgb(38, 43, 53);
        c[ImGuiCol_TabHovered] = rgb(60, 112, 124);
        c[ImGuiCol_TabSelected] = rgb(48, 86, 98);
        c[ImGuiCol_Separator] = rgb(52, 58, 70);
        c[ImGuiCol_ScrollbarBg] = rgb(24, 27, 33);
        c[ImGuiCol_ScrollbarGrab] = rgb(58, 64, 78);
    } else {
        ImGui::StyleColorsLight(&st);
        c[ImGuiCol_Header] = rgb(150, 210, 206);
        c[ImGuiCol_CheckMark] = rgb(20, 140, 130);
    }
}

void App::setStatus(const std::string& s, bool error) {
    status_ = s;
    statusErr_ = error;
    statusTime_ = ImGui::GetTime();
}

ImU32 App::trackColor(const Track& t, float a) const { return withAlpha(kTrackColors[(t.color % 12 + 12) % 12], a); }
ImU32 App::regionColor(const Region& r, const Track& t, float a) const {
    return withAlpha(kTrackColors[((r.color >= 0 ? r.color : t.color) % 12 + 12) % 12], a);
}

double App::gridBeats() const {
    static const double g[] = {4, 2, 1, 0.25, 0.5, 0.125, 1.0 / 3, 1.0 / 6, 1.0 / 12};
    return g[clampv(snapIdx_, 0, 8)] * (snapIdx_ == 0 ? proj_->beatsPerBar() / 4.0 : 1.0);
}

double App::snapBeat(double b) const {
    if (!snapOn_ || ImGui::GetIO().KeyAlt) return std::max(0.0, b);
    double g = gridBeats();
    return std::max(0.0, std::round(b / g) * g);
}

std::string App::positionString(double beat) const {
    double b = std::max(0.0, beat);
    int bar, num, den;
    double inBar;
    proj_->beatToBar(b, bar, inBar, num, den);
    double beatLen = 4.0 / den;
    int bt = (int)(inBar / beatLen + 1e-9);
    double inBeat = inBar - bt * beatLen;
    int sub = (int)(inBeat / (beatLen / 4) + 1e-9);
    int tick = (int)((inBeat - sub * beatLen / 4) / (beatLen / 4) * 240);
    char buf[48];
    snprintf(buf, sizeof buf, "%3d . %d . %d . %03d", bar + 1, bt + 1, sub + 1, tick);
    return buf;
}

// ---------------------------------------------------------------------------
void App::installProject(std::unique_ptr<Project> p) {
    prepareProject(*p, engine_.sampleRate(), MAX_CHUNK);
    std::unique_ptr<Project> old;
    {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        old = std::move(proj_);
        proj_ = std::move(p);
        engine_.project = proj_.get();
    }
    if (!proj_->findTrack(selTrackId_)) selTrackId_ = proj_->tracks.empty() ? -1 : proj_->tracks.front()->id;
    engine_.liveTrack = selTrackId_;
    std::set<int> keep;
    for (int id : selRegions_) if (proj_->findRegion(id)) keep.insert(id);
    selRegions_ = keep;
    if (!proj_->findRegion(editRegionId_)) editRegionId_ = -1;
    refreshFlex();
}

void App::newProject(bool withTemplate) {
    auto p = std::make_unique<Project>();
    if (withTemplate) {
        auto bus = makeTrack(*p, TrackType::Bus);
        bus->name = "Reverb";
        bus->fx.push_back(createEffect("reverb"));
        bus->fx.back()->p[4] = 1.0f;   // 100% molhado em bus de envio
        auto drum = makeTrack(*p, TrackType::Instrument, "drums");
        drum->sends[0] = {bus->id, 0.15f};
        auto syn = makeTrack(*p, TrackType::Instrument, "synth");
        syn->inst->loadPreset(1);
        syn->name = "Pad quente";
        syn->sends[0] = {bus->id, 0.3f};
        auto aud = makeTrack(*p, TrackType::Audio);
        aud->sends[0] = {bus->id, 0.1f};
        int drumId = drum->id;
        p->tracks.push_back(std::move(drum));
        p->tracks.push_back(std::move(syn));
        p->tracks.push_back(std::move(aud));
        p->tracks.push_back(std::move(bus));
        p->master->fx.push_back(createEffect("limiter"));
        selTrackId_ = drumId;
    } else {
        selTrackId_ = -1;
    }
    selRegions_.clear();
    editRegionId_ = -1;
    arrScrollX_ = 0;
    engine_.stopTransport();
    engine_.setPosition(0);
    installProject(std::move(p));
    undoStack_.clear();
    undoIdx_ = -1;
    commit("novo projeto");
    dirty_ = false;
    fxWins_.clear();
    instWinTrack_ = -1;
}

bool App::openProject(const std::string& path) {
    auto p = std::make_unique<Project>();
    std::string err;
    if (!loadProjectFile(path, *p, err)) { setStatus(err, true); return false; }
    engine_.stopTransport();
    engine_.setPosition(0);
    selRegions_.clear();
    editRegionId_ = -1;
    selTrackId_ = p->tracks.empty() ? -1 : p->tracks.front()->id;
    fxWins_.clear();
    instWinTrack_ = -1;
    installProject(std::move(p));
    undoStack_.clear();
    undoIdx_ = -1;
    commit("abrir");
    dirty_ = false;
    auto& rc = settings_.recent;
    rc.erase(std::remove(rc.begin(), rc.end(), path), rc.end());
    rc.insert(rc.begin(), path);
    if (rc.size() > 10) rc.resize(10);
    settings_.lastDir = fs::path(path).parent_path().string();
    settings_.save();
    setStatus("Projeto aberto: " + path);
    return true;
}

bool App::saveProject(const std::string& path) {
    std::string p = path;
    if (fs::path(p).extension() != ".sinus") p += ".sinus";
    std::string oldDir = proj_->path.empty() ? "" : proj_->projectDir();
    proj_->path = p;
    if (proj_->name == "Sem título") proj_->name = fs::path(p).stem().string();
    // copia gravações feitas antes do primeiro salvamento para a pasta do projeto
    std::string audioDir = proj_->audioDir();
    for (auto& t : proj_->tracks)
        for (auto& r : t->regions) {
            if (r.midi || r.samplePath.empty()) continue;
            fs::path src(r.samplePath);
            std::error_code ec;
            if (src.parent_path().filename() == "Audio" && src.parent_path().string() != audioDir &&
                (oldDir.empty() || src.parent_path().string() == oldDir + "/Audio")) {
                fs::path dst = fs::path(audioDir) / src.filename();
                if (!fs::exists(dst, ec)) fs::copy_file(src, dst, ec);
                if (!ec) { r.samplePath = dst.string(); if (r.sample) r.sample->path = r.samplePath; }
            }
        }
    std::string err;
    if (!saveProjectFile(*proj_, p, err)) { setStatus(err, true); return false; }
    dirty_ = false;
    auto& rc = settings_.recent;
    rc.erase(std::remove(rc.begin(), rc.end(), p), rc.end());
    rc.insert(rc.begin(), p);
    if (rc.size() > 10) rc.resize(10);
    settings_.lastDir = fs::path(p).parent_path().string();
    settings_.save();
    setStatus("Projeto salvo: " + p);
    return true;
}

void App::saveOrAsk() {
    if (!proj_->path.empty()) { saveProject(proj_->path); return; }
    std::string start = settings_.lastDir.empty() ? proj_->projectDir() : settings_.lastDir;
    std::error_code ec;
    fs::create_directories(start, ec);
    fileDlg_.open("Salvar projeto", FileDialog::Save, {".sinus"}, start,
                  [this](const std::string& path) {
                      // cada projeto ganha a própria pasta (com subpasta Audio)
                      fs::path p(path);
                      std::string stem = p.stem().string();
                      fs::path dir = p.parent_path();
                      if (dir.filename() != stem) dir /= stem;
                      std::error_code e;
                      fs::create_directories(dir, e);
                      saveProject((dir / (stem + ".sinus")).string());
                  },
                  proj_->name + ".sinus");
}

void App::requestQuit() {
    if (dirty_) confirmQuit_ = true;
    else quit_ = true;
}

void App::loadDemo() {
    newProject(true);
    Track* drums = nullptr;
    Track* pad = nullptr;
    for (auto& t : proj_->tracks) {
        if (t->instId == "drums") drums = t.get();
        if (t->instId == "synth") pad = t.get();
    }
    proj_->bpm = 96;
    createDrummerRegion(drums, 0, 8);
    if (Region* r = editRegion()) { r->dp.genre = 5; r->name = "Baterista — Bossa nova"; regenerateRegion(*r, *proj_); }
    selTrackId_ = pad->id;
    createSessionRegion(pad, 0, 8);
    if (Region* r = editRegion()) { r->sp.chords = "Cmaj7 A7 Dm7 G7 Em7 A7 Dm7 G7"; r->sp.style = 6; r->name = "Sessão — Pad"; regenerateRegion(*r, *proj_); }
    Track* keys = addTrack(TrackType::Instrument, "synth");
    keys->inst->loadPreset(6);
    keys->name = "Piano elétrico";
    createSessionRegion(keys, 0, 8);
    if (Region* r = editRegion()) { r->sp.chords = "Cmaj7 A7 Dm7 G7 Em7 A7 Dm7 G7"; r->sp.style = 3; r->sp.beatsPerChord = 4; r->name = "Sessão — Comping"; regenerateRegion(*r, *proj_); }
    Track* bass = addTrack(TrackType::Instrument, "synth");
    bass->inst->loadPreset(2);
    bass->name = "Baixo";
    createSessionRegion(bass, 0, 8);
    if (Region* r = editRegion()) { r->sp.chords = "Cmaj7 A7 Dm7 G7 Em7 A7 Dm7 G7"; r->sp.style = 1; r->name = "Sessão — Baixo"; regenerateRegion(*r, *proj_); }
    keys->fx.push_back(createEffect("chorus"));
    keys->fx.push_back(createEffect("eq"));
    bass->fx.push_back(createEffect("comp"));
    prepareProject(*proj_, engine_.sampleRate(), MAX_CHUNK);
    keys->volDb = -4;
    keys->lanes.push_back(AutoLane{"vol", {{0, -12}, {8, -4}, {24, -2}, {32, -14}}, false});
    keys->showAuto = true;
    proj_->name = "Demonstração";
    showWelcome_ = false;
    proj_->loopOn = true;
    proj_->loopStart = 0;
    proj_->loopEnd = 32;
    selTrackId_ = keys->id;
    undoStack_.clear();
    undoIdx_ = -1;
    commit("demonstração");
    dirty_ = false;
}

void App::openFileFromArgs(const std::string& path) {
    showWelcome_ = false;
    if (fs::path(path).extension() == ".sinus") openProject(path);
    else if (isMidiFile(path)) importMidi(path);
    else if (isAudioFile(path)) importAudio(path, nullptr, 0);
}

// ---------------------------------------------------------------------------
void App::commit(const char* what) {
    std::string s = serializeProject(*proj_);
    if (undoIdx_ >= 0 && undoIdx_ < (int)undoStack_.size() && undoStack_[undoIdx_] == s) return;
    undoStack_.resize(undoIdx_ + 1);
    undoStack_.push_back(std::move(s));
    if (undoStack_.size() > 150) undoStack_.erase(undoStack_.begin());
    undoIdx_ = (int)undoStack_.size() - 1;
    if (undoStack_.size() > 1) dirty_ = true;
    (void)what;
}

void App::restoreState(const std::string& s) {
    auto p = std::make_unique<Project>();
    p->path = proj_->path;
    std::string err;
    if (!deserializeProject(s, *p, err)) { setStatus(err, true); return; }
    installProject(std::move(p));
    dirty_ = true;
}

void App::undo() {
    if (undoIdx_ <= 0) return;
    --undoIdx_;
    restoreState(undoStack_[undoIdx_]);
    setStatus("Desfeito");
}

void App::redo() {
    if (undoIdx_ + 1 >= (int)undoStack_.size()) return;
    ++undoIdx_;
    restoreState(undoStack_[undoIdx_]);
    setStatus("Refeito");
}

Track* App::selTrack() { return proj_->findTrack(selTrackId_); }

Region* App::editRegion(Track** owner) { return proj_->findRegion(editRegionId_, owner); }

Track* App::addTrack(TrackType type, const std::string& inst, bool select) {
    auto t = makeTrack(*proj_, type, inst);
    if (inst == "bank" && t->inst && !bankGet(t->inst.get())) {
        // usa um banco General MIDI do sistema, se houver (funciona sem internet)
        for (const char* gm : {"/usr/share/sounds/sf2/FluidR3_GM.sf2", "/usr/share/sounds/sf2/default-GM.sf2", "/usr/local/share/sounds/sf2/FluidR3_GM.sf2",
                               "/usr/local/share/fluid-soundfont/FluidR3_GM.sf2", "/usr/share/soundfonts/default.sf2", "/usr/share/sounds/sf2/TimGM6mb.sf2"}) {
            std::error_code ec;
            if (!fs::exists(gm, ec)) continue;
            if (auto b = loadSoundBank(gm)) { bankSet(t->inst.get(), b); t->name = "Banco GM"; break; }
        }
    }
    prepareTrack(*t, engine_.sampleRate(), MAX_CHUNK);
    Track* raw = t.get();
    {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        // novas trilhas entram depois da selecionada (buses sempre no fim)
        auto it = proj_->tracks.end();
        if (type != TrackType::Bus) {
            for (auto i = proj_->tracks.begin(); i != proj_->tracks.end(); ++i)
                if ((*i)->id == selTrackId_) { it = i + 1; break; }
            if (it == proj_->tracks.end())
                for (auto i = proj_->tracks.begin(); i != proj_->tracks.end(); ++i)
                    if ((*i)->isBus()) { it = i; break; }
        }
        proj_->tracks.insert(it, std::move(t));
    }
    if (select) { selTrackId_ = raw->id; engine_.liveTrack = raw->id; }
    return raw;
}

void App::deleteTrack(int id) {
    std::unique_ptr<Track> gone;
    {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        auto& v = proj_->tracks;
        for (auto it = v.begin(); it != v.end(); ++it)
            if ((*it)->id == id) { gone = std::move(*it); v.erase(it); break; }
        for (auto& t : v) for (auto& s : t->sends) if (s.bus == id) s = Send();
        for (auto& t : v) if (t->parent == id) t->parent = -1;
    }
    if (!gone) return;
    for (auto& r : gone->regions) selRegions_.erase(r.id);
    if (selTrackId_ == id) selTrackId_ = proj_->tracks.empty() ? -1 : proj_->tracks.front()->id;
    engine_.liveTrack = selTrackId_;
    if (!proj_->findRegion(editRegionId_)) editRegionId_ = -1;
    commit("excluir trilha");
}

void App::createStack() {
    std::set<int> ids = selTracks_;
    if (ids.empty() && selTrackId_ >= 0) ids.insert(selTrackId_);
    std::vector<int> order;
    for (auto& t : proj_->tracks)
        if (ids.count(t->id) && !t->isBus() && !t->isStack() && t->parent < 0) order.push_back(t->id);
    if (order.empty()) { setStatus("Selecione trilhas (Ctrl+clique nos cabeçalhos) para agrupar numa pilha.", true); return; }
    auto st = makeTrack(*proj_, TrackType::Stack);
    st->name = "Pilha " + std::to_string(st->id);
    prepareTrack(*st, engine_.sampleRate(), MAX_CHUNK);
    int sid = st->id;
    {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        auto& v = proj_->tracks;
        std::vector<std::unique_ptr<Track>> moved;
        size_t insertAt = v.size();
        for (size_t i = 0; i < v.size(); ++i)
            if (v[i]->id == order.front()) { insertAt = i; break; }
        for (int id : order)
            for (auto it = v.begin(); it != v.end(); ++it)
                if ((*it)->id == id) { moved.push_back(std::move(*it)); v.erase(it); break; }
        insertAt = std::min(insertAt, v.size());
        for (auto& m : moved) m->parent = sid;
        v.insert(v.begin() + insertAt, std::move(st));
        for (size_t k = 0; k < moved.size(); ++k) v.insert(v.begin() + insertAt + 1 + k, std::move(moved[k]));
    }
    selTracks_.clear();
    selTrackId_ = sid;
    commit("criar pilha");
    setStatus("Pilha criada: o som das trilhas é somado num canal próprio, com volume e efeitos em comum.");
}

void App::dissolveStack(int id) {
    for (auto& t : proj_->tracks) if (t->parent == id) t->parent = -1;
    deleteTrack(id);
}

void App::duplicateTrack(int id) {
    Track* src = proj_->findTrack(id);
    if (!src || src->type == TrackType::Master) return;
    // duplica via serialização para copiar instrumento, efeitos e regiões
    Project tmp;
    tmp.path = proj_->path;
    std::string err;
    deserializeProject(serializeProject(*proj_), tmp, err);
    Track* copy = tmp.findTrack(id);
    if (!copy) return;
    std::unique_ptr<Track> t;
    for (auto& x : tmp.tracks) if (x->id == id) { t = std::move(x); break; }
    t->id = proj_->newId();
    t->name += " (cópia)";
    t->solo = t->arm = false;
    for (auto& r : t->regions) r.id = proj_->newId();
    prepareTrack(*t, engine_.sampleRate(), MAX_CHUNK);
    int nid = t->id;
    {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        auto it = proj_->tracks.begin();
        for (; it != proj_->tracks.end(); ++it) if ((*it)->id == id) { ++it; break; }
        proj_->tracks.insert(it, std::move(t));
    }
    selTrackId_ = nid;
    engine_.liveTrack = nid;
    commit("duplicar trilha");
}

void App::addEffect(Track* t, const std::string& id) {
    if (!t) return;
    auto e = createEffect(id);
    if (!e) { setStatus("Não foi possível carregar o efeito.", true); return; }
    e->prepare(engine_.sampleRate(), MAX_CHUNK);
    {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        t->fx.push_back(std::move(e));
    }
    fxWins_.push_back({t->id, (int)t->fx.size() - 1, true});
    commit("adicionar efeito");
}

void App::importAudio(const std::string& path, Track* target, double beat) {
    std::string err;
    auto s = loadSample(path, &err);
    if (!s) { setStatus(err, true); return; }
    if (!target || target->type != TrackType::Audio) {
        target = selTrack();
        if (!target || target->type != TrackType::Audio || !target->regions.empty()) target = addTrack(TrackType::Audio);
        target->name = fs::path(path).stem().string();
    }
    Region r;
    r.id = proj_->newId();
    r.name = fs::path(path).stem().string();
    r.midi = false;
    r.samplePath = path;
    r.sample = s;
    r.start = beat;
    // andamento inteligente: o primeiro áudio define o andamento do projeto; loops curtos passam a segui-lo
    std::string note;
    TempoEstimate te = detectTempo(*s);
    if (te.confidence > 0.25 && te.bpm > 0) {
        r.sourceBpm = te.bpm;
        bool empty = proj_->endBeat() <= 0;
        char b[160];
        if (empty) {
            std::lock_guard<std::mutex> lk(engine_.mtx);
            proj_->bpm = te.bpm;
            snprintf(b, sizeof b, " — andamento do projeto ajustado para %.1f BPM (detectado)", te.bpm);
            note = b;
        } else if (s->durationSec() < 30 && std::fabs(te.bpm - proj_->bpm) > 0.2) {
            r.followTempo = true;
            snprintf(b, sizeof b, " — loop de %.1f BPM ajustado ao projeto (%.1f BPM)", te.bpm, proj_->bpm);
            note = b;
        }
    }
    r.length = audioMaxBeats(r);
    {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        target->regions.push_back(r);
    }
    if (Region* rr = proj_->findRegion(r.id)) scheduleRender(*rr);
    selRegions_ = {r.id};
    editRegionId_ = r.id;
    settings_.lastDir = fs::path(path).parent_path().string();
    commit("importar áudio");
    setStatus("Importado: " + r.name + note);
}

void App::importMidi(const std::string& path) {
    std::vector<MidiImportTrack> tracks;
    double bpm = 120;
    std::string err;
    std::vector<std::pair<double, double>> tempos;
    if (!readMidiFile(path, tracks, bpm, err, &tempos)) { setStatus(err, true); return; }
    {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        bool empty = true;
        for (auto& t : proj_->tracks) if (!t->regions.empty()) empty = false;
        if (empty) {
            proj_->bpm = std::round(bpm * 100) / 100;
            proj_->tempoMap.clear();
            for (auto& tp : tempos) if (tp.first > 0) proj_->tempoMap.push_back({tp.first, tp.second});
            std::sort(proj_->tempoMap.begin(), proj_->tempoMap.end(), [](const TempoPoint& a, const TempoPoint& b) { return a.beat < b.beat; });
        }
    }
    for (auto& mt : tracks) {
        Track* t = addTrack(TrackType::Instrument, mt.drums ? "drums" : "synth");
        t->name = mt.name;
        if (!mt.drums) t->inst->loadPreset(6);
        Region r;
        r.id = proj_->newId();
        r.name = mt.name;
        double end = 0;
        for (auto& n : mt.notes) end = std::max(end, n.start + n.length);
        double bpb = proj_->beatsPerBar();
        r.start = 0;
        r.length = std::max(bpb, std::ceil(end / bpb) * bpb);
        r.notes = mt.notes;
        std::lock_guard<std::mutex> lk(engine_.mtx);
        t->regions.push_back(r);
    }
    commit("importar MIDI");
    setStatus("MIDI importado: " + std::to_string(tracks.size()) + " trilha(s)");
}

void App::exportMidi(const std::string& path) {
    std::string err, p = path;
    if (!isMidiFile(p)) p += ".mid";
    if (writeMidiFile(p, *proj_, err)) setStatus("MIDI exportado: " + p);
    else setStatus(err, true);
}

void App::createDrummerRegion(Track* t, double beat, double bars) {
    if (!t || t->type != TrackType::Instrument) {
        t = addTrack(TrackType::Instrument, "drums");
        t->name = "Baterista";
    }
    Region r;
    r.id = proj_->newId();
    r.name = "Baterista — " + drummerGenres()[0];
    r.start = beat;
    r.length = bars * proj_->beatsPerBar();
    r.gen = 1;
    r.dp.seed = (int)(SDL_GetTicks() % 9973) + 1;
    regenerateRegion(r, *proj_);
    {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        t->regions.push_back(r);
    }
    selRegions_ = {r.id};
    editRegionId_ = r.id;
    showBottom_ = true;
    bottomTab_ = 0;
    commit("baterista");
}

void App::createSessionRegion(Track* t, double beat, double bars) {
    if (!t || t->type != TrackType::Instrument || t->instId == "drums") {
        t = addTrack(TrackType::Instrument, "synth");
        t->inst->loadPreset(6);
        t->name = "Músico de sessão";
    }
    Region r;
    r.id = proj_->newId();
    r.name = "Sessão — " + sessionStyles()[0];
    r.start = beat;
    r.length = bars * proj_->beatsPerBar();
    r.gen = 2;
    r.sp.beatsPerChord = proj_->beatsPerBar();
    r.sp.seed = (int)(SDL_GetTicks() % 9973) + 1;
    regenerateRegion(r, *proj_);
    {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        t->regions.push_back(r);
    }
    selRegions_ = {r.id};
    editRegionId_ = r.id;
    showBottom_ = true;
    bottomTab_ = 0;
    commit("músico de sessão");
}

void App::deleteSelectedRegions() {
    if (selRegions_.empty()) return;
    {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        for (auto& t : proj_->tracks) {
            auto& v = t->regions;
            v.erase(std::remove_if(v.begin(), v.end(), [&](const Region& r) { return selRegions_.count(r.id) > 0; }), v.end());
            if (t->inst) t->inst->allNotesOff();
        }
    }
    if (selRegions_.count(editRegionId_)) editRegionId_ = -1;
    selRegions_.clear();
    commit("excluir regiões");
}

void App::duplicateSelectedRegions() {
    if (selRegions_.empty()) return;
    std::set<int> nsel;
    {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        double first = 1e18, last = 0;
        for (auto& t : proj_->tracks)
            for (auto& r : t->regions)
                if (selRegions_.count(r.id)) { first = std::min(first, r.start); last = std::max(last, r.start + r.length); }
        double span = last - first;
        for (auto& t : proj_->tracks) {
            std::vector<Region> add;
            for (auto& r : t->regions)
                if (selRegions_.count(r.id)) {
                    Region c = r;
                    c.id = proj_->newId();
                    c.start += span;
                    add.push_back(c);
                    nsel.insert(c.id);
                }
            for (auto& r : add) t->regions.push_back(r);
        }
    }
    selRegions_ = nsel;
    commit("duplicar regiões");
}

void App::splitAtPlayhead() {
    double ph = engine_.position();
    std::set<int> targets = selRegions_;
    bool any = false;
    {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        for (auto& t : proj_->tracks) {
            std::vector<Region> add;
            for (auto& r : t->regions) {
                bool consider = targets.empty() ? (t->id == selTrackId_) : targets.count(r.id) > 0;
                if (!consider || ph <= r.start + 1e-6 || ph >= r.start + r.length - 1e-6) continue;
                Region b = r;
                double cut = ph - r.start;
                b.id = proj_->newId();
                b.start = ph;
                b.length = r.length - cut;
                b.gen = 0;
                r.length = cut;
                if (r.midi) {
                    b.notes.clear();
                    std::vector<Note> keep;
                    for (auto& n : r.notes) {
                        if (n.start >= cut) { Note m = n; m.start -= cut; b.notes.push_back(m); }
                        else keep.push_back(n);
                    }
                    r.notes = keep;
                } else {
                    b.offsetSec += proj_->durationSec(r.start, cut);
                }
                r.gen = 0;
                add.push_back(b);
                any = true;
            }
            for (auto& r : add) t->regions.push_back(r);
        }
    }
    if (any) commit("dividir");
}

void App::copyRegions() {
    clipboard_.clear();
    for (auto& t : proj_->tracks)
        for (auto& r : t->regions)
            if (selRegions_.count(r.id)) clipboard_.push_back({(int)t->type, r});
    if (!clipboard_.empty()) setStatus(std::to_string(clipboard_.size()) + " região(ões) copiada(s)");
}

void App::pasteRegions() {
    if (clipboard_.empty()) return;
    Track* t = selTrack();
    double first = 1e18;
    for (auto& c : clipboard_) first = std::min(first, c.second.start);
    double ph = engine_.position();
    std::set<int> nsel;
    {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        for (auto& c : clipboard_) {
            Track* dst = t;
            if (!dst || (int)dst->type != c.first) continue;
            Region r = c.second;
            r.id = proj_->newId();
            r.start = ph + (r.start - first);
            dst->regions.push_back(r);
            nsel.insert(r.id);
        }
    }
    if (nsel.empty()) { setStatus("Selecione uma trilha do mesmo tipo para colar.", true); return; }
    selRegions_ = nsel;
    commit("colar");
}

void App::selectAllRegions() {
    selRegions_.clear();
    for (auto& t : proj_->tracks) for (auto& r : t->regions) selRegions_.insert(r.id);
}

void App::joinSelectedRegions() {
    // une regiões MIDI selecionadas da mesma trilha
    bool done = false;
    {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        for (auto& t : proj_->tracks) {
            std::vector<Region*> sel;
            for (auto& r : t->regions) if (selRegions_.count(r.id) && r.midi) sel.push_back(&r);
            if (sel.size() < 2) continue;
            double s = 1e18, e = 0;
            for (auto* r : sel) { s = std::min(s, r->start); e = std::max(e, r->start + r->length); }
            Region m;
            m.id = proj_->newId();
            m.name = sel[0]->name;
            m.start = s; m.length = e - s;
            for (auto* r : sel)
                for (auto& n : r->notes) {
                    if (n.start < 0 || n.start >= r->length) continue;
                    Note x = n; x.start += r->start - s; m.notes.push_back(x);
                }
            std::set<int> ids;
            for (auto* r : sel) ids.insert(r->id);
            t->regions.erase(std::remove_if(t->regions.begin(), t->regions.end(), [&](const Region& r) { return ids.count(r.id) > 0; }),
                             t->regions.end());
            t->regions.push_back(m);
            selRegions_ = {m.id};
            done = true;
        }
    }
    if (done) commit("unir regiões");
}

void App::bounceTrackInPlace(Track* t) {
    if (!t || t->isBus()) return;
    double end = 0;
    for (auto& r : t->regions) end = std::max(end, r.start + r.length);
    if (end <= 0) { setStatus("A trilha não tem regiões para converter.", true); return; }
    std::vector<float> buf;
    if (!engine_.render(0, end, 2.0, buf, t->id)) return;
    // remove o ganho/pan da trilha (aplicados no render) para não dobrar
    std::string path = proj_->audioDir() + "/" + t->name + "_bounce_" + std::to_string(SDL_GetTicks()) + ".wav";
    for (auto& c : path) if (c == ' ') c = '_';
    std::string err;
    if (!writeWav(path, buf.data(), buf.size() / 2, (int)engine_.sampleRate(), 24, &err)) { setStatus(err, true); return; }
    auto s = makeSample(path, std::move(buf), (int)engine_.sampleRate());
    Track* a = addTrack(TrackType::Audio);
    a->name = t->name + " (áudio)";
    Region r;
    r.id = proj_->newId();
    r.name = a->name;
    r.midi = false;
    r.samplePath = path;
    r.sample = s;
    r.start = 0;
    r.length = proj_->beatsForDuration(0, s->durationSec());
    {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        a->regions.push_back(r);
        t->mute = true;
    }
    commit("converter em áudio");
    setStatus("Trilha convertida em áudio (a original foi silenciada).");
}

void App::doExport() {
    double start = 0, end = proj_->endBeat();
    if (expRange_ == 1 && proj_->loopEnd > proj_->loopStart) { start = proj_->loopStart; end = proj_->loopEnd; }
    if (end <= start) { setStatus("Nada para exportar: o projeto está vazio.", true); return; }
    int bits = expBits_ == 0 ? 16 : (expBits_ == 1 ? 24 : 32);
    auto renderOne = [&](int solo, const std::string& path) -> bool {
        std::vector<float> buf;
        if (!engine_.render(start, end, expTail_, buf, solo)) return false;
        if (expNormalize_) {
            float pk = 0;
            for (float v : buf) pk = std::max(pk, std::fabs(v));
            if (pk > 1e-6f) { float g = dbToLin(-0.3f) / pk; for (float& v : buf) v *= g; }
        }
        std::string err;
        auto fmts = audioFormats();
        const AudioFormatInfo& fi = fmts[clampv(expFormat_, 0, (int)fmts.size() - 1)];
        int sr = (int)engine_.sampleRate();
        size_t frames = buf.size() / 2;
        bool dith = expDither_ && bits < 32;
        if (expChannels_ == 3) {   // binaural: alto-falantes virtuais a ±30° para escuta em fones
            VirtualSpeakers vs;
            vs.prepare(sr);
            std::vector<float> l(frames), r(frames);
            for (size_t i = 0; i < frames; ++i) { l[i] = buf[i * 2]; r[i] = buf[i * 2 + 1]; }
            vs.process(l.data(), r.data(), (int)frames);
            for (size_t i = 0; i < frames; ++i) { buf[i * 2] = l[i]; buf[i * 2 + 1] = r[i]; }
        }
        if (expChannels_ == 2) {   // dual mono: um arquivo mono por canal (_L e _R)
            fs::path pp(path);
            std::string stem = (pp.parent_path() / pp.stem()).string();
            for (int c = 0; c < 2; ++c) {
                std::vector<float> st(frames * 2);
                for (size_t i = 0; i < frames; ++i) st[i * 2] = st[i * 2 + 1] = buf[i * 2 + c];
                if (!writeAudioFile(stem + (c ? "_R" : "_L") + pp.extension().string(), st.data(), frames, sr, fi.fmt, bits, expQuality_, dith, &err, 1)) {
                    setStatus(err, true);
                    return false;
                }
            }
            return true;
        }
        if (!writeAudioFile(path, buf.data(), frames, sr, fi.fmt, bits, expQuality_, dith, &err, expChannels_ == 1 ? 1 : 2)) {
            setStatus(err, true);
            return false;
        }
        return true;
    };
    auto fmts = audioFormats();
    std::string ext = fmts[clampv(expFormat_, 0, (int)fmts.size() - 1)].ext;
    std::string path = expPath_;
    if (fs::path(path).extension() != ext) path = (fs::path(path).parent_path() / fs::path(path).stem()).string() + ext;
    if (!renderOne(-1, path)) return;
    int stems = 0;
    if (expStems_) {
        fs::path base = fs::path(path).parent_path() / (fs::path(path).stem().string() + "_trilhas");
        std::error_code ec;
        fs::create_directories(base, ec);
        for (auto& t : proj_->tracks) {
            if (t->isBus() || t->regions.empty()) continue;
            std::string name = t->name;
            for (auto& c : name) if (c == '/' || c == '\\') c = '_';
            if (renderOne(t->id, (base / (name + ext)).string())) ++stems;
        }
    }
    setStatus("Exportado: " + path + (stems ? " + " + std::to_string(stems) + " trilhas" : ""));
}

// ---------------------------------------------------------------------------
void App::togglePlay() {
    if (engine_.isRecording()) { finishRecording(); return; }
    if (engine_.isPlaying()) engine_.stopTransport();
    else engine_.play();
}

void App::goToStart() {
    engine_.setPosition(proj_->loopOn ? proj_->loopStart : 0);
    arrScrollX_ = 0;
}

void App::toggleRecord() {
    if (engine_.isRecording()) { finishRecording(); return; }
    bool anyArmed = false;
    for (auto& t : proj_->tracks) if (t->arm) anyArmed = true;
    Track* st = selTrack();
    if (!anyArmed && st && st->type == TrackType::Instrument) anyArmed = true;   // MIDI vai para a trilha selecionada
    if (!anyArmed) { setStatus("Arme uma trilha (botão R) ou selecione uma trilha de instrumento para gravar.", true); return; }
    bool audioArmed = false;
    for (auto& t : proj_->tracks) if (t->arm && t->type == TrackType::Audio) audioArmed = true;
    if (audioArmed && !engine_.hasInput()) setStatus("Nenhuma entrada de áudio ativa: verifique as Preferências.", true);
    if (pouos_) {   // Flacon/armazenamento: avisa quando a gravação vai para um suporte lento
        std::string where = proj_->path.empty() ? std::string(getenv("HOME") ? getenv("HOME") : "/tmp") : proj_->projectDir();
        std::string ty = pouStorageTypeFor(where);
        if (ty == "usb" || ty == "sd")
            setStatus(std::string("pouOS: o projeto está em ") + (ty == "usb" ? "um pendrive" : "um cartão SD") + ". Para gravações longas, salve o projeto no disco interno.", true);
    }
    recAudio_.clear();
    engine_.startRecording(settings_.countIn);
    wasRecording_ = true;
}

void App::pollRecording() {
    if (engine_.isRecording()) engine_.drainRecordedAudio(recAudio_);
    else if (wasRecording_) finishRecording();
}

void App::finishRecording() {
    if (!wasRecording_) return;
    double recStart = engine_.recordStart();
    double recEnd = engine_.position();
    engine_.stopTransport();
    wasRecording_ = false;
    engine_.drainRecordedAudio(recAudio_);
    std::set<int> nsel;
    // compensação da latência de gravação: o áudio chega atrasado pela ida e volta do dispositivo
    {
        int sr0 = (int)engine_.sampleRate();
        size_t drop = settings_.recLatencyMs < 0 ? (size_t)engine_.roundTripLatency() : (size_t)(settings_.recLatencyMs * sr0 / 1000.0);
        drop = std::min(drop * 2, recAudio_.size());
        recAudio_.erase(recAudio_.begin(), recAudio_.begin() + drop);
    }
    int passes = engine_.recordPasses();
    bool cycle = proj_->loopOn && passes > 0 && proj_->loopEnd > proj_->loopStart;
    double loopLen = proj_->loopEnd - proj_->loopStart;
    int sr = (int)engine_.sampleRate();
    // áudio
    if (!recAudio_.empty()) {
        for (auto& t : proj_->tracks) {
            if (!t->arm || t->type != TrackType::Audio) continue;
            std::vector<float> data = recAudio_;
            if (t->inputChannel != 2)
                for (size_t i = 0; i + 1 < data.size(); i += 2) {
                    float v = data[i + t->inputChannel];
                    data[i] = data[i + 1] = v;
                }
            std::string name = t->name;
            for (auto& c : name) if (c == ' ' || c == '/') c = '_';
            std::string base = proj_->audioDir() + "/" + name + "_" + std::to_string(SDL_GetTicks());
            std::string err;
            Region r;
            r.id = proj_->newId();
            r.midi = false;
            if (cycle) {
                // cada volta do ciclo vira um take; o primeiro é completado com silêncio até o início do ciclo
                size_t loopFrames = (size_t)(proj_->durationSec(proj_->loopStart, loopLen) * sr);
                size_t firstFrames = (size_t)((proj_->beatToSec(proj_->loopEnd) - proj_->beatToSec(recStart)) * sr);
                size_t pad = (size_t)(std::max(0.0, proj_->beatToSec(recStart) - proj_->beatToSec(proj_->loopStart)) * sr);
                size_t pos = 0;
                for (int k = 0; pos < data.size() / 2; ++k) {
                    size_t len = k == 0 ? firstFrames : loopFrames;
                    size_t endF = std::min(data.size() / 2, pos + len);
                    if (endF - pos < (size_t)(sr * 0.2) && k > 0) break;   // sobra muito curta: descarta
                    std::vector<float> tk;
                    if (k == 0) tk.assign(pad * 2, 0.f);
                    tk.insert(tk.end(), data.begin() + pos * 2, data.begin() + endF * 2);
                    std::string path = base + "_take" + std::to_string(k + 1) + ".wav";
                    if (!writeWav(path, tk.data(), tk.size() / 2, sr, 24, &err)) { setStatus(err, true); break; }
                    Region::Take take;
                    take.samplePath = path;
                    take.sample = makeSample(path, std::move(tk), sr);
                    r.takes.push_back(take);
                    pos = endF;
                }
                if (r.takes.empty()) continue;
                // escolhe o último take completo
                r.activeTake = (int)r.takes.size() - 1;
                if (r.takes.size() > 1 && r.takes.back().sample->frames < loopFrames * 0.9) r.activeTake = (int)r.takes.size() - 2;
                r.samplePath = r.takes[r.activeTake].samplePath;
                r.sample = r.takes[r.activeTake].sample;
                r.start = proj_->loopStart;
                r.length = loopLen;
                r.name = t->name + " — " + std::to_string(r.takes.size()) + " takes";
            } else {
                std::string path = base + ".wav";
                size_t frames = data.size() / 2;
                if (!writeWav(path, data.data(), frames, sr, 24, &err)) { setStatus(err, true); continue; }
                r.samplePath = path;
                r.sample = makeSample(path, std::move(data), sr);
                r.name = t->name + " #" + std::to_string(t->regions.size() + 1);
                r.start = recStart;
                r.length = proj_->beatsForDuration(recStart, r.sample->durationSec());
            }
            std::lock_guard<std::mutex> lk(engine_.mtx);
            t->regions.push_back(r);
            nsel.insert(r.id);
        }
    }
    recAudio_.clear();
    // MIDI
    auto evs = engine_.takeRecordedMidi();
    std::map<int, std::vector<Note>> perTrack;
    std::map<std::pair<int, int>, RecEvent> open;
    auto absBeat = [&](const RecEvent& e) { return cycle ? e.beat + e.pass * loopLen : e.beat; };
    double origin = cycle ? proj_->loopStart : recStart;
    for (auto& e : evs) {
        auto key = std::make_pair(e.track, (int)e.note);
        if (e.type == 1) open[key] = e;
        else if (e.type == 0) {
            auto it = open.find(key);
            if (it == open.end()) continue;
            Note n;
            double on = absBeat(it->second);
            n.start = cycle ? (it->second.beat - origin) : (on - origin);
            n.length = std::max(1.0 / 32, absBeat(e) - on);
            n.pitch = e.note;
            n.vel = it->second.vel / 127.f;
            perTrack[e.track].push_back(n);
            open.erase(it);
        }
    }
    for (auto& kv : open) {   // notas ainda pressionadas ao parar
        Note n;
        n.start = (cycle ? kv.second.beat : absBeat(kv.second)) - origin;
        n.length = std::max(1.0 / 32, recEnd - kv.second.beat);
        n.pitch = kv.first.second;
        n.vel = kv.second.vel / 127.f;
        perTrack[kv.first.first].push_back(n);
    }
    for (auto& kv : perTrack) {
        Track* t = proj_->findTrack(kv.first);
        if (!t) continue;
        Region r;
        r.id = proj_->newId();
        double bpb = proj_->beatsPerBar();
        if (cycle) {
            // gravação em ciclo: todas as voltas são mescladas numa única região do tamanho do ciclo
            r.name = t->name + " (ciclo, " + std::to_string(passes + 1) + " voltas)";
            r.start = proj_->loopStart;
            r.length = loopLen;
            r.notes = kv.second;
        } else {
            r.name = t->name + " #" + std::to_string(t->regions.size() + 1);
            double s0 = std::floor(recStart / bpb) * bpb;
            r.start = s0;
            double end = std::max(recEnd, recStart + 0.25);
            r.length = std::max(bpb, std::ceil((end - s0) / bpb) * bpb);
            for (auto& n : kv.second) { n.start += recStart - s0; r.notes.push_back(n); }
        }
        std::lock_guard<std::mutex> lk(engine_.mtx);
        t->regions.push_back(r);
        nsel.insert(r.id);
        editRegionId_ = r.id;
    }
    if (!nsel.empty()) {
        selRegions_ = nsel;
        commit("gravação");
        setStatus("Gravação concluída.");
    }
}

// ---------------------------------------------------------------------------
void App::handleMidiMessage(const MidiMessage& m) {
    int hi = m.status & 0xF0;
    LiveEvent e;
    if (hi == 0x90 && m.d2 > 0) { e.type = 1; e.note = m.d1; e.vel = m.d2; }
    else if (hi == 0x80 || hi == 0x90) { e.type = 0; e.note = m.d1; }
    else if (hi == 0xB0 && m.d1 == 64) { e.type = 2; e.vel = m.d2; }
    else if (hi == 0xB0 && (m.d1 == 120 || m.d1 == 123)) { e.type = 4; }
    else if (hi == 0xE0) { e.type = 3; e.vel = m.d2; }
    else return;
    engine_.sendLive(e);
}

void App::handleMusicalTyping() {
    if (!showKeyboard_) {
        if (!kbHeld_.empty()) {
            for (auto& kv : kbHeld_) engine_.sendLive({-1, 0, (uint8_t)kv.second, 0});
            kbHeld_.clear();
        }
        return;
    }
    if (ImGui::GetIO().WantTextInput || ImGui::GetIO().KeyCtrl) return;
    static const struct { ImGuiKey k; int semi; } map[] = {
        {ImGuiKey_A, 0}, {ImGuiKey_W, 1}, {ImGuiKey_S, 2}, {ImGuiKey_E, 3}, {ImGuiKey_D, 4}, {ImGuiKey_F, 5},
        {ImGuiKey_T, 6}, {ImGuiKey_G, 7}, {ImGuiKey_Y, 8}, {ImGuiKey_H, 9}, {ImGuiKey_U, 10}, {ImGuiKey_J, 11},
        {ImGuiKey_K, 12}, {ImGuiKey_O, 13}, {ImGuiKey_L, 14}, {ImGuiKey_P, 15}, {ImGuiKey_Semicolon, 16}};
    for (auto& m : map) {
        if (ImGui::IsKeyPressed(m.k, false) && !kbHeld_.count(m.k)) {
            int note = clampv((kbOctave_ + 1) * 12 + m.semi, 0, 127);
            kbHeld_[m.k] = note;
            engine_.sendLive({-1, 1, (uint8_t)note, (uint8_t)kbVelocity_});
        }
        if (ImGui::IsKeyReleased(m.k)) {
            auto it = kbHeld_.find(m.k);
            if (it != kbHeld_.end()) { engine_.sendLive({-1, 0, (uint8_t)it->second, 0}); kbHeld_.erase(it); }
        }
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Z, false)) kbOctave_ = std::max(-1, kbOctave_ - 1);
    if (ImGui::IsKeyPressed(ImGuiKey_X, false)) kbOctave_ = std::min(8, kbOctave_ + 1);
    if (ImGui::IsKeyPressed(ImGuiKey_C, false)) kbVelocity_ = std::max(1, kbVelocity_ - 16);
    if (ImGui::IsKeyPressed(ImGuiKey_V, false)) kbVelocity_ = std::min(127, kbVelocity_ + 16);
    if (ImGui::IsKeyPressed(ImGuiKey_Tab, false)) { sustainOn_ = true; engine_.sendLive({-1, 2, 0, 127}); }
    if (ImGui::IsKeyReleased(ImGuiKey_Tab)) { sustainOn_ = false; engine_.sendLive({-1, 2, 0, 0}); }
}

void App::handleShortcuts() {
    ImGuiIO& io = ImGui::GetIO();
    bool ctrl = io.KeyCtrl, shift = io.KeyShift;
    if (ctrl && !io.WantTextInput) {   // zoom pelo teclado
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) pxPerBeat_ = clampv(pxPerBeat_ * 1.25f, 2.f, 400.f);
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) pxPerBeat_ = clampv(pxPerBeat_ / 1.25f, 2.f, 400.f);
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) vZoom_ = clampv(vZoom_ * 1.2f, 0.4f, 4.f);
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) vZoom_ = clampv(vZoom_ / 1.2f, 0.4f, 4.f);
    }
    if (ctrl) {
        if (ImGui::IsKeyPressed(ImGuiKey_N, false)) { if (shift) addTrack(TrackType::Instrument, "synth"), commit("nova trilha"); else newProject(true); }
        if (ImGui::IsKeyPressed(ImGuiKey_O, false))
            fileDlg_.open("Abrir projeto", FileDialog::Open, {".sinus"}, settings_.lastDir.empty() ? proj_->projectDir() : settings_.lastDir,
                          [this](const std::string& p) { openProject(p); });
        if (ImGui::IsKeyPressed(ImGuiKey_S, false)) {
            if (shift) { std::string keep = proj_->path; proj_->path.clear(); saveOrAsk(); if (!fileDlg_.isOpen()) proj_->path = keep; }
            else saveOrAsk();
        }
        if (io.WantTextInput) return;
        if (ImGui::IsKeyPressed(ImGuiKey_Z, false)) { if (shift) redo(); else undo(); }
        if (ImGui::IsKeyPressed(ImGuiKey_Y, false)) redo();
        if (ImGui::IsKeyPressed(ImGuiKey_C, false)) copyRegions();
        if (ImGui::IsKeyPressed(ImGuiKey_V, false)) pasteRegions();
        if (ImGui::IsKeyPressed(ImGuiKey_D, false)) duplicateSelectedRegions();
        if (ImGui::IsKeyPressed(ImGuiKey_E, false)) splitAtPlayhead();
        if (ImGui::IsKeyPressed(ImGuiKey_J, false)) joinSelectedRegions();
        if (ImGui::IsKeyPressed(ImGuiKey_A, false) && bottomTab_ != 0) selectAllRegions();
        if (ImGui::IsKeyPressed(ImGuiKey_K, false)) showKeyboard_ = !showKeyboard_;
        if (ImGui::IsKeyPressed(ImGuiKey_E, false) && shift) showExport_ = true;
        if (ImGui::IsKeyPressed(ImGuiKey_Comma, false)) showPrefs_ = true;
        return;
    }
    if (io.WantTextInput) return;
    if (ImGui::IsKeyPressed(ImGuiKey_Space, false)) togglePlay();
    if (ImGui::IsKeyPressed(ImGuiKey_Home, false) || ImGui::IsKeyPressed(ImGuiKey_Enter, false)) goToStart();
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) { selRegions_.clear(); }
    if (showKeyboard_) return;   // teclas de letras pertencem ao teclado musical
    if (ImGui::IsKeyPressed(ImGuiKey_R, false)) toggleRecord();
    if (ImGui::IsKeyPressed(ImGuiKey_C, false)) { proj_->loopOn = !proj_->loopOn; }
    if (ImGui::IsKeyPressed(ImGuiKey_K, false)) engine_.metronome = !engine_.metronome;
    if (ImGui::IsKeyPressed(ImGuiKey_M, false)) {
        if (Track* t = selTrack()) { t->mute = !t->mute; commit("mudo"); }
    }
    if (ImGui::IsKeyPressed(ImGuiKey_S, false)) {
        if (Track* t = selTrack()) { t->solo = !t->solo; commit("solo"); }
    }
    if (ImGui::IsKeyPressed(ImGuiKey_X, false)) { showBottom_ = !(showBottom_ && bottomTab_ == 1); bottomTab_ = 1; }
    if (ImGui::IsKeyPressed(ImGuiKey_E, false)) { showBottom_ = !(showBottom_ && bottomTab_ == 0); bottomTab_ = 0; }
    if (ImGui::IsKeyPressed(ImGuiKey_I, false)) showInspector_ = !showInspector_;
    if (ImGui::IsKeyPressed(ImGuiKey_B, false)) showBrowser_ = !showBrowser_;
    if (ImGui::IsKeyPressed(ImGuiKey_A, false)) {
        if (Track* t = selTrack()) { t->showAuto = !t->showAuto; }
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F, false)) followPlayhead_ = !followPlayhead_;
    if (ImGui::IsKeyPressed(ImGuiKey_Z, false)) {   // ajustar ao projeto
        pxPerBeat_ = clampv((float)(900.0 * settings_.uiScale / std::max(16.0, proj_->endBeat() + 4)), 2.f, 400.f);
        arrScrollX_ = 0;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Comma, true)) engine_.setPosition(std::max(0.0, engine_.position() - proj_->barLengthAt(engine_.position())));
    if (ImGui::IsKeyPressed(ImGuiKey_Period, true)) engine_.setPosition(engine_.position() + proj_->barLengthAt(engine_.position()));
    if ((ImGui::IsKeyPressed(ImGuiKey_Delete, false) || ImGui::IsKeyPressed(ImGuiKey_Backspace, false)) && ndrag_ == NDNone) {
        // com notas selecionadas no editor visível, a exclusão é tratada pelo piano roll
        bool notesSel = false;
        if (Region* r = editRegion()) for (auto& n : r->notes) if (n.sel) notesSel = true;
        if (!notesSel || !showBottom_ || bottomTab_ != 0) deleteSelectedRegions();
    }
}

// ---------------------------------------------------------------------------
void App::frame() {
    ImGuiIO& io = ImGui::GetIO();
    helpText_.clear();
    pollRecording();
    pollRenderJobs();
    pollPouOS();
    if (ImGui::IsKeyPressed(ImGuiKey_F1, false)) quickHelp_ = !quickHelp_;
    if (!fileDlg_.isOpen()) handleShortcuts();
    handleMusicalTyping();

    // decaimento dos medidores
    float decay = std::exp(-io.DeltaTime * 6.f);
    auto dec = [&](Track& t) { t.peakL = t.peakL.load() * decay; t.peakR = t.peakR.load() * decay; };
    for (auto& t : proj_->tracks) dec(*t);
    dec(*proj_->master);
    engine_.inPeak = engine_.inPeak.load() * decay;

    // salvamento automático (somente projetos já salvos)
    if (settings_.autosave && dirty_ && !proj_->path.empty() && ImGui::GetTime() - lastAutosave_ > 120) {
        lastAutosave_ = ImGui::GetTime();
        std::string err;
        saveProjectFile(*proj_, proj_->path + ".autosave", err);
    }

    // título da janela
    static std::string lastTitle;
    std::string title = proj_->name + (dirty_ ? " •" : "") + " — " SN_APP_NAME;
    if (title != lastTitle) { SDL_SetWindowTitle(win_, title.c_str()); lastTitle = title; }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4, 4));
    ImGui::Begin("##main", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_MenuBar |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar(2);
    drawMenuBar();
    drawTransport();

    ImVec2 avail = ImGui::GetContentRegionAvail();
    float sc = settings_.uiScale;
    float statusH = ImGui::GetFrameHeight();
    const float splitT = 6.f;
    // painéis laterais: largura ajustável pela divisória, limitada para nunca esmagar o arranjo
    float maxSide = std::max(180.f, avail.x * 0.38f);
    float inspW = showInspector_ ? clampv(settings_.inspectorW * sc, 180.f, maxSide) : 0;
    float browW = showBrowser_ ? clampv(settings_.browserW * sc, 200.f, maxSide) : 0;
    if (avail.x - inspW - browW < 420.f) {   // janela estreita: recolhe o navegador, depois reduz o inspetor
        browW = showBrowser_ ? std::max(0.f, std::min(browW, avail.x - inspW - 420.f)) : 0;
        if (browW < 160) browW = 0;
        inspW = showInspector_ ? std::max(0.f, std::min(inspW, avail.x - browW - 420.f)) : 0;
        if (inspW < 150) inspW = 0;
    }
    float bottom = showBottom_ ? clampv(settings_.bottomH * sc, 140.f, std::max(140.f, std::min(avail.y - 200.f, avail.y * 0.55f))) : 0;
    float topH = avail.y - bottom - statusH - (showBottom_ ? splitT : 0);
    if (inspW > 0) {
        drawInspector(inspW, topH);
        ImGui::SameLine(0, 0);
        float v = settings_.inspectorW * sc;
        if (ui::Splitter("splitInsp", true, splitT, topH, &v, 180.f, maxSide)) settings_.inspectorW = v / sc;
        if (ImGui::IsItemDeactivated()) settings_.save();
        ImGui::SameLine(0, 0);
    }
    float arrW = avail.x - inspW - browW - (inspW > 0 ? splitT : 0) - (browW > 0 ? splitT : 0);
    drawArrange(arrW, topH);
    if (browW > 0) {
        ImGui::SameLine(0, 0);
        float v = settings_.browserW * sc;
        if (ui::Splitter("splitBrow", true, splitT, topH, &v, 200.f, maxSide, -1.f)) settings_.browserW = v / sc;
        if (ImGui::IsItemDeactivated()) settings_.save();
        ImGui::SameLine(0, 0);
        drawBrowser(browW, topH);
    }
    if (showBottom_) {
        float v = settings_.bottomH * sc;
        if (ui::Splitter("splitBottom", false, splitT, avail.x, &v, 140.f, std::max(140.f, avail.y - 200.f), -1.f)) settings_.bottomH = v / sc;
        if (ImGui::IsItemDeactivated()) settings_.save();
        drawBottom(avail.x, bottom);
    }
    // barra de status
    {
        double age = ImGui::GetTime() - statusTime_;
        if (!status_.empty() && age < 8) {
            ImGui::PushStyleColor(ImGuiCol_Text, statusErr_ ? IM_COL32(255, 120, 110, 255) : IM_COL32(150, 220, 200, 255));
            ImGui::TextUnformatted(status_.c_str());
            ImGui::PopStyleColor();
        } else {
            ImGui::TextDisabled("%s %s  |  %s @ %.0f Hz  |  %s", SN_APP_NAME, SN_APP_VERSION, engine_.backendName().c_str(),
                                engine_.sampleRate(), proj_->path.empty() ? "projeto não salvo" : proj_->path.c_str());
        }
    }
    ImGui::End();

    drawPluginWindows();
    drawInstrumentWindow();
    drawPreferences();
    drawExportDialog();
    drawTuner();
    drawKeyboardWindow();
    drawShortcuts();
    drawAbout();
    drawMasteringWindow();
    drawLoudnessWindow();
    drawWelcome();
    drawQuickHelp();
    fileDlg_.draw();

    if (confirmQuit_) { ImGui::OpenPopup("Sair?"); confirmQuit_ = false; }
    if (ImGui::BeginPopupModal("Sair?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Há alterações não salvas em \"%s\".", proj_->name.c_str());
        if (ImGui::Button("Salvar e sair")) {
            if (!proj_->path.empty()) { saveProject(proj_->path); quit_ = true; }
            else { saveOrAsk(); }
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Sair sem salvar")) { quit_ = true; ImGui::CloseCurrentPopup(); }
        ImGui::SameLine();
        if (ImGui::Button("Cancelar")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

// ---------------------------------------------------------------------------
void App::drawMenuBar() {
    if (!ImGui::BeginMenuBar()) return;
    if (ImGui::BeginMenu("Arquivo")) {
        if (ImGui::MenuItem("Novo projeto", "Ctrl+N")) newProject(true);
        if (ImGui::MenuItem("Novo a partir de modelo…")) showWelcome_ = true;
        if (ImGui::MenuItem("Novo projeto vazio")) newProject(false);
        if (ImGui::MenuItem("Projeto de demonstração")) loadDemo();
        if (ImGui::MenuItem("Abrir…", "Ctrl+O"))
            fileDlg_.open("Abrir projeto", FileDialog::Open, {".sinus"}, settings_.lastDir.empty() ? proj_->projectDir() : settings_.lastDir,
                          [this](const std::string& p) { openProject(p); });
        if (ImGui::BeginMenu("Abrir recente", !settings_.recent.empty())) {
            std::string pick;
            for (auto& r : settings_.recent) if (ImGui::MenuItem(r.c_str())) pick = r;
            ImGui::EndMenu();
            if (!pick.empty()) openProject(pick);
        }
        if (ImGui::MenuItem("Salvar", "Ctrl+S")) saveOrAsk();
        if (ImGui::MenuItem("Salvar como…", "Ctrl+Shift+S")) { std::string keep = proj_->path; proj_->path.clear(); saveOrAsk(); proj_->path = keep; }
        ImGui::Separator();
        if (ImGui::MenuItem("Importar áudio…"))
            fileDlg_.open("Importar áudio", FileDialog::Open, {".wav", ".flac", ".mp3", ".aif", ".aiff", ".caf", ".ogg", ".opus", ".w64", ".rf64"}, settings_.lastDir,
                          [this](const std::string& p) { importAudio(p, nullptr, engine_.position()); });
        if (ImGui::MenuItem("Importar MIDI…"))
            fileDlg_.open("Importar MIDI", FileDialog::Open, {".mid", ".midi"}, settings_.lastDir, [this](const std::string& p) { importMidi(p); });
        ImGui::Separator();
        if (ImGui::MenuItem("Exportar áudio (mixagem)…", "Ctrl+Shift+E")) showExport_ = true;
        if (ImGui::MenuItem("Exportar MIDI…"))
            fileDlg_.open("Exportar MIDI", FileDialog::Save, {".mid"}, settings_.lastDir.empty() ? proj_->projectDir() : settings_.lastDir,
                          [this](const std::string& p) { exportMidi(p); }, proj_->name + ".mid");
        ImGui::Separator();
        if (ImGui::MenuItem("Preferências…", "Ctrl+,")) showPrefs_ = true;
        ImGui::Separator();
        if (ImGui::MenuItem("Sair", "Ctrl+Q")) requestQuit();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Editar")) {
        if (ImGui::MenuItem("Desfazer", "Ctrl+Z", false, undoIdx_ > 0)) undo();
        if (ImGui::MenuItem("Refazer", "Ctrl+Shift+Z", false, undoIdx_ + 1 < (int)undoStack_.size())) redo();
        ImGui::Separator();
        if (ImGui::MenuItem("Copiar", "Ctrl+C")) copyRegions();
        if (ImGui::MenuItem("Colar no cursor", "Ctrl+V")) pasteRegions();
        if (ImGui::MenuItem("Duplicar", "Ctrl+D")) duplicateSelectedRegions();
        if (ImGui::MenuItem("Dividir no cursor", "Ctrl+E")) splitAtPlayhead();
        if (ImGui::MenuItem("Unir regiões MIDI", "Ctrl+J")) joinSelectedRegions();
        if (ImGui::MenuItem("Excluir", "Del")) deleteSelectedRegions();
        if (ImGui::MenuItem("Selecionar todas as regiões")) selectAllRegions();
        ImGui::Separator();
        ImGui::MenuItem("Ajustar à grade", nullptr, &snapOn_);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Trilha")) {
        if (ImGui::MenuItem("Nova trilha de áudio")) { addTrack(TrackType::Audio); commit("nova trilha"); }
        if (ImGui::BeginMenu("Nova trilha de instrumento")) {
            for (auto& d : builtinInstruments())
                if (ImGui::MenuItem(d.name.c_str())) { addTrack(TrackType::Instrument, d.id); commit("nova trilha"); }
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem("Nova trilha com baterista virtual")) createDrummerRegion(nullptr, 0, 8);
        if (ImGui::MenuItem("Nova trilha com músico de sessão")) createSessionRegion(nullptr, 0, 8);
        if (ImGui::MenuItem("Novo bus auxiliar")) { addTrack(TrackType::Bus); commit("novo bus"); }
        if (ImGui::MenuItem("Criar pilha com as trilhas selecionadas")) createStack();
        ImGui::Separator();
        Track* t = selTrack();
        if (ImGui::MenuItem("Duplicar trilha", nullptr, false, t != nullptr)) duplicateTrack(t->id);
        if (ImGui::MenuItem("Converter em áudio (bounce)", nullptr, false, t && t->type == TrackType::Instrument)) bounceTrackInPlace(t);
        if (ImGui::MenuItem("Mostrar automação", "A", t && t->showAuto, t != nullptr)) t->showAuto = !t->showAuto;
        if (ImGui::MenuItem("Excluir trilha", nullptr, false, t != nullptr)) deleteTrack(t->id);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Criar")) {
        Track* t = selTrack();
        double b = snapBeat(engine_.position());
        if (ImGui::MenuItem("Região de baterista virtual (8 compassos)")) createDrummerRegion(t && t->instId == "drums" ? t : nullptr, b, 8);
        if (ImGui::MenuItem("Região de músico de sessão (8 compassos)")) createSessionRegion(t, b, 8);
        if (ImGui::MenuItem("Região MIDI vazia (1 compasso)", nullptr, false, t && t->type == TrackType::Instrument)) {
            Region r;
            r.id = proj_->newId();
            r.name = t->name;
            r.start = b;
            r.length = proj_->beatsPerBar();
            { std::lock_guard<std::mutex> lk(engine_.mtx); t->regions.push_back(r); }
            selRegions_ = {r.id}; editRegionId_ = r.id;
            commit("nova região");
        }
        if (ImGui::MenuItem("Marcador no cursor")) {
            proj_->markers.push_back({engine_.position(), "Marcador " + std::to_string(proj_->markers.size() + 1)});
            commit("marcador");
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Mixagem")) {
        if (ImGui::MenuItem("Assistente de masterização…")) showMastering_ = true;
        if (ImGui::MenuItem("Medidor de loudness (LUFS)", nullptr, showLoudness_)) { showLoudness_ = !showLoudness_; lmeter_.reset((int)engine_.sampleRate()); }
        if (ImGui::MenuItem("Mixer", "X")) { showBottom_ = true; bottomTab_ = 1; }
        ImGui::Separator();
        if (ImGui::BeginMenu("Monitoração da saída")) {
            static const char* mm[] = {"Estéreo (normal)", "Mono (checar compatibilidade)", "Só o canal esquerdo", "Só o canal direito", "Inverter L/R",
                                       "Só o lado (S) — o que some em mono", "Fones: crossfeed", "Fones: binaural (alto-falantes virtuais)"};
            for (int i = 0; i < 8; ++i)
                if (ImGui::MenuItem(mm[i], nullptr, settings_.monitorMode == i)) { settings_.monitorMode = i; engine_.monitorMode = i; settings_.save(); }
            ImGui::Separator();
            ImGui::TextDisabled("Afeta só o que você ouve; a exportação não muda.");
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Lei de pan do projeto")) {
            auto& pl = panLawNames();
            for (int i = 0; i < (int)pl.size(); ++i)
                if (ImGui::MenuItem(pl[i].c_str(), nullptr, proj_->panLaw == i)) { proj_->panLaw = i; commit("lei de pan"); }
            ImGui::EndMenu();
        }
        if (Track* st = selTrack()) if (ImGui::BeginMenu("Formato da trilha selecionada")) { drawChanFormatMenu(*st); ImGui::EndMenu(); }
        ImGui::Separator();
        Track* t = selTrack();
        if (ImGui::MenuItem("Converter trilha em áudio (bounce)", nullptr, false, t && t->type == TrackType::Instrument)) bounceTrackInPlace(t);
        if (ImGui::MenuItem("Exportar mixagem…")) showExport_ = true;
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Janela")) {
        if (ImGui::MenuItem("Editor", "E", showBottom_ && bottomTab_ == 0)) { showBottom_ = true; bottomTab_ = 0; }
        if (ImGui::MenuItem("Mixer", "X", showBottom_ && bottomTab_ == 1)) { showBottom_ = true; bottomTab_ = 1; }
        ImGui::MenuItem("Inspetor", "I", &showInspector_);
        ImGui::MenuItem("Navegador de arquivos", "B", &showBrowser_);
        ImGui::MenuItem("Teclado musical", "Ctrl+K", &showKeyboard_);
        ImGui::MenuItem("Afinador", nullptr, &showTuner_);
        ImGui::MenuItem("Seguir cursor de reprodução", "F", &followPlayhead_);
        ImGui::Separator();
        if (ImGui::MenuItem("Aumentar interface")) { settings_.uiScale = std::min(2.5f, settings_.uiScale + 0.1f); applyTheme(); }
        if (ImGui::MenuItem("Diminuir interface")) { settings_.uiScale = std::max(0.7f, settings_.uiScale - 0.1f); applyTheme(); }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Ajuda")) {
        if (ImGui::MenuItem("Ajuda rápida", "F1", quickHelp_)) quickHelp_ = !quickHelp_;
        if (ImGui::MenuItem("Tela de boas-vindas")) showWelcome_ = true;
        if (ImGui::MenuItem("Atalhos de teclado")) showShortcuts_ = true;
        if (ImGui::MenuItem("Sobre o " SN_APP_NAME)) showAbout_ = true;
        ImGui::EndMenu();
    }
    ImGui::EndMenuBar();
}

void App::drawTransport() {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float h = 44 * settings_.uiScale;
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x;
    dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + h), IM_COL32(22, 25, 31, 255), 4);
    ImGui::SetCursorScreenPos(ImVec2(p0.x + 8, p0.y + (h - ImGui::GetFrameHeight()) * 0.5f));
    ImGui::BeginGroup();
    ImVec2 bs(34 * settings_.uiScale, 0);
    if (ImGui::Button("|<", bs)) goToStart();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Ir para o início (Home)");
    ImGui::SameLine();
    if (ImGui::Button("<<", bs)) engine_.setPosition(std::max(0.0, engine_.position() - proj_->beatsPerBar()));
    ImGui::SameLine();
    bool playing = engine_.isPlaying();
    ImGui::PushStyleColor(ImGuiCol_Button, playing ? IM_COL32(52, 150, 110, 255) : ImGui::GetColorU32(ImGuiCol_Button));
    if (ImGui::Button(playing ? "||" : ">", ImVec2(46 * settings_.uiScale, 0))) togglePlay();
    ImGui::PopStyleColor();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Reproduzir / parar (Espaço)");
    ImGui::SameLine();
    if (ImGui::Button("[]", bs)) { if (engine_.isRecording()) finishRecording(); else engine_.stopTransport(); }
    ImGui::SameLine();
    if (ImGui::Button(">>", bs)) engine_.setPosition(engine_.position() + proj_->beatsPerBar());
    ImGui::SameLine();
    bool rec = engine_.isRecording();
    bool blink = rec && std::fmod(ImGui::GetTime(), 1.0) < 0.5;
    ImGui::PushStyleColor(ImGuiCol_Button, rec ? (blink ? IM_COL32(230, 60, 60, 255) : IM_COL32(150, 40, 40, 255)) : IM_COL32(80, 40, 44, 255));
    if (ImGui::Button("REC", ImVec2(46 * settings_.uiScale, 0))) toggleRecord();
    ImGui::PopStyleColor();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Gravar (R)");
    ImGui::SameLine(0, 14);
    ui::ToggleButton("Ciclo", &proj_->loopOn, IM_COL32(236, 196, 80, 255));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Repetição do ciclo (C) — arraste na régua superior para definir");
    ImGui::SameLine();
    bool met = engine_.metronome;
    if (ui::ToggleButton("Metrônomo", &met, IM_COL32(64, 196, 186, 255))) engine_.metronome = met;
    ImGui::SameLine();
    ui::ToggleButton("Contagem", &settings_.countIn, IM_COL32(64, 196, 186, 255));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Contagem de um compasso antes de gravar");
    ImGui::EndGroup();

    // visor LCD
    ImGui::SameLine(0, 18);
    ImVec2 lp = ImGui::GetCursorScreenPos();
    float lw = clampv(w - (lp.x - p0.x) - 200 * settings_.uiScale, 300.f * settings_.uiScale, 430 * settings_.uiScale), lh = h - 8;
    lp.y = p0.y + 4;
    dl->AddRectFilled(lp, ImVec2(lp.x + lw, lp.y + lh), IM_COL32(14, 22, 24, 255), 5);
    dl->AddRect(lp, ImVec2(lp.x + lw, lp.y + lh), IM_COL32(40, 70, 70, 255), 5);
    double pos = engine_.position();
    std::string ps = positionString(pos);
    std::string ts = formatTime(proj_->beatToSec(std::max(0.0, pos)));
    ImU32 lcd = IM_COL32(110, 240, 210, 255);
    dl->AddText(ImVec2(lp.x + 10, lp.y + 4), lcd, ps.c_str());
    dl->AddText(ImVec2(lp.x + 10, lp.y + lh * 0.5f + 1), IM_COL32(90, 170, 160, 255), ts.c_str());
    ImGui::SetCursorScreenPos(ImVec2(lp.x + 175 * settings_.uiScale, lp.y + (lh - ImGui::GetFrameHeight()) * 0.5f));
    ImGui::SetNextItemWidth(70 * settings_.uiScale);
    float bpm = (float)proj_->bpm;
    if (ImGui::DragFloat("##bpm", &bpm, 0.1f, 20, 400, "%.1f BPM")) {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        double old = proj_->bpm;
        proj_->bpm = bpm;
        for (auto& t : proj_->tracks)
            for (auto& r : t->regions)
                if (!r.midi && r.sample && !r.followTempo) {
                    // áudio comum mantém a duração em segundos: a região muda de tamanho em tempos
                    r.length *= bpm / old;
                    r.length = std::min(r.length, audioMaxBeats(r));
                }
    }
    help("Andamento inicial do projeto. Arraste ou dê duplo clique para digitar. Mudanças ao longo da música ficam na faixa 'Andamento' da régua.");
    if (!proj_->tempoMap.empty()) {
        ImGui::SameLine(0, 4);
        ImGui::TextColored(ImVec4(0.92f, 0.77f, 0.31f, 1), "♩%.1f", proj_->tempoAt(std::max(0.0, pos)));
        help("Andamento atual no cursor (o projeto tem mudanças de andamento).");
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) { refreshFlex(); commit("andamento"); }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(36 * settings_.uiScale);
    if (ImGui::DragInt("##tsn", &proj_->tsNum, 0.1f, 1, 32)) {}
    if (ImGui::IsItemDeactivatedAfterEdit()) commit("compasso");
    ImGui::SameLine(0, 2);
    ImGui::TextUnformatted("/");
    ImGui::SameLine(0, 2);
    ImGui::SetNextItemWidth(42 * settings_.uiScale);
    static const char* dens[] = {"2", "4", "8", "16"};
    int di = proj_->tsDen == 2 ? 0 : proj_->tsDen == 8 ? 2 : proj_->tsDen == 16 ? 3 : 1;
    if (ImGui::Combo("##tsd", &di, dens, 4)) { proj_->tsDen = std::atoi(dens[di]); commit("compasso"); }
    ImGui::SameLine();
    static const char* keys[] = {"Dó", "Dó#", "Ré", "Mib", "Mi", "Fá", "Fá#", "Sol", "Láb", "Lá", "Sib", "Si"};
    ImGui::SetNextItemWidth(56 * settings_.uiScale);
    if (ImGui::Combo("##key", &proj_->keyRoot, keys, 12)) commit("tonalidade");
    ImGui::SameLine(0, 2);
    ImGui::SetNextItemWidth(70 * settings_.uiScale);
    int km = proj_->keyMinor ? 1 : 0;
    const char* modes[] = {"maior", "menor"};
    if (ImGui::Combo("##km", &km, modes, 2)) { proj_->keyMinor = km == 1; commit("tonalidade"); }

    // CPU, volume principal e medidor (some primeiro o CPU, depois o rótulo, quando a janela é estreita)
    float remainT = p0.x + w - ImGui::GetItemRectMax().x;
    bool showCpu = remainT > 420 * settings_.uiScale;
    ImGui::SameLine(0, 18);
    ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, p0.y + (h - ImGui::GetFrameHeight()) * 0.5f));
    float cpu = engine_.cpuLoad() * 100.f;
    if (showCpu) {
        ImGui::TextDisabled("CPU");
        ImGui::SameLine();
        char cbuf[16];
        snprintf(cbuf, sizeof cbuf, "%.0f%%", cpu);
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, cpu > 80 ? IM_COL32(230, 80, 70, 255) : IM_COL32(64, 196, 186, 255));
        ImGui::ProgressBar(clampv(cpu / 100.f, 0.f, 1.f), ImVec2(60 * settings_.uiScale, 0), cbuf);
        ImGui::PopStyleColor();
        ImGui::SameLine(0, 12);
    }
    if (pouos_ && showCpu) {
        bool studio = pouStudioOn_;
        ImGui::TextColored(studio ? ImVec4(0.95f, 0.55f, 0.2f, 1) : ImVec4(0.55f, 0.6f, 0.68f, 1), studio ? "pouOS ●" : "pouOS");
        if (ImGui::IsItemHovered()) {
            std::string tip = pouosVersion() + "\n";
            if (pouStatus_.ok) {
                char b[256];
                snprintf(b, sizeof b, "Governador: %s · foco %s · CPU %.0f%% · memória livre %.0f%%%s",
                         pouStatus_.mode.c_str(), pouStatus_.focus.c_str(), pouStatus_.cpu, pouStatus_.memLivre,
                         pouStatus_.pressao == "normale" ? "" : " · memória sob pressão");
                tip += b;
            } else tip += "Governador sem estado recente.";
            tip += studio ? "\nModo estúdio: potência máxima enquanto toca ou grava." : "\nModo estúdio aguardando (toque ou grave para ativar).";
            ImGui::SetTooltip("%s", tip.c_str());
        }
        ImGui::SameLine(0, 12);
    }
    ImGui::TextDisabled("Saída");
    ImGui::SameLine();
    float mvW = clampv(p0.x + w - ImGui::GetCursorScreenPos().x - 30 * settings_.uiScale, 50.f, 110.f * settings_.uiScale);
    ImGui::SetNextItemWidth(mvW);
    if (ImGui::SliderFloat("##mvol", &proj_->master->volDb, -60, 6, "%.1f dB")) {}
    if (ImGui::IsItemDeactivatedAfterEdit()) commit("volume principal");
    ImGui::SameLine();
    ImVec2 mp = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos(ImVec2(mp.x, p0.y + 6));
    ui::Meter(proj_->master->peakL, proj_->master->peakR, h - 12, 12);
    ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + h + 4));
    ImGui::Dummy(ImVec2(0, 0));
}

// ---------------------------------------------------------------------------
void App::drawShortcuts() {
    if (!showShortcuts_) return;
    ImGui::SetNextWindowSize(ImVec2(520, 560), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Atalhos de teclado", &showShortcuts_)) {
        static const char* rows[][2] = {
            {"Espaço", "Reproduzir / parar"}, {"R", "Gravar"}, {"Home / Enter", "Voltar ao início"},
            {", / .", "Compasso anterior / próximo"}, {"C", "Ligar/desligar ciclo"}, {"K", "Metrônomo"},
            {"M / S", "Mudo / solo da trilha selecionada"}, {"A", "Mostrar automação da trilha"},
            {"E / X", "Mostrar editor / mixer"}, {"I / B", "Inspetor / navegador"}, {"F", "Seguir cursor"},
            {"Ctrl+N / Ctrl+O / Ctrl+S", "Novo / abrir / salvar"}, {"Ctrl+Shift+N", "Nova trilha de instrumento"},
            {"Ctrl+Z / Ctrl+Shift+Z", "Desfazer / refazer"}, {"Ctrl+C / Ctrl+V", "Copiar / colar regiões"},
            {"Ctrl+D", "Duplicar regiões"}, {"Ctrl+E", "Dividir no cursor"}, {"Ctrl+J", "Unir regiões MIDI"},
            {"Del", "Excluir seleção"}, {"Ctrl+K", "Teclado musical (letras tocam notas)"},
            {"Teclado musical", "A W S E D F T G Y H U J K O L P ; — notas; Z/X oitava; C/V velocidade; Tab sustain"},
            {"Arranjo", "Duplo clique em trilha de instrumento cria região; Alt desativa a grade; Ctrl+arrastar copia"},
            {"Arranjo", "Ctrl+roda: zoom; Shift+roda: rolagem horizontal"},
            {"Piano roll", "Duplo clique cria nota; botão direito apaga; arraste a borda para redimensionar"},
            {"Piano roll", "Q quantiza; setas transpõem (Shift: oitava); Ctrl+A seleciona tudo"},
            {"Botões giratórios", "Arraste vertical; Shift = ajuste fino; duplo clique = padrão; botão direito = automatizar"},
            {"F1", "Ajuda rápida: explica o controle sob o mouse"},
            {"Arranjo", "Ctrl+arrastar a borda direita de uma região de áudio estica o tempo (flex)"},
            {"Gravação em ciclo", "Com o ciclo ligado, cada volta vira um take (áudio) ou é mesclada (MIDI)"}};
        if (ImGui::BeginTable("sc", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV)) {
            for (auto& r : rows) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn(); ImGui::TextUnformatted(r[0]);
                ImGui::TableNextColumn(); ImGui::TextWrapped("%s", r[1]);
            }
            ImGui::EndTable();
        }
    }
    ImGui::End();
}

void App::drawAbout() {
    if (!showAbout_) return;
    ImGui::SetNextWindowSize(ImVec2(460, 0), ImGuiCond_Always);
    if (ImGui::Begin("Sobre", &showAbout_, ImGuiWindowFlags_NoResize)) {
        ImGui::Text("%s %s", SN_APP_NAME, SN_APP_VERSION);
        ImGui::TextWrapped("Estação de trabalho de áudio digital livre para FreeBSD, Debian e Ubuntu.");
        ImGui::Separator();
        ImGui::TextWrapped("Bibliotecas: Dear ImGui (MIT), miniaudio (domínio público / MIT-0), nlohmann/json (MIT), SDL2 (zlib).");
        ImGui::Text("Áudio: %s — %s", engine_.backendName().c_str(), engine_.deviceName().c_str());
        ImGui::Text("Taxa: %.0f Hz   Bloco interno: %d", engine_.sampleRate(), MAX_CHUNK);
#if defined(__i386__)
        ImGui::Text("Arquitetura: i386 (32 bits)");
#elif defined(__x86_64__)
        ImGui::Text("Arquitetura: x86_64 (64 bits)");
#endif
    }
    ImGui::End();
}

}  // namespace sn

// ---------------------------------------------------------------------------
// pouOS: modo estúdio com o Governador, avisos de memória e de armazenamento
namespace sn {
void App::pollPouOS() {
    if (!pouos_) return;
    double now = ImGui::GetTime();
    bool active = engine_.isPlaying() || engine_.isRecording();
    if (now - pouPoll_ > 2.0) {
        pouPoll_ = now;
        pouStatus_ = pouStatus();
        if (active && pouStatus_.ok && (pouStatus_.pressao == "haute" || pouStatus_.pressao == "critique") && now - pouWarnT_ > 60) {
            pouWarnT_ = now;
            setStatus("pouOS: memória sob pressão (o Flacon está segurando). Feche outros programas ou aumente o buffer de áudio nas Preferências.", true);
        }
    }
    if (settings_.pouStudio && active && !pouStudioOn_) {
        pouPrevMode_ = (pouStatus_.ok && !pouStatus_.mode.empty()) ? pouStatus_.mode : "auto";
        if (pouPrevMode_ != "max" && pouPrevMode_ != "off") pouRequestGovernorMode("max");
        pouSignalAudio(true);
        pouStudioOn_ = true;
        pouIdleSince_ = now;
    }
    if (pouStudioOn_) {
        if (active) pouIdleSince_ = now;
        else if (now - pouIdleSince_ > 15.0 || !settings_.pouStudio) leavePouStudio();
    }
}

void App::leavePouStudio(bool wait) {
    if (!pouStudioOn_) return;
    if (pouPrevMode_ != "max" && pouPrevMode_ != "off") pouRequestGovernorMode(pouPrevMode_, wait);
    pouSignalAudio(false);
    pouStudioOn_ = false;
}
}  // namespace sn
