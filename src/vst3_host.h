// Sinusoïdale — hospedeiro de plugins VST3 (efeitos e instrumentos), interface MIT da Steinberg
#pragma once
#include <memory>
#include <string>
#include <vector>

namespace sn {

class Effect;
class Instrument;

struct Vst3PluginInfo {
    std::string id;      // "vst3:<arquivo .so>|<cid em hexadecimal>"
    std::string name, vendor, bundle, file, cid;
    bool instrument = false;
};

const std::vector<Vst3PluginInfo>& vst3Plugins(bool rescan = false);
std::unique_ptr<Effect> createVst3Effect(const std::string& id);
std::unique_ptr<Instrument> createVst3Instrument(const std::string& id);

}  // namespace sn
