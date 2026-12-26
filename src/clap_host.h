// Sinusoïdale — hospedeiro de plugins CLAP (efeitos e instrumentos)
#pragma once
#include <memory>
#include <string>
#include <vector>

namespace sn {

class Effect;
class Instrument;

struct ClapPluginInfo {
    std::string id;     // "clap:<arquivo>:<id do plugin>"
    std::string name, vendor, file, pluginId;
    bool instrument = false;
};

const std::vector<ClapPluginInfo>& clapPlugins(bool rescan = false);
std::unique_ptr<Effect> createClapEffect(const std::string& id);
std::unique_ptr<Instrument> createClapInstrument(const std::string& id);

}  // namespace sn
