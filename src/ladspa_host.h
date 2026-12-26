// Sinusoïdale — hospedeiro de plugins LADSPA (Linux e FreeBSD)
#pragma once
#include <memory>
#include <string>
#include <vector>

namespace sn {

class Effect;

struct LadspaPluginInfo {
    std::string id;       // "ladspa:<arquivo>:<rótulo>"
    std::string name, maker, file, label;
    int audioIn = 0, audioOut = 0;
};

// Varre LADSPA_PATH (ou diretórios padrão) uma única vez e devolve os plugins mono/estéreo
const std::vector<LadspaPluginInfo>& ladspaPlugins(bool rescan = false);
std::unique_ptr<Effect> createLadspaEffect(const std::string& id);

}  // namespace sn
