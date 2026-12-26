// Sinusoïdale — presets de usuário (JSON em ~/.local/share/sinusoidale/presets/<tipo>/)
#include "presets.h"
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include "nlohmann/json.hpp"

namespace sn {
namespace fs = std::filesystem;
using json = nlohmann::json;

static std::string sanitize(const std::string& s) {
    std::string o;
    for (char c : s) o += (std::isalnum((unsigned char)c) || c == '-' || c == '_' || (unsigned char)c >= 0x80) ? c : '_';
    if (o.size() > 120) o = o.substr(o.size() - 120);
    return o;
}

std::string presetDir(const std::string& typeId) {
    const char* x = std::getenv("XDG_DATA_HOME");
    const char* h = std::getenv("HOME");
    std::string base = x && *x ? x : std::string(h ? h : "/tmp") + "/.local/share";
    return base + "/sinusoidale/presets/" + sanitize(typeId);
}

std::vector<std::string> listUserPresets(const std::string& typeId) {
    std::vector<std::string> v;
    std::error_code ec;
    for (auto& e : fs::directory_iterator(presetDir(typeId), ec))
        if (e.path().extension() == ".snpreset") v.push_back(e.path().stem().string());
    std::sort(v.begin(), v.end());
    return v;
}

bool saveUserPreset(const std::string& typeId, const std::string& name, const std::vector<float>& params, std::string* err) {
    std::error_code ec;
    fs::create_directories(presetDir(typeId), ec);
    std::string clean = name;
    for (auto& c : clean) if (c == '/' || c == '\\') c = '-';
    std::ofstream f(presetDir(typeId) + "/" + clean + ".snpreset");
    if (!f) { if (err) *err = "Não foi possível gravar o preset."; return false; }
    f << json{{"format", "sinusoidale-preset"}, {"type", typeId}, {"name", name}, {"params", params}}.dump(1);
    return true;
}

bool loadUserPreset(const std::string& typeId, const std::string& name, std::vector<float>& params) {
    std::ifstream f(presetDir(typeId) + "/" + name + ".snpreset");
    if (!f) return false;
    try {
        json j = json::parse(f);
        auto v = j.at("params").get<std::vector<float>>();
        for (size_t i = 0; i < v.size() && i < params.size(); ++i) params[i] = v[i];
        return true;
    } catch (...) {
        return false;
    }
}

bool deleteUserPreset(const std::string& typeId, const std::string& name) {
    std::error_code ec;
    return fs::remove(presetDir(typeId) + "/" + name + ".snpreset", ec);
}

}  // namespace sn
