#include <android/log.h>
#include <arpa/inet.h>
#include <dlfcn.h>
#include <link.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <cmath>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "Dobby/dobby.h"

#define LOG_TAG "MaximModGuardians"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)

namespace {

constexpr int BRIDGE_PORT = 27055;

struct Vec3 {
    float x;
    float y;
    float z;
};

std::mutex g_cfgMutex;
std::unordered_map<std::string, std::string> g_cfg;

bool cfgBool(const char* key, bool defVal) {
    std::lock_guard<std::mutex> lk(g_cfgMutex);
    auto it = g_cfg.find(key);
    if (it == g_cfg.end()) return defVal;
    return it->second == "true" || it->second == "1";
}

float cfgFloat(const char* key, float defVal) {
    std::lock_guard<std::mutex> lk(g_cfgMutex);
    auto it = g_cfg.find(key);
    if (it == g_cfg.end()) return defVal;
    char* end = nullptr;
    float v = strtof(it->second.c_str(), &end);
    return (end != it->second.c_str()) ? v : defVal;
}

void parseCfgJsonLine(const std::string& json) {
    std::lock_guard<std::mutex> lk(g_cfgMutex);
    size_t pos = 0;
    while (pos < json.size()) {
        size_t k1 = json.find('"', pos);
        if (k1 == std::string::npos) break;
        size_t k2 = json.find('"', k1 + 1);
        if (k2 == std::string::npos) break;
        std::string key = json.substr(k1 + 1, k2 - k1 - 1);
        size_t colon = json.find(':', k2 + 1);
        if (colon == std::string::npos) break;
        size_t v1 = json.find('"', colon + 1);
        if (v1 == std::string::npos) break;
        size_t v2 = json.find('"', v1 + 1);
        if (v2 == std::string::npos) break;
        std::string val = json.substr(v1 + 1, v2 - v1 - 1);
        g_cfg[key] = val;
        pos = v2 + 1;
    }
}

void handleBridgeCommand(const std::string& line) {
    if (line.rfind("CFG_JSON:", 0) == 0) {
        parseCfgJsonLine(line.substr(9));
    } else if (line.rfind("CFG:", 0) == 0) {
        std::string kv = line.substr(4);
        size_t eq = kv.find('=');
        if (eq != std::string::npos) {
            std::lock_guard<std::mutex> lk(g_cfgMutex);
            g_cfg[kv.substr(0, eq)] = kv.substr(eq + 1);
        }
    }
}

std::mutex g_sockMutex;
int g_sockFd = -1;

void sendBridgeLine(const std::string& line) {
    std::lock_guard<std::mutex> lk(g_sockMutex);
    if (g_sockFd < 0) return;
    std::string msg = line + "\n";
    ssize_t sent = send(g_sockFd, msg.data(), msg.size(), MSG_NOSIGNAL);
    if (sent <= 0) {
        close(g_sockFd);
        g_sockFd = -1;
    }
}

void* bridgeThread(void*) {
    while (true) {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd >= 0) {
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_port = htons(BRIDGE_PORT);
            addr.sin_addr.s_addr = inet_addr("127.0.0.1");
            if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
                {
                    std::lock_guard<std::mutex> lk(g_sockMutex);
                    g_sockFd = fd;
                }
                sendBridgeLine("LOG:[Native] Connected (Guardians)");
                char buf[2048];
                std::string pending;
                while (true) {
                    ssize_t n = recv(fd, buf, sizeof(buf), 0);
                    if (n <= 0) break;
                    pending.append(buf, n);
                    size_t nl;
                    while ((nl = pending.find('\n')) != std::string::npos) {
                        std::string line = pending.substr(0, nl);
                        pending.erase(0, nl + 1);
                        if (!line.empty() && line.back() == '\r') line.pop_back();
                        handleBridgeCommand(line);
                    }
                }
                {
                    std::lock_guard<std::mutex> lk(g_sockMutex);
                    if (g_sockFd == fd) g_sockFd = -1;
                }
            }
            close(fd);
        }
        sleep(2);
    }
    return nullptr;
}

struct LibMatch {
    uintptr_t base;
    char path[512];
};

