// Sinusoïdale — presets de usuário para qualquer instrumento ou efeito
#pragma once
#include <string>
#include <vector>

namespace sn {

std::string presetDir(const std::string& typeId);
std::vector<std::string> listUserPresets(const std::string& typeId);
bool saveUserPreset(const std::string& typeId, const std::string& name, const std::vector<float>& params, std::string* err = nullptr);
bool loadUserPreset(const std::string& typeId, const std::string& name, std::vector<float>& params);
bool deleteUserPreset(const std::string& typeId, const std::string& name);

}  // namespace sn
