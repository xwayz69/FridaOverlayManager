#include <arpa/inet.h>
#include <dlfcn.h>
#include <math.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <mutex>
#include <string>
#include <unordered_map>

#include "Dobby/dobby.h"

namespace {

constexpr int BRIDGE_PORT = 27055;

// com.action.survival.craft.rpg ARM64 offsets (from com.action.survival.craft.rpg_dump.cs)
constexpr uintptr_t OFF_CAMERA_GET_MAIN            = 0x421CB30;
constexpr uintptr_t OFF_CAMERA_W2S_INJECTED        = 0x421C2BC;
constexpr uintptr_t OFF_COMPONENT_GET_TRANSFORM    = 0x425176C;
constexpr uintptr_t OFF_TRANSFORM_GET_POS_INJECTED = 0x4261F40;
constexpr uintptr_t OFF_SCREEN_GET_WIDTH           = 0x4225DDC;
constexpr uintptr_t OFF_SCREEN_GET_HEIGHT          = 0x4225E04;

constexpr uintptr_t OFF_PLAYER_UPDATE              = 0x24A1580;
constexpr uintptr_t OFF_MONSTERS_CTRL_GET          = 0x2168B48;
constexpr uintptr_t OFF_LIVE_GET_IS_DEAD           = 0x22D2194;
constexpr uintptr_t OFF_LIVE_TAKE_DAMAGE           = 0x22CF004;

constexpr uintptr_t OFF_CHEST_FAST_LOOT            = 0x1FEFB7C;
constexpr uintptr_t OFF_CACHE_FAST_LOOT            = 0x223C818;
constexpr uintptr_t OFF_CHESTDATA_FAST_LOOT        = 0x3C53AB8;

constexpr uintptr_t OFF_NEEDS_GET                  = 0x1F5A72C;
constexpr uintptr_t OFF_NEEDS_RESET_ALL            = 0x1F5A384;
constexpr uintptr_t OFF_NEEDS_REMOVE_VALUE         = 0x1F5AFE4;

constexpr uintptr_t OFF_WEAPON_DURAB_DMG           = 0x3C58DE8;
constexpr uintptr_t OFF_WEAPON_SUB_DURAB_DMG       = 0x1DB89A4;
constexpr uintptr_t OFF_LEFTHAND_DURAB_DMG         = 0x3C54808;

constexpr uintptr_t OFF_STAMINA_RECOVERY_COST      = 0x23CAD00;

struct Vec3 { float x, y, z; };

// 24-byte struct matching KGPCAOGNAEB return layout on ARM64
struct TakeDamageResult {
    float f0;
    float f1;
    bool b0;
    uint8_t pad0[3];
    float f2;
    float f3;
    bool b1;
    uint8_t pad1[3];
};

uintptr_t g_il2cppBase = 0;
void* g_localPlayer = nullptr;
std::atomic<bool> g_needResetNeeds{false};

std::mutex g_cfgMutex;
std::unordered_map<std::string, std::string> g_cfg = {
    {"ESP_OVERLAY", "true"},
    {"ESP_MAX_DISTANCE", "100.0"},
    {"FAST_LOOT", "true"},
    {"MULTIDMG", "true"},
    {"DAMAGE_MULT", "10.0"},
    {"GOD_MODE", "true"},
    {"UNLI_HUNGER_THIRST", "true"},
    {"UNLI_DURABLE", "true"},
    {"UNLI_STAMINA", "true"},
};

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
    return strtof(it->second.c_str(), nullptr);
}

std::mutex g_sockMutex;
int g_sockFd = -1;

void sendBridgeLine(const std::string& line) {
    std::lock_guard<std::mutex> lk(g_sockMutex);
    if (g_sockFd < 0) return;
    std::string msg = line + "\n";
    send(g_sockFd, msg.data(), msg.size(), MSG_NOSIGNAL);
}