int phdrCb(struct dl_phdr_info* info, size_t, void* data) {
    if (!info->dlpi_name) return 0;
    if (strstr(info->dlpi_name, "libil2cpp.so")) {
        auto* out = reinterpret_cast<LibMatch*>(data);
        out->base = static_cast<uintptr_t>(info->dlpi_addr);
        snprintf(out->path, sizeof(out->path), "%s", info->dlpi_name);
        return 1;
    }
    return 0;
}

LibMatch findIl2Cpp() {
    LibMatch m{0, {0}};
    dl_iterate_phdr(phdrCb, &m);
    return m;
}

#ifdef __aarch64__
using FnDomainGet = void* (*)();
using FnDomainAsm = void** (*)(void* domain, size_t* size);
using FnAsmGetImg = void* (*)(void* asmObj);
using FnImgGetName = const char* (*)(void* img);
using FnClassFromName = void* (*)(void* img, const char* ns, const char* name);
using FnMethodFromName = void* (*)(void* klass, const char* name, int argsCount);
using FnResolveIcall = void* (*)(const char* name);

struct MethodInfoHead {
    void* methodPointer;
};

void* g_fnCamMain = nullptr;
void* g_fnW2S = nullptr;
void* g_fnScrW = nullptr;
void* g_fnScrH = nullptr;
void* g_fnGetTrns = nullptr;
void* g_fnGetPos = nullptr;
void* g_fnCmdUpdate = nullptr;
void* g_fnCmdIsPlayer = nullptr;
void* g_fnBattleIsDead = nullptr;
void* g_fnCalcAtk = nullptr;
void* g_fnCalcFix = nullptr;

constexpr uintptr_t GD_CMD_STAT_OFF = 0x70;
constexpr uintptr_t GD_CMD_BATTLE_OFF = 0x78;
constexpr uintptr_t GD_CMD_TEAM_OFF = 0x188;
constexpr uintptr_t GD_STAT_FINAL_OFF = 0x40;

void* g_localCmd = nullptr;
void* g_localStatCalc = nullptr;
bool g_loggedLocal = false;
std::mutex g_entMutex;
std::vector<void*> g_commanders;

using FnStaticPtr = void* (*)();
using FnPtrPtr = void* (*)(void*);
using FnWorldToScreen = Vec3 (*)(void* cam, Vec3 pos);
using FnScreenInt = int (*)();
using FnTrnsVec3 = Vec3 (*)(void* trns);
using FnBoolSelf = bool (*)(void* self);

void (*orig_CmdOnUpdate)(void* self, float deltaTime) = nullptr;
float (*orig_CalcAtkPower)(void* self) = nullptr;
float (*orig_CalcFixDmg)(void* self) = nullptr;

bool isValidPtr(void* p) {
    uintptr_t v = reinterpret_cast<uintptr_t>(p);
    return v > 0x10000000ULL && v < 0x0000800000000000ULL;
}

float hook_CalcAtkPower(void* self) {
    float val = orig_CalcAtkPower ? orig_CalcAtkPower(self) : 0.0f;
    if (cfgBool("MULTIPLE_DMG", false) && self != nullptr && self == g_localStatCalc) {
        float mult = cfgFloat("DAMAGE_MULT", 5.0f);
        if (mult > 1.0f && mult <= 100.0f) val *= mult;
    }
    return val;
}

float hook_CalcFixDmg(void* self) {
    float val = orig_CalcFixDmg ? orig_CalcFixDmg(self) : 0.0f;
    if (cfgBool("MULTIPLE_DMG", false) && self != nullptr && self == g_localStatCalc) {
        float mult = cfgFloat("DAMAGE_MULT", 5.0f);
        if (mult > 1.0f && mult <= 100.0f) val *= mult;
    }
    return val;
}

uint64_t g_lastEspMs = 0;

uint64_t nowMs() {
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000ULL + static_cast<uint64_t>(ts.tv_nsec) / 1000000ULL;
}

