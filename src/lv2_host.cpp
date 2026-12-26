// Sinusoïdale — hospedeiro LV2 com interface genérica (controles automáticos para cada porta)
#include "lv2_host.h"
#include "dsp.h"

#ifdef SN_HAVE_LV2
#include <lilv/lilv.h>
#include <lv2/atom/atom.h>
#include <lv2/core/lv2.h>
#include <lv2/urid/urid.h>
#include <map>
#include <mutex>

#define SN_PPROPS_LOG "http://lv2plug.in/ns/ext/port-props#logarithmic"

namespace sn {
namespace {

std::mutex g_mtx;
LilvWorld* g_world = nullptr;
std::map<std::string, LV2_URID> g_uris;
std::vector<std::string> g_uriList;

LV2_URID mapUri(LV2_URID_Map_Handle, const char* uri) {
    std::lock_guard<std::mutex> lk(g_mtx);
    auto it = g_uris.find(uri);
    if (it != g_uris.end()) return it->second;
    g_uriList.push_back(uri);
    LV2_URID id = (LV2_URID)g_uriList.size();
    g_uris[uri] = id;
    return id;
}
const char* unmapUri(LV2_URID_Unmap_Handle, LV2_URID id) {
    std::lock_guard<std::mutex> lk(g_mtx);
    return id >= 1 && id <= g_uriList.size() ? g_uriList[id - 1].c_str() : nullptr;
}

LV2_URID_Map g_map = {nullptr, mapUri};
LV2_URID_Unmap g_unmap = {nullptr, unmapUri};
LV2_Feature g_fMap = {LV2_URID__map, &g_map};
LV2_Feature g_fUnmap = {LV2_URID__unmap, &g_unmap};
const LV2_Feature* g_features[] = {&g_fMap, &g_fUnmap, nullptr};

struct Nodes {
    LilvNode *audio, *control, *input, *output, *atom, *cv, *toggled, *integer, *enumeration, *logarithmic, *reportsLatency, *latency, *optional;
};
Nodes g_n;

LilvWorld* world() {
    if (!g_world) {
        g_world = lilv_world_new();
        lilv_world_load_all(g_world);
        g_n.audio = lilv_new_uri(g_world, LV2_CORE__AudioPort);
        g_n.control = lilv_new_uri(g_world, LV2_CORE__ControlPort);
        g_n.input = lilv_new_uri(g_world, LV2_CORE__InputPort);
        g_n.output = lilv_new_uri(g_world, LV2_CORE__OutputPort);
        g_n.atom = lilv_new_uri(g_world, LV2_ATOM__AtomPort);
        g_n.cv = lilv_new_uri(g_world, LV2_CORE__CVPort);
        g_n.toggled = lilv_new_uri(g_world, LV2_CORE__toggled);
        g_n.integer = lilv_new_uri(g_world, LV2_CORE__integer);
        g_n.enumeration = lilv_new_uri(g_world, LV2_CORE__enumeration);
        g_n.logarithmic = lilv_new_uri(g_world, SN_PPROPS_LOG);
        g_n.reportsLatency = lilv_new_uri(g_world, LV2_CORE__reportsLatency);
        g_n.latency = lilv_new_uri(g_world, LV2_CORE__latency);
        g_n.optional = lilv_new_uri(g_world, LV2_CORE__connectionOptional);
    }
    return g_world;
}

bool supported(const LilvPlugin* p, int& ain, int& aout) {
    LilvNodes* req = lilv_plugin_get_required_features(p);
    bool ok = true;
    LILV_FOREACH(nodes, i, req) {
        std::string f = lilv_node_as_uri(lilv_nodes_get(req, i));
        if (f != LV2_URID__map && f != LV2_URID__unmap && f != LV2_CORE__isLive && f != LV2_CORE__inPlaceBroken) ok = false;
    }
    lilv_nodes_free(req);
    if (!ok) return false;
    ain = aout = 0;
    uint32_t n = lilv_plugin_get_num_ports(p);
    for (uint32_t k = 0; k < n; ++k) {
        const LilvPort* port = lilv_plugin_get_port_by_index(p, k);
        bool in = lilv_port_is_a(p, port, g_n.input);
        if (lilv_port_is_a(p, port, g_n.audio)) (in ? ain : aout)++;
        else if (lilv_port_is_a(p, port, g_n.cv)) return false;
        else if (!lilv_port_is_a(p, port, g_n.control) && !lilv_port_is_a(p, port, g_n.atom) &&
                 !lilv_port_has_property(p, port, g_n.optional))
            return false;
    }
    return (ain == 1 && aout == 1) || (ain == 2 && aout == 2) || (ain == 1 && aout == 2);
}

class Lv2Effect : public Effect {
public:
    Lv2Effect(const LilvPlugin* p, const std::string& id) : p_(p), id_(id) {
        LilvNode* nm = lilv_plugin_get_name(p);
        name_ = nm ? lilv_node_as_string(nm) : id;
        if (nm) lilv_node_free(nm);
        uint32_t n = lilv_plugin_get_num_ports(p);
        std::vector<float> mins(n), maxs(n), defs(n);
        lilv_plugin_get_port_ranges_float(p, mins.data(), maxs.data(), defs.data());
        portVal_.assign(n, 0.f);
        for (uint32_t k = 0; k < n; ++k) {
            const LilvPort* port = lilv_plugin_get_port_by_index(p, k);
            bool in = lilv_port_is_a(p, port, g_n.input);
            if (lilv_port_is_a(p, port, g_n.audio)) { (in ? ains_ : aouts_).push_back(k); continue; }
            if (lilv_port_is_a(p, port, g_n.atom)) { (in ? atomIns_ : atomOuts_).push_back(k); continue; }
            if (!lilv_port_is_a(p, port, g_n.control)) continue;
            if (!in) {
                if (lilv_port_has_property(p, port, g_n.reportsLatency)) latPort_ = (int)k;
                continue;
            }
            ParamInfo pi;
            LilvNode* pn = lilv_port_get_name(p, port);
            pi.name = pn ? lilv_node_as_string(pn) : ("Parâmetro " + std::to_string(k));
            if (pn) lilv_node_free(pn);
            pi.min = std::isnan(mins[k]) ? 0.f : mins[k];
            pi.max = std::isnan(maxs[k]) ? 1.f : maxs[k];
            if (pi.max <= pi.min) pi.max = pi.min + 1;
            pi.def = std::isnan(defs[k]) ? pi.min : clampv(defs[k], pi.min, pi.max);
            if (lilv_port_has_property(p, port, g_n.toggled)) pi.flags |= PF_TOGGLE;
            if (lilv_port_has_property(p, port, g_n.integer)) pi.flags |= PF_INT;
            if (lilv_port_has_property(p, port, g_n.logarithmic) && pi.min > 0) pi.flags |= PF_LOG;
            if (lilv_port_has_property(p, port, g_n.enumeration)) {
                LilvScalePoints* sp = lilv_port_get_scale_points(p, port);
                std::vector<std::pair<float, std::string>> pts;
                LILV_FOREACH(scale_points, i, sp) {
                    const LilvScalePoint* s = lilv_scale_points_get(sp, i);
                    pts.push_back({lilv_node_as_float(lilv_scale_point_get_value(s)), lilv_node_as_string(lilv_scale_point_get_label(s))});
                }
                if (sp) lilv_scale_points_free(sp);
                std::sort(pts.begin(), pts.end());
                if (!pts.empty()) {
                    // escolhas: o índice vira o valor real da porta
                    for (auto& x : pts) { pi.choices.push_back(x.second); enumVals_[k].push_back(x.first); }
                    int di = 0;
                    for (size_t q = 0; q < pts.size(); ++q) if (std::fabs(pts[q].first - pi.def) < 1e-4f) di = (int)q;
                    pi.min = 0; pi.max = (float)pts.size() - 1; pi.def = (float)di; pi.flags |= PF_INT;
                }
            }
            ctrlPorts_.push_back(k);
            info_.push_back(pi);
        }
        initDefaults();
    }
    ~Lv2Effect() override { release(); }
    std::string typeId() const override { return id_; }
    std::string name() const override { return name_ + " (LV2)"; }
    const std::vector<ParamInfo>& params() const override { return info_; }
    int latency() const override { return latPort_ >= 0 ? (int)portVal_[latPort_] : 0; }
    void release() {
        for (auto* in : inst_) { lilv_instance_deactivate(in); lilv_instance_free(in); }
        inst_.clear();
    }
    void prepare(double sr, int mb) override {
        Effect::prepare(sr, mb);
        release();
        int count = (ains_.size() == 1 && aouts_.size() == 1) ? 2 : 1;
        outL_.assign(mb, 0.f); outR_.assign(mb, 0.f);
        inCopyL_.assign(mb, 0.f); inCopyR_.assign(mb, 0.f);
        atomBuf_.assign((atomIns_.size() + atomOuts_.size()) * count, std::vector<uint8_t>(8192, 0));
        for (int c = 0; c < count; ++c) {
            LilvInstance* in = lilv_plugin_instantiate(p_, sr, g_features);
            if (!in) continue;
            for (uint32_t k : ctrlPorts_) lilv_instance_connect_port(in, k, &portVal_[k]);
            if (latPort_ >= 0) lilv_instance_connect_port(in, latPort_, &portVal_[latPort_]);
            size_t ai = c * (atomIns_.size() + atomOuts_.size());
            for (uint32_t k : atomIns_) lilv_instance_connect_port(in, k, atomBuf_[ai++].data());
            for (uint32_t k : atomOuts_) lilv_instance_connect_port(in, k, atomBuf_[ai++].data());
            lilv_instance_activate(in);
            inst_.push_back(in);
        }
        seqType_ = mapUri(nullptr, LV2_ATOM__Sequence);
        chunkType_ = mapUri(nullptr, LV2_ATOM__Chunk);
    }
    void process(float* L, float* R, int n, const ProcessContext&) override {
        if (inst_.empty() || n > (int)outL_.size()) return;
        for (size_t c = 0; c < ctrlPorts_.size(); ++c) {
            uint32_t k = ctrlPorts_[c];
            auto it = enumVals_.find(k);
            if (it != enumVals_.end()) portVal_[k] = it->second[clampv((int)std::lround(p[c]), 0, (int)it->second.size() - 1)];
            else portVal_[k] = p[c];
        }
        // sequências de átomos vazias (entrada) e espaço livre (saída)
        size_t per = atomIns_.size() + atomOuts_.size();
        for (size_t c = 0; c < inst_.size(); ++c) {
            for (size_t q = 0; q < atomIns_.size(); ++q) {
                auto* seq = (LV2_Atom_Sequence*)atomBuf_[c * per + q].data();
                seq->atom.size = sizeof(LV2_Atom_Sequence_Body);
                seq->atom.type = seqType_;
                seq->body.unit = 0; seq->body.pad = 0;
            }
            for (size_t q = 0; q < atomOuts_.size(); ++q) {
                auto* seq = (LV2_Atom_Sequence*)atomBuf_[c * per + atomIns_.size() + q].data();
                seq->atom.size = 8192 - sizeof(LV2_Atom);
                seq->atom.type = chunkType_;
            }
        }
        std::copy(L, L + n, inCopyL_.begin());
        std::copy(R, R + n, inCopyR_.begin());
        if (inst_.size() == 2) {
            lilv_instance_connect_port(inst_[0], ains_[0], inCopyL_.data());
            lilv_instance_connect_port(inst_[0], aouts_[0], outL_.data());
            lilv_instance_connect_port(inst_[1], ains_[0], inCopyR_.data());
            lilv_instance_connect_port(inst_[1], aouts_[0], outR_.data());
            lilv_instance_run(inst_[0], n);
            lilv_instance_run(inst_[1], n);
        } else {
            LilvInstance* in = inst_[0];
            lilv_instance_connect_port(in, ains_[0], inCopyL_.data());
            if (ains_.size() > 1) lilv_instance_connect_port(in, ains_[1], inCopyR_.data());
            lilv_instance_connect_port(in, aouts_[0], outL_.data());
            if (aouts_.size() > 1) lilv_instance_connect_port(in, aouts_[1], outR_.data());
            lilv_instance_run(in, n);
            if (aouts_.size() == 1) std::copy(outL_.begin(), outL_.begin() + n, outR_.begin());
        }
        std::copy(outL_.begin(), outL_.begin() + n, L);
        std::copy(outR_.begin(), outR_.begin() + n, R);
    }

private:
    const LilvPlugin* p_;
    std::string id_, name_;
    std::vector<uint32_t> ains_, aouts_, atomIns_, atomOuts_, ctrlPorts_;
    std::map<uint32_t, std::vector<float>> enumVals_;
    std::vector<ParamInfo> info_;
    std::vector<float> portVal_, outL_, outR_, inCopyL_, inCopyR_;
    std::vector<std::vector<uint8_t>> atomBuf_;
    std::vector<LilvInstance*> inst_;
    int latPort_ = -1;
    LV2_URID seqType_ = 0, chunkType_ = 0;
};

}  // namespace

bool lv2Available() { return true; }

const std::vector<Lv2PluginInfo>& lv2Plugins(bool rescan) {
    static std::vector<Lv2PluginInfo> list;
    static bool done = false;
    if (done && !rescan) return list;
    done = true;
    list.clear();
    LilvWorld* w = world();
    const LilvPlugins* all = lilv_world_get_all_plugins(w);
    LILV_FOREACH(plugins, i, all) {
        const LilvPlugin* p = lilv_plugins_get(all, i);
        int ain, aout;
        if (!supported(p, ain, aout)) continue;
        Lv2PluginInfo info;
        info.uri = lilv_node_as_uri(lilv_plugin_get_uri(p));
        info.id = "lv2:" + info.uri;
        LilvNode* nm = lilv_plugin_get_name(p);
        info.name = nm ? lilv_node_as_string(nm) : info.uri;
        if (nm) lilv_node_free(nm);
        LilvNode* au = lilv_plugin_get_author_name(p);
        if (au) { info.author = lilv_node_as_string(au); lilv_node_free(au); }
        list.push_back(info);
    }
    std::sort(list.begin(), list.end(), [](const Lv2PluginInfo& a, const Lv2PluginInfo& b) { return a.name < b.name; });
    return list;
}

std::unique_ptr<Effect> createLv2Effect(const std::string& id) {
    if (id.rfind("lv2:", 0) != 0) return nullptr;
    LilvWorld* w = world();
    LilvNode* uri = lilv_new_uri(w, id.substr(4).c_str());
    const LilvPlugin* p = lilv_plugins_get_by_uri(lilv_world_get_all_plugins(w), uri);
    lilv_node_free(uri);
    if (!p) return nullptr;
    int ain, aout;
    if (!supported(p, ain, aout)) return nullptr;
    return std::unique_ptr<Effect>(new Lv2Effect(p, id));
}

}  // namespace sn

#else   // sem lilv: funções vazias

namespace sn {
bool lv2Available() { return false; }
const std::vector<Lv2PluginInfo>& lv2Plugins(bool) { static std::vector<Lv2PluginInfo> e; return e; }
std::unique_ptr<Effect> createLv2Effect(const std::string&) { return nullptr; }
}  // namespace sn

#endif
