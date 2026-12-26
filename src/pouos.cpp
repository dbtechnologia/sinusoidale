// Sinusoïdale — integração com o pouOS
#include "pouos.h"
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <climits>
#include <cstring>
#if defined(__FreeBSD__)
#include <sys/mount.h>
#include <sys/param.h>
#endif
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <climits>
#include <regex>
#include <sstream>
#include <fcntl.h>
#include <thread>
#include "nlohmann/json.hpp"

namespace sn {

static std::string root() {
    const char* r = std::getenv("SN_POU_ROOT");
    return r ? r : "";
}

static std::map<std::string, std::string> readKv(const std::string& path) {
    std::map<std::string, std::string> kv;
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line)) {
        size_t eq = line.find('=');
        if (eq == std::string::npos || line[0] == '#') continue;
        std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
        kv[k] = v;
    }
    return kv;
}

bool pouosDetected() {
    struct stat st;
    return stat((root() + "/usr/local/etc/pou-release").c_str(), &st) == 0;
}

std::string pouosVersion() {
    auto kv = readKv(root() + "/usr/local/etc/pou-release");
    if (kv.empty()) return "";
    std::string s = kv["NAME"] + " " + kv["VERSION"];
    if (!kv["ARCH"].empty()) s += " (" + kv["ARCH"] + (kv["FREEBSD"].empty() ? "" : ", FreeBSD " + kv["FREEBSD"]) + ")";
    return s;
}

PouStatus pouStatus() {
    PouStatus st;
    std::ifstream f(root() + "/var/run/pou-gouverneur.json");
    if (!f) return st;
    try {
        auto j = nlohmann::json::parse(f);
        st.horodatage = j.value("horodatage", 0L);
        st.mode = j.value("mode", std::string());
        st.phase = j.value("phase", std::string());
        st.focus = j.value("focus", std::string());
        st.pressao = j.value("pression", std::string());
        st.frequencia = j.value("frequence", std::string());
        st.audio = j.value("audio", false);
        st.cpu = j.value("cpu", 0.f);
        st.memLivre = j.value("memoire_libre", 0.f);
        st.swap = j.value("swap", 0.f);
        // estado antigo (Governador parado) não conta
        st.ok = st.horodatage > 0 && (std::getenv("SN_POU_ROOT") || std::labs((long)std::time(nullptr) - st.horodatage) < 30);
    } catch (...) {
        st.ok = false;
    }
    return st;
}

std::map<std::string, std::string> pouProfil() { return readKv(root() + "/var/db/pou/profil"); }

// dispositivo que monta um caminho, sem passar o caminho por um shell
static std::string deviceOf(const std::string& path) {
#if defined(__FreeBSD__)
    struct statfs fs;
    if (statfs(path.c_str(), &fs) == 0) return fs.f_mntfromname;
    return "";
#else
    int fd[2];
    if (pipe(fd) != 0) return "";
    pid_t pid = fork();
    if (pid < 0) { close(fd[0]); close(fd[1]); return ""; }
    if (pid == 0) {
        dup2(fd[1], 1);
        int nul = ::open("/dev/null", O_WRONLY);
        if (nul >= 0) dup2(nul, 2);
        close(fd[0]); close(fd[1]);
        execlp("df", "df", "-P", "--", path.c_str(), (char*)nullptr);
        _exit(127);
    }
    close(fd[1]);
    std::string out;
    char buf[512];
    ssize_t r;
    while ((r = read(fd[0], buf, sizeof buf)) > 0) out.append(buf, (size_t)r);
    close(fd[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    std::istringstream is(out);
    std::string line, dev;
    std::getline(is, line);
    if (std::getline(is, line)) { std::istringstream ls(line); ls >> dev; }
    return dev;
#endif
}

std::string pouStorageTypeFor(const std::string& pathIn) {
    auto prof = pouProfil();
    // caminho relativo ou vazio: resolve a partir da pasta atual
    std::string path = pathIn.empty() ? "." : pathIn;
    char abs[PATH_MAX];
    if (realpath(path.c_str(), abs)) path = abs;
    if (prof.empty()) return "";
    std::string dev;
    if (const char* fake = std::getenv("SN_POU_DF")) dev = fake;   // testes
    else dev = deviceOf(path);
    if (dev.empty()) return "";
    // ZFS: conjunto de dados do sistema (zroot/…, pouOS/…) mora no disco raiz
    if (dev.rfind("/dev/", 0) != 0) return prof["RACINE_TYPE"];
    std::smatch m;
    std::string name = dev.substr(5);
    static const std::regex base(R"(^([a-z]+[0-9]+)(p[0-9]+|s[0-9]+[a-h]?)?(\.eli)?$)");
    if (std::regex_match(name, m, base)) name = m[1];
    std::istringstream ds(prof["DISQUES"]);
    std::string e;
    while (ds >> e) {
        size_t a = e.find(':');
        if (a == std::string::npos) continue;
        if (e.substr(0, a) == name) {
            size_t b = e.find(':', a + 1);
            return e.substr(a + 1, b == std::string::npos ? std::string::npos : b - a - 1);
        }
    }
    return name == prof["RACINE_DISQUE"] ? prof["RACINE_TYPE"] : "";
}

static void runGovernor(const std::string& mode) {
    pid_t pid = fork();
    if (pid == 0) {
        int nul = ::open("/dev/null", O_RDWR);
        if (nul >= 0) { dup2(nul, 0); dup2(nul, 1); dup2(nul, 2); }
        execl("/usr/local/bin/doas", "doas", "-n", "/usr/local/sbin/pou-gouverneur", "mode", mode.c_str(), (char*)nullptr);
        _exit(127);
    }
    if (pid > 0) { int st = 0; waitpid(pid, &st, 0); }
}

void pouRequestGovernorMode(const std::string& mode, bool wait) {
    if (mode != "auto" && mode != "max" && mode != "eco" && mode != "off") return;
    if (std::getenv("SN_POU_ROOT")) return;   // testes: nunca muda o sistema
    if (wait) runGovernor(mode);               // ao fechar: o pedido termina antes do processo sair
    else std::thread([mode] { runGovernor(mode); }).detach();
}

void pouSignalAudio(bool active) {
    // arquivo por usuário em /tmp; o Governador corrigido (packaging/pouos) o lê como "áudio em uso"
    std::string f = root() + "/tmp/pou-audio-sinusoidale-" + std::to_string(getuid());
    if (!active) { std::remove(f.c_str()); return; }
    // sem seguir links simbólicos: em /tmp, ninguém pode desviar a escrita para outro arquivo
    std::remove(f.c_str());
    int fd = ::open(f.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644);
    if (fd < 0) return;
    std::string pid = std::to_string(getpid()) + "\n";
    ssize_t w = ::write(fd, pid.data(), pid.size());
    (void)w;
    ::close(fd);
}

}  // namespace sn