Vec3 getCmdPos(void* cmd) {
    if (!g_fnGetTrns || !g_fnGetPos) return {0, 0, 0};
    auto fnTrns = reinterpret_cast<FnPtrPtr>(g_fnGetTrns);
    auto fnPos = reinterpret_cast<FnTrnsVec3>(g_fnGetPos);
    void* trns = fnTrns(cmd);
    if (!isValidPtr(trns)) return {0, 0, 0};
    return fnPos(trns);
}

void hook_CmdOnUpdate(void* self, float deltaTime) {
    if (orig_CmdOnUpdate) orig_CmdOnUpdate(self, deltaTime);
    if (!isValidPtr(self)) return;

    {
        std::lock_guard<std::mutex> lk(g_entMutex);
        bool found = false;
        for (void* c : g_commanders) {
            if (c == self) { found = true; break; }
        }
        if (!found && g_commanders.size() < 64) {
            g_commanders.push_back(self);
        }
    }

    auto fnIsPlayer = reinterpret_cast<FnBoolSelf>(g_fnCmdIsPlayer);
    if (fnIsPlayer && fnIsPlayer(self)) {
        g_localCmd = self;
        void* stat = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(self) + GD_CMD_STAT_OFF);
        if (isValidPtr(stat)) {
            g_localStatCalc = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(stat) + GD_STAT_FINAL_OFF);
        }
        if (!g_loggedLocal) {
            g_loggedLocal = true;
            sendBridgeLine("LOG:[Guardians] Local Commander active!");
        }
    }

    if (self != g_localCmd) return;

    uint64_t t = nowMs();
    if (t - g_lastEspMs < 16) return;
    g_lastEspMs = t;

    if (!cfgBool("ESP_OVERLAY", true)) {
        sendBridgeLine("ESP:[]");
        return;
    }

    auto fnCamMain = reinterpret_cast<FnStaticPtr>(g_fnCamMain);
    auto fnW2S = reinterpret_cast<FnWorldToScreen>(g_fnW2S);
    auto fnScrW = reinterpret_cast<FnScreenInt>(g_fnScrW);
    auto fnScrH = reinterpret_cast<FnScreenInt>(g_fnScrH);
    auto fnIsDead = reinterpret_cast<FnBoolSelf>(g_fnBattleIsDead);
    if (!fnCamMain || !fnW2S || !fnScrW || !fnScrH) return;

    void* cam = fnCamMain();
    if (!isValidPtr(cam)) return;
    int sw = fnScrW();
    int sh = fnScrH();
    if (sw <= 0 || sh <= 0) return;

    Vec3 myPos = getCmdPos(g_localCmd);
    int32_t myTeam = *reinterpret_cast<int32_t*>(reinterpret_cast<uintptr_t>(g_localCmd) + GD_CMD_TEAM_OFF);
    float maxDist = cfgFloat("ESP_MAX_DISTANCE", 150.0f);

    std::vector<void*> snap;
    {
        std::lock_guard<std::mutex> lk(g_entMutex);
        snap = g_commanders;
    }

    std::string out = "ESP:[";
    bool first = true;
    char item[200];
    for (void* ent : snap) {
        if (!isValidPtr(ent) || ent == g_localCmd) continue;
        int32_t team = *reinterpret_cast<int32_t*>(reinterpret_cast<uintptr_t>(ent) + GD_CMD_TEAM_OFF);
        if (team == myTeam) continue;

        void* battle = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(ent) + GD_CMD_BATTLE_OFF);
        if (isValidPtr(battle) && fnIsDead && fnIsDead(battle)) continue;

        Vec3 feet = getCmdPos(ent);
        float dx = feet.x - myPos.x;
        float dy = feet.y - myPos.y;
        float dz = feet.z - myPos.z;
        float dist = sqrtf(dx * dx + dy * dy + dz * dz);
        if (dist > maxDist || dist < 0.2f) continue;

        Vec3 head{feet.x, feet.y + 1.85f, feet.z};
        Vec3 sFeet = fnW2S(cam, feet);
        Vec3 sHead = fnW2S(cam, head);
        if (sFeet.z <= 0.1f || sHead.z <= 0.1f) continue;

        float fSw = static_cast<float>(sw);
        float fSh = static_cast<float>(sh);
        float cx = sFeet.x / fSw;
        float feetNy = 1.0f - (sFeet.y / fSh);
        float headNy = 1.0f - (sHead.y / fSh);
        float boxH = fabsf(feetNy - headNy);
        if (boxH < 0.05f) boxH = 0.05f;
        if (boxH > 0.30f) boxH = 0.30f;
        float boxW = boxH * 0.55f;
        float cy = (feetNy + headNy) * 0.5f;

        if (cx >= -0.1f && cx <= 1.1f && cy >= -0.1f && cy <= 1.1f) {
            int n = snprintf(item, sizeof(item),
                "%s{\"norm\":true,\"x\":%.4f,\"y\":%.4f,\"w\":%.4f,\"h\":%.4f,\"color\":\"#EF4444\",\"label\":\"Enemy [%dm]\"}",
                first ? "" : ",", cx, cy, boxW, boxH, static_cast<int>(dist));
            if (n > 0) out.append(item, n);
            first = false;
        }
    }
    out += "]";
    sendBridgeLine(out);
}

