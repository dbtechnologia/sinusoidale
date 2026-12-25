// Sinusoïdale — hospedeiro de plugins LV2 (via lilv), opcional na compilação
#pragma once
#include <memory>
#include <string>
#include <vector>

namespace sn {

class Effect;

struct Lv2PluginInfo {
    std::string id;     // "lv2:<URI>"
    std::string name, author, uri;
};

bool lv2Available();
const std::vector<Lv2PluginInfo>& lv2Plugins(bool rescan = false);
std::unique_ptr<Effect> createLv2Effect(const std::string& id);

}  // namespace sn
