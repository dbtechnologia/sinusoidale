// Sinusoïdale — mixer, janelas de efeitos/instrumentos, preferências, exportação, afinador, teclado
#include <SDL.h>
#include <filesystem>
#include "app.h"
#include "imgui_internal.h"
#include "soundbank.h"
#include "presets.h"
#include "fft.h"

namespace sn {
namespace fs = std::filesystem;

// ===========================================================================
void App::drawMixer(float h) {
    ImGui::BeginChild("mixer", ImVec2(0, h), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
    float sh = ImGui::GetContentRegionAvail().y - ImGui::GetStyle().ScrollbarSize - 4;
    for (auto& t : proj_->tracks) {
        drawChannelStrip(*t, sh, false);
        ImGui::SameLine();
    }
    ImGui::Dummy(ImVec2(12, 0));
    ImGui::SameLine();
    drawChannelStrip(*proj_->master, sh, true);
    ImGui::EndChild();
}

void App::drawChannelStrip(Track& t, float h, bool master) {
    float sc = settings_.uiScale;
    float w = 104 * sc;
    ImGui::PushID(t.id + 100000);
    ImGui::BeginChild("strip", ImVec2(w, h), ImGuiChildFlags_Borders);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetWindowPos();
    bool sel = t.id == selTrackId_;
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + 4), master ? IM_COL32(220, 222, 226, 255) : trackColor(t));
    if (sel) dl->AddRect(p, ImVec2(p.x + w, p.y + h), IM_COL32(255, 255, 255, 120), 3);
    float iw = w - 16;
    // nome
    std::string nm = t.name;
    nm = ui::Ellipsize(nm, iw - ImGui::GetStyle().FramePadding.x * 2);
    ImGui::PushStyleColor(ImGuiCol_Button, sel ? IM_COL32(60, 112, 124, 255) : IM_COL32(44, 50, 62, 255));
    if (ImGui::Button(nm.c_str(), ImVec2(iw, 0)) && !master) { selTrackId_ = t.id; engine_.liveTrack = t.id; }
    ImGui::PopStyleColor();
    if (!master && t.type == TrackType::Instrument && ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) instWinTrack_ = t.id;
    // efeitos de inserção
    ImGui::TextDisabled("Efeitos");
    for (int i = 0; i < (int)t.fx.size(); ++i) {
        ImGui::PushID(i);
        Effect* e = t.fx[i].get();
        ImGui::PushStyleColor(ImGuiCol_Button, e->bypass ? IM_COL32(50, 52, 58, 255) : IM_COL32(40, 86, 96, 255));
        static const char* cmTag[] = {"", "[M] ", "[MM] ", "[M/S] ", "[L] ", "[R] "};
        std::string nm = std::string(cmTag[clampv(e->chanMode, 0, 5)]) + e->name();
        nm = ui::Ellipsize(nm, iw - ImGui::GetStyle().FramePadding.x * 2);
        if (ImGui::Button(nm.c_str(), ImVec2(iw, 0))) fxWins_.push_back({t.id, i, true});
        ImGui::PopStyleColor();
        if (ImGui::BeginPopupContextItem("fxctx")) {
            if (ImGui::MenuItem(e->bypass ? "Ativar" : "Desativar (bypass)")) { e->bypass = !e->bypass; commit("bypass"); }
            if (ImGui::BeginMenu("Canais")) {
                auto& cm = chanModeNames();
                for (int k = 0; k < (int)cm.size(); ++k) if (ImGui::MenuItem(cm[k].c_str(), nullptr, e->chanMode == k)) setEffectChanMode(*e, k);
                ImGui::EndMenu();
            }
            if (i > 0 && ImGui::MenuItem("Mover para cima")) { std::lock_guard<std::mutex> lk(engine_.mtx); std::swap(t.fx[i], t.fx[i - 1]); fxSlotsSwapped(t, i, i - 1); commit("ordem dos efeitos"); }
            if (i + 1 < (int)t.fx.size() && ImGui::MenuItem("Mover para baixo")) { std::lock_guard<std::mutex> lk(engine_.mtx); std::swap(t.fx[i], t.fx[i + 1]); fxSlotsSwapped(t, i, i + 1); commit("ordem dos efeitos"); }
            if (ImGui::MenuItem("Remover")) {
                { std::lock_guard<std::mutex> lk(engine_.mtx); t.fx.erase(t.fx.begin() + i); fxSlotRemoved(t, i); }
                commit("remover efeito");
                ImGui::EndPopup(); ImGui::PopID();
                break;
            }
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    if (ImGui::Button("+", ImVec2(iw, 0))) ImGui::OpenPopup("addfx");
    if (ImGui::BeginPopup("addfx")) { drawEffectMenu(&t); ImGui::EndPopup(); }
    // envios
    if (t.parent >= 0) ImGui::TextDisabled("↳ na pilha");
    if (!master && !t.isBus()) {
        ImGui::TextDisabled("Envios");
        for (int s = 0; s < 2; ++s) {
            ImGui::PushID(s + 50);
            Send& sd = t.sends[s];
            Track* b = proj_->findTrack(sd.bus);
            ImGui::SetNextItemWidth(b ? iw * 0.52f : iw);
            std::string lbl = b ? b->name : "—";
            if (ImGui::BeginCombo("##sb", lbl.c_str(), ImGuiComboFlags_NoArrowButton)) {
                if (ImGui::Selectable("—", !b)) { sd.bus = -1; commit("envio"); }
                for (auto& x : proj_->tracks)
                    if (x->isBus() && ImGui::Selectable(x->name.c_str(), x.get() == b)) { sd.bus = x->id; if (sd.level <= 0) sd.level = 0.3f; commit("envio"); }
                ImGui::EndCombo();
            }
            if (b) {
                ImGui::SameLine(0, 2);
                ImGui::SetNextItemWidth(-1);
                ImGui::DragFloat("##sl", &sd.level, 0.005f, 0, 1, "%.2f");
                if (ImGui::IsItemDeactivatedAfterEdit()) commit("nível de envio");
            }
            ImGui::PopID();
        }
    }
    // formato e panorama
    drawPanner(t, true);
    // fader e medidor
    float reserve = ImGui::GetFrameHeightWithSpacing() * 1 + ImGui::GetTextLineHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y * 3 + ImGui::GetStyle().WindowPadding.y + 12;
    float fh = std::max(40.f, ImGui::GetContentRegionAvail().y - reserve);
    float x0 = (w - 46 * sc) * 0.5f;
    ImGui::SetCursorPosX(x0);
    ImGui::BeginGroup();
    if (ui::Fader("fader", &t.volDb, fh, 20 * sc)) {}
    autoTouch(t, "vol", ImGui::IsItemActive(), t.volDb);
    help("Fader de volume. Duplo clique volta a 0 dB; Shift = ajuste fino. O medidor ao lado fica vermelho quando o sinal satura.");
    if (ImGui::IsItemDeactivated()) commit("volume");
    ImGui::SameLine(0, 6);
    ui::Meter(t.peakL, t.peakR, fh, 14 * sc);
    ImGui::EndGroup();
    char vb[32];
    snprintf(vb, sizeof vb, "%.1f dB", t.volDb);
    ImGui::SetCursorPosX((w - ImGui::CalcTextSize(vb).x) * 0.5f);
    ImGui::TextUnformatted(vb);
    // botões
    ImVec2 bs(26 * sc, 0);
    ImGui::SetCursorPosX((w - (master ? 26 : ((t.isBus() || t.isStack()) ? 56 : 86)) * sc) * 0.5f);
    if (ui::ToggleButton("M", &t.mute, IM_COL32(92, 156, 236, 255), bs)) commit("mudo");
    if (!master) {
        ImGui::SameLine(0, 4);
        if (ui::ToggleButton("S", &t.solo, IM_COL32(236, 196, 80, 255), bs)) commit("solo");
        if (!t.isBus() && !t.isStack()) {
            ImGui::SameLine(0, 4);
            if (ui::ToggleButton("R", &t.arm, IM_COL32(232, 80, 80, 255), bs)) commit("armar");
        }
    }
    ImGui::EndChild();
    ImGui::PopID();
}

// ===========================================================================
void App::drawParamKnobs(std::vector<float>& vals, const std::vector<ParamInfo>& ps, const char* idPrefix, bool grouped, bool* changed,
                         Track* autoTrack, const char* autoPrefix, int indexOffset) {
    float sc = settings_.uiScale;
    float kw = 76 * sc;
    std::string group = "\x01";
    float avail = ImGui::GetContentRegionAvail().x;
    float x = 0;
    float spacing = ImGui::GetStyle().ItemSpacing.x;
    auto widthOf = [&](const ParamInfo& pi) { return (!pi.choices.empty()) ? 150 * sc : ((pi.flags & PF_TOGGLE) ? 120 * sc : kw); };
    // seções pequenas ficam lado a lado quando cabem; as grandes ocupam a largura toda
    bool inGroup = false;
    float gx = 0, gw = avail, limit = avail;
    ImGui::PushID(idPrefix);
    for (size_t i = 0; i < ps.size() && i < vals.size(); ++i) {
        const ParamInfo& pi = ps[i];
        if (grouped && pi.group != group) {
            group = pi.group;
            float need = 0;
            for (size_t k = i; k < ps.size() && ps[k].group == group; ++k) need += widthOf(ps[k]) + spacing;
            float w = std::min(avail, std::max(need, ImGui::CalcTextSize(group.c_str()).x + 30 * sc));
            if (inGroup) {
                ImGui::EndGroup();
                gx += gw + spacing * 4;
                if (gx + w <= avail) ImGui::SameLine(0, spacing * 4);
                else gx = 0;
            }
            gw = w;
            limit = w;
            ImGui::BeginGroup();
            inGroup = true;
            ImVec2 hp = ImGui::GetCursorScreenPos();
            ImGui::TextColored(ImVec4(0.55f, 0.78f, 0.80f, 1), "%s", group.c_str());
            float th = ImGui::GetTextLineHeight();
            float tx = ImGui::CalcTextSize(group.c_str()).x;
            ImGui::GetWindowDrawList()->AddLine(ImVec2(hp.x + tx + 6, hp.y + th * 0.5f), ImVec2(hp.x + std::max(tx + 12, w - 4), hp.y + th * 0.5f), IM_COL32(70, 78, 92, 255));
            x = 0;
        }
        ImGui::PushID((int)i);
        float itemW = widthOf(pi);
        if (x > 0 && x + itemW > limit) { x = 0; }
        else if (x > 0) ImGui::SameLine();
        ImGui::BeginGroup();
        if (!pi.choices.empty()) {
            int v = (int)std::lround(vals[i]);
            ImGui::TextUnformatted(pi.name.c_str());
            ImGui::SetNextItemWidth(itemW - 8);
            if (ImGui::BeginCombo("##c", pi.choices[clampv(v, 0, (int)pi.choices.size() - 1)].c_str())) {
                for (int k = 0; k < (int)pi.choices.size(); ++k)
                    if (ImGui::Selectable(pi.choices[k].c_str(), k == v)) { vals[i] = (float)k; if (changed) *changed = true; commit("parâmetro"); }
                ImGui::EndCombo();
            }
        } else if (pi.flags & PF_TOGGLE) {
            bool b = vals[i] > 0.5f;
            ImGui::Dummy(ImVec2(1, ImGui::GetTextLineHeight()));
            if (ImGui::Checkbox(pi.name.c_str(), &b)) { vals[i] = b ? 1.f : 0.f; if (changed) *changed = true; commit("parâmetro"); }
        } else {
            char fmt[48];
            const char* u = pi.unit.c_str();
            if (pi.flags & PF_INT) snprintf(fmt, sizeof fmt, "%%.0f %s", u);
            else if (pi.max - pi.min >= 100) snprintf(fmt, sizeof fmt, "%%.0f %s", u);
            else if (pi.max - pi.min >= 10) snprintf(fmt, sizeof fmt, "%%.1f %s", u);
            else snprintf(fmt, sizeof fmt, "%%.2f %s", u);
            float v = vals[i];
            if (ui::Knob("k", &v, pi.min, pi.max, pi.def, fmt, (pi.flags & PF_LOG) != 0, 40 * sc, pi.name.c_str())) {
                if (pi.flags & PF_INT) v = std::round(v);
                vals[i] = v;
                if (changed) *changed = true;
            }
            if (ImGui::IsItemDeactivated()) commit("parâmetro");
        }
        ImGui::EndGroup();
        if (autoTrack && autoPrefix) {
            std::string target = std::string(autoPrefix) + std::to_string(indexOffset + (int)i);
            autoTouch(*autoTrack, target, ImGui::IsItemActive(), vals[i]);
            if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(1)) ImGui::OpenPopup("paramctx");
            if (ImGui::BeginPopup("paramctx")) {
                if (ImGui::MenuItem("Mostrar automação deste parâmetro")) {
                    autoTrack->lane(target, true);
                    for (size_t k = 0; k < autoTrack->lanes.size(); ++k) if (autoTrack->lanes[k].target == target) autoTrack->autoLane = (int)k;
                    autoTrack->showAuto = true;
                }
                if (ImGui::MenuItem("Restaurar valor padrão")) { vals[i] = pi.def; commit("parâmetro"); }
                ImGui::EndPopup();
            }
        }
        x += itemW + spacing;
        ImGui::PopID();
    }
    if (inGroup) ImGui::EndGroup();
    ImGui::PopID();
}

// ---------------------------------------------------------------------------
// formato de canal e panorama
void App::setChanFormat(Track& t, int fmt) {
    if (fmt == t.chanFormat) return;
    {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        int old = t.chanFormat;
        t.chanFormat = fmt;
        if (fmt == 1) { t.pan = -1; t.panR = 1; }
        else if (old == 1) t.pan = 0;
        if (fmt == 3) { t.pan = 0; for (auto& b : t.bin) b.reset(); }
    }
    commit("formato de canal");
    static const char* msg[] = {"Mono: os dois canais são somados e o pan posiciona a fonte.",
                                "Dual mono: os canais esquerdo e direito viram duas fontes mono, cada uma com seu pan.",
                                "Estéreo: pan como balanço ou, no modo panorama estéreo, posição e largura.",
                                "Binaural (3D): a trilha vira uma fonte no espaço ao redor da cabeça. Ouça em fones."};
    setStatus(msg[clampv(fmt, 0, 3)]);
}

void App::setEffectChanMode(Effect& e, int mode) {
    {
        std::lock_guard<std::mutex> lk(engine_.mtx);
        e.chanMode = mode;
        if (mode == 2 && !e.twin) {
            e.twin = createEffect(e.typeId());
            if (e.twin) { e.twin->p = e.p; e.twin->prepare(engine_.sampleRate(), MAX_CHUNK); e.twin->reset(); }
        }
    }
    commit("modo de canais do efeito");
}

void App::drawChanFormatMenu(Track& t) {
    for (int f = 0; f < 4; ++f)
        if (ImGui::MenuItem(chanFormatName(f), chanFormatShort(f), t.chanFormat == f)) setChanFormat(t, f);
    if (t.chanFormat == 2) {
        ImGui::Separator();
        if (ImGui::MenuItem("Pan como balanço", nullptr, t.stereoPan == 0)) { t.stereoPan = 0; commit("modo de pan"); }
        if (ImGui::MenuItem("Panorama estéreo (posição + largura)", nullptr, t.stereoPan == 1)) { t.stereoPan = 1; commit("modo de pan"); }
    }
}

void App::drawPanner(Track& t, bool compact) {
    float sc = settings_.uiScale;
    ImGui::PushID("panner");
    float w = ImGui::GetContentRegionAvail().x;
    // botão do formato
    ImGui::PushStyleColor(ImGuiCol_Button, t.chanFormat == 3 ? IM_COL32(110, 70, 130, 255) : IM_COL32(52, 60, 74, 255));
    std::string fl = compact ? chanFormatShort(t.chanFormat) : std::string("Formato: ") + chanFormatName(t.chanFormat);
    if (ImGui::Button(fl.c_str(), ImVec2(compact ? w : -1, 0))) ImGui::OpenPopup("fmtmenu");
    ImGui::PopStyleColor();
    help("Formato de canal da trilha: mono, dual mono, estéreo ou binaural (3D). Cada formato tem o seu tipo de panorama.");
    if (ImGui::BeginPopup("fmtmenu")) { drawChanFormatMenu(t); ImGui::EndPopup(); }
    auto knob = [&](const char* id, float* v, const char* target, const char* tip, float size) {
        ui::Knob(id, v, -1, 1, (std::string(target) == "panR") ? 1.f : (t.chanFormat == 1 ? -1.f : 0.f), "%.2f", false, size);
        autoTouch(t, target, ImGui::IsItemActive(), *v);
        help(tip);
        if (ImGui::IsItemDeactivatedAfterEdit()) commit("pan");
    };
    float ks = (compact ? 34 : 40) * sc;
    switch (t.chanFormat) {
        case 1: {   // dual mono: dois botões
            float k2 = compact ? std::min(ks, (w - 4) * 0.5f) : ks;
            if (compact) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, (w - k2 * 2 - 4) * 0.5f));
            ImGui::BeginGroup(); knob("pl", &t.pan, "pan", "Posição do canal esquerdo.", k2); if (!compact) ImGui::TextDisabled("L"); ImGui::EndGroup();
            ImGui::SameLine(0, 4);
            ImGui::BeginGroup(); knob("pr", &t.panR, "panR", "Posição do canal direito.", k2); if (!compact) ImGui::TextDisabled("R"); ImGui::EndGroup();
            break;
        }
        case 3: {   // binaural
            float pad = compact ? std::min(w, 74 * sc) : std::min(w, 190 * sc);
            if (compact) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, (w - pad) * 0.5f));
            float az = t.az, ds = t.dist;
            if (ui::SpatialPad("sp", &az, &ds, t.spread, pad)) { t.az = az; t.dist = ds; }
            bool act = ImGui::IsItemActive();
            autoTouch(t, "az", act, t.az);
            autoTouch(t, "dist", act, t.dist);
            if (ImGui::IsItemDeactivated()) commit("posição 3D");
            auto sl = [&](const char* lbl, const char* id, float* v, float mn, float mx, const char* fmt, const char* target, ImGuiSliderFlags fl = 0) {
                if (!compact) ui::LabelRow(lbl); else ImGui::SetNextItemWidth(w);
                ImGui::SliderFloat(id, v, mn, mx, fmt, fl);
                if (target) autoTouch(t, target, ImGui::IsItemActive(), *v);
                if (ImGui::IsItemDeactivatedAfterEdit()) commit(lbl);
            };
            sl("Elevação", "##el", &t.el, -45, 90, compact ? "↕ %.0f°" : "%.0f°", "el");
            if (!compact) {
                sl("Azimute", "##az", &t.az, -180, 180, "%.0f°", "az");
                sl("Distância", "##dist", &t.dist, 0.2f, 20, "%.2f m", "dist", ImGuiSliderFlags_Logarithmic);
                sl("Abertura", "##spread", &t.spread, 0, 180, "%.0f°", "spread");
                help("Abertura: distância angular entre os canais esquerdo e direito da fonte. Zero = fonte única (mono).");
                sl("Sala", "##room", &t.room, 0, 1, "%.2f", nullptr);
                help("Reflexões de uma sala virtual: ajudam o som a parecer fora da cabeça.");
            }
            break;
        }
        default: {
            if (compact) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, (w - ks) * 0.5f));
            knob("pan", &t.pan, "pan", t.chanFormat == 2 && t.stereoPan == 1 ? "Posição da imagem estéreo." : "Pan: posição entre os alto-falantes esquerdo e direito.", ks);
            if (t.chanFormat == 2 && t.stereoPan == 1) {
                if (!compact) ui::LabelRow("Largura"); else ImGui::SetNextItemWidth(w);
                ImGui::SliderFloat("##width", &t.width, 0, 1, compact ? "↔ %.2f" : "%.2f");
                autoTouch(t, "width", ImGui::IsItemActive(), t.width);
                if (ImGui::IsItemDeactivatedAfterEdit()) commit("largura");
            }
        }
    }
    ImGui::PopID();
}

