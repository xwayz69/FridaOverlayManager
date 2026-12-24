#include <android/log.h>
#include <arpa/inet.h>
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

uintptr_t findLibBase(const char* name) {
    FILE* fp = fopen("/proc/self/maps", "r");
    if (!fp) return 0;
    char line[512];
    uintptr_t base = 0;
    while (fgets(line, sizeof(line), fp)) {
        if (strstr(line, name)) {
            unsigned long start = 0;
            if (sscanf(line, "%lx-", &start) == 1) {
                base = static_cast<uintptr_t>(start);
                break;
            }
        }
    }
    fclose(fp);
    return base;
}

#ifdef __aarch64__
// ================= Guardians (com.valofe.guardians) ARM64 Offsets =================
constexpr uintptr_t GD_CAMERA_GET_MAIN       = 0x508D884;
constexpr uintptr_t GD_CAMERA_W2S            = 0x508CFD0;
constexpr uintptr_t GD_SCREEN_GET_WIDTH      = 0x50A3E5C;
constexpr uintptr_t GD_SCREEN_GET_HEIGHT     = 0x50A3E84;
constexpr uintptr_t GD_TRNS_GET_POSITION     = 0x5117E18;

constexpr uintptr_t GD_CMD_ON_UPDATE         = 0x27FB524;
constexpr uintptr_t GD_CMD_IS_PLAYER         = 0x2801A54;
constexpr uintptr_t GD_CMD_GET_TRANSFORM     = 0x282E69C;
constexpr uintptr_t GD_CMD_STAT_OFF          = 0x70;
constexpr uintptr_t GD_CMD_BATTLE_OFF        = 0x78;
constexpr uintptr_t GD_CMD_TEAM_OFF          = 0x188;
constexpr uintptr_t GD_STAT_FINAL_OFF        = 0x40;

constexpr uintptr_t GD_BATTLE_IS_DEATH       = 0x28355D4;
constexpr uintptr_t GD_STAT_CALC_ATK_POWER   = 0x2855424;
constexpr uintptr_t GD_STAT_CALC_FIX_DMG     = 0x285537C;

uintptr_t g_il2cppBase = 0;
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
    auto fnTrns = reinterpret_cast<FnPtrPtr>(g_il2cppBase + GD_CMD_GET_TRANSFORM);
    auto fnPos = reinterpret_cast<FnTrnsVec3>(g_il2cppBase + GD_TRNS_GET_POSITION);
    void* trns = fnTrns(cmd);
    if (!trns) return {0, 0, 0};
    return fnPos(trns);
}

void hook_CmdOnUpdate(void* self, float deltaTime) {
    if (orig_CmdOnUpdate) orig_CmdOnUpdate(self, deltaTime);
    if (!self || !g_il2cppBase) return;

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

    auto fnIsPlayer = reinterpret_cast<FnBoolSelf>(g_il2cppBase + GD_CMD_IS_PLAYER);
    if (fnIsPlayer(self)) {
        g_localCmd = self;
        void* stat = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(self) + GD_CMD_STAT_OFF);
        if (stat) {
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

    auto fnCamMain = reinterpret_cast<FnStaticPtr>(g_il2cppBase + GD_CAMERA_GET_MAIN);
    auto fnW2S = reinterpret_cast<FnWorldToScreen>(g_il2cppBase + GD_CAMERA_W2S);
    auto fnScrW = reinterpret_cast<FnScreenInt>(g_il2cppBase + GD_SCREEN_GET_WIDTH);
    auto fnScrH = reinterpret_cast<FnScreenInt>(g_il2cppBase + GD_SCREEN_GET_HEIGHT);
    auto fnIsDead = reinterpret_cast<FnBoolSelf>(g_il2cppBase + GD_BATTLE_IS_DEATH);

    void* cam = fnCamMain();
    if (!cam) return;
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
        if (!ent || ent == g_localCmd) continue;
        int32_t team = *reinterpret_cast<int32_t*>(reinterpret_cast<uintptr_t>(ent) + GD_CMD_TEAM_OFF);
        if (team == myTeam) continue;

        void* battle = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(ent) + GD_CMD_BATTLE_OFF);
        if (battle && fnIsDead(battle)) continue;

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

void installGuardiansHooks(uintptr_t base) {
    g_il2cppBase = base;
    DobbyHook(reinterpret_cast<void*>(base + GD_CMD_ON_UPDATE),
              reinterpret_cast<void*>(hook_CmdOnUpdate),
              reinterpret_cast<void**>(&orig_CmdOnUpdate));
    DobbyHook(reinterpret_cast<void*>(base + GD_STAT_CALC_ATK_POWER),
              reinterpret_cast<void*>(hook_CalcAtkPower),
              reinterpret_cast<void**>(&orig_CalcAtkPower));
    DobbyHook(reinterpret_cast<void*>(base + GD_STAT_CALC_FIX_DMG),
              reinterpret_cast<void*>(hook_CalcFixDmg),
              reinterpret_cast<void**>(&orig_CalcFixDmg));
    sendBridgeLine("LOG:[Guardians] Hooks installed on libil2cpp.so");
    LOGI("Guardians hooks installed at base=0x%lx", static_cast<unsigned long>(base));
}
#endif

void* initThread(void*) {
#ifdef __aarch64__
    uintptr_t base = 0;
    for (int i = 0; i < 60; i++) {
        base = findLibBase("libil2cpp.so");
        if (base != 0) break;
        usleep(250000);
    }
    if (base != 0) {
        sleep(2);
        installGuardiansHooks(base);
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
