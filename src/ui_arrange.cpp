#include <SDL.h>
// Sinusoïdale — área de arranjo, inspetor e navegador
#include <filesystem>
#include "app.h"
#include "imgui_internal.h"
#include "ladspa_host.h"
#include "lv2_host.h"
#include "soundbank.h"
#include "clap_host.h"
#include "vst3_host.h"

namespace sn {
namespace fs = std::filesystem;

namespace {
struct Row {
    Track* t;
    float y, h, autoY, autoH;
};
const char* kSnapNames[] = {"Compasso", "1/2", "1/4", "1/16", "1/8", "1/32", "1/4 terc.", "1/8 terc.", "1/16 terc."};
}  // namespace

// ===========================================================================
void App::drawInspector(float w, float h) {
    ImGui::BeginChild("inspector", ImVec2(w, h), ImGuiChildFlags_Borders);
    Track* t = selTrack();
    if (ImGui::CollapsingHeader("Trilha", ImGuiTreeNodeFlags_DefaultOpen)) {
        if (!t) ImGui::TextDisabled("Nenhuma trilha selecionada");
        else {
            ImGui::PushID(t->id);
            char buf[128];
            snprintf(buf, sizeof buf, "%s", t->name.c_str());
            ImGui::SetNextItemWidth(-1);
            if (ImGui::InputText("##nome", buf, sizeof buf)) t->name = buf;
            if (ImGui::IsItemDeactivatedAfterEdit()) commit("renomear");
            const char* types[] = {"Áudio", "Instrumento", "Bus auxiliar", "Saída", "Pilha de somatória"};
            ImGui::TextDisabled("Tipo: %s", types[(int)t->type]);
            ui::LabelRow("Volume");
            ImGui::SliderFloat("##Volume", &t->volDb, -60, 6, "%.1f dB");
            autoTouch(*t, "vol", ImGui::IsItemActive(), t->volDb);
            help("Volume da trilha. No modo de automação 'Toque', mexer aqui durante a reprodução grava a automação.");
            if (ImGui::IsItemDeactivatedAfterEdit()) commit("volume");
            drawPanner(*t, false);
            const char* modes[] = {"Desligada", "Ler", "Toque (gravar)"};
            ui::LabelRow("Automação");
            if (ImGui::Combo("##Automação", &t->autoMode, modes, 3)) commit("modo de automação");
            help("Ler: a trilha segue as curvas desenhadas. Toque: enquanto você mexe num controle durante a reprodução, os movimentos são gravados; ao soltar, a curva volta a ser lida.");
            if (t->type == TrackType::Audio) {
                const char* ins[] = {"Entrada 1 (esq.)", "Entrada 2 (dir.)", "Entradas 1+2 (estéreo)"};
                ui::LabelRow("Entrada");
                if (ImGui::Combo("##Entrada", &t->inputChannel, ins, 3)) commit("entrada");
                if (ImGui::Checkbox("Monitorar entrada", &t->monitor)) commit("monitor");
            }
            if (t->type == TrackType::Instrument && t->inst) {
                ImGui::Separator();
                ImGui::Text("Instrumento: %s", t->inst->name().c_str());
                auto pr = t->inst->presets();
                if (!pr.empty()) {
                    ImGui::SetNextItemWidth(-60);
                    int pi = t->inst->presetIndex;
                    if (ImGui::BeginCombo("Preset", pi >= 0 && pi < (int)pr.size() ? pr[pi].c_str() : "(personalizado)")) {
                        for (int i = 0; i < (int)pr.size(); ++i)
                            if (ImGui::Selectable(pr[i].c_str(), i == pi)) {
                                std::lock_guard<std::mutex> lk(engine_.mtx);
                                t->inst->loadPreset(i);
                                commit("preset");
                            }
                        ImGui::EndCombo();
                    }
                }
                if (ImGui::Button("Editar instrumento…", ImVec2(-1, 0))) instWinTrack_ = t->id;
                help("Abre os controles do instrumento (timbre, envelopes, presets e, na bateria de amostras, os 16 pads).");
                ImGui::TextDisabled("Efeitos MIDI");
                for (int i = 0; i < (int)t->midifx.size(); ++i) {
                    ImGui::PushID(1000 + i);
                    MidiEffect* e = t->midifx[i].get();
                    bool on = !e->bypass;
                    if (ImGui::Checkbox("##mon", &on)) { e->bypass = !on; commit("bypass MIDI"); }
                    ImGui::SameLine();
                    if (ImGui::Button(e->name().c_str(), ImVec2(-28, 0))) { FxWin fw{t->id, i, true}; fw.midi = true; fxWins_.push_back(fw); }
                    ImGui::SameLine();
                    if (ImGui::Button("x")) {
                        { std::lock_guard<std::mutex> lk(engine_.mtx); t->midifx.erase(t->midifx.begin() + i); t->inst->allNotesOff(); }
                        commit("remover efeito MIDI");
                        ImGui::PopID();
                        break;
                    }
                    ImGui::PopID();
                }
                if (ImGui::Button("+ Efeito MIDI", ImVec2(-1, 0))) ImGui::OpenPopup("addmfx");
                help("Efeitos MIDI transformam as notas antes do instrumento: arpejador, acordes automáticos, forçar escala e controle de velocidade.");
                if (ImGui::BeginPopup("addmfx")) { drawMidiEffectMenu(t); ImGui::EndPopup(); }
            }
            if (t->type != TrackType::Master) {
                ImGui::Separator();
                ImGui::TextDisabled("Envios");
                std::vector<Track*> buses;
                for (auto& x : proj_->tracks) if (x->isBus() && x.get() != t) buses.push_back(x.get());
                for (int s = 0; s < 4; ++s) {
                    ImGui::PushID(s);
                    Send& sd = t->sends[s];
                    Track* b = proj_->findTrack(sd.bus);
                    ImGui::SetNextItemWidth(w * 0.45f);
                    if (ImGui::BeginCombo("##bus", b ? b->name.c_str() : "—")) {
                        if (ImGui::Selectable("—", !b)) { sd.bus = -1; commit("envio"); }
                        for (auto* x : buses)
                            if (ImGui::Selectable(x->name.c_str(), x == b)) { sd.bus = x->id; if (sd.level <= 0) sd.level = 0.3f; commit("envio"); }
                        ImGui::EndCombo();
                    }
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(-1);
                    ImGui::SliderFloat("##lvl", &sd.level, 0, 1, "%.2f");
                    if (ImGui::IsItemDeactivatedAfterEdit()) commit("nível de envio");
                    ImGui::PopID();
                }
            }
            ImGui::Separator();
            ImGui::TextDisabled("Efeitos de inserção");
            for (int i = 0; i < (int)t->fx.size(); ++i) {
                ImGui::PushID(i);
                Effect* e = t->fx[i].get();
                bool on = !e->bypass;
                if (ImGui::Checkbox("##on", &on)) { e->bypass = !on; commit("bypass"); }
                ImGui::SameLine();
                if (ImGui::Button(e->name().c_str(), ImVec2(-28, 0))) fxWins_.push_back({t->id, i, true});
                ImGui::SameLine();
                if (ImGui::Button("x")) {
                    { std::lock_guard<std::mutex> lk(engine_.mtx); t->fx.erase(t->fx.begin() + i); fxSlotRemoved(*t, i); }
                    commit("remover efeito");
                    ImGui::PopID();
                    break;
                }
                ImGui::PopID();
            }
            if (ImGui::Button("+ Adicionar efeito", ImVec2(-1, 0))) ImGui::OpenPopup("addfx_insp");
            help("Efeitos de inserção processam o som da trilha em série, de cima para baixo (EQ, compressor, saturação, correção de afinação…).");
            if (ImGui::BeginPopup("addfx_insp")) { drawEffectMenu(t); ImGui::EndPopup(); }
            ImGui::PopID();
        }
    }
    // região
    Track* owner = nullptr;
    Region* r = selRegions_.size() == 1 ? proj_->findRegion(*selRegions_.begin(), &owner) : nullptr;
    if (ImGui::CollapsingHeader("Região", ImGuiTreeNodeFlags_DefaultOpen)) {
        if (!r) ImGui::TextDisabled(selRegions_.empty() ? "Nenhuma região selecionada" : "%d regiões selecionadas", (int)selRegions_.size());
        else {
            ImGui::PushID(r->id);
            char buf[128];
            snprintf(buf, sizeof buf, "%s", r->name.c_str());
            ImGui::SetNextItemWidth(-1);
            if (ImGui::InputText("##rn", buf, sizeof buf)) r->name = buf;
            if (ImGui::IsItemDeactivatedAfterEdit()) commit("renomear região");
            ImGui::Text("Início: %s", positionString(r->start).c_str());
            float len = (float)r->length;
            ui::LabelRow("Duração");
            if (ImGui::DragFloat("##Duração", &len, 0.05f, 0.0625f, 4096, "%.2f tempos")) {
                if (!r->midi && r->sample) len = std::min(len, (float)audioMaxBeats(*r));
                r->length = std::max(0.0625f, len);
            }
            if (ImGui::IsItemDeactivatedAfterEdit()) { if (r->gen) regenerateRegion(*r, *proj_); commit("duração"); }
            if (ImGui::Checkbox("Mudo", &r->muted)) commit("região muda");
            ui::LabelRow("Cor");
            ImGui::SliderInt("##Cor", &r->color, -1, 11, r->color < 0 ? "da trilha" : "%d");
            if (ImGui::IsItemDeactivatedAfterEdit()) commit("cor");
            if (r->midi) {
                ImGui::Text("Notas: %d", (int)r->notes.size());
                if (ImGui::Button("Quantizar", ImVec2(-1, 0))) {
                    std::lock_guard<std::mutex> lk(engine_.mtx);
                    quantizeNotes(r->notes, gridBeats(), 1.f, false, swing_);
                    commit("quantizar");
                }
                if (ImGui::Button("Transpor +1", ImVec2(w * 0.45f, 0))) { for (auto& n : r->notes) n.pitch = std::min(127, n.pitch + 1); commit("transpor"); }
                ImGui::SameLine();
                if (ImGui::Button("Transpor -1", ImVec2(-1, 0))) { for (auto& n : r->notes) n.pitch = std::max(0, n.pitch - 1); commit("transpor"); }
                if (r->gen && ImGui::Button("Converter em MIDI comum", ImVec2(-1, 0))) { r->gen = 0; commit("converter região"); }
            } else {
                ui::LabelRow("Ganho");
                ImGui::SliderFloat("##Ganho", &r->gainDb, -48, 24, "%.1f dB");
                if (ImGui::IsItemDeactivatedAfterEdit()) commit("ganho");
                float fi = (float)r->fadeIn * 1000, fo = (float)r->fadeOut * 1000;
                ui::LabelRow("Fade in");
                if (ImGui::DragFloat("##Fade in", &fi, 5, 0, 30000, "%.0f ms")) r->fadeIn = fi / 1000;
                if (ImGui::IsItemDeactivatedAfterEdit()) commit("fade");
                ui::LabelRow("Fade out");
                if (ImGui::DragFloat("##Fade out", &fo, 5, 0, 30000, "%.0f ms")) r->fadeOut = fo / 1000;
                if (ImGui::IsItemDeactivatedAfterEdit()) commit("fade");
                ImGui::SeparatorText("Flex (tempo e afinação)");
                if (ImGui::Checkbox("Seguir andamento do projeto", &r->followTempo)) {
                    if (r->followTempo && r->sourceBpm <= 0 && r->sample) {
                        TempoEstimate te = detectTempo(*r->sample);
                        r->sourceBpm = te.bpm > 0 ? te.bpm : proj_->bpm;
                    }
                    double ratioOld = r->followTempo ? 1.0 : r->sourceBpm / proj_->bpm;
                    (void)ratioOld;
                    r->length = audioMaxBeats(*r);
                    scheduleRender(*r);
                    commit("seguir andamento");
                }
                help("Estica ou comprime o áudio para acompanhar o andamento do projeto, sem mudar a afinação. Ideal para loops.");
                float sb = (float)r->sourceBpm;
                ui::LabelRow("Andamento original");
                if (ImGui::DragFloat("##Andamento original", &sb, 0.1f, 0, 400, sb > 0 ? "%.1f BPM" : "desconhecido")) r->sourceBpm = sb;
                if (ImGui::IsItemDeactivatedAfterEdit()) { r->length = audioMaxBeats(*r); scheduleRender(*r); commit("andamento original"); }
                ImGui::SameLine();
                if (ImGui::SmallButton("Detectar") && r->sample) {
                    TempoEstimate te = detectTempo(*r->sample);
                    if (te.bpm > 0) {
                        r->sourceBpm = te.bpm;
                        char b[96]; snprintf(b, sizeof b, "Andamento detectado: %.1f BPM (confiança %.0f%%)", te.bpm, te.confidence * 100);
                        setStatus(b);
                        r->length = audioMaxBeats(*r);
                        scheduleRender(*r);
                        commit("detectar andamento");
                    } else setStatus("Não foi possível detectar o andamento (áudio curto ou sem pulsação clara).", true);
                }
                float st = (float)(r->stretch * 100);
                ui::LabelRow("Esticar");
                if (ImGui::DragFloat("##Esticar", &st, 0.5f, 25, 400, "%.1f %%")) {}
                help("Duração relativa do áudio: 200% fica duas vezes mais lento sem mudar a afinação. Atalho: Ctrl+arrastar a borda direita da região.");
                if (ImGui::IsItemDeactivatedAfterEdit()) { setRegionStretch(*r, st / 100.0); commit("esticar"); }
                ui::LabelRow("Transpor");
                if (ImGui::SliderFloat("##Transpor", &r->transpose, -12, 12, "%.1f st")) {}
                help("Muda a afinação do áudio em semitons sem alterar a duração.");
                if (ImGui::IsItemDeactivatedAfterEdit()) { scheduleRender(*r); commit("transpor áudio"); }
                if (!renderJobs_.empty()) ImGui::TextColored(ImVec4(0.92f, 0.77f, 0.31f, 1), "Processando flex…");
                if (!r->takes.empty()) {
                    ImGui::SeparatorText("Takes");
                    for (int k = 0; k < (int)r->takes.size(); ++k) {
                        ImGui::PushID(k);
                        std::string lbl = "Take " + std::to_string(k + 1);
                        if (ImGui::RadioButton(lbl.c_str(), r->activeTake == k)) selectTake(*r, k);
                        ImGui::SameLine();
                        if (ImGui::SmallButton("ouvir")) engine_.preview(r->takes[k].sample);
                        ImGui::PopID();
                    }
                    if (ImGui::Button(r->comp.empty() ? "Manter só o take ativo" : "Achatar o comp num arquivo", ImVec2(-1, 0))) {
                        if (!r->comp.empty() && r->sample) {
                            std::string path = proj_->audioDir() + "/comp_" + std::to_string(r->id) + "_" + std::to_string(SDL_GetTicks()) + ".wav";
                            std::string err;
                            if (writeWav(path, r->sample->data.data(), r->sample->frames, r->sample->sampleRate, 24, &err)) {
                                std::lock_guard<std::mutex> lk(engine_.mtx);
                                std::vector<float> d = r->sample->data;
                                r->sample = makeSample(path, std::move(d), r->sample->sampleRate);
                                r->samplePath = path;
                            } else setStatus(err, true);
                        }
                        { std::lock_guard<std::mutex> lk(engine_.mtx); r->takes.clear(); r->comp.clear(); r->activeTake = -1; }
                        commit("achatar takes");
                    }
                    help("Cada volta da gravação em ciclo virou um take. Escolha o melhor; os outros continuam guardados até você achatar a pasta.");
                }
                if (r->sample && ImGui::Button("Normalizar", ImVec2(-1, 0))) {
                    float pk = r->sample->peakAbs();
                    if (pk > 1e-6f) { r->gainDb = -0.3f - linToDb(pk); commit("normalizar"); }
                }
                ImGui::TextWrapped("Arquivo: %s", r->samplePath.c_str());
            }
            ImGui::PopID();
        }
    }
    if (ImGui::CollapsingHeader("Projeto")) {
        char buf[128];
        snprintf(buf, sizeof buf, "%s", proj_->name.c_str());
        ImGui::SetNextItemWidth(-1);
        if (ImGui::InputText("##pn", buf, sizeof buf)) proj_->name = buf;
        if (ImGui::IsItemDeactivatedAfterEdit()) commit("nome do projeto");
        float ls = (float)proj_->loopStart / proj_->beatsPerBar() + 1, le = (float)proj_->loopEnd / proj_->beatsPerBar() + 1;
        ui::LabelRow("Ciclo início");
        if (ImGui::DragFloat("##Ciclo início", &ls, 0.05f, 1, 9999, "comp. %.2f")) proj_->loopStart = (ls - 1) * proj_->beatsPerBar();
        ui::LabelRow("Ciclo fim");
        if (ImGui::DragFloat("##Ciclo fim", &le, 0.05f, 1, 9999, "comp. %.2f")) proj_->loopEnd = std::max(proj_->loopStart + 0.25, (double)(le - 1) * proj_->beatsPerBar());
        ImGui::Text("Marcadores:");
        for (size_t i = 0; i < proj_->markers.size(); ++i) {
            ImGui::PushID((int)i);
            if (ImGui::SmallButton(">")) engine_.setPosition(proj_->markers[i].beat);
            ImGui::SameLine();
            char mb[96];
            snprintf(mb, sizeof mb, "%s", proj_->markers[i].name.c_str());
            ImGui::SetNextItemWidth(-28);
            if (ImGui::InputText("##m", mb, sizeof mb)) proj_->markers[i].name = mb;
            ImGui::SameLine();
            if (ImGui::SmallButton("x")) { proj_->markers.erase(proj_->markers.begin() + i); commit("marcador"); ImGui::PopID(); break; }
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
}

void App::drawEffectMenu(Track* t) {
    // efeitos internos agrupados por categoria (submenus), na ordem em que aparecem
    auto all = builtinEffects();
    std::vector<std::string> cats;
    for (auto& d : all) if (std::find(cats.begin(), cats.end(), d.category) == cats.end()) cats.push_back(d.category);
    ImGui::SeparatorText("Efeitos do Sinusoïdale");
    for (auto& c : cats) {
        if (!ImGui::BeginMenu(c.c_str())) continue;
        for (auto& d : all) if (d.category == c && ImGui::MenuItem(d.name.c_str())) addEffect(t, d.id);
        ImGui::EndMenu();
    }
    ImGui::SeparatorText("Plugins instalados");
    if (ImGui::BeginMenu("Plugins VST3", true)) {
        int shown = 0;
        for (auto& p : vst3Plugins()) {
            if (p.instrument) continue;
            ++shown;
            if (ImGui::MenuItem(p.name.c_str(), p.vendor.c_str())) addEffect(t, p.id);
        }
        if (!shown) ImGui::TextDisabled("Nenhum efeito VST3 encontrado (~/.vst3, /usr/lib/vst3). Ex.: lsp-plugins-vst3, dpf-plugins-vst3.");
        ImGui::Separator();
        if (ImGui::MenuItem("Procurar novamente")) vst3Plugins(true);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Plugins CLAP", true)) {
        auto& cl = clapPlugins();
        int shown = 0;
        for (auto& p : cl) {
            if (p.instrument) continue;
            ++shown;
            if (ImGui::MenuItem(p.name.c_str(), p.vendor.c_str())) addEffect(t, p.id);
        }
        if (!shown) ImGui::TextDisabled("Nenhum efeito CLAP encontrado (~/.clap, /usr/lib/clap). Ex.: lsp-plugins-clap, dpf-plugins-clap.");
        ImGui::Separator();
        if (ImGui::MenuItem("Procurar novamente")) clapPlugins(true);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Plugins LV2", true)) {
        if (!lv2Available()) ImGui::TextDisabled("Esta compilação não inclui suporte a LV2 (biblioteca lilv ausente).");
        else {
            auto& lv = lv2Plugins();
            if (lv.empty()) ImGui::TextDisabled("Nenhum plugin LV2 compatível encontrado (instale p.ex. x42-plugins, lsp-plugins-lv2, calf-plugins).");
            static char filt[64] = "";
            ImGui::SetNextItemWidth(200);
            ImGui::InputTextWithHint("##lv2f", "Buscar…", filt, sizeof filt);
            std::string f = filt;
            for (auto& c : f) c = (char)std::tolower((unsigned char)c);
            int shown = 0;
            for (auto& p : lv) {
                std::string n = p.name;
                for (auto& c : n) c = (char)std::tolower((unsigned char)c);
                if (!f.empty() && n.find(f) == std::string::npos) continue;
                if (++shown > 300) { ImGui::TextDisabled("… refine a busca"); break; }
                if (ImGui::MenuItem(p.name.c_str(), p.author.c_str())) addEffect(t, p.id);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Procurar novamente")) lv2Plugins(true);
        }
        ImGui::EndMenu();
    }
    auto& lp = ladspaPlugins();
    if (ImGui::BeginMenu("Plugins LADSPA", true)) {
        if (lp.empty()) ImGui::TextDisabled("Nenhum plugin encontrado (instale p.ex. swh-plugins, caps, tap-plugins)");
        std::string maker;
        for (auto& p : lp)
            if (ImGui::MenuItem(p.name.c_str(), p.maker.c_str())) addEffect(t, p.id);
        ImGui::Separator();
        if (ImGui::MenuItem("Procurar novamente")) ladspaPlugins(true);
        ImGui::EndMenu();
    }
}

// ===========================================================================
void App::drawArrange(float w, float h) {
    ImGuiIO& io = ImGui::GetIO();
    float sc = settings_.uiScale;
    ImGui::BeginChild("arrange", ImVec2(w, h), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    // barra de ferramentas
    if (ImGui::Button("+ Trilha")) ImGui::OpenPopup("newtrack");
    help("Cria uma trilha: áudio (gravar voz/instrumentos), instrumento virtual, baterista, músico de sessão ou bus de efeitos.");
    if (ImGui::BeginPopup("newtrack")) {
        if (ImGui::MenuItem("Áudio")) { addTrack(TrackType::Audio); commit("nova trilha"); }
        for (auto& d : builtinInstruments()) if (ImGui::MenuItem(d.name.c_str())) { addTrack(TrackType::Instrument, d.id); commit("nova trilha"); }
        if (ImGui::BeginMenu("Instrumentos VST3")) {
            int shown = 0;
            for (auto& p : vst3Plugins())
                if (p.instrument && ++shown && ImGui::MenuItem(p.name.c_str(), p.vendor.c_str())) {
                    Track* nt = addTrack(TrackType::Instrument, p.id);
                    if (!nt->inst) setStatus("Não foi possível carregar " + p.name, true);
                    else nt->name = p.name;
                    commit("nova trilha");
                }
            if (!shown) ImGui::TextDisabled("Nenhum instrumento VST3 encontrado.");
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Instrumentos CLAP")) {
            int shown = 0;
            for (auto& p : clapPlugins())
                if (p.instrument && ++shown && ImGui::MenuItem(p.name.c_str(), p.vendor.c_str())) {
                    Track* nt = addTrack(TrackType::Instrument, p.id);
                    if (!nt->inst) setStatus("Não foi possível carregar " + p.name, true);
                    else nt->name = p.name;
                    commit("nova trilha");
                }
            if (!shown) ImGui::TextDisabled("Nenhum instrumento CLAP encontrado.");
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem("Baterista virtual")) createDrummerRegion(nullptr, 0, 8);
        if (ImGui::MenuItem("Músico de sessão")) createSessionRegion(nullptr, 0, 8);
        if (ImGui::MenuItem("Bus auxiliar")) { addTrack(TrackType::Bus); commit("novo bus"); }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    ui::ToggleButton("Grade ao vivo", &liveView_, IM_COL32(84, 196, 120, 255));
    help("Grade ao vivo: cada trilha ganha células com loops que você dispara em tempo real, sempre no tempo certo. Ótimo para experimentar ideias e se apresentar.");
    if (liveView_) {
        drawLiveGrid(ImGui::GetContentRegionAvail().x, ImGui::GetContentRegionAvail().y);
        ImGui::EndChild();
        return;
    }
    auto btnW = [](const char* l) { return ImGui::CalcTextSize(l).x + ImGui::GetStyle().FramePadding.x * 2; };
    ui::SameLineIfFits(ImGui::GetFrameHeight() + btnW("Grade"));
    ImGui::Checkbox("Grade", &snapOn_);
    help("Com a grade ligada, regiões e notas se encaixam nas divisões escolhidas ao lado. Segure Alt para mover livremente.");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(96 * sc);
    ImGui::Combo("##snap", &snapIdx_, kSnapNames, 9);
    ui::SameLineIfFits(ImGui::GetFrameHeight() + btnW("Seguir"));
    ImGui::Checkbox("Seguir", &followPlayhead_);
    ui::SameLineIfFits(btnW("Dividir"));
    if (ImGui::Button("Dividir")) splitAtPlayhead();
    ui::SameLineIfFits(btnW("Duplicar"));
    if (ImGui::Button("Duplicar")) duplicateSelectedRegions();
    ui::SameLineIfFits(btnW("Excluir"));
    if (ImGui::Button("Excluir")) deleteSelectedRegions();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    float headerW = clampv(230 * sc, 150.f, ImGui::GetContentRegionAvail().x * 0.4f);
    float tempoH = 20 * sc;
    float rulerH = 36 * sc + tempoH;
    ImVec2 o = ImGui::GetCursorScreenPos();
    float areaW = ImGui::GetContentRegionAvail().x;
    float laneX0 = o.x + headerW;
    float laneW = areaW - headerW;
    double ppb = pxPerBeat_;
    double bpb = proj_->beatsPerBar();
    double totalBeats = std::max(proj_->endBeat() + bpb * 16, (double)(laneW / ppb) + bpb * 4);
    float maxScroll = std::max(0.f, (float)(totalBeats * ppb - laneW));
    arrScrollX_ = clampv(arrScrollX_, 0.f, maxScroll);
    double playhead = engine_.position();
    if (followPlayhead_ && engine_.isPlaying() && drag_ == DragNone) {
        float px = (float)(playhead * ppb) - arrScrollX_;
        if (px > laneW - 40 || px < 0) arrScrollX_ = clampv((float)(playhead * ppb) - 60.f, 0.f, maxScroll);
    }
    auto xOf = [&](double beat) { return laneX0 + (float)(beat * ppb) - arrScrollX_; };
    auto beatOf = [&](float x) { return (x - laneX0 + arrScrollX_) / ppb; };

    // ---------------- régua
    {
        ImGui::SetCursorScreenPos(ImVec2(laneX0, o.y));
        ImGui::InvisibleButton("##ruler", ImVec2(std::max(1.f, laneW), rulerH));
        bool hov = ImGui::IsItemHovered();
        dl->PushClipRect(ImVec2(laneX0, o.y), ImVec2(laneX0 + laneW, o.y + rulerH), true);
        dl->AddRectFilled(ImVec2(laneX0, o.y), ImVec2(laneX0 + laneW, o.y + rulerH), IM_COL32(34, 38, 47, 255));
        float loopH = 11 * sc;
        // faixa do ciclo
        float lx0 = xOf(proj_->loopStart), lx1 = xOf(proj_->loopEnd);
        dl->AddRectFilled(ImVec2(lx0, o.y), ImVec2(lx1, o.y + loopH),
                          proj_->loopOn ? IM_COL32(236, 196, 80, 230) : IM_COL32(120, 110, 80, 160), 3);
        // números de compasso (respeitando mudanças de fórmula de compasso)
        float barsH = rulerH - tempoH;
        {
            int b0i, n0, d0;
            double in0;
            proj_->beatToBar(std::max(0.0, beatOf(laneX0)), b0i, in0, n0, d0);
            double avgBar = proj_->barLengthAt(std::max(0.0, beatOf(laneX0)));
            int barStep = ppb * avgBar < 30 ? (ppb * avgBar < 12 ? 8 : 4) : 1;
            for (int b = std::max(0, b0i - 1);; ++b) {
                double bb = proj_->barToBeat(b);
                float x = xOf(bb);
                if (x > laneX0 + laneW + 4) break;
                int num, den;
                proj_->sigAtBar(b, num, den);
                bool major = b % barStep == 0;
                dl->AddLine(ImVec2(x, o.y + (major ? loopH : barsH - 6)), ImVec2(x, o.y + barsH), IM_COL32(120, 128, 140, 255));
                if (major) {
                    char nb[16];
                    snprintf(nb, sizeof nb, "%d", b + 1);
                    dl->AddText(ImVec2(x + 3, o.y + loopH + 2), IM_COL32(200, 205, 212, 255), nb);
                }
                for (auto& sc2 : proj_->sigChanges)
                    if (sc2.bar == b) {
                        char sb[16];
                        snprintf(sb, sizeof sb, "%d/%d", sc2.num, sc2.den);
                        dl->AddText(ImVec2(x + 3, o.y + barsH - 15 * sc), IM_COL32(120, 200, 230, 255), sb);
                    }
                double beatLen = 4.0 / den;
                if (ppb * beatLen > 14)
                    for (int k = 1; k < num; ++k) {
                        float xb = xOf(bb + k * beatLen);
                        dl->AddLine(ImVec2(xb, o.y + barsH - 4), ImVec2(xb, o.y + barsH), IM_COL32(90, 96, 108, 255));
                    }
            }
        }
        // faixa de andamento
        float ty0 = o.y + barsH, ty1 = o.y + rulerH;
        dl->AddRectFilled(ImVec2(laneX0, ty0), ImVec2(laneX0 + laneW, ty1), IM_COL32(28, 31, 38, 255));
        double tmin = proj_->bpm, tmax = proj_->bpm;
        for (auto& tp : proj_->tempoMap) { tmin = std::min(tmin, tp.bpm); tmax = std::max(tmax, tp.bpm); }
        tmin -= 10; tmax += 10;
        auto tY = [&](double b) { return ty1 - 3 - (float)((b - tmin) / (tmax - tmin)) * (tempoH - 6); };
        {
            double cur = proj_->bpm, pos = 0;
            ImU32 tc = IM_COL32(236, 196, 80, 255);
            for (auto& tp : proj_->tempoMap) {
                dl->AddLine(ImVec2(xOf(pos), tY(cur)), ImVec2(xOf(tp.beat), tY(cur)), tc, 1.5f);
                dl->AddLine(ImVec2(xOf(tp.beat), tY(cur)), ImVec2(xOf(tp.beat), tY(tp.bpm)), tc, 1.5f);
                dl->AddCircleFilled(ImVec2(xOf(tp.beat), tY(tp.bpm)), 3.5f, tc);
                char tb[16];
                snprintf(tb, sizeof tb, "%.0f", tp.bpm);
                dl->AddText(ImVec2(xOf(tp.beat) + 4, ty0), IM_COL32(236, 196, 80, 200), tb);
                pos = tp.beat;
                cur = tp.bpm;
            }
            dl->AddLine(ImVec2(xOf(pos), tY(cur)), ImVec2(laneX0 + laneW, tY(cur)), tc, 1.5f);
        }
        for (auto& m : proj_->markers) {
            float x = xOf(m.beat);
            dl->AddTriangleFilled(ImVec2(x, o.y + rulerH), ImVec2(x - 5, o.y + rulerH - 8), ImVec2(x + 5, o.y + rulerH - 8), IM_COL32(214, 104, 196, 255));
            dl->AddText(ImVec2(x + 6, o.y + rulerH - 16 * sc), IM_COL32(230, 160, 220, 255), m.name.c_str());
        }
        float phx = xOf(playhead);
        dl->AddTriangleFilled(ImVec2(phx - 6, o.y + loopH), ImVec2(phx + 6, o.y + loopH), ImVec2(phx, o.y + loopH + 9), IM_COL32(255, 255, 255, 255));
        dl->PopClipRect();
        bool inTempo = io.MousePos.y >= o.y + rulerH - tempoH;
        if (ImGui::IsItemActivated()) {
            dragStart_ = io.MousePos;
            if (inTempo) {
                // faixa de andamento: clique perto de um ponto arrasta; duplo clique cria
                dragTempoIdx_ = -1;
                for (size_t k = 0; k < proj_->tempoMap.size(); ++k)
                    if (std::fabs(xOf(proj_->tempoMap[k].beat) - io.MousePos.x) < 7) dragTempoIdx_ = (int)k;
                if (dragTempoIdx_ < 0 && ImGui::IsMouseDoubleClicked(0)) {
                    double b = snapBeat(beatOf(io.MousePos.x));
                    if (b > 0) {
                        std::lock_guard<std::mutex> lk(engine_.mtx);
                        TempoPoint tp{b, proj_->tempoAt(b)};
                        auto it = std::upper_bound(proj_->tempoMap.begin(), proj_->tempoMap.end(), b, [](double x, const TempoPoint& p) { return x < p.beat; });
                        dragTempoIdx_ = (int)(proj_->tempoMap.insert(it, tp) - proj_->tempoMap.begin());
                    }
                }
                drag_ = dragTempoIdx_ >= 0 ? DragTempo : DragNone;
            } else if (io.MousePos.y < o.y + loopH) { drag_ = DragLoop; dragBeat0_ = snapBeat(beatOf(io.MousePos.x)); }
            else {
                drag_ = DragPlayhead;
                // clique em marcador salta para ele
                for (auto& m : proj_->markers) if (std::fabs(xOf(m.beat) - io.MousePos.x) < 6) dragBeat0_ = m.beat;
            }
        }
        if (ImGui::IsItemActive()) {
            double b = snapBeat(beatOf(io.MousePos.x));
            if (drag_ == DragLoop && std::fabs(io.MousePos.x - dragStart_.x) > 3) {
                proj_->loopStart = std::min(dragBeat0_, b);
                proj_->loopEnd = std::max(dragBeat0_ + 0.25, b);
                if (proj_->loopEnd - proj_->loopStart < gridBeats()) proj_->loopEnd = proj_->loopStart + gridBeats();
                proj_->loopOn = true;
            } else if (drag_ == DragPlayhead) {
                engine_.setPosition(std::max(0.0, io.KeyAlt ? beatOf(io.MousePos.x) : b));
            } else if (drag_ == DragTempo && dragTempoIdx_ >= 0 && dragTempoIdx_ < (int)proj_->tempoMap.size()) {
                std::lock_guard<std::mutex> lk(engine_.mtx);
                auto& tm = proj_->tempoMap;
                TempoPoint& tp = tm[dragTempoIdx_];
                tp.bpm = clampv(tp.bpm - io.MouseDelta.y * (io.KeyShift ? 0.05 : 0.5), 20.0, 400.0);
                double lo = dragTempoIdx_ > 0 ? tm[dragTempoIdx_ - 1].beat + 0.25 : 0.25;
                double hi = dragTempoIdx_ + 1 < (int)tm.size() ? tm[dragTempoIdx_ + 1].beat - 0.25 : 1e9;
                if (std::fabs(io.MousePos.x - dragStart_.x) > 4) tp.beat = clampv(b, lo, hi);
                ImGui::SetTooltip("%.1f BPM em %s", tp.bpm, positionString(tp.beat).c_str());
            }
        }
        if (ImGui::IsItemDeactivated()) {
            if (drag_ == DragLoop && std::fabs(io.MousePos.x - dragStart_.x) <= 3) proj_->loopOn = !proj_->loopOn;
            if (drag_ == DragTempo) { refreshFlex(); commit("mapa de andamento"); }
            drag_ = DragNone;
        }
        if (hov && inTempo) {
            ImGui::SetTooltip("Faixa de andamento: duplo clique cria uma mudança; arraste o ponto (vertical = BPM, Shift = fino); botão direito apaga.");
            help("Mapa de andamento: a música pode acelerar ou desacelerar. Duplo clique adiciona um ponto, arraste para mudar o BPM e use o botão direito para apagar.");
        }
        if (hov && inTempo && ImGui::IsMouseClicked(1)) {
            for (size_t k = 0; k < proj_->tempoMap.size(); ++k)
                if (std::fabs(xOf(proj_->tempoMap[k].beat) - io.MousePos.x) < 7) {
                    { std::lock_guard<std::mutex> lk(engine_.mtx); proj_->tempoMap.erase(proj_->tempoMap.begin() + k); }
                    refreshFlex();
                    commit("apagar mudança de andamento");
                    break;
                }
        } else if (hov && ImGui::IsMouseClicked(1)) {
            dragBeat0_ = snapBeat(beatOf(io.MousePos.x));
            int bb, nn, dd;
            double in;
            proj_->beatToBar(dragBeat0_, bb, in, nn, dd);
            sigBar_ = in > 1e-3 ? bb + 1 : bb;
            sigNum_ = nn; sigDen_ = dd;
            ImGui::OpenPopup("rulerctx");
        }
        if (ImGui::BeginPopup("rulerctx")) {
            if (ImGui::MenuItem("Adicionar marcador aqui")) {
                proj_->markers.push_back({dragBeat0_, "Marcador " + std::to_string(proj_->markers.size() + 1)});
                commit("marcador");
            }
            if (ImGui::MenuItem("Definir início do ciclo aqui")) proj_->loopStart = dragBeat0_;
            if (ImGui::MenuItem("Definir fim do ciclo aqui")) proj_->loopEnd = std::max(proj_->loopStart + 0.25, dragBeat0_);
            if (ImGui::MenuItem("Mover cursor para cá")) engine_.setPosition(dragBeat0_);
            ImGui::Separator();
            if (ImGui::BeginMenu("Mudar fórmula de compasso…")) {
                ImGui::Text("A partir do compasso %d:", sigBar_ + 1);
                ImGui::SetNextItemWidth(60);
                ImGui::InputInt("##sn", &sigNum_, 1);
                sigNum_ = clampv(sigNum_, 1, 32);
                ImGui::SameLine(); ImGui::TextUnformatted("/"); ImGui::SameLine();
                static const int dens[] = {2, 4, 8, 16};
                ImGui::SetNextItemWidth(60);
                if (ImGui::BeginCombo("##sd", std::to_string(sigDen_).c_str())) {
                    for (int dv : dens) if (ImGui::Selectable(std::to_string(dv).c_str(), dv == sigDen_)) sigDen_ = dv;
                    ImGui::EndCombo();
                }
                if (ImGui::Button("Aplicar")) {
                    std::lock_guard<std::mutex> lk(engine_.mtx);
                    if (sigBar_ == 0) { proj_->tsNum = sigNum_; proj_->tsDen = sigDen_; }
                    else {
                        auto& v = proj_->sigChanges;
                        v.erase(std::remove_if(v.begin(), v.end(), [&](const SigChange& x) { return x.bar == sigBar_; }), v.end());
                        v.push_back({sigBar_, sigNum_, sigDen_});
                        std::sort(v.begin(), v.end(), [](const SigChange& a, const SigChange& b) { return a.bar < b.bar; });
                    }
                    commit("fórmula de compasso");
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (sigBar_ > 0 && ImGui::Button("Remover mudança")) {
                    std::lock_guard<std::mutex> lk(engine_.mtx);
                    auto& v = proj_->sigChanges;
                    v.erase(std::remove_if(v.begin(), v.end(), [&](const SigChange& x) { return x.bar == sigBar_; }), v.end());
                    commit("fórmula de compasso");
                }
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem("Mudança de andamento aqui")) {
                std::lock_guard<std::mutex> lk(engine_.mtx);
                if (dragBeat0_ > 0) {
                    proj_->tempoMap.push_back({dragBeat0_, proj_->tempoAt(dragBeat0_)});
                    std::sort(proj_->tempoMap.begin(), proj_->tempoMap.end(), [](const TempoPoint& a, const TempoPoint& b) { return a.beat < b.beat; });
                }
            }
            if (!proj_->tempoMap.empty() && ImGui::MenuItem("Remover todas as mudanças de andamento")) {
                { std::lock_guard<std::mutex> lk(engine_.mtx); proj_->tempoMap.clear(); }
                refreshFlex();
                commit("mapa de andamento");
            }
            ImGui::EndPopup();
        }
        // canto: informações
        dl->AddRectFilled(o, ImVec2(laneX0 - 2, o.y + rulerH), IM_COL32(34, 38, 47, 255));
        char info[64];
        snprintf(info, sizeof info, "%d trilhas", (int)proj_->tracks.size());
        dl->AddText(ImVec2(o.x + 8, o.y + 10 * sc), IM_COL32(150, 156, 168, 255), info);
        dl->AddText(ImVec2(laneX0 - 90 * sc, o.y + rulerH - tempoH + 2), IM_COL32(236, 196, 80, 200), "Andamento");
    }

    // ---------------- trilhas
    float scrollbarH = 16 * sc;
    float vsbW = 16 * sc;
    ImGui::SetCursorScreenPos(ImVec2(o.x, o.y + rulerH + 2));
    float tracksH = ImGui::GetContentRegionAvail().y - scrollbarH - 4;
    // altura total das trilhas sem zoom (para a barra de rolagem vertical com zoom)
    double baseContent = 60;
    for (auto& tp : proj_->tracks) {
        if (tp->parent >= 0) { Track* st = proj_->findTrack(tp->parent); if (st && st->isStack() && st->collapsed) continue; }
        baseContent += tp->height * sc + (tp->showAuto ? 56 * sc : 0) + 1;
    }
    ImGui::SetNextWindowScroll(ImVec2(0, arrScrollY_));
    ImGui::BeginChild("tracks", ImVec2(areaW - vsbW - 2, tracksH), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoScrollbar);
    ImDrawList* tdl = ImGui::GetWindowDrawList();
    ImVec2 to = ImGui::GetCursorScreenPos();
    float visTop = ImGui::GetWindowPos().y, visBot = visTop + ImGui::GetWindowHeight();
    std::vector<Row> rows;
    float y = to.y;
    for (auto& tp : proj_->tracks) {
        if (tp->parent >= 0) {
            Track* st = proj_->findTrack(tp->parent);
            if (st && st->isStack() && st->collapsed) continue;   // pilha recolhida
        }
        Row r{tp.get(), y, tp->height * sc * vZoom_, 0, 0};
        y += r.h;
        if (tp->showAuto) { r.autoY = y; r.autoH = 56 * sc * std::max(0.7f, std::min(vZoom_, 1.6f)); y += r.autoH; }
        rows.push_back(r);
        y += 1;
    }
    float contentH = std::max(y - to.y + 60, tracksH - 4);

    // cabeçalhos
    for (auto& row : rows) {
        Track& t = *row.t;
        if (row.y + row.h + row.autoH < visTop - 10 || row.y > visBot + 10) continue;
        ImGui::PushID(t.id);
        bool sel = t.id == selTrackId_ || selTracks_.count(t.id);
        float indent = t.parent >= 0 ? 14.f * sc : 0.f;
        ImVec2 a(to.x + indent, row.y), b(to.x + headerW - 4, row.y + row.h);
        if (indent > 0) tdl->AddLine(ImVec2(to.x + 6, row.y), ImVec2(to.x + 6, row.y + row.h + row.autoH), IM_COL32(110, 116, 128, 255), 2);
        tdl->AddRectFilled(a, ImVec2(b.x, row.y + row.h + row.autoH), sel ? IM_COL32(48, 58, 72, 255) : IM_COL32(36, 40, 50, 255), 3);
        tdl->AddRectFilled(a, ImVec2(a.x + 5, b.y), trackColor(t), 2);
        ImGui::SetCursorScreenPos(a);
        ImGui::SetNextItemAllowOverlap();
        ImGui::InvisibleButton("##hdr", ImVec2(headerW - 4 - indent, row.h));
        if (ImGui::IsItemClicked(0) && io.KeyCtrl) {
            if (selTracks_.empty() && selTrackId_ >= 0) selTracks_.insert(selTrackId_);
            if (selTracks_.count(t.id)) selTracks_.erase(t.id); else selTracks_.insert(t.id);
        } else if (ImGui::IsItemClicked(0) || ImGui::IsItemClicked(1)) {
            if (!(ImGui::IsItemClicked(1) && selTracks_.count(t.id))) selTracks_.clear();
            selTrackId_ = t.id;
            engine_.liveTrack = t.id;
        }
        help("Clique seleciona a trilha; Ctrl+clique seleciona várias (para criar uma pilha); arraste para reordenar; duplo clique renomeia; botão direito abre o menu.");
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) {
            renameTrackId_ = t.id;
            snprintf(renameBuf_, sizeof renameBuf_, "%s", t.name.c_str());
        }
        // arrastar o cabeçalho reordena as trilhas
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(0, 6)) {
            float my = io.MousePos.y;
            for (size_t k = 0; k < rows.size(); ++k) {
                if (rows[k].t == &t) continue;
                if (my > rows[k].y && my < rows[k].y + rows[k].h) {
                    if (rows[k].t->parent != t.parent || rows[k].t->isStack() || t.isStack()) break;   // só reordena dentro do mesmo nível
                    std::lock_guard<std::mutex> lk(engine_.mtx);
                    auto& v = proj_->tracks;
                    auto ia = std::find_if(v.begin(), v.end(), [&](auto& x) { return x.get() == &t; });
                    auto ib = std::find_if(v.begin(), v.end(), [&](auto& x) { return x.get() == rows[k].t; });
                    if (ia != v.end() && ib != v.end()) std::iter_swap(ia, ib);
                    break;
                }
            }
        }
        if (ImGui::IsItemDeactivated() && ImGui::GetMouseDragDelta(0).y != 0) commit("reordenar");
        if (ImGui::BeginPopupContextItem("hdrctx")) {
            if (ImGui::MenuItem("Renomear")) { renameTrackId_ = t.id; snprintf(renameBuf_, sizeof renameBuf_, "%s", t.name.c_str()); }
            if (ImGui::BeginMenu("Formato de canal")) { drawChanFormatMenu(t); ImGui::EndMenu(); }
            if (ImGui::BeginMenu("Cor")) {
                for (int c = 0; c < 12; ++c) {
                    ImGui::PushID(c);
                    ImGui::PushStyleColor(ImGuiCol_Button, trackPaletteColor(c));
                    if (ImGui::Button("   ")) { t.color = c; commit("cor"); }
                    ImGui::PopStyleColor();
                    if (c % 6 != 5) ImGui::SameLine();
                    ImGui::PopID();
                }
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem("Altura: compacta")) t.height = 44;
            if (ImGui::MenuItem("Altura: normal")) t.height = 64;
            if (ImGui::MenuItem("Altura: grande")) t.height = 110;
            if (ImGui::MenuItem("Mostrar automação", nullptr, t.showAuto)) t.showAuto = !t.showAuto;
            ImGui::Separator();
            if (t.type == TrackType::Instrument && ImGui::MenuItem("Editar instrumento…")) instWinTrack_ = t.id;
            if (t.type == TrackType::Instrument && ImGui::BeginMenu("Trocar instrumento")) {
                for (auto& d : builtinInstruments())
                    if (ImGui::MenuItem(d.name.c_str(), nullptr, d.id == t.instId)) {
                        auto inst = createInstrument(d.id);
                        inst->prepare(engine_.sampleRate());
                        std::lock_guard<std::mutex> lk(engine_.mtx);
                        t.inst = std::move(inst);
                        t.instId = d.id;
                        commit("trocar instrumento");
                    }
                ImGui::EndMenu();
            }
            if (t.type == TrackType::Instrument && ImGui::MenuItem("Converter em áudio (bounce)")) bounceTrackInPlace(&t);
            if (!t.isStack() && !t.isBus() && t.parent < 0 && ImGui::MenuItem("Criar pilha com as trilhas selecionadas")) { ImGui::EndPopup(); ImGui::PopID(); createStack(); goto tracks_changed; }
            if (t.parent >= 0 && ImGui::MenuItem("Tirar da pilha")) { t.parent = -1; commit("tirar da pilha"); }
            if (t.isStack() && ImGui::MenuItem("Desfazer pilha (manter trilhas)")) { ImGui::EndPopup(); ImGui::PopID(); dissolveStack(t.id); goto tracks_changed; }
            if (ImGui::MenuItem("Duplicar trilha")) { ImGui::EndPopup(); ImGui::PopID(); duplicateTrack(t.id); goto tracks_changed; }
            if (ImGui::MenuItem("Excluir trilha")) { ImGui::EndPopup(); ImGui::PopID(); deleteTrack(t.id); goto tracks_changed; }
            ImGui::EndPopup();
        }
        {
            float pad = 8 * sc;
            ImGui::SetCursorScreenPos(ImVec2(a.x + pad + 2, a.y + 4));
            if (renameTrackId_ == t.id) {
                ImGui::SetNextItemWidth(headerW - 30);
                ImGui::SetKeyboardFocusHere();
                if (ImGui::InputText("##ren", renameBuf_, sizeof renameBuf_, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll)) {
                    t.name = renameBuf_;
                    renameTrackId_ = -1;
                    commit("renomear");
                }
                if (ImGui::IsItemDeactivated() && renameTrackId_ == t.id) renameTrackId_ = -1;
            } else {
                const char* icon = t.type == TrackType::Audio ? "~" : t.type == TrackType::Instrument ? (t.instId == "drums" ? "#" : "♪") : "»";
                if (t.type == TrackType::Instrument && t.instId != "drums") icon = "M";
                if (t.isStack()) {
                    if (ImGui::SmallButton(t.collapsed ? "▸" : "▾")) t.collapsed = !t.collapsed;
                    help("Recolhe ou expande a pilha. Uma pilha soma o som das trilhas de dentro num único canal, com volume e efeitos em comum.");
                    ImGui::SameLine();
                    icon = "▣";
                }
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(trackColor(t)), "%s", icon);
                ImGui::SameLine();
                ui::TextEllipsis(t.name, b.x - ImGui::GetCursorScreenPos().x - 18);
            }
            ImGui::SetCursorScreenPos(ImVec2(a.x + pad + 2, a.y + row.h - ImGui::GetFrameHeight() - 4));
            ImVec2 bs(22 * sc, 0);
            if (ui::ToggleButton("M", &t.mute, IM_COL32(92, 156, 236, 255), bs)) commit("mudo");
            help("Mudo: silencia esta trilha.");
            ImGui::SameLine(0, 2);
            if (ui::ToggleButton("S", &t.solo, IM_COL32(236, 196, 80, 255), bs)) commit("solo");
            help("Solo: ouve só as trilhas em solo.");
            if (t.type != TrackType::Bus && !t.isStack()) {
                ImGui::SameLine(0, 2);
                if (ui::ToggleButton("R", &t.arm, IM_COL32(232, 80, 80, 255), bs)) commit("armar");
                help("Armar para gravação: ao apertar REC, esta trilha grava a entrada de áudio (ou o MIDI, em trilhas de instrumento).");
            }
            if (t.type == TrackType::Audio) {
                ImGui::SameLine(0, 2);
                if (ui::ToggleButton("I", &t.monitor, IM_COL32(240, 140, 72, 255), bs)) commit("monitor");
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Monitorar entrada");
            }
            ImGui::SameLine(0, 6);
            ImGui::SetNextItemWidth(headerW - ImGui::GetCursorScreenPos().x + a.x - 22);
            ImGui::SliderFloat("##v", &t.volDb, -60, 6, "%.0f dB");
            autoTouch(t, "vol", ImGui::IsItemActive(), t.volDb);
            if (ImGui::IsItemDeactivatedAfterEdit()) commit("volume");
            // medidor vertical estreito
            float mh = row.h - 10;
            float mx = a.x + headerW - 16;
            float lvl = clampv((linToDb(std::max(t.peakL.load(), t.peakR.load())) + 60.f) / 66.f, 0.f, 1.f);
            tdl->AddRectFilled(ImVec2(mx, a.y + 5), ImVec2(mx + 6, a.y + 5 + mh), IM_COL32(18, 20, 26, 255));
            tdl->AddRectFilled(ImVec2(mx, a.y + 5 + mh * (1 - lvl)), ImVec2(mx + 6, a.y + 5 + mh),
                               lvl > 0.91f ? IM_COL32(235, 70, 60, 255) : IM_COL32(60, 200, 150, 255));
        }
        if (row.autoH > 0) {
            ImGui::SetCursorScreenPos(ImVec2(a.x + 12, row.autoY + 6));
            std::string target = t.lanes.empty() ? "vol" : t.lanes[clampv(t.autoLane, 0, (int)t.lanes.size() - 1)].target;
            LaneInfo li = laneInfo(t, target);
            std::string nm = li.valid ? li.name : "(parâmetro removido)";
            if (nm.size() > 24) nm = "…" + nm.substr(nm.size() - 22);
            if (ImGui::Button((nm + " ▾").c_str(), ImVec2(headerW - 34, 0))) ImGui::OpenPopup("autotarget");
            help("Escolha qual parâmetro esta faixa de automação controla: volume, pan, envios ou qualquer botão de efeito e instrumento.");
            if (ImGui::BeginPopup("autotarget")) { drawAutomationTargetMenu(t); ImGui::EndPopup(); }
            ImGui::SetCursorScreenPos(ImVec2(a.x + 12, row.autoY + 8 + ImGui::GetFrameHeight()));
            const char* modes[] = {"Desligada", "Ler", "Toque"};
            ImGui::SetNextItemWidth(84 * sc);
            if (ImGui::Combo("##amode", &t.autoMode, modes, 3)) commit("modo de automação");
            ImGui::SameLine();
            if (ImGui::SmallButton("Limpar")) {
                if (AutoLane* l = t.lane(target)) { std::lock_guard<std::mutex> lk(engine_.mtx); l->pts.clear(); }
                commit("limpar automação");
            }
        }
        ImGui::PopID();
    }

    // área das faixas (regiões)
    {
        ImGui::SetCursorScreenPos(ImVec2(laneX0, to.y));
        ImGui::InvisibleButton("##lanes", ImVec2(std::max(1.f, laneW), contentH));
        bool hovered = ImGui::IsItemHovered();
        ImVec2 mp = io.MousePos;
        help("Área de arranjo: arraste regiões para mover (Ctrl copia), puxe as bordas para cortar, duplo clique numa trilha de instrumento cria uma região. Arquivos do navegador podem ser soltos aqui.");
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload("SN_FILE")) {
                std::string path((const char*)pl->Data);
                Track* dst = nullptr;
                for (auto& row : rows) if (mp.y >= row.y && mp.y < row.y + row.h && row.t->type == TrackType::Audio) dst = row.t;
                importAudio(path, dst, snapBeat(beatOf(mp.x)));
            }
            ImGui::EndDragDropTarget();
        }
        tdl->PushClipRect(ImVec2(laneX0, visTop), ImVec2(laneX0 + laneW, visBot), true);
        // fundo e grade
        tdl->AddRectFilled(ImVec2(laneX0, to.y), ImVec2(laneX0 + laneW, to.y + contentH), IM_COL32(26, 29, 36, 255));
        for (auto& row : rows) {
            if (row.t->isStack()) {
                // a faixa da pilha mostra um resumo das regiões das trilhas de dentro
                for (auto& c : proj_->tracks) {
                    if (c->parent != row.t->id) continue;
                    for (auto& r : c->regions)
                        tdl->AddRectFilled(ImVec2(xOf(r.start), row.y + 6), ImVec2(xOf(r.start + r.length), row.y + row.h - 6), regionColor(r, *c, 0.35f), 3);
                }
            }
            if (row.t->id == selTrackId_) tdl->AddRectFilled(ImVec2(laneX0, row.y), ImVec2(laneX0 + laneW, row.y + row.h), IM_COL32(255, 255, 255, 8));
            tdl->AddLine(ImVec2(laneX0, row.y + row.h + row.autoH), ImVec2(laneX0 + laneW, row.y + row.h + row.autoH), IM_COL32(44, 49, 60, 255));
            if (row.autoH > 0) tdl->AddRectFilled(ImVec2(laneX0, row.autoY), ImVec2(laneX0 + laneW, row.autoY + row.autoH), IM_COL32(22, 25, 31, 255));
        }
        double b0 = beatOf(laneX0), b1 = beatOf(laneX0 + laneW);
        double g = ppb * gridBeats() >= 8 ? gridBeats() : (ppb >= 8 ? 1.0 : bpb);
        for (double gb = std::floor(b0 / g) * g; gb <= b1; gb += g) {
            float x = xOf(gb);
            int gbar, gn, gd;
            double gin;
            proj_->beatToBar(gb + 1e-7, gbar, gin, gn, gd);
            bool bar = gin < 1e-4;
            tdl->AddLine(ImVec2(x, to.y), ImVec2(x, to.y + contentH), bar ? IM_COL32(54, 60, 72, 255) : IM_COL32(38, 42, 52, 255));
        }
        if (proj_->loopOn)
            tdl->AddRectFilled(ImVec2(xOf(proj_->loopStart), to.y), ImVec2(xOf(proj_->loopEnd), to.y + contentH), IM_COL32(236, 196, 80, 14));

        // regiões
        int hoverRegion = -1;
        Drag hoverMode = DragNone;
        Track* hoverTrack = nullptr;
        int rowIdx = 0;
        int hoverRow = -1;
        for (auto& row : rows) {
            if (mp.y >= row.y && mp.y < row.y + row.h) hoverRow = rowIdx;
            ++rowIdx;
        }
        rowIdx = 0;
        for (auto& row : rows) {
            Track& t = *row.t;
            for (auto& r : t.regions) {
                bool sel = selRegions_.count(r.id) > 0;
                double start = r.start, len = r.length;
                int drow = rowIdx;
                if (sel && drag_ != DragNone && dragOrig_.count(r.id)) {
                    auto og = dragOrig_[r.id];
                    if (drag_ == DragMove) {
                        start = og.first + dragDeltaBeats_;
                        int nr = rowIdx + dragDeltaRows_;
                        if (nr >= 0 && nr < (int)rows.size()) {
                            Track* tt = rows[nr].t;
                            bool ok = (r.midi && tt->type == TrackType::Instrument) || (!r.midi && tt->type == TrackType::Audio);
                            if (ok) drow = nr;
                        }
                    } else if (drag_ == DragResizeR) len = std::max(gridBeats() * 0.25, og.second + dragDeltaBeats_);
                    else if (drag_ == DragResizeL) {
                        double d = std::min(dragDeltaBeats_, og.second - 0.0625);
                        d = std::max(d, -og.first);
                        start = og.first + d;
                        len = og.second - d;
                    }
                }
                if (!r.midi && r.sample && drag_ == DragResizeR && sel && !dragCopy_) len = std::min(len, audioMaxBeats(r));
                const Row& dr = rows[drow];
                float x0 = xOf(start), x1 = xOf(start + len);
                float y0 = dr.y + 2, y1 = dr.y + dr.h - 2;
                if (x1 < laneX0 || x0 > laneX0 + laneW || y1 < visTop || y0 > visBot) {
                    goto hit_test;
                }
                {
                    ImU32 col = r.muted ? IM_COL32(90, 94, 102, 200) : regionColor(r, t, 0.85f);
                    ImU32 dark = r.muted ? IM_COL32(60, 62, 68, 220) : regionColor(r, t, 0.35f);
                    tdl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), dark, 4);
                    float hh = std::min(16.f * sc, (y1 - y0) * 0.35f);
                    tdl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y0 + hh), col, 4, ImDrawFlags_RoundCornersTop);
                    tdl->PushClipRect(ImVec2(std::max(x0, laneX0), y0), ImVec2(std::min(x1, laneX0 + laneW), y1), true);
                    std::string label = r.name.empty() ? t.name : r.name;
                    if (r.gen == 1) label = "♦ " + label;
                    if (r.gen == 2) label = "♣ " + label;
                    if (!r.takes.empty()) label = "▤ " + label + "  [take " + std::to_string(r.activeTake + 1) + "/" + std::to_string(r.takes.size()) + "]";
                    if (!r.midi && (r.followTempo || std::fabs(r.stretch - 1) > 1e-3 || std::fabs(r.transpose) > 1e-3)) label = "⇔ " + label;
                    tdl->AddText(ImVec2(x0 + 4, y0 + (hh - ImGui::GetFontSize()) * 0.5f), IM_COL32(16, 18, 22, 255), label.c_str());
                    float cy0 = y0 + hh + 2, cy1 = y1 - 2;
                    if (r.midi && !r.notes.empty()) {
                        int lo = 127, hi = 0;
                        for (auto& n : r.notes) { lo = std::min(lo, n.pitch); hi = std::max(hi, n.pitch); }
                        if (hi - lo < 12) { int c = (lo + hi) / 2; lo = c - 6; hi = c + 6; }
                        float nh = std::max(1.5f, (cy1 - cy0) / (hi - lo + 1));
                        for (auto& n : r.notes) {
                            if (n.start >= len || n.start < 0) continue;
                            float nx0 = x0 + (float)(n.start * ppb), nx1 = x0 + (float)(std::min(n.start + n.length, len) * ppb);
                            float ny = cy1 - (n.pitch - lo + 1) * nh;
                            tdl->AddRectFilled(ImVec2(nx0, ny), ImVec2(std::max(nx0 + 1.5f, nx1 - 0.5f), ny + std::max(1.5f, nh - 0.5f)), col);
                        }
                    } else if (!r.midi && playSample(r)) {
                        const Sample& s = *playSample(r);
                        float mid = (cy0 + cy1) * 0.5f, amp = (cy1 - cy0) * 0.5f * std::min(4.f, dbToLin(r.gainDb));
                        double secPerPx = 60.0 / (proj_->tempoAt(r.start) * ppb);
                        float xs = std::max(x0, laneX0), xe = std::min(x1, laneX0 + laneW);
                        for (float x = xs; x < xe; x += 1.f) {
                            double tsec = r.offsetSec + (x - x0) * secPerPx;
                            size_t f0 = (size_t)std::max(0.0, tsec * s.sampleRate), f1 = (size_t)std::max(0.0, (tsec + secPerPx) * s.sampleRate);
                            size_t b0i = f0 / Sample::PEAK_BLOCK, b1i = std::max(b0i + 1, f1 / Sample::PEAK_BLOCK);
                            if (b0i * 2 >= s.peaks.size()) break;
                            float mn = 0, mx = 0;
                            for (size_t k = b0i; k < b1i && k * 2 + 1 < s.peaks.size(); ++k) { mn = std::min(mn, s.peaks[k * 2]); mx = std::max(mx, s.peaks[k * 2 + 1]); }
                            tdl->AddLine(ImVec2(x, mid - clampv(mx * amp, -amp, amp)), ImVec2(x, mid - clampv(mn * amp, -amp, amp) + 1), col);
                        }
                    }
                    tdl->PopClipRect();
                    tdl->AddRect(ImVec2(x0, y0), ImVec2(x1, y1), sel ? IM_COL32(255, 255, 255, 255) : regionColor(r, t, 1.f), 4, 0, sel ? 2.f : 1.f);
                }
            hit_test:
                if (drag_ == DragNone && hovered && mp.x >= xOf(r.start) && mp.x <= xOf(r.start + r.length) &&
                    mp.y >= row.y + 2 && mp.y <= row.y + row.h - 2) {
                    hoverRegion = r.id;
                    hoverTrack = &t;
                    float rx0 = xOf(r.start), rx1 = xOf(r.start + r.length);
                    float edge = std::min(8.f, (rx1 - rx0) * 0.25f);
                    hoverMode = mp.x > rx1 - edge ? DragResizeR : (mp.x < rx0 + edge ? DragResizeL : DragMove);
                }
            }
            // automação
            if (row.autoH > 0) {
                std::string target = t.lanes.empty() ? "vol" : t.lanes[clampv(t.autoLane, 0, (int)t.lanes.size() - 1)].target;
                LaneInfo li = laneInfo(t, target);
                AutoLane* lane = t.lane(target);
                static std::vector<AutoPoint> emptyPts;
                auto& pts = lane ? lane->pts : emptyPts;
                float ay0 = row.autoY + 4, ay1 = row.autoY + row.autoH - 4;
                bool isVol = target == "vol";
                auto toNorm = [&](float v) -> float {
                    if (!li.valid) return 0.5f;
                    if (isVol) return v <= -60 ? 0.f : std::pow((v + 60.f) / 66.f, 2.f);
                    if (li.log && li.min > 0) return (std::log(v) - std::log(li.min)) / (std::log(li.max) - std::log(li.min));
                    return (v - li.min) / std::max(1e-9f, li.max - li.min);
                };
                auto fromNorm = [&](float n) -> float {
                    n = clampv(n, 0.f, 1.f);
                    if (isVol) return std::sqrt(n) * 66.f - 60.f;
                    if (li.log && li.min > 0) return std::exp(std::log(li.min) + n * (std::log(li.max) - std::log(li.min)));
                    return li.min + n * (li.max - li.min);
                };
                auto vToY = [&](float v) { return ay1 - clampv(toNorm(v), 0.f, 1.f) * (ay1 - ay0); };
                ImU32 ac = t.autoMode == 0 ? IM_COL32(120, 124, 132, 255) : trackColor(t);
                if (pts.empty()) tdl->AddLine(ImVec2(laneX0, vToY(li.def)), ImVec2(laneX0 + laneW, vToY(li.def)), colorWithAlpha(ac, 0.5f), 1.5f);
                else {
                    tdl->AddLine(ImVec2(laneX0, vToY(pts.front().value)), ImVec2(xOf(pts.front().beat), vToY(pts.front().value)), ac, 2);
                    for (size_t k = 0; k + 1 < pts.size(); ++k)
                        tdl->AddLine(ImVec2(xOf(pts[k].beat), vToY(pts[k].value)), ImVec2(xOf(pts[k + 1].beat), vToY(pts[k + 1].value)), ac, 2);
                    tdl->AddLine(ImVec2(xOf(pts.back().beat), vToY(pts.back().value)), ImVec2(laneX0 + laneW, vToY(pts.back().value)), ac, 2);
                    if (pts.size() < 400)
                        for (auto& p : pts) tdl->AddCircleFilled(ImVec2(xOf(p.beat), vToY(p.value)), 3.5f, IM_COL32(255, 255, 255, 230));
                }
                bool inLane = hovered && mp.y >= row.autoY && mp.y < row.autoY + row.autoH && li.valid;
                if (inLane && drag_ == DragNone) {
                    int near = -1;
                    for (size_t k = 0; k < pts.size(); ++k)
                        if (std::fabs(xOf(pts[k].beat) - mp.x) < 6 && std::fabs(vToY(pts[k].value) - mp.y) < 6) near = (int)k;
                    if (ImGui::IsMouseClicked(1) && near >= 0) {
                        { std::lock_guard<std::mutex> lk(engine_.mtx); pts.erase(pts.begin() + near); }
                        commit("automação");
                    } else if (ImGui::IsItemActivated()) {
                        AutoLane* l = t.lane(target, true);
                        auto& lp = l->pts;
                        if (near < 0) {
                            float v = fromNorm((ay1 - mp.y) / (ay1 - ay0));
                            AutoPoint np{snapBeat(beatOf(mp.x)), v};
                            std::lock_guard<std::mutex> lk(engine_.mtx);
                            auto it = std::upper_bound(lp.begin(), lp.end(), np.beat, [](double b, const AutoPoint& a) { return b < a.beat; });
                            near = (int)(lp.insert(it, np) - lp.begin());
                        }
                        drag_ = DragAuto;
                        dragAutoIdx_ = near;
                        dragAutoTrack_ = t.id;
                    }
                }
                if (drag_ == DragAuto && dragAutoTrack_ == t.id && lane && dragAutoIdx_ >= 0 && dragAutoIdx_ < (int)lane->pts.size()) {
                    auto& lp = lane->pts;
                    std::lock_guard<std::mutex> lk(engine_.mtx);
                    lp[dragAutoIdx_].value = fromNorm((ay1 - mp.y) / (ay1 - ay0));
                    double lo = dragAutoIdx_ > 0 ? lp[dragAutoIdx_ - 1].beat : 0.0;
                    double hi = dragAutoIdx_ + 1 < (int)lp.size() ? lp[dragAutoIdx_ + 1].beat : 1e9;
                    lp[dragAutoIdx_].beat = clampv(snapBeat(beatOf(mp.x)), lo, hi);
                    char tip[96];
                    if (target == "pan") snprintf(tip, sizeof tip, "%+.0f%%", lp[dragAutoIdx_].value * 100);
                    else snprintf(tip, sizeof tip, "%.2f", lp[dragAutoIdx_].value);
                    ImGui::SetTooltip("%s", tip);
                }
            }
            ++rowIdx;
        }

        // cursor do mouse
        if (hovered && drag_ == DragNone) {
            if (hoverMode == DragResizeR || hoverMode == DragResizeL) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        }

        // clique
        if (ImGui::IsItemActivated() && drag_ == DragNone) {
            dragStart_ = mp;
            if (hoverRegion >= 0) {
                if (io.KeyShift) {
                    if (selRegions_.count(hoverRegion)) selRegions_.erase(hoverRegion);
                    else selRegions_.insert(hoverRegion);
                } else if (!selRegions_.count(hoverRegion)) selRegions_ = {hoverRegion};
                selTrackId_ = hoverTrack->id;
                engine_.liveTrack = hoverTrack->id;
                editRegionId_ = hoverRegion;
                drag_ = hoverMode;
                dragCopy_ = io.KeyCtrl && (hoverMode == DragMove || hoverMode == DragResizeR);   // na borda: esticar (flex)
                dragOrig_.clear();
                for (auto& t : proj_->tracks)
                    for (auto& r : t->regions)
                        if (selRegions_.count(r.id)) dragOrig_[r.id] = {r.start, r.length};
                dragDeltaBeats_ = 0;
                dragDeltaRows_ = 0;
                dragTrackRow0_ = hoverRow;
                if (ImGui::IsMouseDoubleClicked(0)) { showBottom_ = true; bottomTab_ = 0; rollScrollToNotes_ = true; drag_ = DragNone; }
            } else if (hoverRow >= 0) {
                Track* t = rows[hoverRow].t;
                selTrackId_ = t->id;
                engine_.liveTrack = t->id;
                if (ImGui::IsMouseDoubleClicked(0) && t->type == TrackType::Instrument) {
                    Region r;
                    r.id = proj_->newId();
                    r.name = t->name;
                    r.start = std::floor(beatOf(mp.x) / bpb) * bpb;
                    r.length = bpb;
                    { std::lock_guard<std::mutex> lk(engine_.mtx); t->regions.push_back(r); }
                    selRegions_ = {r.id};
                    editRegionId_ = r.id;
                    showBottom_ = true;
                    bottomTab_ = 0;
                    commit("nova região");
                } else {
                    if (!io.KeyShift) selRegions_.clear();
                    drag_ = DragBox;
                }
            } else {
                selRegions_.clear();
                drag_ = DragBox;
            }
        }
        if (ImGui::IsItemActive() && drag_ != DragNone && drag_ != DragAuto) {
            if (drag_ == DragMove || drag_ == DragResizeR || drag_ == DragResizeL) {
                double raw = (mp.x - dragStart_.x) / ppb;
                // a grade é aplicada sobre a posição da região âncora
                auto anchor = dragOrig_.count(editRegionId_) ? dragOrig_[editRegionId_] : std::make_pair(0.0, 0.0);
                double ref = drag_ == DragResizeR ? anchor.first + anchor.second : anchor.first;
                double snapped = snapBeat(ref + raw);
                dragDeltaBeats_ = snapped - ref;
                if (drag_ == DragMove) {
                    double minStart = 1e18;
                    for (auto& kv : dragOrig_) minStart = std::min(minStart, kv.second.first);
                    dragDeltaBeats_ = std::max(dragDeltaBeats_, -minStart);
                    if (hoverRow >= 0 || mp.y > to.y) {
                        int cur = -1;
                        for (size_t k = 0; k < rows.size(); ++k) if (mp.y >= rows[k].y && mp.y < rows[k].y + rows[k].h + rows[k].autoH) cur = (int)k;
                        if (cur >= 0 && dragTrackRow0_ >= 0) dragDeltaRows_ = cur - dragTrackRow0_;
                    }
                }
            } else if (drag_ == DragBox) {
                ImVec2 a(std::min(dragStart_.x, mp.x), std::min(dragStart_.y, mp.y)), b(std::max(dragStart_.x, mp.x), std::max(dragStart_.y, mp.y));
                tdl->AddRectFilled(a, b, IM_COL32(64, 196, 186, 40));
                tdl->AddRect(a, b, IM_COL32(64, 196, 186, 200));
            }
            // rolagem automática nas bordas
            if (mp.x > laneX0 + laneW - 20) arrScrollX_ = std::min(maxScroll, arrScrollX_ + 8);
            if (mp.x < laneX0 + 20 && drag_ != DragBox) arrScrollX_ = std::max(0.f, arrScrollX_ - 8);
        }
        if (ImGui::IsItemDeactivated()) {
            if (drag_ == DragMove && (std::fabs(dragDeltaBeats_) > 1e-9 || dragDeltaRows_ != 0)) {
                std::lock_guard<std::mutex> lk(engine_.mtx);
                std::vector<std::pair<Track*, Region>> moved;
                std::set<int> nsel;
                for (size_t k = 0; k < rows.size(); ++k) {
                    Track* t = rows[k].t;
                    for (auto it = t->regions.begin(); it != t->regions.end();) {
                        if (!dragOrig_.count(it->id)) { ++it; continue; }
                        Region r = *it;
                        r.start = dragOrig_[r.id].first + dragDeltaBeats_;
                        Track* dst = t;
                        int nr = (int)k + dragDeltaRows_;
                        if (nr >= 0 && nr < (int)rows.size()) {
                            Track* tt = rows[nr].t;
                            if ((r.midi && tt->type == TrackType::Instrument) || (!r.midi && tt->type == TrackType::Audio)) dst = tt;
                        }
                        if (dragCopy_) { r.id = proj_->newId(); ++it; }
                        else it = t->regions.erase(it);
                        nsel.insert(r.id);
                        moved.push_back({dst, r});
                    }
                    if (t->inst) t->inst->allNotesOff();
                }
                for (auto& m : moved) m.first->regions.push_back(m.second);
                selRegions_ = nsel;
            }
            if (drag_ == DragMove && (std::fabs(dragDeltaBeats_) > 1e-9 || dragDeltaRows_ != 0)) commit(dragCopy_ ? "copiar regiões" : "mover regiões");
            std::vector<int> stretchedIds;
            if ((drag_ == DragResizeR || drag_ == DragResizeL) && std::fabs(dragDeltaBeats_) > 1e-9) {
                std::lock_guard<std::mutex> lk(engine_.mtx);
                for (auto& t : proj_->tracks)
                    for (auto& r : t->regions) {
                        if (!dragOrig_.count(r.id)) continue;
                        auto og = dragOrig_[r.id];
                        if (drag_ == DragResizeR) {
                            double nl = std::max(gridBeats() * 0.25, og.second + dragDeltaBeats_);
                            if (!r.midi && r.sample && dragCopy_) {
                                // Ctrl+arrastar: estica o áudio proporcionalmente (flex)
                                r.stretch = clampv(r.stretch * nl / og.second, 0.25, 4.0);
                                r.offsetSec *= nl / og.second;
                                r.length = nl;
                                stretchedIds.push_back(r.id);
                                continue;
                            }
                            r.length = nl;
                            if (!r.midi && r.sample) r.length = std::min(r.length, audioMaxBeats(r));
                            if (r.gen) regenerateRegion(r, *proj_);
                        } else {
                            double d = std::min(dragDeltaBeats_, og.second - 0.0625);
                            d = std::max(d, -og.first);
                            if (!r.midi) d = std::max(d, -r.offsetSec * proj_->tempoAt(og.first) / 60.0);   // não recua antes do início do arquivo
                            r.start = og.first + d;
                            r.length = og.second - d;
                            if (r.midi) for (auto& n : r.notes) n.start -= d;
                            else r.offsetSec += d >= 0 ? proj_->durationSec(og.first, d) : -proj_->durationSec(og.first + d, -d);
                        }
                    }
            }
            for (int id : stretchedIds) if (Region* rr = proj_->findRegion(id)) scheduleRender(*rr);
            if ((drag_ == DragResizeR || drag_ == DragResizeL) && std::fabs(dragDeltaBeats_) > 1e-9) commit(stretchedIds.empty() ? "redimensionar" : "esticar áudio");
            if (drag_ == DragBox) {
                ImVec2 a(std::min(dragStart_.x, mp.x), std::min(dragStart_.y, mp.y)), b(std::max(dragStart_.x, mp.x), std::max(dragStart_.y, mp.y));
                if (b.x - a.x > 3 || b.y - a.y > 3) {
                    for (auto& row : rows)
                        for (auto& r : row.t->regions) {
                            float x0 = xOf(r.start), x1 = xOf(r.start + r.length);
                            if (x1 >= a.x && x0 <= b.x && row.y + row.h >= a.y && row.y <= b.y) selRegions_.insert(r.id);
                        }
                } else if (std::fabs(mp.x - dragStart_.x) < 3) {
                    engine_.setPosition(snapBeat(beatOf(mp.x)));   // clique simples move o cursor
                }
            }
            if (drag_ == DragAuto) {
                if (Track* at = proj_->findTrack(dragAutoTrack_))
                    for (auto& l : at->lanes)
                        std::sort(l.pts.begin(), l.pts.end(), [](const AutoPoint& a, const AutoPoint& b) { return a.beat < b.beat; });
                commit("automação");
            }
            drag_ = DragNone;
            dragOrig_.clear();
        }
        // menu de contexto na área de regiões
        if (hovered && ImGui::IsMouseClicked(1) && drag_ == DragNone) {
            if (hoverRegion >= 0 && !selRegions_.count(hoverRegion)) selRegions_ = {hoverRegion};
            if (hoverRow >= 0) { selTrackId_ = rows[hoverRow].t->id; engine_.liveTrack = selTrackId_; }
            dragBeat0_ = snapBeat(beatOf(mp.x));
            ImGui::OpenPopup(hoverRegion >= 0 ? "regctx" : "lanectx");
        }
        if (ImGui::BeginPopup("regctx")) {
            if (ImGui::MenuItem("Abrir no editor")) { showBottom_ = true; bottomTab_ = 0; if (!selRegions_.empty()) editRegionId_ = *selRegions_.begin(); }
            if (ImGui::MenuItem("Copiar", "Ctrl+C")) copyRegions();
            if (ImGui::MenuItem("Duplicar", "Ctrl+D")) duplicateSelectedRegions();
            if (ImGui::MenuItem("Dividir no cursor", "Ctrl+E")) splitAtPlayhead();
            if (ImGui::MenuItem("Unir", "Ctrl+J")) joinSelectedRegions();
            if (ImGui::MenuItem("Silenciar / reativar")) {
                for (auto& t : proj_->tracks) for (auto& r : t->regions) if (selRegions_.count(r.id)) r.muted = !r.muted;
                commit("silenciar região");
            }
            if (ImGui::MenuItem("Definir ciclo pela região")) {
                double s = 1e18, e = 0;
                for (auto& t : proj_->tracks) for (auto& r : t->regions) if (selRegions_.count(r.id)) { s = std::min(s, r.start); e = std::max(e, r.start + r.length); }
                if (e > s) { proj_->loopStart = s; proj_->loopEnd = e; proj_->loopOn = true; }
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Excluir", "Del")) deleteSelectedRegions();
            ImGui::EndPopup();
        }
        if (ImGui::BeginPopup("lanectx")) {
            Track* t = selTrack();
            if (t && t->type == TrackType::Instrument) {
                if (ImGui::MenuItem("Nova região MIDI")) {
                    Region r;
                    r.id = proj_->newId(); r.name = t->name; r.start = std::floor(dragBeat0_ / bpb) * bpb; r.length = bpb;
                    { std::lock_guard<std::mutex> lk(engine_.mtx); t->regions.push_back(r); }
                    selRegions_ = {r.id}; editRegionId_ = r.id;
                    commit("nova região");
                }
                if (ImGui::MenuItem("Baterista virtual aqui (8 compassos)")) createDrummerRegion(t->instId == "drums" ? t : nullptr, std::floor(dragBeat0_ / bpb) * bpb, 8);
                if (ImGui::MenuItem("Músico de sessão aqui (8 compassos)")) createSessionRegion(t, std::floor(dragBeat0_ / bpb) * bpb, 8);
            }
            if (t && t->type == TrackType::Audio && ImGui::MenuItem("Importar áudio aqui…")) {
                double b = dragBeat0_;
                int tid = t->id;
                fileDlg_.open("Importar áudio", FileDialog::Open, {".wav", ".flac", ".mp3", ".aif", ".aiff", ".caf", ".ogg", ".opus", ".w64", ".rf64"}, settings_.lastDir,
                              [this, b, tid](const std::string& p) { importAudio(p, proj_->findTrack(tid), b); });
            }
            if (ImGui::MenuItem("Colar aqui", "Ctrl+V", false, !clipboard_.empty())) { engine_.setPosition(dragBeat0_); pasteRegions(); }
            if (ImGui::MenuItem("Mover cursor para cá")) engine_.setPosition(dragBeat0_);
            ImGui::EndPopup();
        }

        // cursor de reprodução
        float phx = xOf(playhead);
        tdl->AddLine(ImVec2(phx, to.y), ImVec2(phx, to.y + contentH), engine_.isRecording() ? IM_COL32(240, 80, 80, 255) : IM_COL32(255, 255, 255, 220), 1.5f);
        tdl->PopClipRect();

        // roda do mouse
        if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && io.MouseWheel != 0) {
            if (io.KeyCtrl) {
                double mb = beatOf(mp.x);
                pxPerBeat_ = clampv(pxPerBeat_ * std::pow(1.15f, io.MouseWheel), 2.f, 400.f);
                arrScrollX_ = std::max(0.f, (float)(mb * pxPerBeat_) - (mp.x - laneX0));
            } else if (io.KeyShift) {
                arrScrollX_ = std::max(0.f, arrScrollX_ - io.MouseWheel * 60.f);
            } else if (io.KeyAlt) {
                vZoom_ = clampv(vZoom_ * std::pow(1.12f, io.MouseWheel), 0.4f, 4.f);
            } else {
                arrScrollY_ = std::max(0.f, arrScrollY_ - io.MouseWheel * 40.f);
            }
        }
        if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && io.MouseWheelH != 0)
            arrScrollX_ = std::max(0.f, arrScrollX_ - io.MouseWheelH * 60.f);
    }