void* resolveMethodPtr(FnClassFromName fnClass, FnMethodFromName fnMethod, void* img, const char* ns, const char* cls, const char* m, int argc) {
    if (!img || !fnClass || !fnMethod) return nullptr;
    void* k = fnClass(img, ns, cls);
    if (!k) return nullptr;
    auto* mi = reinterpret_cast<MethodInfoHead*>(fnMethod(k, m, argc));
    return mi ? mi->methodPointer : nullptr;
}

void installGuardiansHooks(const LibMatch& lib) {
    void* h = dlopen(lib.path, RTLD_NOLOAD);
    if (!h) h = dlopen("libil2cpp.so", RTLD_NOLOAD);

    auto fnDomainGet = h ? reinterpret_cast<FnDomainGet>(dlsym(h, "il2cpp_domain_get")) : nullptr;
    auto fnDomainAsm = h ? reinterpret_cast<FnDomainAsm>(dlsym(h, "il2cpp_domain_get_assemblies")) : nullptr;
    auto fnAsmImg = h ? reinterpret_cast<FnAsmGetImg>(dlsym(h, "il2cpp_assembly_get_image")) : nullptr;
    auto fnImgName = h ? reinterpret_cast<FnImgGetName>(dlsym(h, "il2cpp_image_get_name")) : nullptr;
    auto fnClass = h ? reinterpret_cast<FnClassFromName>(dlsym(h, "il2cpp_class_from_name")) : nullptr;
    auto fnMethod = h ? reinterpret_cast<FnMethodFromName>(dlsym(h, "il2cpp_class_get_method_from_name")) : nullptr;

    void* imgCSharp = nullptr;
    void* imgCore = nullptr;
    if (fnDomainGet && fnDomainAsm && fnAsmImg && fnImgName) {
        void* dom = fnDomainGet();
        size_t count = 0;
        void** asms = dom ? fnDomainAsm(dom, &count) : nullptr;
        for (size_t i = 0; i < count; i++) {
            void* img = fnAsmImg(asms[i]);
            const char* name = img ? fnImgName(img) : nullptr;
            if (!name) continue;
            if (strcmp(name, "Assembly-CSharp.dll") == 0) imgCSharp = img;
            else if (strcmp(name, "UnityEngine.CoreModule.dll") == 0) imgCore = img;
        }
    }

    uintptr_t base = lib.base;
    g_fnCamMain = resolveMethodPtr(fnClass, fnMethod, imgCore, "UnityEngine", "Camera", "get_main", 0);
    g_fnW2S = resolveMethodPtr(fnClass, fnMethod, imgCore, "UnityEngine", "Camera", "WorldToScreenPoint", 1);
    g_fnScrW = resolveMethodPtr(fnClass, fnMethod, imgCore, "UnityEngine", "Screen", "get_width", 0);
    g_fnScrH = resolveMethodPtr(fnClass, fnMethod, imgCore, "UnityEngine", "Screen", "get_height", 0);
    g_fnGetTrns = resolveMethodPtr(fnClass, fnMethod, imgCore, "UnityEngine", "Component", "get_transform", 0);
    g_fnGetPos = resolveMethodPtr(fnClass, fnMethod, imgCore, "UnityEngine", "Transform", "get_position", 0);

    g_fnCmdUpdate = resolveMethodPtr(fnClass, fnMethod, imgCSharp, "", "Commander", "OnUpdate", 1);
    g_fnCmdIsPlayer = resolveMethodPtr(fnClass, fnMethod, imgCSharp, "", "Commander", "IsPlayer", 0);
    g_fnBattleIsDead = resolveMethodPtr(fnClass, fnMethod, imgCSharp, "", "CharacterBattle", "get_IsDeathState", 0);
    g_fnCalcAtk = resolveMethodPtr(fnClass, fnMethod, imgCSharp, "", "StatCalculator", "get_CalculateAttackPower", 0);
    g_fnCalcFix = resolveMethodPtr(fnClass, fnMethod, imgCSharp, "", "StatCalculator", "get_CalculateFixDamage", 0);

    if (!g_fnCamMain) g_fnCamMain = reinterpret_cast<void*>(base + 0x508D884);
    if (!g_fnW2S) g_fnW2S = reinterpret_cast<void*>(base + 0x508CFD0);
    if (!g_fnScrW) g_fnScrW = reinterpret_cast<void*>(base + 0x50A3E5C);
    if (!g_fnScrH) g_fnScrH = reinterpret_cast<void*>(base + 0x50A3E84);
    if (!g_fnGetTrns) g_fnGetTrns = reinterpret_cast<void*>(base + 0x5101150);
    if (!g_fnGetPos) g_fnGetPos = reinterpret_cast<void*>(base + 0x5117E18);
    if (!g_fnCmdUpdate) g_fnCmdUpdate = reinterpret_cast<void*>(base + 0x27FB524);
    if (!g_fnCmdIsPlayer) g_fnCmdIsPlayer = reinterpret_cast<void*>(base + 0x2801A54);
    if (!g_fnBattleIsDead) g_fnBattleIsDead = reinterpret_cast<void*>(base + 0x28355D4);
    if (!g_fnCalcAtk) g_fnCalcAtk = reinterpret_cast<void*>(base + 0x2855424);
    if (!g_fnCalcFix) g_fnCalcFix = reinterpret_cast<void*>(base + 0x285537C);

    char msg[192];
    snprintf(msg, sizeof(msg), "LOG:[Guardians] imgCSharp=%d base=0x%lx OnUpdate=%p",
             imgCSharp ? 1 : 0, static_cast<unsigned long>(base), g_fnCmdUpdate);
    sendBridgeLine(msg);

    if (g_fnCmdUpdate) {
        DobbyHook(g_fnCmdUpdate, reinterpret_cast<void*>(hook_CmdOnUpdate), reinterpret_cast<void**>(&orig_CmdOnUpdate));
    }
    if (g_fnCalcAtk) {
        DobbyHook(g_fnCalcAtk, reinterpret_cast<void*>(hook_CalcAtkPower), reinterpret_cast<void**>(&orig_CalcAtkPower));
    }
    if (g_fnCalcFix) {
        DobbyHook(g_fnCalcFix, reinterpret_cast<void*>(hook_CalcFixDmg), reinterpret_cast<void**>(&orig_CalcFixDmg));
    }
    sendBridgeLine("LOG:[Guardians] Hooks v2 installed");
}
#endif

void* initThread(void*) {
#ifdef __aarch64__
    LibMatch lib{0, {0}};
    for (int i = 0; i < 60; i++) {
        lib = findIl2Cpp();
        if (lib.base != 0) break;
        usleep(250000);
    }
    if (lib.base != 0) {
        sendBridgeLine("LOG:[Guardians] Waiting 15s for startup check...");
        sleep(15);
        installGuardiansHooks(lib);
    } else {
        sendBridgeLine("LOG:[Guardians] libil2cpp.so not found");
    }
#endif
    return nullptr;
}

__attribute__((constructor))
void onMaximModLoad() {
    pthread_t t1{}, t2{};
    pthread_create(&t1, nullptr, bridgeThread, nullptr);
    pthread_detach(t1);
    pthread_create(&t2, nullptr, initThread, nullptr);
    pthread_detach(t2);
}

} // namespace
