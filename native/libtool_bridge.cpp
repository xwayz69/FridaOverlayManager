#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <jni.h>
#include <math.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdarg.h>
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

namespace {

constexpr int BRIDGE_PORT = 27055;

std::atomic<bool> g_started{false};
std::atomic<bool> g_autoDumped{false};
std::atomic<bool> g_modStarted{false};
std::atomic<bool> g_bridgeAuthorized{false};

int g_pipeFd[2] = {-1, -1};
std::mutex g_memMutex;

// Snapshot of Survival RPG pointers for CMD:STATUS
std::atomic<uintptr_t> g_dbgBc{0}, g_dbgMc{0}, g_dbgNeeds{0}, g_dbgPlayer{0}, g_dbgWpn{0}, g_dbgAtk{0};

std::mutex g_sockMutex;
int g_sockFd = -1;

std::mutex g_cfgMutex;
std::unordered_map<std::string, std::string> g_cfg = {
    {"ESP_OVERLAY", "false"},
    {"ESP_MAX_DISTANCE", "100.0"},
    {"MULTIDMG", "false"},
    {"DAMAGE_MULT", "10.0"},
    {"FAST_ATTACK", "false"},
    {"ATTACK_RANGE", "false"},
    {"NO_ATK_HUNGER", "false"},
    {"CRIT_BOOST", "false"},
    {"UNLI_DURABLE", "false"},
    {"GOD_MODE", "false"},
    {"FAST_LOOT", "false"},
    {"ONE_HIT_KILL", "false"},
    {"FAST_MOVE", "false"},
    {"FAST_CRAFT", "true"},
    {"AUTO_SHOOT_GOAL", "false"},
    {"UNLI_STAMINA_SKILL", "false"},
    {"UNLI_SPRINT", "false"},
};

inline uintptr_t untagPtr(uintptr_t addr) {
    return addr & 0x00FFFFFFFFFFFFFFULL;
}

template <typename T>
bool readMem(uintptr_t addr, T& out) {
    uintptr_t clean = untagPtr(addr);
    if (g_pipeFd[0] < 0 || clean < 0x10000000ULL || clean > 0x0000800000000000ULL) return false;
    std::lock_guard<std::mutex> lk(g_memMutex);
    if (write(g_pipeFd[1], reinterpret_cast<const void*>(clean), sizeof(T)) != static_cast<ssize_t>(sizeof(T))) {
        return false;
    }
    return read(g_pipeFd[0], &out, sizeof(T)) == static_cast<ssize_t>(sizeof(T));
}

template <typename T>
bool writeMem(uintptr_t addr, const T& val) {
    uintptr_t clean = untagPtr(addr);
    if (g_pipeFd[0] < 0 || clean < 0x10000000ULL || clean > 0x0000800000000000ULL) return false;
    T dummy{};
    if (!readMem(clean, dummy)) return false;
    memcpy(reinterpret_cast<void*>(clean), &val, sizeof(T));
    return true;
}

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

void sendLog(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    sendBridgeLine(std::string("LOG:") + buf);
}

std::string getSelfPackage() {
    FILE* fp = fopen("/proc/self/cmdline", "r");
    if (!fp) return "unknown";
    char buf[256]{};
    size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    if (n == 0) return "unknown";
    buf[n] = '\0';
    return std::string(buf);
}

uintptr_t findSelfModuleBase(const char* modName) {
    FILE* fp = fopen("/proc/self/maps", "r");
    if (!fp) return 0;
    char line[512];
    uintptr_t lastZeroBase = 0;
    uintptr_t firstBase = 0;
    while (fgets(line, sizeof(line), fp)) {
        if (!strstr(line, modName)) continue;
        uintptr_t start = 0, end = 0, offset = 0;
        char perms[8] = {};
        if (sscanf(line, "%lx-%lx %7s %lx", &start, &end, perms, &offset) == 4) {
            if (firstBase == 0) firstBase = start;
            if (offset == 0) lastZeroBase = start;
        }
    }
    fclose(fp);
    return lastZeroBase ? lastZeroBase : firstBase;
}

// ---------------- Survival RPG (com.action.survival.craft.rpg) ----------------
namespace srpg {
constexpr uintptr_t OFF_BATTLECTRL_SLOT      = 0x4726908;
constexpr uintptr_t OFF_NEEDSCTRL_SLOT       = 0x4728560;
constexpr uintptr_t OFF_MONSTERSCTRL_SLOT    = 0x4744090;
constexpr uintptr_t OFF_STORAGEMGR_SLOT      = 0x47246E0;
constexpr uintptr_t OFF_IL2CPP_STATIC        = 0xB8;

constexpr uintptr_t OFF_NEEDS_LPP            = 0x20;
constexpr uintptr_t OFF_NEEDS_PCF            = 0x28;
constexpr uintptr_t OFF_PCF_LIVE_OBJ         = 0x50;
constexpr uintptr_t OFF_PCF_CUR_HP           = 0x64;
constexpr uintptr_t OFF_PCF_MAX_HP           = 0x68;
constexpr uintptr_t OFF_ACF_OBSCURED         = 0x28;

constexpr uintptr_t OFF_BC_CAMERA            = 0x48;
constexpr uintptr_t OFF_BC_MAIN_CAM_CTRL     = 0x50;
constexpr uintptr_t OFF_MCC_CAMERA           = 0x28;
constexpr uintptr_t OFF_BC_CAMERA_ALT        = 0x60;
constexpr uintptr_t OFF_BC_PLAYER_LIST       = 0x88;
constexpr uintptr_t OFF_BC_PLAYER            = 0x90;

constexpr uintptr_t OFF_MC_LIST              = 0x20;

constexpr uintptr_t OFF_LO_ATTACK_DATA       = 0x100;
constexpr uintptr_t OFF_PO_CAMERA            = 0x1F0;
constexpr uintptr_t OFF_PO_PLAYER_CTRL       = 0x208;
constexpr uintptr_t OFF_PO_CHEST_CTRL        = 0x220;
constexpr uintptr_t OFF_PO_WEAPON_DATA       = 0x2F0;

constexpr uintptr_t OFF_PC_MOVE_HELPER       = 0x38;
constexpr uintptr_t OFF_MH_SPEED             = 0x20;

constexpr uintptr_t OFF_CHEST_OPENING        = 0x28;
constexpr uintptr_t OFF_CHEST_TIMER          = 0x40;
constexpr uintptr_t OFF_CHEST_DURATION       = 0x44;

constexpr uintptr_t OFF_WPN_MIN_DMG          = 0x58;
constexpr uintptr_t OFF_WPN_MAX_DMG          = 0x5C;
constexpr uintptr_t OFF_WPN_DURABILITY       = 0x68;
constexpr uintptr_t OFF_WPN_SELF_DURAB_DMG   = 0x6C;
constexpr uintptr_t OFF_WPN_CRIT_CHANCE      = 0xA8;
constexpr uintptr_t OFF_WPN_CRIT_POWER       = 0xAC;
constexpr uintptr_t OFF_WPN_TARGET_RANGE     = 0xC0;

constexpr uintptr_t OFF_ATK_TIME             = 0x28;
constexpr uintptr_t OFF_ATK_EST_DIST         = 0x2C;
constexpr uintptr_t OFF_ATK_DMG_ADD_MOD      = 0x34;
constexpr uintptr_t OFF_ATK_TIME_LOOP        = 0x50;
constexpr uintptr_t OFF_ATK_DASH_DIST        = 0x90;
constexpr uintptr_t OFF_ATK_SATIETY_RED      = 0xDC;
constexpr uintptr_t OFF_ATK_SERIES_INTERVAL  = 0xE4;

uintptr_t readSingleton(uintptr_t il2cppBase, uintptr_t slotRva) {
    uintptr_t slotPtr = 0;
    if (!readMem(il2cppBase + slotRva, slotPtr) || !slotPtr) return 0;
    uintptr_t klass = 0;
    if (!readMem(slotPtr, klass) || untagPtr(klass) < 0x10000000ULL) return 0;
    uintptr_t sf = 0;
    if (!readMem(klass + OFF_IL2CPP_STATIC, sf) || untagPtr(sf) < 0x10000000ULL) return 0;
    uintptr_t inst = 0;
    readMem(sf, inst);
    return inst;
}

struct TrsX {
    float px, py, pz, pw;
    float qx, qy, qz, qw;
    float sx, sy, sz, sw;
};

bool readMonoBehaviourPos(uintptr_t monoObj, float& outX, float& outY, float& outZ) {
    if (!monoObj) return false;
    uintptr_t nativeMono = 0;
    if (!readMem(monoObj + 0x10, nativeMono) || untagPtr(nativeMono) < 0x10000000ULL) return false;

    uintptr_t nativeTrans = 0, hierarchy = 0;
    int32_t idx = -1;
    uintptr_t tArrOffUsed = 0x18, pArrOffUsed = 0x20;
    for (uintptr_t goOff : {uintptr_t(0x20), uintptr_t(0x28), uintptr_t(0x38), uintptr_t(0x18), uintptr_t(0x40), uintptr_t(0x30)}) {
        uintptr_t nativeGo = 0;
        if (!readMem(nativeMono + goOff, nativeGo) || untagPtr(nativeGo) < 0x10000000ULL || (untagPtr(nativeGo) & 7ULL) != 0) continue;
        for (uintptr_t caOff : {uintptr_t(0x30), uintptr_t(0x38), uintptr_t(0x28), uintptr_t(0x40), uintptr_t(0x48)}) {
            uintptr_t compArr = 0;
            if (!readMem(nativeGo + caOff, compArr) || untagPtr(compArr) < 0x10000000ULL || (untagPtr(compArr) & 7ULL) != 0) continue;
            for (uintptr_t cpOff : {uintptr_t(0x08), uintptr_t(0x10), uintptr_t(0x00), uintptr_t(0x18)}) {
                uintptr_t candTrans = 0;
                if (!readMem(compArr + cpOff, candTrans) || untagPtr(candTrans) < 0x10000000ULL || (untagPtr(candTrans) & 7ULL) != 0) continue;
                for (uintptr_t taOff = 0x20; taOff <= 0x90; taOff += 4) {
                    uintptr_t h = 0;
                    int32_t i = -1;
                    if (!readMem(candTrans + taOff, h) || untagPtr(h) < 0x10000000ULL) continue;
                    if (!readMem(candTrans + taOff + 8, i) || i < 0 || i >= 65536) continue;
                    for (uintptr_t tOff = 0x08; tOff <= 0x48; tOff += 8) {
                        uintptr_t tArr = 0;
                        if (!readMem(h + tOff, tArr) || untagPtr(tArr) < 0x10000000ULL) continue;
                        TrsX testTrs{};
                        if (!readMem(tArr + static_cast<uintptr_t>(i) * sizeof(TrsX), testTrs)) continue;
                        if (!isfinite(testTrs.px) || !isfinite(testTrs.py) || !isfinite(testTrs.pz)) continue;
                        if (fabsf(testTrs.px) > 100000.0f || fabsf(testTrs.pz) > 100000.0f) continue;
                        if (fabsf(testTrs.sx) < 0.01f || fabsf(testTrs.sx) > 50.0f) continue;
                        float qNorm = testTrs.qx * testTrs.qx + testTrs.qy * testTrs.qy +
                                      testTrs.qz * testTrs.qz + testTrs.qw * testTrs.qw;
                        if (!isfinite(qNorm) || qNorm < 0.80f || qNorm > 1.25f) continue;

                        uintptr_t foundPOff = 0;
                        for (uintptr_t pOff = 0x08; pOff <= 0x50; pOff += 8) {
                            if (pOff == tOff) continue;
                            uintptr_t pArr = 0;
                            if (!readMem(h + pOff, pArr) || untagPtr(pArr) < 0x10000000ULL) continue;
                            int32_t testP = -2;
                            if (readMem(pArr + static_cast<uintptr_t>(i) * 4, testP) &&
                                testP >= -1 && testP < 65536) {
                                foundPOff = pOff;
                                break;
                            }
                        }
                        if (foundPOff != 0) {
                            nativeTrans = candTrans;
                            hierarchy = h;
                            idx = i;
                            tArrOffUsed = tOff;
                            pArrOffUsed = foundPOff;
                            break;
                        }
                    }
                    if (nativeTrans) break;
                }
                if (nativeTrans) break;
            }
            if (nativeTrans) break;
        }
        if (nativeTrans) break;
    }
    if (!nativeTrans) return false;

    uintptr_t trsArr = 0, parentArr = 0;
    if (!readMem(hierarchy + tArrOffUsed, trsArr) || !readMem(hierarchy + pArrOffUsed, parentArr)) return false;

    TrsX trs{};
    if (!readMem(trsArr + static_cast<uintptr_t>(idx) * sizeof(TrsX), trs)) return false;
    float x = trs.px, y = trs.py, z = trs.pz;

    int32_t parent = -1;
    if (!readMem(parentArr + static_cast<uintptr_t>(idx) * 4, parent)) return false;
    for (int hop = 0; hop < 32 && parent >= 0 && parent < 65536; hop++) {
        TrsX p{};
        if (!readMem(trsArr + static_cast<uintptr_t>(parent) * sizeof(TrsX), p)) break;
        float sx = x * p.sx, sy = y * p.sy, sz = z * p.sz;
        float tx = 2.0f * (p.qy * sz - p.qz * sy);
        float ty = 2.0f * (p.qz * sx - p.qx * sz);
        float tz = 2.0f * (p.qx * sy - p.qy * sx);
        x = sx + p.qw * tx + (p.qy * tz - p.qz * ty) + p.px;
        y = sy + p.qw * ty + (p.qz * tx - p.qx * tz) + p.py;
        z = sz + p.qw * tz + (p.qx * ty - p.qy * tx) + p.pz;
        int32_t nextP = -1;
        if (!readMem(parentArr + static_cast<uintptr_t>(parent) * 4, nextP)) break;
        parent = nextP;
    }
    if (!isfinite(x) || !isfinite(y) || !isfinite(z)) return false;
    outX = x; outY = y; outZ = z;
    return true;
}

struct Mat4 { float m[16]; };

bool projectWorld(const Mat4& vp, float x, float y, float z, float& outNx, float& outNy) {
    float w = vp.m[3] * x + vp.m[7] * y + vp.m[11] * z + vp.m[15];
    if (w < 0.1f) return false;
    float cx = vp.m[0] * x + vp.m[4] * y + vp.m[8] * z + vp.m[12];
    float cy = vp.m[1] * x + vp.m[5] * y + vp.m[9] * z + vp.m[13];
    float ndcX = cx / w;
    float ndcY = cy / w;
    if (!isfinite(ndcX) || !isfinite(ndcY)) return false;
    outNx = (ndcX + 1.0f) * 0.5f;
    outNy = (1.0f - ndcY) * 0.5f;
    return true;
}

uintptr_t findViewProjOffset(uintptr_t nativeCam, float hx, float hy, float hz) {
    if (!nativeCam) return 0;
    for (uintptr_t off = 0x40; off <= 0x700; off += 4) {
        Mat4 mat{};
        if (!readMem(nativeCam + off, mat)) continue;
        if (fabsf(mat.m[3]) < 1e-4f && fabsf(mat.m[7]) < 1e-4f && fabsf(mat.m[11]) < 1e-4f) continue;
        float fx = 0, fy = 0, hxs = 0, hys = 0;
        if (!projectWorld(mat, hx, hy, hz, fx, fy) ||
            !projectWorld(mat, hx, hy + 1.8f, hz, hxs, hys)) continue;
        if (fx < 0.15f || fx > 0.85f || fy < 0.15f || fy > 0.85f) continue;
        if (hys >= fy - 0.005f || (fy - hys) > 0.45f || fabsf(hxs - fx) > 0.12f) continue;
        float x10 = 0, y10 = 0, z10x = 0, z10y = 0;
        if (!projectWorld(mat, hx + 5.0f, hy, hz, x10, y10) ||
            !projectWorld(mat, hx, hy, hz + 5.0f, z10x, z10y)) continue;
        float dx1 = x10 - fx, dy1 = y10 - fy;
        float dx2 = z10x - fx, dy2 = z10y - fy;
        float d1 = sqrtf(dx1 * dx1 + dy1 * dy1);
        float d2 = sqrtf(dx2 * dx2 + dy2 * dy2);
        if (d1 > 0.03f && d1 < 0.95f && d2 > 0.03f && d2 < 0.95f && fabsf(dx1 * dy2 - dy1 * dx2) > 0.002f) {
            return off;
        }
    }
    return 0;
}

void* modThread(void*) {
    uintptr_t lastPlayer = 0, lastWpn = 0, lastNativeCam = 0, vpOffset = 0, lastCraftData = 0;
    float baseCraftConst = 0.0f;
    bool logCraft = false;
    int32_t baseMinDmg = 0, baseMaxDmg = 0;
    uint32_t ticks = 0;

    while (true) {
        usleep(40000); // 25 Hz
        ticks++;
        if (!g_bridgeAuthorized.load()) continue;
        uintptr_t il2cppBase = findSelfModuleBase("libil2cpp.so");
        if (!il2cppBase || g_pipeFd[0] < 0) {
            if (ticks % 75 == 1 && g_sockFd >= 0) {
                sendLog("[SRPG] wait il2cpp=0x%lx pipe=%d",
                        static_cast<unsigned long>(il2cppBase), g_pipeFd[0]);
            }
            continue;
        }

        uintptr_t bc = readSingleton(il2cppBase, OFF_BATTLECTRL_SLOT);
        uintptr_t mc = readSingleton(il2cppBase, OFF_MONSTERSCTRL_SLOT);
        uintptr_t needs = readSingleton(il2cppBase, OFF_NEEDSCTRL_SLOT);
        g_dbgBc.store(bc); g_dbgMc.store(mc); g_dbgNeeds.store(needs);

        uintptr_t player = 0, cam = 0, wpn = 0, pcf = 0;
        if (needs && readMem(needs + OFF_NEEDS_PCF, pcf) && pcf) {
            readMem(pcf + OFF_PCF_LIVE_OBJ, player);
        }
        if (bc) {
            if (!player) readMem(bc + OFF_BC_PLAYER, player);
            if (!player) {
                uintptr_t pList = 0, pItems = 0;
                int32_t pCnt = 0;
                if (readMem(bc + OFF_BC_PLAYER_LIST, pList) && pList &&
                    readMem(pList + 0x10, pItems) && pItems &&
                    readMem(pList + 0x18, pCnt) && pCnt > 0) {
                    readMem(pItems + 0x20, player);
                }
            }
            readMem(bc + OFF_BC_CAMERA, cam);
            if (!cam) readMem(bc + OFF_BC_CAMERA_ALT, cam);
        }
        if (player) {
            if (!cam) readMem(player + OFF_PO_CAMERA, cam);
            readMem(player + OFF_PO_WEAPON_DATA, wpn);
        }
        g_dbgPlayer.store(player); g_dbgWpn.store(wpn);

        if ((player != lastPlayer && g_sockFd >= 0) || (ticks % 100 == 1 && g_sockFd >= 0)) {
            lastPlayer = player;
            sendLog("[SRPG] bc=0x%lx mc=0x%lx needs=0x%lx p=0x%lx wpn=0x%lx cam=0x%lx",
                    static_cast<unsigned long>(bc), static_cast<unsigned long>(mc),
                    static_cast<unsigned long>(needs), static_cast<unsigned long>(player),
                    static_cast<unsigned long>(wpn), static_cast<unsigned long>(cam));
        }

        if (wpn && wpn != lastWpn) {
            lastWpn = wpn;
            readMem(wpn + OFF_WPN_MIN_DMG, baseMinDmg);
            readMem(wpn + OFF_WPN_MAX_DMG, baseMaxDmg);
        }

        if (wpn && cfgBool("UNLI_DURABLE", true)) {
            int32_t zero = 0, sd = 0, dur = 0;
            if (readMem(wpn + OFF_WPN_SELF_DURAB_DMG, sd) && sd != 0) {
                writeMem(wpn + OFF_WPN_SELF_DURAB_DMG, zero);
            }
            if (readMem(wpn + OFF_WPN_DURABILITY, dur) && dur < 50) {
                int32_t full = 100;
                writeMem(wpn + OFF_WPN_DURABILITY, full);
            }
        }

        if (wpn && baseMaxDmg > 0) {
            float mult = cfgBool("ONE_HIT_KILL", false) ? 100.0f
                       : (cfgBool("MULTIDMG", true) ? cfgFloat("DAMAGE_MULT", 10.0f) : 1.0f);
            if (mult < 1.0f) mult = 1.0f;
            int32_t targetMin = static_cast<int32_t>(baseMinDmg * mult);
            int32_t targetMax = static_cast<int32_t>(baseMaxDmg * mult);
            int32_t curMax = 0;
            if (readMem(wpn + OFF_WPN_MAX_DMG, curMax) && curMax != targetMax) {
                writeMem(wpn + OFF_WPN_MIN_DMG, targetMin);
                writeMem(wpn + OFF_WPN_MAX_DMG, targetMax);
            }
        }

        // God Mode (Auto-Heal HP on PCFADMCMJKA)
        if (pcf && cfgBool("GOD_MODE", false)) {
            int32_t curHp = 0, maxHp = 0;
            if (readMem(pcf + OFF_PCF_CUR_HP, curHp) && readMem(pcf + OFF_PCF_MAX_HP, maxHp) &&
                maxHp > 0 && curHp < maxHp) {
                writeMem(pcf + OFF_PCF_CUR_HP, maxHp);
            }
        }

        // Fast Loot (Instant Chest / Loot opening)
        if (player && cfgBool("FAST_LOOT", false)) {
            uintptr_t chestCtrl = 0;
            if (readMem(player + OFF_PO_CHEST_CTRL, chestCtrl) && chestCtrl) {
                uint8_t opening = 0;
                if (readMem(chestCtrl + OFF_CHEST_OPENING, opening) && opening != 0) {
                    float instant = 0.05f;
                    writeMem(chestCtrl + OFF_CHEST_DURATION, instant);
                    writeMem(chestCtrl + OFF_CHEST_TIMER, instant);
                }
            }
        }

        // Fast Craft: reduce CraftSettingStorageData.WBCraftTimeConst by 85% (x0.15)
        uintptr_t sm = readSingleton(il2cppBase, OFF_STORAGEMGR_SLOT);
        if (sm) {
            uintptr_t ak = 0, craftData = 0;
            if (readMem(sm + 0x1A8, ak) && ak && readMem(ak + 0x18, craftData) && craftData) {
                if (craftData != lastCraftData) {
                    lastCraftData = craftData;
                    readMem(craftData + 0x14, baseCraftConst);
                }
                if (baseCraftConst > 0.001f) {
                    float targetConst = cfgBool("FAST_CRAFT", true) ? (baseCraftConst * 0.15f) : baseCraftConst;
                    float curConst = 0.0f;
                    if (readMem(craftData + 0x14, curConst) && fabsf(curConst - targetConst) > 0.001f) {
                        writeMem(craftData + 0x14, targetConst);
                        if (!logCraft && cfgBool("FAST_CRAFT", true)) {
                            logCraft = true;
                            sendLog("[SRPG] FAST_CRAFT: AKTIF (%.2f -> %.2f)", baseCraftConst, targetConst);
                        }
                    }
                }
            }
        }

        // Fast Move (PlayerController -> JKLCKLANFAG.HGECPLPNHDK)
        if (player && cfgBool("FAST_MOVE", false)) {
            uintptr_t pc = 0, mh = 0;
            if (readMem(player + OFF_PO_PLAYER_CTRL, pc) && pc &&
                readMem(pc + OFF_PC_MOVE_HELPER, mh) && mh) {
                float curSpd = 0.0f;
                if (readMem(mh + OFF_MH_SPEED, curSpd) && curSpd > 0.1f && curSpd < 12.0f) {
                    float fastSpd = 12.0f;
                    writeMem(mh + OFF_MH_SPEED, fastSpd);
                }
            }
        }

        if (wpn && cfgBool("CRIT_BOOST", true)) {
            float curCrit = 0.0f, curPow = 0.0f;
            if (readMem(wpn + OFF_WPN_CRIT_CHANCE, curCrit) && curCrit < 0.99f) {
                float fullCrit = 1.0f;
                writeMem(wpn + OFF_WPN_CRIT_CHANCE, fullCrit);
            }
            if (readMem(wpn + OFF_WPN_CRIT_POWER, curPow) && curPow < 4.9f) {
                float highPow = 5.0f;
                writeMem(wpn + OFF_WPN_CRIT_POWER, highPow);
            }
        }
        if (wpn && cfgBool("ATTACK_RANGE", true)) {
            float tr = 0.0f, longRange = 8.0f;
            if (readMem(wpn + OFF_WPN_TARGET_RANGE, tr) && tr < 7.5f) {
                writeMem(wpn + OFF_WPN_TARGET_RANGE, longRange);
            }
        }

        if (player) {
            uintptr_t atk = 0;
            if (readMem(player + OFF_LO_ATTACK_DATA, atk) && atk) {
                g_dbgAtk.store(atk);
                float targetMod = cfgBool("ONE_HIT_KILL", false) ? 5000.0f
                                : (cfgBool("MULTIDMG", true) ? (cfgFloat("DAMAGE_MULT", 10.0f) * 50.0f) : 0.0f);
                float curMod = 0.0f;
                if (readMem(atk + OFF_ATK_DMG_ADD_MOD, curMod) && fabsf(curMod - targetMod) > 0.5f) {
                    writeMem(atk + OFF_ATK_DMG_ADD_MOD, targetMod);
                }
                if (cfgBool("FAST_ATTACK", true)) {
                    float t = 0.0f, tl = 0.0f, si = 0.0f;
                    float fastT = 0.15f, fastSi = 0.05f;
                    if (readMem(atk + OFF_ATK_TIME, t) && t > 0.16f) writeMem(atk + OFF_ATK_TIME, fastT);
                    if (readMem(atk + OFF_ATK_TIME_LOOP, tl) && tl > 0.16f) writeMem(atk + OFF_ATK_TIME_LOOP, fastT);
                    if (readMem(atk + OFF_ATK_SERIES_INTERVAL, si) && si > 0.06f) writeMem(atk + OFF_ATK_SERIES_INTERVAL, fastSi);
                }
                if (cfgBool("ATTACK_RANGE", true)) {
                    float ed = 0.0f, dd = 0.0f, longDist = 8.0f;
                    if (readMem(atk + OFF_ATK_EST_DIST, ed) && ed < 7.5f) writeMem(atk + OFF_ATK_EST_DIST, longDist);
                    if (readMem(atk + OFF_ATK_DASH_DIST, dd) && dd > 0.1f && dd < 7.5f) writeMem(atk + OFF_ATK_DASH_DIST, longDist);
                }
                if (cfgBool("NO_ATK_HUNGER", true)) {
                    float sat = 0.0f, zeroF = 0.0f;
                    if (readMem(atk + OFF_ATK_SATIETY_RED, sat) && sat > 0.001f) writeMem(atk + OFF_ATK_SATIETY_RED, zeroF);
                }
            }
        }

        // ESP (try all candidate cameras: MainCameraController.OANLNHMCDDF, bc+0x48, bc+0x60, player+0x1F0)
        if (!cfgBool("ESP_OVERLAY", true) || !mc || !player) {
            sendBridgeLine("ESP:[]");
            continue;
        }
        float px = 0, py = 0, pz = 0;
        if (!readMonoBehaviourPos(player, px, py, pz)) {
            sendBridgeLine("ESP:[]");
            continue;
        }

        uintptr_t camCands[4] = {0, 0, 0, 0};
        if (bc) {
            uintptr_t mcc = 0;
            if (readMem(bc + OFF_BC_MAIN_CAM_CTRL, mcc) && mcc) {
                readMem(mcc + OFF_MCC_CAMERA, camCands[0]);
            }
            readMem(bc + OFF_BC_CAMERA, camCands[1]);
            readMem(bc + OFF_BC_CAMERA_ALT, camCands[2]);
        }
        readMem(player + OFF_PO_CAMERA, camCands[3]);

        uintptr_t activeNativeCam = 0;
        if (lastNativeCam != 0 && vpOffset != 0) {
            bool stillValid = false;
            for (uintptr_t c : camCands) {
                uintptr_t nc = 0;
                if (c && readMem(c + 0x10, nc) && nc == lastNativeCam) {
                    stillValid = true;
                    break;
                }
            }
            if (stillValid) activeNativeCam = lastNativeCam;
            else { lastNativeCam = 0; vpOffset = 0; }
        }
        if (activeNativeCam == 0) {
            for (uintptr_t c : camCands) {
                if (!c) continue;
                uintptr_t nc = 0;
                if (!readMem(c + 0x10, nc) || untagPtr(nc) < 0x10000000ULL) continue;
                uintptr_t off = findViewProjOffset(nc, px, py, pz);
                if (off != 0) {
                    lastNativeCam = nc;
                    vpOffset = off;
                    activeNativeCam = nc;
                    sendLog("[LibToolBridge] VP locked cam=0x%lx vp=0x%lx",
                            static_cast<unsigned long>(nc), static_cast<unsigned long>(vpOffset));
                    break;
                }
            }
        }
        if (activeNativeCam == 0 || vpOffset == 0) {
            sendBridgeLine("ESP:[]");
            continue;
        }
        Mat4 vp{};
        if (!readMem(activeNativeCam + vpOffset, vp)) {
            sendBridgeLine("ESP:[]");
            continue;
        }
        uintptr_t listPtr = 0, items = 0;
        int32_t count = 0;
        if (!readMem(mc + OFF_MC_LIST, listPtr) || !listPtr ||
            !readMem(listPtr + 0x10, items) || !items ||
            !readMem(listPtr + 0x18, count) || count <= 0 || count > 256) {
            sendBridgeLine("ESP:[]");
            continue;
        }
        float maxDist = cfgFloat("ESP_MAX_DISTANCE", 100.0f);
        std::string out = "ESP:[";
        bool first = true;
        char item[192];
        for (int32_t i = 0; i < count; i++) {
            uintptr_t mon = 0;
            if (!readMem(items + 0x20 + static_cast<uintptr_t>(i) * 8, mon) || !mon || mon == player) continue;
            float mx = 0, my = 0, mz = 0;
            if (!readMonoBehaviourPos(mon, mx, my, mz)) continue;
            float dist = sqrtf((mx - px) * (mx - px) + (my - py) * (my - py) + (mz - pz) * (mz - pz));
            if (dist > maxDist) continue;
            float fx = 0, fy = 0, hx = 0, hy = 0;
            if (!projectWorld(vp, mx, my, mz, fx, fy)) continue;
            if (!projectWorld(vp, mx, my + 1.8f, mz, hx, hy)) continue;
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
    return nullptr;
}
} // namespace srpg

// ---------------- CRGame / Rumble Stars (com.moco.crgame) ----------------
namespace crgame {
constexpr int64_t FP_ONE = 4294967296LL; // 1LL << 32
constexpr uintptr_t OFF_GAMEMAIN_TYPEINFO    = 0x6E83A50;
constexpr uintptr_t OFF_IL2CPP_STATIC_FIELDS = 0xB8;

bool readEntityClassName(uintptr_t obj, char* out, size_t outSize) {
    if (!obj || !out || outSize == 0) return false;
    uintptr_t klass = 0, namePtr = 0;
    if (!readMem(obj, klass) || !klass) return false;
    if (!readMem(klass + 0x10, namePtr) || !namePtr) return false;
    char buf[32]{};
    if (!readMem(namePtr, buf)) return false;
    buf[31] = '\0';
    snprintf(out, outSize, "%s", buf);
    return true;
}

bool setBoundedFp(uintptr_t bc, int64_t val, bool setMinZero = false) {
    if (!bc) return false;
    int64_t curCached = 0;
    if (!readMem(bc + 0x48, curCached)) return false;
    if (curCached == val) return false;
    if (setMinZero) {
        int64_t zero = 0;
        writeMem(bc + 0x10, zero);
    }
    writeMem(bc + 0x20, val);
    writeMem(bc + 0x48, val);
    uint8_t dirty = 0;
    writeMem(bc + 0x50, dirty);
    return true;
}

int applyPlayerAttributes(uintptr_t attrComp, bool autoShoot, bool unliStam, bool unliSprint) {
    uintptr_t dict = 0, entries = 0;
    int32_t count = 0;
    if (!readMem(attrComp + 0x28, dict) || !dict) return 0;
    if (!readMem(dict + 0x18, entries) || !entries) return 0;
    if (!readMem(dict + 0x20, count) || count <= 0 || count > 256) return 0;

    int modified = 0;
    for (int32_t i = 0; i < count; i++) {
        uintptr_t e = entries + 0x20 + static_cast<uintptr_t>(i) * 24;
        int32_t hash = -1, key = 0;
        uintptr_t bc = 0;
        if (!readMem(e + 0x00, hash) || hash < 0) continue;
        if (!readMem(e + 0x08, key)) continue;
        if (!readMem(e + 0x10, bc) || !bc) continue;

        if (unliStam) {
            if (key == 6002) {
                int64_t maxVal = 0;
                if (!readMem(bc + 0x18, maxVal) || maxVal <= 0) maxVal = 100LL * FP_ONE;
                if (setBoundedFp(bc, maxVal)) modified++;
            } else if (key == 3044) {
                if (setBoundedFp(bc, 100LL * FP_ONE)) modified++;
            }
        }
        if (unliSprint) {
            if (key == 6001) {
                int64_t maxVal = 0;
                if (!readMem(bc + 0x18, maxVal) || maxVal <= 0) maxVal = 100LL * FP_ONE;
                if (setBoundedFp(bc, maxVal)) modified++;
            } else if (key == 3034 || key == 3035 || key == 3036 ||
                       key == 3037 || key == 3038 || key == 3039) {
                if (setBoundedFp(bc, 100LL * FP_ONE)) modified++;
            } else if (key == 3024 || key == 3030) {
                if (setBoundedFp(bc, 12LL * FP_ONE)) modified++;
            }
        }
        if (autoShoot) {
            if (key == 2005 || key == 2007 || key == 2013) {
                if (setBoundedFp(bc, 100LL * FP_ONE)) modified++;
            } else if (key == 3005 || key == 3007 || key == 3012 || key == 3009) {
                if (setBoundedFp(bc, 0, true)) modified++;
            } else if (key == 3006 || key == 3008) {
                if (setBoundedFp(bc, 2LL * FP_ONE)) modified++;
            }
        }
    }
    return modified;
}

void* modThread(void*) {
    bool loggedRoot = false;
    bool loggedMatch = false;
    uint32_t ticks = 0;

    while (true) {
        usleep(33000); // ~30 Hz
        ticks++;
        if (!g_bridgeAuthorized.load()) continue;
        uintptr_t il2cppBase = findSelfModuleBase("libil2cpp.so");
        if (!il2cppBase || g_pipeFd[0] < 0) continue;

        uintptr_t gmTypeInfo = 0, gmStatic = 0, master = 0;
        readMem(il2cppBase + OFF_GAMEMAIN_TYPEINFO, gmTypeInfo);
        if (gmTypeInfo) readMem(gmTypeInfo + OFF_IL2CPP_STATIC_FIELDS, gmStatic);
        if (gmStatic) readMem(gmStatic + 0x00, master);

        if (!gmTypeInfo || !gmStatic || !master) {
            if (ticks % 120 == 1 && g_sockFd >= 0) {
                sendLog("[CRGame] wait ti=0x%lx st=0x%lx m=0x%lx",
                        static_cast<unsigned long>(gmTypeInfo),
                        static_cast<unsigned long>(gmStatic),
                        static_cast<unsigned long>(master));
            }
            continue;
        }
        if (!loggedRoot && g_sockFd >= 0) {
            loggedRoot = true;
            sendLog("[CRGame] GameMain + Master active (non-root bridge)");
        }

        uintptr_t currentGame = 0, logicWorld = 0, viewWorld = 0;
        if (!readMem(master + 0x38, currentGame) || !currentGame) {
            loggedMatch = false;
            continue;
        }
        if (!readMem(currentGame + 0x10, logicWorld) || !logicWorld) continue;
        if (!readMem(currentGame + 0x18, viewWorld) || !viewWorld) continue;

        uintptr_t inputSys = 0, entitySys = 0;
        if (!readMem(viewWorld + 0x48, inputSys) || !inputSys) continue;
        if (!readMem(logicWorld + 0x40, entitySys) || !entitySys) continue;

        uint32_t localEntityId = 0;
        if (!readMem(inputSys + 0x24, localEntityId) || localEntityId == 0) continue;

        uintptr_t entitiesList = 0, items = 0;
        int32_t size = 0;
        if (!readMem(entitySys + 0x30, entitiesList) || !entitiesList) continue;
        if (!readMem(entitiesList + 0x10, items) || !items) continue;
        if (!readMem(entitiesList + 0x18, size) || size <= 0 || size > 256) continue;

        bool autoShoot = cfgBool("AUTO_SHOOT_GOAL", true);
        bool unliStam = cfgBool("UNLI_STAMINA_SKILL", true);
        bool unliSprint = cfgBool("UNLI_SPRINT", true);

        for (int32_t i = 0; i < size; i++) {
            uintptr_t ent = 0;
            if (!readMem(items + 0x20 + static_cast<uintptr_t>(i) * 8, ent) || !ent) continue;
            uint32_t entId = 0;
            if (!readMem(ent + 0x28, entId) || entId != localEntityId) continue;

            uintptr_t compList = 0, cItems = 0;
            int32_t cSize = 0;
            if (!readMem(ent + 0x18, compList) || !compList) break;
            if (!readMem(compList + 0x10, cItems) || !cItems) break;
            if (!readMem(compList + 0x18, cSize) || cSize <= 0 || cSize > 128) break;

            for (int32_t c = 0; c < cSize; c++) {
                uintptr_t comp = 0;
                if (!readMem(cItems + 0x20 + static_cast<uintptr_t>(c) * 8, comp) || !comp) continue;
                char cname[32]{};
                if (readEntityClassName(comp, cname, sizeof(cname)) && strcmp(cname, "PlayerAttributeComponent") == 0) {
                    int modCount = applyPlayerAttributes(comp, autoShoot, unliStam, unliSprint);
                    if (!loggedMatch && modCount > 0 && g_sockFd >= 0) {
                        loggedMatch = true;
                        sendLog("[CRGame] Player#%u active (%d attrs)", localEntityId, modCount);
                    }
                    break;
                }
            }
            break;
        }
    }
    return nullptr;
}
} // namespace crgame

// ---------------- Minimal IL2CPP C-API (for unstripped games) ----------------
struct Il2CppDomain;
struct Il2CppAssembly;
struct Il2CppImage;
struct Il2CppClass;
struct FieldInfo;
struct MethodInfo { uintptr_t methodPointer; };

struct Il2CppApi {
    void* handle = nullptr;
    Il2CppDomain* (*domain_get)() = nullptr;
    const Il2CppAssembly** (*domain_get_assemblies)(const Il2CppDomain*, size_t*) = nullptr;
    const Il2CppImage* (*assembly_get_image)(const Il2CppAssembly*) = nullptr;
    const char* (*image_get_name)(const Il2CppImage*) = nullptr;
    size_t (*image_get_class_count)(const Il2CppImage*) = nullptr;
    const Il2CppClass* (*image_get_class)(const Il2CppImage*, size_t) = nullptr;
    const char* (*class_get_name)(const Il2CppClass*) = nullptr;
    const char* (*class_get_namespace)(const Il2CppClass*) = nullptr;
    FieldInfo* (*class_get_fields)(const Il2CppClass*, void**) = nullptr;
    const char* (*field_get_name)(FieldInfo*) = nullptr;
    size_t (*field_get_offset)(FieldInfo*) = nullptr;
    const MethodInfo* (*class_get_methods)(const Il2CppClass*, void**) = nullptr;
    const char* (*method_get_name)(const MethodInfo*) = nullptr;

    bool resolve() {
        if (domain_get && domain_get_assemblies && assembly_get_image &&
            image_get_class_count && image_get_class && class_get_name) {
            return true;
        }
        handle = dlopen("libil2cpp.so", RTLD_NOLOAD | RTLD_LAZY);
        if (!handle) return false;
        domain_get = reinterpret_cast<decltype(domain_get)>(dlsym(handle, "il2cpp_domain_get"));
        domain_get_assemblies = reinterpret_cast<decltype(domain_get_assemblies)>(dlsym(handle, "il2cpp_domain_get_assemblies"));
        assembly_get_image = reinterpret_cast<decltype(assembly_get_image)>(dlsym(handle, "il2cpp_assembly_get_image"));
        image_get_name = reinterpret_cast<decltype(image_get_name)>(dlsym(handle, "il2cpp_image_get_name"));
        image_get_class_count = reinterpret_cast<decltype(image_get_class_count)>(dlsym(handle, "il2cpp_image_get_class_count"));
        image_get_class = reinterpret_cast<decltype(image_get_class)>(dlsym(handle, "il2cpp_image_get_class"));
        class_get_name = reinterpret_cast<decltype(class_get_name)>(dlsym(handle, "il2cpp_class_get_name"));
        class_get_namespace = reinterpret_cast<decltype(class_get_namespace)>(dlsym(handle, "il2cpp_class_get_namespace"));
        class_get_fields = reinterpret_cast<decltype(class_get_fields)>(dlsym(handle, "il2cpp_class_get_fields"));
        field_get_name = reinterpret_cast<decltype(field_get_name)>(dlsym(handle, "il2cpp_field_get_name"));
        field_get_offset = reinterpret_cast<decltype(field_get_offset)>(dlsym(handle, "il2cpp_field_get_offset"));
        class_get_methods = reinterpret_cast<decltype(class_get_methods)>(dlsym(handle, "il2cpp_class_get_methods"));
        method_get_name = reinterpret_cast<decltype(method_get_name)>(dlsym(handle, "il2cpp_method_get_name"));
        return domain_get && domain_get_assemblies && assembly_get_image &&
               image_get_class_count && image_get_class && class_get_name;
    }
};

Il2CppApi g_il2cpp;

void dumpIl2cppSafe(const std::string& pkg, uintptr_t il2cppBase) {
    if (!il2cppBase || !g_il2cpp.resolve()) {
        sendLog("[LibToolBridge] Gagal resolve API il2cpp_* (stripped/obfuscated)");
        return;
    }
    Il2CppDomain* domain = g_il2cpp.domain_get();
    if (!domain) {
        sendLog("[LibToolBridge] il2cpp_domain_get() == null");
        return;
    }
    std::string outPath = "/storage/emulated/0/Download/" + pkg + "_libtool_dump.cs";
    FILE* fp = fopen(outPath.c_str(), "w");
    if (!fp) {
        outPath = "/data/user/0/" + pkg + "/files/" + pkg + "_libtool_dump.cs";
        fp = fopen(outPath.c_str(), "w");
    }
    if (!fp) {
        sendLog("[LibToolBridge] Gagal buka file output dump (errno=%d)", errno);
        return;
    }
    size_t asmCount = 0;
    const Il2CppAssembly** asms = g_il2cpp.domain_get_assemblies(domain, &asmCount);
    if (!asms || asmCount == 0) {
        fclose(fp);
        sendLog("[LibToolBridge] asmCount=0");
        return;
    }
    size_t totalClasses = 0;
    fprintf(fp, "// LibToolBridge Safe Dump | pkg=%s | il2cpp=0x%lx | assemblies=%zu\n\n",
            pkg.c_str(), static_cast<unsigned long>(il2cppBase), asmCount);
    for (size_t i = 0; i < asmCount; i++) {
        const Il2CppImage* img = g_il2cpp.assembly_get_image(asms[i]);
        if (!img) continue;
        const char* imgName = g_il2cpp.image_get_name ? g_il2cpp.image_get_name(img) : "unknown";
        size_t clsCount = g_il2cpp.image_get_class_count(img);
        fprintf(fp, "// Image: %s (%zu classes)\n", imgName ? imgName : "unknown", clsCount);
        for (size_t c = 0; c < clsCount; c++) {
            const Il2CppClass* klass = g_il2cpp.image_get_class(img, c);
            if (!klass) continue;
            const char* ns = g_il2cpp.class_get_namespace ? g_il2cpp.class_get_namespace(klass) : "";
            const char* name = g_il2cpp.class_get_name(klass);
            fprintf(fp, "namespace %s { class %s {\n", ns ? ns : "", name ? name : "?");
            totalClasses++;
            if (g_il2cpp.class_get_fields && g_il2cpp.field_get_name && g_il2cpp.field_get_offset) {
                void* fIter = nullptr;
                FieldInfo* f = nullptr;
                while ((f = g_il2cpp.class_get_fields(klass, &fIter)) != nullptr) {
                    fprintf(fp, "  // field: %s +0x%zx\n", g_il2cpp.field_get_name(f), g_il2cpp.field_get_offset(f));
                }
            }
            if (g_il2cpp.class_get_methods && g_il2cpp.method_get_name) {
                void* mIter = nullptr;
                const MethodInfo* m = nullptr;
                while ((m = g_il2cpp.class_get_methods(klass, &mIter)) != nullptr) {
                    uintptr_t rva = (m->methodPointer > il2cppBase) ? (m->methodPointer - il2cppBase) : 0;
                    fprintf(fp, "  // method: %s RVA=0x%lx\n", g_il2cpp.method_get_name(m), static_cast<unsigned long>(rva));
                }
            }
            fprintf(fp, "} }\n\n");
        }
    }
    fclose(fp);
    sendLog("[LibToolBridge] Dump selesai! %zu classes -> %s", totalClasses, outPath.c_str());
}

void handleIncomingCommand(const std::string& cmd, const std::string& pkg, uintptr_t il2cppBase) {
    if (cmd.rfind("CMD:SET:", 0) == 0) {
        std::string kv = cmd.substr(8);
        size_t eq = kv.find('=');
        if (eq != std::string::npos) {
            std::lock_guard<std::mutex> lk(g_cfgMutex);
            g_cfg[kv.substr(0, eq)] = kv.substr(eq + 1);
            g_bridgeAuthorized.store(true);
        }
    } else if (cmd.rfind("CMD:BATCH:", 0) == 0) {
        std::string rest = cmd.substr(10);
        size_t pos = 0;
        std::lock_guard<std::mutex> lk(g_cfgMutex);
        while (pos < rest.size()) {
            size_t semi = rest.find(';', pos);
            std::string tok = (semi == std::string::npos) ? rest.substr(pos) : rest.substr(pos, semi - pos);
            size_t eq = tok.find('=');
            if (eq != std::string::npos) g_cfg[tok.substr(0, eq)] = tok.substr(eq + 1);
            if (semi == std::string::npos) break;
            pos = semi + 1;
        }
        g_bridgeAuthorized.store(true);
    } else if (cmd == "CMD:STATUS") {
        bool apiOk = (il2cppBase != 0) && g_il2cpp.resolve();
        sendLog("[LibToolBridge] pid=%d pkg=%s il2cpp=0x%lx api=%s pipe=%d",
                static_cast<int>(getpid()), pkg.c_str(),
                static_cast<unsigned long>(il2cppBase), apiOk ? "READY" : "STRIPPED",
                g_pipeFd[0]);
        sendLog("[SRPG] bc=0x%lx mc=0x%lx needs=0x%lx p=0x%lx wpn=0x%lx atk=0x%lx",
                static_cast<unsigned long>(g_dbgBc.load()),
                static_cast<unsigned long>(g_dbgMc.load()),
                static_cast<unsigned long>(g_dbgNeeds.load()),
                static_cast<unsigned long>(g_dbgPlayer.load()),
                static_cast<unsigned long>(g_dbgWpn.load()),
                static_cast<unsigned long>(g_dbgAtk.load()));
    } else if (cmd == "CMD:DUMP_IL2CPP") {
        dumpIl2cppSafe(pkg, il2cppBase);
    }
}

int connectBridge() {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    struct timeval tv{};
    tv.tv_sec = 0;
    tv.tv_usec = 200000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(BRIDGE_PORT);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

void* bridgeThread(void*) {
    sleep(2);

    std::string pkg = getSelfPackage();
    if (pkg.rfind("com.google.android.gms", 0) == 0 ||
        pkg.rfind("com.android.vending", 0) == 0 ||
        pkg.rfind("com.sherrytse.parallel", 0) == 0) {
        return nullptr;
    }

    pipe(g_pipeFd);

    uintptr_t lastIl2cpp = 0;
    std::string rxBuf;

    while (true) {
        uintptr_t il2cppBase = findSelfModuleBase("libil2cpp.so");
        if (il2cppBase == 0) {
            usleep(500000);
            continue;
        }

        if (pkg.rfind("com.action.survival.craft.rpg", 0) == 0 && !g_modStarted.exchange(true)) {
            pthread_t mt{};
            pthread_create(&mt, nullptr, srpg::modThread, nullptr);
            pthread_detach(mt);
        } else if (pkg.rfind("com.moco.crgame", 0) == 0 && !g_modStarted.exchange(true)) {
            pthread_t mt{};
            pthread_create(&mt, nullptr, crgame::modThread, nullptr);
            pthread_detach(mt);
        }

        {
            std::lock_guard<std::mutex> lk(g_sockMutex);
            if (g_sockFd < 0) {
                g_sockFd = connectBridge();
                if (g_sockFd >= 0) {
                    char hex[32];
                    snprintf(hex, sizeof(hex), "%lx", static_cast<unsigned long>(il2cppBase));
                    std::string hello = "LOG:[LibToolBridge] Connected! pid=" +
                                        std::to_string(getpid()) + " pkg=" + pkg +
                                        " il2cpp=0x" + hex + "\n";
                    send(g_sockFd, hello.data(), hello.size(), MSG_NOSIGNAL);
                    lastIl2cpp = il2cppBase;
                    rxBuf.clear();
                }
            }
        }

        if (il2cppBase != 0 && il2cppBase != lastIl2cpp) {
            lastIl2cpp = il2cppBase;
            sendLog("[LibToolBridge] libil2cpp.so base=0x%lx", static_cast<unsigned long>(il2cppBase));
        }

        int curFd = -1;
        {
            std::lock_guard<std::mutex> lk(g_sockMutex);
            curFd = g_sockFd;
        }

        if (curFd >= 0) {
            char tmp[512];
            ssize_t n = recv(curFd, tmp, sizeof(tmp), 0);
            if (n > 0) {
                rxBuf.append(tmp, static_cast<size_t>(n));
                size_t pos = 0;
                while ((pos = rxBuf.find('\n')) != std::string::npos) {
                    std::string line = rxBuf.substr(0, pos);
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    rxBuf.erase(0, pos + 1);
                    if (!line.empty()) handleIncomingCommand(line, pkg, il2cppBase);
                }
            } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                g_bridgeAuthorized.store(false);
                std::lock_guard<std::mutex> lk(g_sockMutex);
                if (g_sockFd == curFd) {
                    close(g_sockFd);
                    g_sockFd = -1;
                }
            }
        } else {
            usleep(1000000);
        }
    }
    return nullptr;
}

void ensureStarted() {
    if (!g_started.exchange(true)) {
        pthread_t tid;
        pthread_create(&tid, nullptr, bridgeThread, nullptr);
        pthread_detach(tid);
    }
}

} // namespace

__attribute__((constructor))
static void libtool_ctor() {
    ensureStarted();
}

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM*, void*) {
    ensureStarted();
    return JNI_VERSION_1_6;
}