tracks_changed:
    ImGui::EndChild();
    // barra vertical com zoom (à direita das trilhas)
    {
        ImVec2 vp(o.x + areaW - vsbW, o.y + rulerH + 2);
        ImGui::SetCursorScreenPos(vp);
        ui::ZoomScrollbar("vzsb", &arrScrollY_, &vZoom_, baseContent, tracksH, ImVec2(vsbW, tracksH), false, 0.4f, 4.f);
        help("Barra vertical: arraste o meio para rolar as trilhas; arraste as pontas para aumentar ou diminuir a altura de todas as trilhas (zoom vertical). Alt+roda também faz zoom vertical.");
    }
    // rodapé: barra horizontal com zoom + controles deslizantes de zoom (como nos sequenciadores clássicos)
    {
        float y0 = o.y + rulerH + 2 + tracksH + 3;
        float sliderW = 92 * sc;
        float fitW = ImGui::CalcTextSize("Ajustar").x + ImGui::GetStyle().FramePadding.x * 2;
        float zoneW = sliderW * 2 + fitW + 40 * sc;
        float hsbW = std::max(60.f, laneW - zoneW - vsbW);
        ImGui::SetCursorScreenPos(ImVec2(laneX0, y0));
        float oldZ = pxPerBeat_;
        if (ui::ZoomScrollbar("hzsb", &arrScrollX_, &pxPerBeat_, totalBeats, laneW, ImVec2(hsbW, scrollbarH), true, 2.f, 400.f) && oldZ != pxPerBeat_) {}
        help("Barra horizontal: arraste o meio para rolar no tempo; arraste as pontas para esticar ou encolher a linha do tempo (zoom). Ctrl+roda também faz zoom.");
        ImGui::SetCursorScreenPos(ImVec2(laneX0 + hsbW + 8, y0 - 2));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4, 1));
        ImGui::TextDisabled("↔");
        ImGui::SameLine(0, 2);
        ImGui::SetNextItemWidth(sliderW);
        float centerBeat = (float)((arrScrollX_ + laneW * 0.5f) / pxPerBeat_);
        if (ImGui::SliderFloat("##hz", &pxPerBeat_, 2, 400, "", ImGuiSliderFlags_Logarithmic))
            arrScrollX_ = std::max(0.f, centerBeat * pxPerBeat_ - laneW * 0.5f);   // zoom ao redor do centro
        help("Zoom horizontal (Ctrl+→ / Ctrl+←).");
        ImGui::SameLine(0, 6);
        ImGui::TextDisabled("↕");
        ImGui::SameLine(0, 2);
        ImGui::SetNextItemWidth(sliderW);
        ImGui::SliderFloat("##vz", &vZoom_, 0.4f, 4.f, "", ImGuiSliderFlags_Logarithmic);
        help("Zoom vertical: altura das trilhas (Ctrl+↑ / Ctrl+↓).");
        ImGui::SameLine(0, 6);
        if (ImGui::SmallButton("Ajustar")) {
            double endB = std::max(proj_->barLengthAt(0) * 4, proj_->endBeat() + proj_->barLengthAt(0));
            pxPerBeat_ = clampv((float)(laneW / endB), 2.f, 400.f);
            arrScrollX_ = 0;
            vZoom_ = clampv((float)(tracksH / std::max(1.0, baseContent)), 0.4f, 4.f);
            arrScrollY_ = 0;
        }
        help("Ajusta o zoom para mostrar o projeto inteiro (atalho: Z).");
        ImGui::PopStyleVar();
    }
    ImGui::EndChild();
}