void handleBridgeCommand(const std::string& line) {
    if (line.rfind("CMD:SET:", 0) == 0) {
        std::string rest = line.substr(8);
        size_t eq = rest.find('=');
        if (eq != std::string::npos) {
            std::string k = rest.substr(0, eq);
            std::string v = rest.substr(eq + 1);
            std::lock_guard<std::mutex> lk(g_cfgMutex);
            g_cfg[k] = v;
            if (k == "UNLI_HUNGER_THIRST" && (v == "true" || v == "1")) {
                g_needResetNeeds.store(true);
            }
        }
    } else if (line.rfind("CMD:BATCH:", 0) == 0) {
        std::string rest = line.substr(10);
        size_t pos = 0;
        std::lock_guard<std::mutex> lk(g_cfgMutex);
        while (pos < rest.size()) {
            size_t semi = rest.find(';', pos);
            std::string tok = (semi == std::string::npos) ? rest.substr(pos) : rest.substr(pos, semi - pos);
            size_t eq = tok.find('=');
            if (eq != std::string::npos) {
                g_cfg[tok.substr(0, eq)] = tok.substr(eq + 1);
            }
            if (semi == std::string::npos) break;
            pos = semi + 1;
        }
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
                sendBridgeLine("LOG:[SurvivalMod] Connected (libmod_survivalrpg.so)");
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

template <typename T>
inline T safeRead(uintptr_t addr) {
    if (addr < 0x10000000ULL || addr > 0x0000800000000000ULL) return T{};
    return *reinterpret_cast<T*>(addr);
}

// Function pointers into libil2cpp.so
using FnGetMainCam   = void* (*)();
using FnW2SInjected  = void (*)(void* cam, const Vec3* pos, int eye, Vec3* out);
using FnGetTransform = void* (*)(void* comp);
using FnGetPosInj    = void (*)(void* trans, Vec3* out);
using FnScreenInt    = int (*)();
using FnGetMonsters  = void* (*)();
using FnIsDead       = bool (*)(void* liveObj);
using FnNeedsGet     = void* (*)();
using FnNeedsReset   = void (*)(void* needsCtrl);

FnGetMainCam   fn_getMainCam   = nullptr;
FnW2SInjected  fn_w2sInj       = nullptr;
FnGetTransform fn_getTransform = nullptr;
FnGetPosInj    fn_getPosInj    = nullptr;
FnScreenInt    fn_screenW      = nullptr;
FnScreenInt    fn_screenH      = nullptr;
FnGetMonsters  fn_getMonsters  = nullptr;
FnIsDead       fn_isDead       = nullptr;
FnNeedsGet     fn_needsGet     = nullptr;
FnNeedsReset   fn_needsReset   = nullptr;

// Original hooked functions
void (*orig_PlayerUpdate)(void* self) = nullptr;
TakeDamageResult (*orig_TakeDamage)(void* self, float dmg, Vec3 dir, void* attacker, bool opm, int type, float mdm, bool ahc) = nullptr;
bool (*orig_ChestFastLoot)(void* self) = nullptr;
bool (*orig_CacheFastLoot)(void* self) = nullptr;
bool (*orig_ChestDataFastLoot)(void* self) = nullptr;
void (*orig_RemoveNeedValue)(void* self, int needType, float val) = nullptr;
int (*orig_WeaponDurab)(void* self) = nullptr;
int (*orig_WeaponSubDurab)(void* self) = nullptr;
int (*orig_LeftHandDurab)(void* self) = nullptr;
int (*orig_StaminaCost)(void* self) = nullptr;

uint32_t g_frameTick = 0;

void hook_PlayerUpdate(void* self) {
    g_localPlayer = self;
    orig_PlayerUpdate(self);

    g_frameTick++;
    if (g_needResetNeeds.exchange(false) && fn_needsGet && fn_needsReset) {
        void* needs = fn_needsGet();
        if (needs) fn_needsReset(needs);
    }

    // Throttle ESP updates to ~20 Hz (every 3 frames)
    if (g_frameTick % 3 != 0) return;

    if (!cfgBool("ESP_OVERLAY", true)) {
        sendBridgeLine("ESP:[]");
        return;
    }

    if (!fn_getMainCam || !fn_w2sInj || !fn_getTransform || !fn_getPosInj ||
        !fn_screenW || !fn_screenH || !fn_getMonsters) {
        return;
    }

    void* cam = fn_getMainCam();
    void* mc = fn_getMonsters();
    if (!cam || !mc) {
        sendBridgeLine("ESP:[]");
        return;
    }

    int sw = fn_screenW();
    int sh = fn_screenH();
    if (sw <= 0 || sh <= 0) return;

    void* pTrans = fn_getTransform(self);
    if (!pTrans) return;
    Vec3 pPos{};
    fn_getPosInj(pTrans, &pPos);

    // MonstersController.MNODGILPIKO at +0x20 (List<MonsterObject>)
    uintptr_t listPtr = safeRead<uintptr_t>(reinterpret_cast<uintptr_t>(mc) + 0x20);
    if (!listPtr) {
        sendBridgeLine("ESP:[]");
        return;
    }
    uintptr_t items = safeRead<uintptr_t>(listPtr + 0x10);
    int32_t count = safeRead<int32_t>(listPtr + 0x18);
    if (!items || count <= 0 || count > 256) {
        sendBridgeLine("ESP:[]");
        return;
    }

    float maxDist = cfgFloat("ESP_MAX_DISTANCE", 100.0f);
    std::string out = "ESP:[";
    bool first = true;
    char item[192];

    for (int32_t i = 0; i < count; i++) {
        void* mon = reinterpret_cast<void*>(safeRead<uintptr_t>(items + 0x20 + static_cast<uintptr_t>(i) * 8));
        if (!mon || mon == self) continue;
        if (fn_isDead && fn_isDead(mon)) continue;

        void* mTrans = fn_getTransform(mon);
        if (!mTrans) continue;
        Vec3 mPos{};
        fn_getPosInj(mTrans, &mPos);

        float dx = mPos.x - pPos.x;
        float dy = mPos.y - pPos.y;
        float dz = mPos.z - pPos.z;
        float dist = sqrtf(dx * dx + dy * dy + dz * dz);
        if (dist > maxDist) continue;

        Vec3 feetScr{}, headPos{mPos.x, mPos.y + 1.8f, mPos.z}, headScr{};
        fn_w2sInj(cam, &mPos, 2, &feetScr);
        fn_w2sInj(cam, &headPos, 2, &headScr);
        if (feetScr.z <= 0.1f || headScr.z <= 0.1f) continue;

        float fx = feetScr.x / static_cast<float>(sw);
        float fy = 1.0f - (feetScr.y / static_cast<float>(sh));
        float hy = 1.0f - (headScr.y / static_cast<float>(sh));
        float boxH = fabsf(fy - hy);
        if (boxH < 0.04f) boxH = 0.04f;
        if (boxH > 0.35f) boxH = 0.35f;
        float boxW = boxH * 0.55f;
        float cy = (fy + hy) * 0.5f;

        if (fx >= -0.2f && fx <= 1.2f && cy >= -0.2f && cy <= 1.2f) {
            int n = snprintf(item, sizeof(item),
                "%s{\"norm\":true,\"x\":%.4f,\"y\":%.4f,\"w\":%.4f,\"h\":%.4f,\"color\":\"#EF4444\",\"label\":\"Enemy [%dm]\"}",
                first ? "" : ",", fx, cy, boxW, boxH, static_cast<int>(dist));
            if (n > 0) out.append(item, n);
            first = false;
        }
    }
    out.push_back(']');
    sendBridgeLine(out);
}

TakeDamageResult hook_TakeDamage(void* self, float dmg, Vec3 dir, void* attacker, bool opm, int type, float mdm, bool ahc) {
    if (self && self == g_localPlayer && cfgBool("GOD_MODE", true)) {
        return TakeDamageResult{};
    }
    if (attacker && attacker == g_localPlayer && self != g_localPlayer && cfgBool("MULTIDMG", true)) {
        float mult = cfgFloat("DAMAGE_MULT", 10.0f);
        if (mult < 1.0f) mult = 1.0f;
        dmg *= mult;
    }
    return orig_TakeDamage(self, dmg, dir, attacker, opm, type, mdm, ahc);
}

bool hook_ChestFastLoot(void* self) {
    if (cfgBool("FAST_LOOT", true)) return true;
    return orig_ChestFastLoot(self);
}

bool hook_CacheFastLoot(void* self) {
    if (cfgBool("FAST_LOOT", true)) return true;
    return orig_CacheFastLoot(self);
}

bool hook_ChestDataFastLoot(void* self) {
    if (cfgBool("FAST_LOOT", true)) return true;
    return orig_ChestDataFastLoot(self);
}

void hook_RemoveNeedValue(void* self, int needType, float val) {
    if (cfgBool("UNLI_HUNGER_THIRST", true)) return;
    orig_RemoveNeedValue(self, needType, val);
}

int hook_WeaponDurab(void* self) {
    if (cfgBool("UNLI_DURABLE", true)) return 0;
    return orig_WeaponDurab(self);
}

int hook_WeaponSubDurab(void* self) {
    if (cfgBool("UNLI_DURABLE", true)) return 0;
    return orig_WeaponSubDurab(self);
}

int hook_LeftHandDurab(void* self) {
    if (cfgBool("UNLI_DURABLE", true)) return 0;
    return orig_LeftHandDurab(self);
}

int hook_StaminaCost(void* self) {
    if (cfgBool("UNLI_STAMINA", true)) return 0;
    return orig_StaminaCost(self);
}

uintptr_t findLibIl2cppBase() {
    FILE* fp = fopen("/proc/self/maps", "r");
    if (!fp) return 0;
    char line[512];
    uintptr_t base = 0;
    while (fgets(line, sizeof(line), fp)) {
        if (strstr(line, "libil2cpp.so")) {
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

void* initThread(void*) {
    for (int i = 0; i < 60; i++) {
        g_il2cppBase = findLibIl2cppBase();
        if (g_il2cppBase != 0) break;
        usleep(250000);
    }
    if (!g_il2cppBase) {
        sendBridgeLine("LOG:[SurvivalMod ERR] libil2cpp.so not found");
        return nullptr;
    }

    sleep(2);

    fn_getMainCam   = reinterpret_cast<FnGetMainCam>(g_il2cppBase + OFF_CAMERA_GET_MAIN);
    fn_w2sInj       = reinterpret_cast<FnW2SInjected>(g_il2cppBase + OFF_CAMERA_W2S_INJECTED);
    fn_getTransform = reinterpret_cast<FnGetTransform>(g_il2cppBase + OFF_COMPONENT_GET_TRANSFORM);
    fn_getPosInj    = reinterpret_cast<FnGetPosInj>(g_il2cppBase + OFF_TRANSFORM_GET_POS_INJECTED);
    fn_screenW      = reinterpret_cast<FnScreenInt>(g_il2cppBase + OFF_SCREEN_GET_WIDTH);
    fn_screenH      = reinterpret_cast<FnScreenInt>(g_il2cppBase + OFF_SCREEN_GET_HEIGHT);
    fn_getMonsters  = reinterpret_cast<FnGetMonsters>(g_il2cppBase + OFF_MONSTERS_CTRL_GET);
    fn_isDead       = reinterpret_cast<FnIsDead>(g_il2cppBase + OFF_LIVE_GET_IS_DEAD);
    fn_needsGet     = reinterpret_cast<FnNeedsGet>(g_il2cppBase + OFF_NEEDS_GET);
    fn_needsReset   = reinterpret_cast<FnNeedsReset>(g_il2cppBase + OFF_NEEDS_RESET_ALL);

    DobbyHook(reinterpret_cast<void*>(g_il2cppBase + OFF_PLAYER_UPDATE),
              reinterpret_cast<void*>(hook_PlayerUpdate),
              reinterpret_cast<void**>(&orig_PlayerUpdate));
    DobbyHook(reinterpret_cast<void*>(g_il2cppBase + OFF_LIVE_TAKE_DAMAGE),
              reinterpret_cast<void*>(hook_TakeDamage),
              reinterpret_cast<void**>(&orig_TakeDamage));
    DobbyHook(reinterpret_cast<void*>(g_il2cppBase + OFF_CHEST_FAST_LOOT),
              reinterpret_cast<void*>(hook_ChestFastLoot),
              reinterpret_cast<void**>(&orig_ChestFastLoot));
    DobbyHook(reinterpret_cast<void*>(g_il2cppBase + OFF_CACHE_FAST_LOOT),
              reinterpret_cast<void*>(hook_CacheFastLoot),
              reinterpret_cast<void**>(&orig_CacheFastLoot));
    DobbyHook(reinterpret_cast<void*>(g_il2cppBase + OFF_CHESTDATA_FAST_LOOT),
              reinterpret_cast<void*>(hook_ChestDataFastLoot),
              reinterpret_cast<void**>(&orig_ChestDataFastLoot));
    DobbyHook(reinterpret_cast<void*>(g_il2cppBase + OFF_NEEDS_REMOVE_VALUE),
              reinterpret_cast<void*>(hook_RemoveNeedValue),
              reinterpret_cast<void**>(&orig_RemoveNeedValue));
    DobbyHook(reinterpret_cast<void*>(g_il2cppBase + OFF_WEAPON_DURAB_DMG),
              reinterpret_cast<void*>(hook_WeaponDurab),
              reinterpret_cast<void**>(&orig_WeaponDurab));
    DobbyHook(reinterpret_cast<void*>(g_il2cppBase + OFF_WEAPON_SUB_DURAB_DMG),
              reinterpret_cast<void*>(hook_WeaponSubDurab),
              reinterpret_cast<void**>(&orig_WeaponSubDurab));
    DobbyHook(reinterpret_cast<void*>(g_il2cppBase + OFF_LEFTHAND_DURAB_DMG),
              reinterpret_cast<void*>(hook_LeftHandDurab),
              reinterpret_cast<void**>(&orig_LeftHandDurab));
    DobbyHook(reinterpret_cast<void*>(g_il2cppBase + OFF_STAMINA_RECOVERY_COST),
              reinterpret_cast<void*>(hook_StaminaCost),
              reinterpret_cast<void**>(&orig_StaminaCost));

    char buf[128];
    snprintf(buf, sizeof(buf), "LOG:[SurvivalMod] Hooks installed! il2cpp=0x%lx",
             static_cast<unsigned long>(g_il2cppBase));
    sendBridgeLine(buf);
    return nullptr;
}

} // namespace

__attribute__((constructor))
static void onLoad() {
    pthread_t bt{}, it{};
    pthread_create(&bt, nullptr, bridgeThread, nullptr);
    pthread_detach(bt);
    pthread_create(&it, nullptr, initThread, nullptr);
    pthread_detach(it);
}