// combo de entrada lateral (sidechain): lista as outras trilhas do projeto
static bool sidechainCombo(Project& P, int selfId, int& sc) {
    bool changed = false;
    std::string cur = "Nenhuma";
    if (Track* s = P.findTrack(sc)) cur = s->name;
    ImGui::SetNextItemWidth(200);
    if (ImGui::BeginCombo("Entrada lateral", cur.c_str())) {
        if (ImGui::Selectable("Nenhuma", sc < 0)) { sc = -1; changed = true; }
        for (auto& t : P.tracks) {
            if (t->id == selfId || t->type == TrackType::Master) continue;
            if (ImGui::Selectable((t->name + "##sc" + std::to_string(t->id)).c_str(), sc == t->id)) { sc = t->id; changed = true; }
        }
        ImGui::EndCombo();
    }
    return changed;
}

void App::drawPresetBar(const std::string& typeId, std::vector<float>& vals, Instrument* factory, const char* id) {
    ImGui::PushID(id);
    std::vector<std::string> fac = factory ? factory->presets() : std::vector<std::string>{};
    std::vector<std::string> usr = listUserPresets(typeId);
    std::string cur = "Presets…";
    if (factory && factory->presetIndex >= 0 && factory->presetIndex < (int)fac.size()) cur = fac[factory->presetIndex];
    ImGui::SetNextItemWidth(std::min(260.f, ImGui::GetContentRegionAvail().x * 0.45f));
    if (ImGui::BeginCombo("##preset", cur.c_str(), ImGuiComboFlags_HeightLarge)) {
        if (!factory && ImGui::Selectable("Valores padrão")) { std::lock_guard<std::mutex> lk(engine_.mtx); }
        if (!fac.empty()) {
            ImGui::SeparatorText("De fábrica");
            for (int i = 0; i < (int)fac.size(); ++i)
                if (ImGui::Selectable(fac[i].c_str(), factory->presetIndex == i)) { std::lock_guard<std::mutex> lk(engine_.mtx); factory->loadPreset(i); commit("preset"); }
        }
        ImGui::SeparatorText(usr.empty() ? "Seus presets (nenhum ainda)" : "Seus presets");
        for (auto& u : usr)
            if (ImGui::Selectable(u.c_str())) { std::lock_guard<std::mutex> lk(engine_.mtx); loadUserPreset(typeId, u, vals); if (factory) factory->presetIndex = -1; commit("preset do usuário"); }
        ImGui::EndCombo();
    }
    help("Escolha um preset de fábrica ou um dos seus. Os presets do usuário ficam em ~/.local/share/sinusoidale/presets e funcionam em qualquer projeto.");
    ImGui::SameLine();
    if (ImGui::Button("Salvar…")) { presetNameBuf_[0] = 0; ImGui::OpenPopup("savepreset"); }
    if (ImGui::BeginPopup("savepreset")) {
        ImGui::TextUnformatted("Nome do preset:");
        ImGui::SetNextItemWidth(220);
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        bool enter = ImGui::InputText("##pn", presetNameBuf_, sizeof presetNameBuf_, ImGuiInputTextFlags_EnterReturnsTrue);
        if ((ImGui::Button("Salvar") || enter) && presetNameBuf_[0]) {
            std::string err;
            if (saveUserPreset(typeId, presetNameBuf_, vals, &err)) setStatus(std::string("Preset salvo: ") + presetNameBuf_);
            else setStatus(err, true);
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    if (!usr.empty()) {
        ImGui::SameLine();
        if (ImGui::Button("Excluir…")) ImGui::OpenPopup("delpreset");
        if (ImGui::BeginPopup("delpreset")) {
            for (auto& u : usr) if (ImGui::Selectable(u.c_str())) { deleteUserPreset(typeId, u); setStatus("Preset excluído: " + u); }
            ImGui::EndPopup();
        }
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Copiar")) { paramClipboard_ = vals; paramClipboardType_ = typeId; }
    help("Copia todos os parâmetros para colar em outra instância do mesmo instrumento ou efeito.");
    ImGui::SameLine();
    ImGui::BeginDisabled(paramClipboardType_ != typeId);
    if (ImGui::SmallButton("Colar")) { std::lock_guard<std::mutex> lk(engine_.mtx); for (size_t i = 0; i < vals.size() && i < paramClipboard_.size(); ++i) vals[i] = paramClipboard_[i]; commit("colar parâmetros"); }
    ImGui::EndDisabled();
    ImGui::SameLine();
    std::string abKey = typeId + "#" + id;
    bool hasA = abSlot_.count(abKey) > 0;
    if (ImGui::SmallButton(hasA ? "A/B ⇄" : "Guardar A")) {
        if (!hasA) abSlot_[abKey] = vals;
        else { std::lock_guard<std::mutex> lk(engine_.mtx); std::swap(abSlot_[abKey], vals); }
    }
    help("Comparação A/B: 'Guardar A' memoriza o som atual; depois de mexer, 'A/B ⇄' alterna entre as duas versões para você escolher a melhor.");
    ImGui::PopID();
}

// tirantes do órgão: puxar para baixo aumenta o volume de cada harmônico (0 a 8)
void App::drawDrawbars(Track& t) {
    float sc = settings_.uiScale;
    static const char* labels[9] = {"16'", "5⅓'", "8'", "4'", "2⅔'", "2'", "1⅗'", "1⅓'", "1'"};
    static const ImU32 cols[9] = {IM_COL32(120, 60, 40, 255), IM_COL32(120, 60, 40, 255), IM_COL32(230, 226, 214, 255), IM_COL32(230, 226, 214, 255),
                                  IM_COL32(30, 30, 30, 255), IM_COL32(230, 226, 214, 255), IM_COL32(30, 30, 30, 255), IM_COL32(30, 30, 30, 255), IM_COL32(230, 226, 214, 255)};
    ImGui::SeparatorText("Tirantes (arraste para baixo)");
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float bw = 34 * sc, gap = 8 * sc, H = 150 * sc;
    for (int d = 0; d < 9 && d < (int)t.inst->p.size(); ++d) {
        ImGui::PushID(d);
        if (d) ImGui::SameLine(0, gap);
        ImGui::BeginGroup();
        ImVec2 p0 = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("db", ImVec2(bw, H));
        float& v = t.inst->p[d];
        if (ImGui::IsItemActive()) {
            float nv = clampv(std::round((ImGui::GetIO().MousePos.y - p0.y) / H * 8.f), 0.f, 8.f);
            if (nv != v) { std::lock_guard<std::mutex> lk(engine_.mtx); v = nv; }
        }
        if (ImGui::IsItemDeactivated()) commit("tirante");
        if (ImGui::IsItemHovered() && ImGui::GetIO().MouseWheel != 0) { std::lock_guard<std::mutex> lk(engine_.mtx); v = clampv(v - ImGui::GetIO().MouseWheel, 0.f, 8.f); commit("tirante"); }
        float len = v / 8.f * (H - 24 * sc);
        dl->AddRectFilled(ImVec2(p0.x + bw * 0.3f, p0.y), ImVec2(p0.x + bw * 0.7f, p0.y + H), IM_COL32(25, 25, 28, 255), 3);
        ImVec2 a(p0.x + 2, p0.y + len), b(p0.x + bw - 2, p0.y + len + 24 * sc);
        dl->AddRectFilled(ImVec2(p0.x + bw * 0.25f, p0.y), ImVec2(p0.x + bw * 0.75f, a.y), IM_COL32(60, 60, 64, 255));
        for (int k = 1; k <= (int)v; ++k) dl->AddLine(ImVec2(p0.x + bw * 0.25f, p0.y + k / 8.f * (H - 24 * sc)), ImVec2(p0.x + bw * 0.75f, p0.y + k / 8.f * (H - 24 * sc)), IM_COL32(140, 140, 140, 200));
        dl->AddRectFilled(a, b, cols[d], 5);
        char num[4]; snprintf(num, sizeof num, "%d", (int)v);
        ImU32 tc = (cols[d] == IM_COL32(230, 226, 214, 255)) ? IM_COL32(20, 20, 20, 255) : IM_COL32(240, 240, 240, 255);
        dl->AddText(ImVec2(a.x + bw / 2 - 5, a.y + 4 * sc), tc, num);
        ImGui::TextUnformatted(labels[d]);
        ImGui::EndGroup();
        ImGui::PopID();
    }
    ImGui::Spacing();
}

void App::drawPluginWindows() {
    for (auto& fw : fxWins_) {
        if (!fw.open) continue;
        Track* t = proj_->findTrack(fw.track);
        if (fw.midi) {
            if (!t || fw.slot >= (int)t->midifx.size()) { fw.open = false; continue; }
            MidiEffect* me = t->midifx[fw.slot].get();
            char title[256];
            snprintf(title, sizeof title, "%s — %s###mfx_%d_%d", me->name().c_str(), t->name.c_str(), fw.track, fw.slot);
            ImGui::SetNextWindowSize(ImVec2(420 * settings_.uiScale, 0), ImGuiCond_Appearing);
            if (ImGui::Begin(title, &fw.open, ImGuiWindowFlags_AlwaysAutoResize)) {
                bool on = !me->bypass;
                if (ImGui::Checkbox("Ativo", &on)) { me->bypass = !on; if (t->inst) t->inst->allNotesOff(); commit("bypass MIDI"); }
                ImGui::SameLine();
                if (ImGui::Button("Restaurar padrões")) { me->initDefaults(); commit("padrões"); }
                ImGui::SameLine();
                drawPresetBar("midifx:" + me->typeId(), me->p, nullptr, "mfxpb");
                if (me->typeId() == "arp") ImGui::TextDisabled("Segure um acorde: as notas são tocadas uma a uma, no ritmo do projeto.");
                else if (me->typeId() == "chord") ImGui::TextDisabled("Cada tecla toca um acorde inteiro. 'Diatônico' segue a tonalidade do projeto.");
                else if (me->typeId() == "scale") ImGui::TextDisabled("Notas fora da escala são corrigidas: impossível errar.");
                drawParamKnobs(me->p, me->params(), "mfxp", false, nullptr);
            }
            ImGui::End();
            continue;
        }
        if (!t || fw.slot >= (int)t->fx.size()) { fw.open = false; continue; }
        Effect* e = t->fx[fw.slot].get();
        char title[256];
        snprintf(title, sizeof title, "%s — %s###fx_%d_%d", e->name().c_str(), t->name.c_str(), fw.track, fw.slot);
        ImGui::SetNextWindowSize(ImVec2(440 * settings_.uiScale, 0), ImGuiCond_Appearing);
        {   // janelas novas em cascata, para não se sobreporem
            ImVec2 ds = ImGui::GetIO().DisplaySize;
            float off = (float)((fw.slot % 6) * 36) * settings_.uiScale;
            ImGui::SetNextWindowPos(ImVec2(std::min(ds.x * 0.45f + off, ds.x - 300), std::min(ds.y * 0.12f + off, ds.y - 200)), ImGuiCond_FirstUseEver);
            ImGui::SetNextWindowSizeConstraints(ImVec2(320 * settings_.uiScale, 120), ImVec2(ds.x * 0.95f, ds.y * 0.85f));
        }
        if (ImGui::Begin(title, &fw.open, ImGuiWindowFlags_AlwaysAutoResize)) {
            bool on = !e->bypass;
            if (ImGui::Checkbox("Ativo", &on)) { e->bypass = !on; commit("bypass"); }
            ImGui::SameLine();
            if (ImGui::Button("Restaurar padrões")) { e->initDefaults(); commit("padrões"); }
            ImGui::SameLine();
            drawPresetBar(e->typeId(), e->p, nullptr, "fxpb");
            {
                auto& cm = chanModeNames();
                int mode = e->chanMode;
                ImGui::SetNextItemWidth(230 * settings_.uiScale);
                if (ImGui::Combo("Canais", &mode, [](void* d, int i) { return ((const std::vector<std::string>*)d)->at(i).c_str(); }, (void*)&cm, (int)cm.size()))
                    setEffectChanMode(*e, mode);
                help("Como o efeito trata os canais: estéreo; mono (soma L+R); dual mono (uma instância por canal); meio/lado (processa o centro e as laterais separadamente); ou só um dos lados.");
                if (e->chanMode == 2 && e->twin) {
                    ImGui::SameLine();
                    bool link = e->linkDual;
                    if (ImGui::Checkbox("L e R vinculados", &link)) { std::lock_guard<std::mutex> lk(engine_.mtx); e->linkDual = link; if (!link) e->twin->p = e->p; commit("vínculo dual mono"); }
                    if (!e->linkDual) {
                        ImGui::SameLine();
                        ImGui::RadioButton("Editar L", &dualEdit_, 0); ImGui::SameLine(); ImGui::RadioButton("Editar R", &dualEdit_, 1);
                    }
                }
            }
            if (e->latency() > 0) ImGui::TextDisabled("Latência: %d amostras (compensada automaticamente)", e->latency());
            if (e->usesSidechain()) {
                int sc = e->sidechain;
                if (sidechainCombo(*proj_, t->id, sc)) { { std::lock_guard<std::mutex> lk(engine_.mtx); e->sidechain = sc; } commit("entrada lateral"); }
                help("Usa o som de outra trilha para controlar este efeito (p.ex. o bumbo comprimindo o baixo: 'ducking').");
            }
            if (e->acceptsFile()) {
                int tid = t->id, slot = fw.slot;
                if (ImGui::Button("Carregar resposta ao impulso…"))
                    fileDlg_.open("Resposta ao impulso", FileDialog::Open, {".wav", ".flac", ".aif", ".aiff", ".caf", ".w64", ".ogg"}, settings_.lastDir, [this, tid, slot](const std::string& path) {
                        Track* tt = proj_->findTrack(tid);
                        if (!tt || slot >= (int)tt->fx.size()) return;
                        std::string err;
                        if (tt->fx[slot]->loadFile(path, &err)) { commit("resposta ao impulso"); setStatus("Resposta ao impulso carregada: " + path); }
                        else setStatus(err.empty() ? "Não foi possível ler o arquivo." : err, true);
                    });
                ImGui::SameLine();
                std::string fp = e->filePath();
                ImGui::TextDisabled("%s", fp.empty() ? "Respostas sintetizadas internamente; carregue um WAV/FLAC para usar a sua." : fp.c_str());
            }
            // curva do EQ
            std::vector<double> freqs(200), resp;
            for (int i = 0; i < 200; ++i) freqs[i] = 20.0 * std::pow(1000.0, i / 199.0);
            if (e->response(freqs, resp)) {
                ImDrawList* dl = ImGui::GetWindowDrawList();
                ImVec2 p = ImGui::GetCursorScreenPos();
                float W = std::max(420 * settings_.uiScale, ImGui::GetContentRegionAvail().x), H = 130 * settings_.uiScale;
                ImGui::Dummy(ImVec2(W, H));
                dl->AddRectFilled(p, ImVec2(p.x + W, p.y + H), IM_COL32(18, 22, 28, 255), 4);
                for (double f : {100.0, 1000.0, 10000.0}) {
                    float x = p.x + (float)(std::log(f / 20.0) / std::log(1000.0)) * W;
                    dl->AddLine(ImVec2(x, p.y), ImVec2(x, p.y + H), IM_COL32(44, 50, 60, 255));
                    char b[16]; snprintf(b, sizeof b, f >= 1000 ? "%.0fk" : "%.0f", f >= 1000 ? f / 1000 : f);
                    dl->AddText(ImVec2(x + 2, p.y + H - 16), IM_COL32(110, 116, 128, 255), b);
                }
                for (float db : {-12.f, 0.f, 12.f}) {
                    float y = p.y + H * 0.5f - db / 24.f * H * 0.5f;
                    dl->AddLine(ImVec2(p.x, y), ImVec2(p.x + W, y), db == 0 ? IM_COL32(70, 76, 90, 255) : IM_COL32(40, 46, 56, 255));
                }
                std::vector<ImVec2> pts;
                for (int i = 0; i < 200; ++i)
                    pts.push_back(ImVec2(p.x + i / 199.f * W, p.y + H * 0.5f - clampv((float)resp[i], -24.f, 24.f) / 24.f * H * 0.5f));
                // analisador de espectro (FFT com janela de Hann, suavizado)
                std::vector<float> smp;
                if (e->spectrum(smp) && smp.size() >= 4096) {
                    static Fft fft;
                    fft.init(4096);
                    std::vector<Cpx> buf(4096);
                    for (int i = 0; i < 4096; ++i) buf[i] = {smp[i] * (0.5f - 0.5f * std::cos((float)TWO_PI * i / 4095)), 0.f};
                    fft.forward(buf.data());
                    auto& sm = specSmooth_[e];
                    sm.resize(200, -120.f);
                    std::vector<ImVec2> sp;
                    double sr = engine_.sampleRate();
                    for (int i = 0; i < 200; ++i) {
                        int bin = clampv((int)(freqs[i] / sr * 4096), 1, 2047);
                        int bin2 = clampv((int)(freqs[std::min(199, i + 1)] / sr * 4096), bin, 2047);
                        float mag = 0;
                        for (int b = bin; b <= bin2; ++b) mag = std::max(mag, buf[b].re * buf[b].re + buf[b].im * buf[b].im);
                        float db = 10 * std::log10(mag + 1e-12f) - 40;
                        sm[i] = db > sm[i] ? db : sm[i] * 0.85f + db * 0.15f;
                        float y = p.y + H - clampv((sm[i] + 90) / 90.f, 0.f, 1.f) * H;
                        sp.push_back(ImVec2(p.x + i / 199.f * W, y));
                    }
                    for (int i = 0; i + 1 < 200; ++i)
                        dl->AddQuadFilled(sp[i], sp[i + 1], ImVec2(sp[i + 1].x, p.y + H), ImVec2(sp[i].x, p.y + H), IM_COL32(90, 160, 220, 60));
                    dl->AddPolyline(sp.data(), (int)sp.size(), IM_COL32(110, 180, 240, 160), 0, 1.f);
                }
                dl->AddPolyline(pts.data(), (int)pts.size(), IM_COL32(255, 196, 92, 255), 0, 2.f);
            }
            float gr = e->gainReductionDb();
            if (e->showsGainReduction() || e->typeId() == "limiter") {
                char b[32];
                snprintf(b, sizeof b, "Redução: %.1f dB", gr);
                ImGui::ProgressBar(clampv(gr / 24.f, 0.f, 1.f), ImVec2(-1, 0), b);
            }
            if (e->typeId() == "pitchcorrect") ImGui::TextDisabled("Use em vozes e instrumentos de uma nota por vez. Velocidade baixa = efeito robótico; alta = natural.");
            std::string prefix = "fx:" + std::to_string(fw.slot) + ":";
            if (e->chanMode == 2 && e->twin && !e->linkDual && dualEdit_ == 1)
                drawParamKnobs(e->twin->p, e->params(), "fxpR", e->groupedParams(), nullptr, nullptr, nullptr);
            else
                drawParamKnobs(e->p, e->params(), "fxp", e->groupedParams(), nullptr, t, prefix.c_str());
            ImGui::TextDisabled("Botão direito num controle: automatizar.");
        }
        ImGui::End();
    }
    fxWins_.erase(std::remove_if(fxWins_.begin(), fxWins_.end(), [](const FxWin& f) { return !f.open; }), fxWins_.end());
    // remove janelas duplicadas
    for (size_t i = 0; i < fxWins_.size(); ++i)
        for (size_t j = i + 1; j < fxWins_.size();)
            if (fxWins_[j].track == fxWins_[i].track && fxWins_[j].slot == fxWins_[i].slot && fxWins_[j].midi == fxWins_[i].midi) fxWins_.erase(fxWins_.begin() + j);
            else ++j;
}

void App::drawInstrumentWindow() {
    if (instWinTrack_ < 0) return;
    Track* t = proj_->findTrack(instWinTrack_);
    if (!t || !t->inst) { instWinTrack_ = -1; return; }
    bool open = true;
    char title[200];
    snprintf(title, sizeof title, "%s — %s###instwin", t->inst->name().c_str(), t->name.c_str());
    ImGui::SetNextWindowSize(ImVec2(720 * settings_.uiScale, 560 * settings_.uiScale), ImGuiCond_FirstUseEver);
    if (ImGui::Begin(title, &open)) {
        drawPresetBar(t->instId, t->inst->p, t->inst.get(), "instpb");
        ImGui::SameLine();
        if (ImGui::Button("Silenciar notas")) engine_.sendLive({t->id, 4, 0, 0});
        if (t->instId == "bank") {
            auto b = bankGet(t->inst.get());
            ImGui::SameLine();
            int tid = t->id;
            if (ImGui::Button("Carregar banco SF2/SFZ…"))
                fileDlg_.open("Banco de timbres", FileDialog::Open, {".sf2", ".sfz"}, settings_.lastDir, [this, tid](const std::string& p) {
                    std::string err;
                    auto nb = loadSoundBank(p, &err);
                    Track* tt = proj_->findTrack(tid);
                    if (!nb || !tt) { setStatus(err, true); return; }
                    { std::lock_guard<std::mutex> lk(engine_.mtx); bankSet(tt->inst.get(), nb); }
                    tt->name = nb->name;
                    commit("banco de timbres");
                    setStatus("Banco carregado: " + nb->name + " (" + std::to_string(nb->presets.size()) + " presets)");
                });
            if (b) {
                size_t zones = 0;
                for (auto& pr : b->presets) zones += pr.zones.size();
                ImGui::TextDisabled("%s — %s • %d presets • %d zonas", b->format.c_str(), b->name.c_str(), (int)b->presets.size(), (int)zones);
            } else ImGui::TextDisabled("Nenhum banco carregado. Aceita SoundFont 2 (.sf2) e SFZ (.sfz); também é possível arrastar do navegador.");
        }
        if (t->instId == "sampler") {
            auto s = samplerGetSample(t->inst.get());
            ImGui::SameLine();
            if (ImGui::Button("Carregar amostra…")) {
                int tid = t->id;
                fileDlg_.open("Carregar amostra", FileDialog::Open, {".wav", ".flac", ".mp3", ".aif", ".aiff", ".caf", ".ogg", ".opus", ".w64", ".rf64"}, settings_.lastDir, [this, tid](const std::string& p) {
                    std::string err;
                    auto smp = loadSample(p, &err);
                    Track* tt = proj_->findTrack(tid);
                    if (!smp || !tt) { setStatus(err, true); return; }
                    { std::lock_guard<std::mutex> lk(engine_.mtx); samplerSetSample(tt->inst.get(), smp); }
                    commit("amostra");
                });
            }
            ImGui::TextDisabled("%s", s ? s->path.c_str() : "Nenhuma amostra carregada");
            if (s) {
                ImDrawList* dl = ImGui::GetWindowDrawList();
                ImVec2 p = ImGui::GetCursorScreenPos();
                float W = ImGui::GetContentRegionAvail().x, H = 70;
                ImGui::Dummy(ImVec2(W, H));
                dl->AddRectFilled(p, ImVec2(p.x + W, p.y + H), IM_COL32(18, 22, 28, 255), 4);
                size_t nb = s->peaks.size() / 2;
                for (int x = 0; x < (int)W; ++x) {
                    size_t b0 = (size_t)((double)x / W * nb), b1 = std::max(b0 + 1, (size_t)((double)(x + 1) / W * nb));
                    float mn = 0, mx = 0;
                    for (size_t k = b0; k < b1 && k < nb; ++k) { mn = std::min(mn, s->peaks[k * 2]); mx = std::max(mx, s->peaks[k * 2 + 1]); }
                    dl->AddLine(ImVec2(p.x + x, p.y + H / 2 - mx * H / 2), ImVec2(p.x + x, p.y + H / 2 - mn * H / 2 + 1), trackColor(*t));
                }
            }
        }
        if (t->inst->usesSidechain()) {
            int sc = t->inst->sidechain;
            if (sidechainCombo(*proj_, t->id, sc)) { { std::lock_guard<std::mutex> lk(engine_.mtx); t->inst->sidechain = sc; } commit("entrada lateral"); }
            help("Escolha a trilha com a voz (ou outro som) que vai modular a portadora. Toque as notas no teclado ou numa região MIDI.");
            if (sc < 0) { ImGui::SameLine(); ImGui::TextDisabled("Sem entrada lateral: sintetizador de formantes (vogais)."); }
        }
        ImGui::Separator();
        ImGui::BeginChild("params", ImVec2(0, -110 * settings_.uiScale));
        if (t->instId == "organ") drawDrawbars(*t);
        if (t->instId == "padkit") drawPadKit(*t);
        else if (t->instId == "organ" && t->inst->p.size() > 9) {
            // os tirantes já aparecem acima; os demais controles seguem como botões giratórios
            std::vector<float> sub(t->inst->p.begin() + 9, t->inst->p.end());
            std::vector<ParamInfo> ps(t->inst->params().begin() + 9, t->inst->params().end());
            drawParamKnobs(sub, ps, "ip", true, nullptr, t, "inst:", 9);
            std::lock_guard<std::mutex> lk(engine_.mtx);
            std::copy(sub.begin(), sub.end(), t->inst->p.begin() + 9);
        } else drawParamKnobs(t->inst->p, t->inst->params(), "ip", true, nullptr, t, "inst:");
        ImGui::EndChild();
        // teclado clicável
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 p = ImGui::GetCursorScreenPos();
        float W = ImGui::GetContentRegionAvail().x, H = 100 * settings_.uiScale;
        int first = t->instId == "drums" ? 36 : 36, nwhite = 0;
        for (int n = first; n < first + 61; ++n) { int k = n % 12; if (!(k == 1 || k == 3 || k == 6 || k == 8 || k == 10)) ++nwhite; }
        float ww = W / nwhite;
        ImGui::InvisibleButton("##kbd", ImVec2(W, H));
        static int held = -1;
        int hoverNote = -1;
        ImVec2 m = ImGui::GetIO().MousePos;
        std::vector<std::pair<int, ImVec4>> blacks;
        int wi = 0;
        for (int n = first; n < first + 61; ++n) {
            int k = n % 12;
            bool blk = k == 1 || k == 3 || k == 6 || k == 8 || k == 10;
            if (blk) { blacks.push_back({n, ImVec4(p.x + wi * ww - ww * 0.3f, p.y, p.x + wi * ww + ww * 0.3f, p.y + H * 0.6f)}); continue; }
            ImVec2 a(p.x + wi * ww, p.y), b(p.x + (wi + 1) * ww - 1, p.y + H);
            bool on = held == n;
            for (auto& kv : kbHeld_) if (kv.second == n) on = true;
            dl->AddRectFilled(a, b, on ? IM_COL32(64, 196, 186, 255) : IM_COL32(232, 234, 238, 255), 2);
            if (k == 0) { char nb[8]; snprintf(nb, sizeof nb, "C%d", n / 12 - 1); dl->AddText(ImVec2(a.x + 2, b.y - 16), IM_COL32(60, 60, 70, 255), nb); }
            if (m.x >= a.x && m.x < b.x && m.y >= a.y && m.y < b.y) hoverNote = n;
            ++wi;
        }
        for (auto& bk : blacks) {
            ImVec4 r = bk.second;
            bool on = held == bk.first;
            for (auto& kv : kbHeld_) if (kv.second == bk.first) on = true;
            dl->AddRectFilled(ImVec2(r.x, r.y), ImVec2(r.z, r.w), on ? IM_COL32(64, 196, 186, 255) : IM_COL32(28, 30, 36, 255), 2);
            if (m.x >= r.x && m.x < r.z && m.y >= r.y && m.y < r.w) hoverNote = bk.first;
        }
        if (ImGui::IsItemActive() && hoverNote != held) {
            if (held >= 0) engine_.sendLive({t->id, 0, (uint8_t)held, 0});
            if (hoverNote >= 0) engine_.sendLive({t->id, 1, (uint8_t)hoverNote, (uint8_t)kbVelocity_});
            held = hoverNote;
        }
        if (!ImGui::IsItemActive() && held >= 0) { engine_.sendLive({t->id, 0, (uint8_t)held, 0}); held = -1; }
    }
    ImGui::End();
    if (!open) instWinTrack_ = -1;
}

// ===========================================================================
void App::drawPreferences() {
    if (!showPrefs_) return;
    static std::vector<std::string> outs, ins, backs;
    static std::string listedFor = "\x01";
    ImGui::SetNextWindowSize(ImVec2(560 * settings_.uiScale, 0), ImGuiCond_Appearing);
    if (ImGui::Begin("Preferências", &showPrefs_, ImGuiWindowFlags_AlwaysAutoResize)) {
        AudioSettings& a = settings_.audio;
        if (backs.empty()) backs = engine_.backends();
        if (listedFor != a.backend) {
            std::string b = a.backend.empty() ? engine_.backendName() : a.backend;
            outs = engine_.outputDevices(b);
            ins = engine_.inputDevices(b);
            listedFor = a.backend;
        }
        ImGui::SeparatorText("Áudio");
        ImGui::Text("Em uso: %s — %s, %.0f Hz", engine_.backendName().c_str(), engine_.deviceName().c_str(), engine_.sampleRate());
        if (ImGui::BeginCombo("Sistema de áudio", a.backend.empty() ? "Automático" : a.backend.c_str())) {
            if (ImGui::Selectable("Automático", a.backend.empty())) { a.backend.clear(); a.outputDevice = a.inputDevice = -1; }
            for (auto& b : backs) if (ImGui::Selectable(b.c_str(), a.backend == b)) { a.backend = b; a.outputDevice = a.inputDevice = -1; }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("(?)");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Linux: ALSA, PulseAudio (inclui PipeWire) ou JACK.\nFreeBSD: OSS, sndio ou audio(4).");
        if (ImGui::BeginCombo("Saída", a.outputDevice >= 0 && a.outputDevice < (int)outs.size() ? outs[a.outputDevice].c_str() : "Padrão do sistema")) {
            if (ImGui::Selectable("Padrão do sistema", a.outputDevice < 0)) a.outputDevice = -1;
            for (int i = 0; i < (int)outs.size(); ++i) { ImGui::PushID(i); if (ImGui::Selectable(outs[i].c_str(), a.outputDevice == i)) a.outputDevice = i; ImGui::PopID(); }
            ImGui::EndCombo();
        }
        ImGui::Checkbox("Ativar entrada de áudio (gravação)", &a.enableInput);
        if (a.enableInput && ImGui::BeginCombo("Entrada", a.inputDevice >= 0 && a.inputDevice < (int)ins.size() ? ins[a.inputDevice].c_str() : "Padrão do sistema")) {
            if (ImGui::Selectable("Padrão do sistema", a.inputDevice < 0)) a.inputDevice = -1;
            for (int i = 0; i < (int)ins.size(); ++i) { ImGui::PushID(i + 1000); if (ImGui::Selectable(ins[i].c_str(), a.inputDevice == i)) a.inputDevice = i; ImGui::PopID(); }
            ImGui::EndCombo();
        }
        static const int rates[] = {44100, 48000, 88200, 96000};
        static const char* rateN[] = {"44100 Hz", "48000 Hz", "88200 Hz", "96000 Hz"};
        int ri = 1;
        for (int i = 0; i < 4; ++i) if (rates[i] == a.sampleRate) ri = i;
        if (ImGui::Combo("Taxa de amostragem", &ri, rateN, 4)) a.sampleRate = rates[ri];
        static const int bufs[] = {64, 128, 256, 512, 1024, 2048};
        static const char* bufN[] = {"64", "128", "256", "512", "1024", "2048"};
        int bi = 2;
        for (int i = 0; i < 6; ++i) if (bufs[i] == a.bufferSize) bi = i;
        if (ImGui::Combo("Tamanho do buffer", &bi, bufN, 6)) a.bufferSize = bufs[bi];
        ImGui::TextDisabled("Latência aproximada: %.1f ms", a.bufferSize * 1000.0 / a.sampleRate);
        if (ImGui::Button("Aplicar configurações de áudio")) {
            engine_.stopTransport();
            if (engine_.start(a)) setStatus("Áudio reiniciado: " + engine_.backendName() + " — " + engine_.deviceName());
            else setStatus(engine_.lastError, true);
            settings_.save();
            listedFor = "\x01";
        }
        ImGui::SeparatorText("Latência");
        bool pdc = settings_.pdc;
        if (ImGui::Checkbox("Compensação automática de latência dos efeitos (PDC)", &pdc)) { settings_.pdc = pdc; engine_.pdcEnabled = pdc; settings_.save(); }
        ImGui::SameLine();
        ImGui::TextDisabled("atual: %.1f ms", engine_.pdcLatency() * 1000.0 / engine_.sampleRate());
        bool autoLat = settings_.recLatencyMs < 0;
        if (ImGui::Checkbox("Compensar a latência de gravação automaticamente", &autoLat)) { settings_.recLatencyMs = autoLat ? -1.f : 10.f; settings_.save(); }
        if (autoLat) ImGui::TextDisabled("Estimativa do dispositivo: %.1f ms", engine_.roundTripLatency() * 1000.0 / engine_.sampleRate());
        else {
            if (ImGui::SliderFloat("Deslocamento de gravação", &settings_.recLatencyMs, 0, 200, "%.1f ms")) {}
            if (ImGui::IsItemDeactivatedAfterEdit()) settings_.save();
            ImGui::TextDisabled("Dica: grave o metrônomo com um microfone e ajuste até o clique coincidir com a grade.");
        }
        ImGui::SeparatorText("MIDI");
        if (ImGui::Button("Procurar dispositivos MIDI") || midiDevList_.empty()) midiDevList_ = MidiInput::listDevices();
        if (midiDevList_.empty()) ImGui::TextDisabled("Nenhum dispositivo encontrado (/dev/snd/midi* no Linux, /dev/umidi* no FreeBSD).");
        auto opened = midi_.openDevices();
        for (auto& d : midiDevList_) {
            bool on = std::find(opened.begin(), opened.end(), d) != opened.end();
            if (ImGui::Checkbox(d.c_str(), &on)) {
                if (on) { std::string e; if (!midi_.open(d, e)) setStatus(e, true); }
                else midi_.close(d);
                settings_.midiDevices = midi_.openDevices();
                settings_.save();
            }
        }
        if (pouos_) drawPouPanel();
        ImGui::SeparatorText("Interface");
        if (ImGui::SliderFloat("Escala", &settings_.uiScale, 0.7f, 2.5f, "%.1fx")) applyTheme();
        const char* themes[] = {"Escuro", "Claro"};
        if (ImGui::Combo("Tema", &settings_.theme, themes, 2)) applyTheme();
        ImGui::Checkbox("Salvamento automático a cada 2 minutos (arquivo .autosave)", &settings_.autosave);
        ImGui::Checkbox("Contagem de um compasso antes de gravar", &settings_.countIn);
        if (ImGui::Button("Fechar")) { showPrefs_ = false; settings_.save(); }
    }
    ImGui::End();
}

void App::drawExportDialog() {
    if (!showExport_) return;
    ImGui::SetNextWindowSize(ImVec2(520 * settings_.uiScale, 0), ImGuiCond_Appearing);
    if (ImGui::Begin("Exportar áudio", &showExport_, ImGuiWindowFlags_AlwaysAutoResize)) {
        if (expPath_.empty()) expPath_ = (fs::path(proj_->projectDir()) / (proj_->name + ".wav")).string();
        char buf[1024];
        snprintf(buf, sizeof buf, "%s", expPath_.c_str());
        ImGui::SetNextItemWidth(380 * settings_.uiScale);
        if (ImGui::InputText("##path", buf, sizeof buf)) expPath_ = buf;
        ImGui::SameLine();
        if (ImGui::Button("Escolher…"))
            fileDlg_.open("Exportar como", FileDialog::Save, {".wav"}, fs::path(expPath_).parent_path().string(),
                          [this](const std::string& p) { expPath_ = p; }, fs::path(expPath_).filename().string());
        auto fmts = audioFormats();
        const auto& cur = fmts[clampv(expFormat_, 0, (int)fmts.size() - 1)];
        if (ImGui::BeginCombo("Formato", cur.name)) {
            for (int i = 0; i < (int)fmts.size(); ++i) {
                std::string lbl = std::string(fmts[i].name) + (fmts[i].lossless ? "" : "  (com perdas)") + (fmts[i].available ? "" : "  — indisponível");
                if (ImGui::Selectable(lbl.c_str(), i == expFormat_, fmts[i].available ? 0 : ImGuiSelectableFlags_Disabled)) expFormat_ = i;
            }
            ImGui::EndCombo();
        }
        {
            const char* chN[] = {"Estéreo", "Mono (soma L+R)", "Dual mono (arquivos _L e _R)", "Binaural para fones (alto-falantes virtuais)"};
            ImGui::Combo("Canais", &expChannels_, chN, 4);
            help("Estéreo: padrão. Mono: soma compatível dos dois canais. Dual mono: dois arquivos mono, um por canal (útil para vídeo e transmissão). Binaural: a mixagem estéreo como se ouvida por alto-falantes numa sala, para escuta em fones.");
        }
        if (cur.lossless) {
            const char* bitsN[] = {"16 bits", "24 bits", "32 bits (ponto flutuante)"};
            int nb = (cur.fmt == AudioFormat::FLAC || cur.fmt == AudioFormat::ALAC) ? 2 : 3;
            if (expBits_ >= nb) expBits_ = nb - 1;
            ImGui::Combo("Resolução", &expBits_, bitsN, nb);
            if (expBits_ < 2) ImGui::Checkbox("Dither (TPDF) ao reduzir a resolução", &expDither_);
        } else {
            ImGui::SliderFloat("Qualidade", &expQuality_, 0.f, 1.f, "%.2f");
        }
        const char* ranges[] = {"Projeto inteiro", "Somente o ciclo"};
        ImGui::Combo("Intervalo", &expRange_, ranges, 2);
        ImGui::SliderFloat("Cauda (reverb/delay)", &expTail_, 0, 10, "%.1f s");
        ImGui::Checkbox("Normalizar para -0,3 dBFS", &expNormalize_);
        ImGui::Checkbox("Exportar também cada trilha separadamente (stems)", &expStems_);
        ImGui::TextDisabled("Taxa de amostragem: %.0f Hz (a do dispositivo atual)", engine_.sampleRate());
        if (ImGui::Button("Exportar", ImVec2(140, 0))) {
            std::error_code ec;
            fs::create_directories(fs::path(expPath_).parent_path(), ec);
            engine_.stopTransport();
            doExport();
            showExport_ = false;
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancelar")) showExport_ = false;
    }
    ImGui::End();
}

// ===========================================================================
void App::drawTuner() {
    if (!showTuner_) return;
    ImGui::SetNextWindowSize(ImVec2(360 * settings_.uiScale, 220 * settings_.uiScale), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Afinador", &showTuner_)) {
        double now = ImGui::GetTime();
        if (now - lastTunerUpdate_ > 0.08) {
            lastTunerUpdate_ = now;
            engine_.inputSnapshot(tunerBuf_);
            // função de diferença normalizada (estilo YIN) sobre a janela mais recente
            int N = 2048;
            const float* x = tunerBuf_.data() + tunerBuf_.size() - N - 1;
            float rms = 0;
            for (int i = 0; i < N; ++i) rms += x[i] * x[i];
            rms = std::sqrt(rms / N);
            double sr = engine_.sampleRate();
            int minLag = (int)(sr / 1200), maxLag = std::min(N / 2, (int)(sr / 40));
            std::vector<float> d(maxLag + 1, 0.f);
            float run = 0;
            int best = -1;
            for (int tau = 1; tau <= maxLag; ++tau) {
                float s = 0;
                for (int i = 0; i < N / 2; ++i) { float df = x[i] - x[i + tau]; s += df * df; }
                run += s;
                d[tau] = run > 0 ? s * tau / run : 1.f;
                if (tau >= minLag && best < 0 && d[tau] < 0.15f) {
                    while (tau + 1 <= maxLag) {   // procura o mínimo local
                        float s2 = 0;
                        for (int i = 0; i < N / 2; ++i) { float df = x[i] - x[i + tau + 1]; s2 += df * df; }
                        float d2 = s2 * (tau + 1) / (run + s2);
                        if (d2 < d[tau]) { run += s2; ++tau; d[tau] = d2; } else break;
                    }
                    best = tau;
                    break;
                }
            }
            if (rms > 0.01f && best > 0) {
                double tauF = best;
                if (best > 1 && best < maxLag) {
                    float a = d[best - 1], b = d[best], c = (best + 1 <= maxLag) ? d[best + 1] : b;
                    float den = a - 2 * b + c;
                    if (std::fabs(den) > 1e-9f) tauF += 0.5 * (a - c) / den;
                }
                float hz = (float)(sr / tauF);
                tunerHz_ = tunerHz_ > 0 ? tunerHz_ * 0.6f + hz * 0.4f : hz;
            } else tunerHz_ = 0;
        }
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 p = ImGui::GetCursorScreenPos();
        float W = ImGui::GetContentRegionAvail().x, H = ImGui::GetContentRegionAvail().y;
        ImVec2 c(p.x + W / 2, p.y + H * 0.85f);
        float R = std::min(W * 0.45f, H * 0.75f);
        dl->PathArcTo(c, R, (float)PI * 1.15f, (float)PI * 1.85f, 40);
        dl->PathStroke(IM_COL32(70, 78, 92, 255), 0, 3.f);
        if (tunerHz_ > 0) {
            float midi = 69 + 12 * std::log2(tunerHz_ / 440.f);
            int n = (int)std::lround(midi);
            float cents = (midi - n) * 100;
            float a = (float)PI * 1.5f + cents / 50.f * (float)PI * 0.35f;
            ImU32 col = std::fabs(cents) < 5 ? IM_COL32(80, 220, 140, 255) : IM_COL32(236, 196, 80, 255);
            dl->AddLine(c, ImVec2(c.x + std::cos(a) * R, c.y + std::sin(a) * R), col, 3);
            std::string nn = noteName(n);
            char info[64];
            snprintf(info, sizeof info, "%.1f Hz  %+.0f cents", tunerHz_, cents);
            ImGui::SetWindowFontScale(2.0f);
            ImVec2 ts = ImGui::CalcTextSize(nn.c_str());
            ImGui::SetCursorScreenPos(ImVec2(c.x - ts.x / 2, p.y + 4));
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(col), "%s", nn.c_str());
            ImGui::SetWindowFontScale(1.0f);
            ImVec2 is = ImGui::CalcTextSize(info);
            ImGui::SetCursorScreenPos(ImVec2(c.x - is.x / 2, c.y - 24));
            ImGui::TextUnformatted(info);
        } else {
            ImGui::TextDisabled(engine_.hasInput() ? "Toque uma nota…" : "Entrada de áudio desativada (veja Preferências).");
        }
        dl->AddCircleFilled(c, 5, IM_COL32(200, 205, 212, 255));
    }
    ImGui::End();
}

void App::drawKeyboardWindow() {
    if (!showKeyboard_) return;
    ImGui::SetNextWindowSize(ImVec2(520 * settings_.uiScale, 0), ImGuiCond_Appearing);
    if (ImGui::Begin("Teclado musical", &showKeyboard_, ImGuiWindowFlags_AlwaysAutoResize)) {
        Track* t = selTrack();
        ImGui::Text("Tocando em: %s", t && t->inst ? t->name.c_str() : "(selecione uma trilha de instrumento)");
        ImGui::Text("Oitava: %d  (Z / X)     Velocidade: %d  (C / V)     Sustain: Tab %s", kbOctave_, kbVelocity_, sustainOn_ ? "●" : "");
        ImGui::TextDisabled("Enquanto esta janela estiver aberta, as letras tocam notas (Espaço continua controlando o transporte).");
        static const char* white = "A S D F G H J K L ;";
        static const char* black = " W E   T Y U   O P";
        ImGui::TextDisabled("Brancas: %s", white);
        ImGui::TextDisabled("Pretas:  %s", black);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 p = ImGui::GetCursorScreenPos();
        float ww = 34 * settings_.uiScale, H = 90 * settings_.uiScale;
        int base = (kbOctave_ + 1) * 12;
        static const int whites[] = {0, 2, 4, 5, 7, 9, 11, 12, 14, 16};
        static const int blacks[] = {1, 3, -1, 6, 8, 10, -1, 13, 15};
        ImGui::Dummy(ImVec2(ww * 10, H));
        auto held = [&](int n) { for (auto& kv : kbHeld_) if (kv.second == n) return true; return false; };
        for (int i = 0; i < 10; ++i) {
            ImVec2 a(p.x + i * ww, p.y), b(p.x + (i + 1) * ww - 2, p.y + H);
            dl->AddRectFilled(a, b, held(base + whites[i]) ? IM_COL32(64, 196, 186, 255) : IM_COL32(232, 234, 238, 255), 3);
        }
        for (int i = 0; i < 9; ++i) {
            if (blacks[i] < 0) continue;
            float x = p.x + (i + 1) * ww - ww * 0.3f;
            dl->AddRectFilled(ImVec2(x, p.y), ImVec2(x + ww * 0.6f, p.y + H * 0.6f), held(base + blacks[i]) ? IM_COL32(64, 196, 186, 255) : IM_COL32(28, 30, 36, 255), 3);
        }
    }
    ImGui::End();
}

// ===========================================================================
void FileDialog::open(const std::string& title, Mode mode, const std::vector<std::string>& exts, const std::string& startDir,
                      std::function<void(const std::string&)> cb, const std::string& defaultName) {
    title_ = title;
    mode_ = mode;
    exts_ = exts;
    cb_ = std::move(cb);
    name_ = defaultName;
    std::error_code ec;
    dir_ = (!startDir.empty() && fs::is_directory(startDir, ec)) ? startDir : (std::getenv("HOME") ? std::getenv("HOME") : "/");
    selected_ = -1;
    open_ = true;
    needOpen_ = true;
    refresh();
}

void FileDialog::refresh() {
    entries_.clear();
    std::error_code ec;
    for (auto& e : fs::directory_iterator(dir_, fs::directory_options::skip_permission_denied, ec)) {
        std::string n = e.path().filename().string();
        if (n.empty() || n[0] == '.') continue;
        bool isDir = e.is_directory(ec);
        if (!isDir && mode_ != Folder && !exts_.empty()) {
            std::string ext = e.path().extension().string();
            for (auto& c : ext) c = (char)std::tolower((unsigned char)c);
            if (std::find(exts_.begin(), exts_.end(), ext) == exts_.end()) continue;
        }
        if (!isDir && mode_ == Folder) continue;
        entries_.push_back({n, isDir});
    }
    std::sort(entries_.begin(), entries_.end(), [](auto& a, auto& b) { return a.second != b.second ? a.second : a.first < b.first; });
    selected_ = -1;
}

void FileDialog::draw() {
    if (!open_) return;
    if (needOpen_) { ImGui::OpenPopup(title_.c_str()); needOpen_ = false; }
    ImGui::SetNextWindowSize(ImVec2(640, 460), ImGuiCond_Appearing);
    bool keep = true;
    if (ImGui::BeginPopupModal(title_.c_str(), &keep)) {
        if (ImGui::Button("^ Acima")) { dir_ = fs::path(dir_).parent_path().string(); if (dir_.empty()) dir_ = "/"; refresh(); }
        ImGui::SameLine();
        if (ImGui::Button("Pasta pessoal")) { const char* h = std::getenv("HOME"); dir_ = h ? h : "/"; refresh(); }
        ImGui::SameLine();
        if (ImGui::Button("Nova pasta")) {
            std::error_code ec;
            std::string nd = (fs::path(dir_) / "Nova pasta").string();
            int k = 2;
            while (fs::exists(nd, ec)) nd = (fs::path(dir_) / ("Nova pasta " + std::to_string(k++))).string();
            fs::create_directory(nd, ec);
            refresh();
        }
        char pbuf[1024];
        snprintf(pbuf, sizeof pbuf, "%s", dir_.c_str());
        ImGui::SetNextItemWidth(-1);
        if (ImGui::InputText("##dir", pbuf, sizeof pbuf, ImGuiInputTextFlags_EnterReturnsTrue)) {
            std::error_code ec;
            if (fs::is_directory(pbuf, ec)) { dir_ = pbuf; refresh(); }
        }
        ImGui::BeginChild("list", ImVec2(0, -ImGui::GetFrameHeightWithSpacing() * 2), ImGuiChildFlags_Borders);
        std::string chosen;
        for (int i = 0; i < (int)entries_.size(); ++i) {
            auto& e = entries_[i];
            std::string label = (e.second ? "[ ] " : "    ") + e.first;
            if (ImGui::Selectable(label.c_str(), selected_ == i, ImGuiSelectableFlags_AllowDoubleClick)) {
                selected_ = i;
                if (!e.second) name_ = e.first;
                if (ImGui::IsMouseDoubleClicked(0)) {
                    if (e.second) { dir_ = (fs::path(dir_) / e.first).string(); refresh(); break; }
                    chosen = (fs::path(dir_) / e.first).string();
                }
            }
        }
        ImGui::EndChild();
        if (mode_ != Folder) {
            char nbuf[512];
            snprintf(nbuf, sizeof nbuf, "%s", name_.c_str());
            ImGui::SetNextItemWidth(-200);
            if (ImGui::InputText("Nome", nbuf, sizeof nbuf)) name_ = nbuf;
        }
        if (ImGui::Button(mode_ == Save ? "Salvar" : (mode_ == Folder ? "Escolher pasta" : "Abrir"), ImVec2(120, 0))) {
            if (mode_ == Folder) chosen = dir_;
            else if (!name_.empty()) chosen = (fs::path(dir_) / name_).string();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancelar", ImVec2(120, 0))) { open_ = false; ImGui::CloseCurrentPopup(); }
        if (!chosen.empty()) {
            std::error_code ec;
            if (mode_ == Open && !fs::exists(chosen, ec)) {
            } else {
                open_ = false;
                ImGui::CloseCurrentPopup();
                auto cb = cb_;
                ImGui::EndPopup();
                if (cb) cb(chosen);
                return;
            }
        }
        ImGui::EndPopup();
    }
    if (!keep) open_ = false;
}

}  // namespace sn

namespace sn {
// a consulta de armazenamento roda no máximo a cada 5 s ou quando o caminho muda (nunca a cada quadro)
std::string App::pouStorageCached(const std::string& path) {
    double now = ImGui::GetTime();
    if (path != pouStorePath_ || now - pouStoreT_ > 5.0) {
        pouStorePath_ = path;
        pouStoreType_ = pouStorageTypeFor(path);
        pouStoreT_ = now;
    }
    return pouStoreType_;
}

void App::drawPouPanel() {
    ImGui::SeparatorText("pouOS");
    ImGui::TextUnformatted(pouosVersion().c_str());
    if (ImGui::Checkbox("Modo estúdio (Governador em potência máxima enquanto toca ou grava)", &settings_.pouStudio)) settings_.save();
    help("Evita falhas e estalos no áudio: o Governador do pouOS mantém o processador na frequência máxima enquanto o transporte toca ou grava, e volta ao modo anterior 15 s depois de parar.");
    if (pouStatus_.ok) {
        ImGui::TextDisabled("Governador: %s · fase %s · foco %s", pouStatus_.mode.c_str(), pouStatus_.phase.c_str(), pouStatus_.focus.c_str());
        ImGui::TextDisabled("CPU %.0f%% · memória livre %.0f%% · troca (Flacon) %.0f%% · pressão %s", pouStatus_.cpu, pouStatus_.memLivre, pouStatus_.swap, pouStatus_.pressao.c_str());
        if (!pouStatus_.audio && pouStudioOn_)
            ImGui::TextColored(ImVec4(0.95f, 0.7f, 0.3f, 1), "Este Governador ainda não reconhece o Sinusoïdale como áudio (latência do kernel não reduzida).");
    } else ImGui::TextDisabled("Governador sem estado recente (serviço parado?).");
    auto prof = pouProfil();
    if (!prof.empty()) {
        std::string where = proj_->path.empty() ? std::string(getenv("HOME") ? getenv("HOME") : "/tmp") : proj_->projectDir();
        std::string ty = pouStorageCached(where);
        ImGui::TextDisabled("Máquina: %s núcleos · %s MB de RAM · gráficos %s · projeto em: %s",
                            prof["CPU_COEURS"].c_str(), prof["MEM_MO"].c_str(), prof["GPU_NOM"].empty() ? "?" : prof["GPU_NOM"].c_str(), ty.empty() ? "?" : ty.c_str());
    }
}
}  // namespace sn