// ===========================================================================
void App::drawBrowser(float w, float h) {
    ImGui::BeginChild("browser", ImVec2(w, h), ImGuiChildFlags_Borders);
    if (ImGui::BeginTabBar("browsertabs")) {
        if (ImGui::BeginTabItem("Arquivos")) {
            static std::string dir;
            static std::vector<std::pair<std::string, bool>> entries;
            static std::string listed;
            if (dir.empty()) {
                const char* home = std::getenv("HOME");
                dir = settings_.lastDir.empty() ? (home ? home : "/") : settings_.lastDir;
            }
            if (listed != dir) {
                entries.clear();
                std::error_code ec;
                for (auto& e : fs::directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)) {
                    std::string n = e.path().filename().string();
                    if (n.empty() || n[0] == '.') continue;
                    bool isDir = e.is_directory(ec);
                    if (!isDir && !isAudioFile(n) && !isMidiFile(n) && !isSoundBankFile(n) && e.path().extension() != ".sinus") continue;
                    entries.push_back({n, isDir});
                }
                std::sort(entries.begin(), entries.end(), [](auto& a, auto& b) { return a.second != b.second ? a.second : a.first < b.first; });
                listed = dir;
            }
            if (ImGui::Button("^")) { dir = fs::path(dir).parent_path().string(); if (dir.empty()) dir = "/"; }
            ImGui::SameLine();
            if (ImGui::Button("Início")) { const char* home = std::getenv("HOME"); dir = home ? home : "/"; }
            ImGui::SameLine();
            if (ImGui::Button("Projeto")) dir = proj_->projectDir();
            ImGui::TextDisabled("%s", dir.c_str());
            ImGui::TextDisabled("Clique: ouvir • Duplo clique: importar");
            ImGui::BeginChild("files");
            for (auto& e : entries) {
                std::string full = (fs::path(dir) / e.first).string();
                std::string label = (e.second ? "[ ] " : (isMidiFile(e.first) ? "♪ " : (isAudioFile(e.first) ? "~ " : (isSoundBankFile(e.first) ? "◈ " : "▣ ")))) + e.first;
                if (ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_AllowDoubleClick)) {
                    if (e.second) { if (ImGui::IsMouseDoubleClicked(0) || true) { dir = full; ImGui::EndChild(); ImGui::EndTabItem(); ImGui::EndTabBar(); ImGui::EndChild(); return; } }
                    else if (ImGui::IsMouseDoubleClicked(0)) {
                        engine_.stopPreview();
                        if (isAudioFile(full)) importAudio(full, nullptr, snapBeat(engine_.position()));
                        else if (isMidiFile(full)) importMidi(full);
                        else if (isSoundBankFile(full)) {
                            std::string err;
                            auto nb = loadSoundBank(full, &err);
                            if (!nb) setStatus(err, true);
                            else {
                                Track* t = addTrack(TrackType::Instrument, "bank");
                                { std::lock_guard<std::mutex> lk(engine_.mtx); bankSet(t->inst.get(), nb); }
                                t->name = nb->name;
                                commit("banco de timbres");
                                setStatus("Banco carregado: " + nb->name + " (" + std::to_string(nb->presets.size()) + " presets). Toque com o teclado musical (Ctrl+K).");
                            }
                        }
                        else openProject(full);
                    } else if (isAudioFile(full)) {
                        if (auto s = loadSample(full)) engine_.preview(s);
                    }
                }
                if (!e.second && isAudioFile(full) && ImGui::BeginDragDropSource()) {
                    ImGui::SetDragDropPayload("SN_FILE", full.c_str(), full.size() + 1);
                    ImGui::Text("%s", e.first.c_str());
                    ImGui::EndDragDropSource();
                }
            }
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Instrumentos")) {
            ImGui::TextDisabled("Clique para aplicar à trilha selecionada\n(ou criar uma nova trilha)");
            for (auto& d : builtinInstruments()) {
                auto inst = createInstrument(d.id);
                if (ImGui::TreeNodeEx(d.name.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
                    auto pr = inst->presets();
                    if (pr.empty()) pr.push_back("Padrão");
                    for (int i = 0; i < (int)pr.size(); ++i) {
                        ImGui::PushID(i);
                        if (ImGui::Selectable(pr[i].c_str())) {
                            Track* t = selTrack();
                            if (!t || t->type != TrackType::Instrument || t->instId != d.id) t = addTrack(TrackType::Instrument, d.id);
                            std::lock_guard<std::mutex> lk(engine_.mtx);
                            t->inst->loadPreset(i);
                            if (d.id == "synth") t->name = pr[i];
                            commit("preset");
                        }
                        ImGui::PopID();
                    }
                    ImGui::TreePop();
                }
            }
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::EndChild();
}

}  // namespace sn
