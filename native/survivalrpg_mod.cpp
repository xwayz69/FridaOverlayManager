#include <arpa/inet.h>
#include <fcntl.h>
#include <math.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

constexpr int BRIDGE_PORT = 27055;

// com.action.survival.craft.rpg ARM64 offsets (from com.action.survival.craft.rpg_dump)
constexpr uintptr_t OFF_BATTLECTRL_SLOT      = 0x4726908; // BattleController_TypeInfo
constexpr uintptr_t OFF_NEEDSCTRL_SLOT       = 0x4728560; // MyPlayerBodyNeedsController_TypeInfo
constexpr uintptr_t OFF_MONSTERSCTRL_SLOT    = 0x4744090; // MonstersController_TypeInfo
constexpr uintptr_t OFF_STORAGEMGR_SLOT      = 0x47246E0; // StorageManager_TypeInfo
constexpr uintptr_t OFF_IL2CPP_STATIC        = 0xB8;

// MyPlayerBodyNeedsController & PCFADMCMJKA fields
constexpr uintptr_t OFF_NEEDS_LPP            = 0x20;
constexpr uintptr_t OFF_NEEDS_PCF            = 0x28;
constexpr uintptr_t OFF_PCF_LIVE_OBJ         = 0x50;
constexpr uintptr_t OFF_PCF_CUR_HP           = 0x64;
constexpr uintptr_t OFF_PCF_MAX_HP           = 0x68;

// LPPKFANHGBI & ACFDLCAIIFF (Hunger / Thirst ObscuredFloat)
constexpr uintptr_t OFF_LPP_HUNGER           = 0x68;
constexpr uintptr_t OFF_LPP_THIRST           = 0x70;
constexpr uintptr_t OFF_ACF_OBSCURED         = 0x28; // ObscuredFloat: key@0x0, hidden@0x4, fake@0x10, fakeActive@0x14

// BattleController fields
constexpr uintptr_t OFF_BC_CAMERA            = 0x48;
constexpr uintptr_t OFF_BC_MAIN_CAM_CTRL     = 0x50;
constexpr uintptr_t OFF_MCC_CAMERA           = 0x28;
constexpr uintptr_t OFF_BC_CAMERA_ALT        = 0x60;
constexpr uintptr_t OFF_BC_PLAYER_LIST       = 0x88;
constexpr uintptr_t OFF_BC_PLAYER            = 0x90;

// MonstersController fields
constexpr uintptr_t OFF_MC_LIST              = 0x20; // List<MonsterObject>

// BattleObject / LiveObject / PlayerObject fields
constexpr uintptr_t OFF_BO_NET_X             = 0x24;
constexpr uintptr_t OFF_BO_NET_Y             = 0x28;
constexpr uintptr_t OFF_LO_ATTACK_DATA       = 0x100; // AttackStorageData
constexpr uintptr_t OFF_PO_CAMERA            = 0x1F0; // Camera
constexpr uintptr_t OFF_PO_PLAYER_CTRL       = 0x208; // PlayerController
constexpr uintptr_t OFF_PO_CHEST_CTRL        = 0x220; // PlayerChestController
constexpr uintptr_t OFF_PO_WEAPON_DATA       = 0x2F0; // WeaponStorageData

constexpr uintptr_t OFF_PC_MOVE_HELPER       = 0x38;  // JKLCKLANFAG
constexpr uintptr_t OFF_MH_SPEED             = 0x20;  // float HGECPLPNHDK

constexpr uintptr_t OFF_CHEST_OPENING        = 0x28;
constexpr uintptr_t OFF_CHEST_TIMER          = 0x40;
constexpr uintptr_t OFF_CHEST_DURATION       = 0x44;

// WeaponStorageData fields
constexpr uintptr_t OFF_WPN_MIN_DMG          = 0x58;
constexpr uintptr_t OFF_WPN_MAX_DMG          = 0x5C;
constexpr uintptr_t OFF_WPN_DURABILITY       = 0x68;
constexpr uintptr_t OFF_WPN_SELF_DURAB_DMG   = 0x6C;
constexpr uintptr_t OFF_WPN_CRIT_CHANCE      = 0xA8;
constexpr uintptr_t OFF_WPN_CRIT_POWER       = 0xAC;
constexpr uintptr_t OFF_WPN_TARGET_RANGE     = 0xC0;

// AttackStorageData fields
constexpr uintptr_t OFF_ATK_TIME             = 0x28;
constexpr uintptr_t OFF_ATK_EST_DIST         = 0x2C;
constexpr uintptr_t OFF_ATK_DMG_ADD_MOD      = 0x34;
constexpr uintptr_t OFF_ATK_TIME_LOOP        = 0x50;
constexpr uintptr_t OFF_ATK_DASH_DIST        = 0x90;
constexpr uintptr_t OFF_ATK_SATIETY_RED      = 0xDC;
constexpr uintptr_t OFF_ATK_SERIES_INTERVAL  = 0xE4;

int g_pid = 0;
int g_memFd = -1;

inline uintptr_t untagPtr(uintptr_t addr) {
    return addr & 0x00FFFFFFFFFFFFFFULL;
}

template <typename T>
bool readMem(uintptr_t addr, T& out) {
    uintptr_t clean = untagPtr(addr);
    if (g_memFd < 0 || clean < 0x10000000ULL || clean > 0x0000800000000000ULL) return false;
    return pread64(g_memFd, &out, sizeof(T), static_cast<off64_t>(clean)) == sizeof(T);
}

template <typename T>
bool writeMem(uintptr_t addr, const T& val) {
    uintptr_t clean = untagPtr(addr);
    if (g_memFd < 0 || clean < 0x10000000ULL || clean > 0x0000800000000000ULL) return false;
    return pwrite64(g_memFd, &val, sizeof(T), static_cast<off64_t>(clean)) == sizeof(T);
}

uintptr_t findLibIl2cppBase(int pid) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/maps", pid);
    FILE* fp = fopen(path, "r");
    if (!fp) return 0;
    char line[512];
    uintptr_t lastZeroBase = 0;
    uintptr_t firstBase = 0;
    while (fgets(line, sizeof(line), fp)) {
        if (!strstr(line, "libil2cpp.so")) continue;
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

uintptr_t readSingleton(uintptr_t il2cppBase, uintptr_t slotRva, uintptr_t* outKlass = nullptr, uintptr_t* outSf = nullptr) {
    uintptr_t slotPtr = 0;
    if (!readMem(il2cppBase + slotRva, slotPtr) || !slotPtr) return 0;
    uintptr_t klass = 0;
    if (!readMem(slotPtr, klass) || untagPtr(klass) < 0x10000000ULL) return 0;
    if (outKlass) *outKlass = klass;
    uintptr_t sf = 0;
    if (!readMem(klass + OFF_IL2CPP_STATIC, sf) || untagPtr(sf) < 0x10000000ULL) return 0;
    if (outSf) *outSf = sf;
    uintptr_t inst = 0;
    readMem(sf, inst);
    return inst;
}

std::mutex g_cfgMutex;
std::unordered_map<std::string, std::string> g_cfg = {
    {"ESP_OVERLAY", "true"},
    {"ESP_MAX_DISTANCE", "100.0"},
    {"MULTIDMG", "true"},
    {"DAMAGE_MULT", "10.0"},
    {"FAST_ATTACK", "true"},
    {"ATTACK_RANGE", "true"},
    {"NO_ATK_HUNGER", "true"},
    {"CRIT_BOOST", "true"},
    {"UNLI_DURABLE", "true"},
    {"GOD_MODE", "false"},
    {"FAST_LOOT", "false"},
    {"ONE_HIT_KILL", "false"},
    {"FAST_MOVE", "false"},
    {"FAST_CRAFT", "true"},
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
            std::lock_guard<std::mutex> lk(g_cfgMutex);
            g_cfg[rest.substr(0, eq)] = rest.substr(eq + 1);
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
    } else if (line == "CMD:STOP") {
        _exit(0);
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
                sendBridgeLine("LOG:[ExtReader] Connected (Survival RPG no-inject)");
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

struct Vec3 { float x, y, z; };
struct Vec4 { float x, y, z, w; };
struct TrsX {
    float px, py, pz, pw;
    float qx, qy, qz, qw;
    float sx, sy, sz, sw;
};

bool readMonoBehaviourPos(uintptr_t monoObj, float& outX, float& outY, float& outZ, char* dbg = nullptr, size_t dbgSz = 0) {
    if (!monoObj) return false;
    uintptr_t nativeMono = 0;
    if (!readMem(monoObj + 0x10, nativeMono) || untagPtr(nativeMono) < 0x10000000ULL) {
        if (dbg) snprintf(dbg, dbgSz, "m0=0x%lx", static_cast<unsigned long>(nativeMono));
        return false;
    }

    uintptr_t nativeTrans = 0, hierarchy = 0;
    int32_t idx = -1;
    uintptr_t tArrOffUsed = 0x18, pArrOffUsed = 0x20;
    uintptr_t dbgGo = 0, dbgCa = 0, dbgCt = 0, dbgH0 = 0;
    for (uintptr_t goOff : {uintptr_t(0x20), uintptr_t(0x28), uintptr_t(0x38), uintptr_t(0x18), uintptr_t(0x40), uintptr_t(0x30)}) {
        uintptr_t nativeGo = 0;
        if (!readMem(nativeMono + goOff, nativeGo) || untagPtr(nativeGo) < 0x10000000ULL || (untagPtr(nativeGo) & 7ULL) != 0) continue;
        dbgGo = nativeGo;
        for (uintptr_t caOff : {uintptr_t(0x30), uintptr_t(0x38), uintptr_t(0x28), uintptr_t(0x40), uintptr_t(0x48)}) {
            uintptr_t compArr = 0;
            if (!readMem(nativeGo + caOff, compArr) || untagPtr(compArr) < 0x10000000ULL || (untagPtr(compArr) & 7ULL) != 0) continue;
            dbgCa = compArr;
            for (uintptr_t cpOff : {uintptr_t(0x08), uintptr_t(0x10), uintptr_t(0x00), uintptr_t(0x18)}) {
                uintptr_t candTrans = 0;
                if (!readMem(compArr + cpOff, candTrans) || untagPtr(candTrans) < 0x10000000ULL || (untagPtr(candTrans) & 7ULL) != 0) continue;
                if (!dbgCt) {
                    dbgCt = candTrans;
                    readMem(candTrans + 0x38, dbgH0);
                }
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

    if (!nativeTrans) {
        if (dbg) snprintf(dbg, dbgSz, "m0=0x%lx go=0x%lx ca=0x%lx ct=0x%lx h0=0x%lx",
                          static_cast<unsigned long>(nativeMono), static_cast<unsigned long>(dbgGo),
                          static_cast<unsigned long>(dbgCa), static_cast<unsigned long>(dbgCt),
                          static_cast<unsigned long>(dbgH0));
        return false;
    }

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

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) return 1;
    g_pid = atoi(argv[1]);
    if (g_pid <= 0) return 1;

    pthread_t bt{};
    pthread_create(&bt, nullptr, bridgeThread, nullptr);
    pthread_detach(bt);

    char memPath[64];
    snprintf(memPath, sizeof(memPath), "/proc/%d/mem", g_pid);
    g_memFd = open(memPath, O_RDWR);
    if (g_memFd < 0) {
        g_memFd = open(memPath, O_RDONLY);
        sendBridgeLine("LOG:[ExtReader WARN] /proc/pid/mem opened read-only");
    }
    if (g_memFd < 0) {
        sendBridgeLine("LOG:[ExtReader ERR] Cannot open /proc/pid/mem");
        return 1;
    }

    uintptr_t il2cppBase = 0;
    for (int i = 0; i < 60; i++) {
        il2cppBase = findLibIl2cppBase(g_pid);
        if (il2cppBase != 0) break;
        usleep(250000);
    }
    if (!il2cppBase) {
        sendBridgeLine("LOG:[ExtReader ERR] libil2cpp.so not found");
        return 1;
    }

    uintptr_t lastBc = 0, lastMc = 0, lastNeeds = 0, lastPlayer = 0;
    uint32_t ticks = 0;
    uintptr_t lastWpn = 0;
    int32_t baseMinDmg = 0, baseMaxDmg = 0;
    uintptr_t vpOffset = 0, lastNativeCam = 0;
    uintptr_t lastCraftData = 0;
    float baseCraftConst = 0.0f;
    bool logDur = false, logDmg = false, logCrit = false, logAtk = false, logRange = false,
         logNoHung = false, logGod = false, logLoot = false, logMove = false, logCraft = false;

    while (true) {
        usleep(33333); // ~30 Hz
        ticks++;
        if (kill(g_pid, 0) != 0) {
            sendBridgeLine("EVENT:GAME_CLOSED");
            usleep(100000);
            break;
        }

        uintptr_t bc = readSingleton(il2cppBase, OFF_BATTLECTRL_SLOT);
        uintptr_t mc = readSingleton(il2cppBase, OFF_MONSTERSCTRL_SLOT);
        uintptr_t needs = readSingleton(il2cppBase, OFF_NEEDSCTRL_SLOT);

        uintptr_t player = 0, cam = 0, wpn = 0, pcf = 0, lpp = 0;
        if (needs) {
            readMem(needs + OFF_NEEDS_LPP, lpp);
            if (readMem(needs + OFF_NEEDS_PCF, pcf) && pcf) {
                readMem(pcf + OFF_PCF_LIVE_OBJ, player);
            }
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

        int32_t mcCntDbg = 0;
        if (mc) {
            uintptr_t lPtr = 0;
            if (readMem(mc + OFF_MC_LIST, lPtr) && lPtr) readMem(lPtr + 0x18, mcCntDbg);
        }

        if (bc != lastBc || mc != lastMc || needs != lastNeeds || player != lastPlayer || (!player && ticks % 150 == 1)) {
            lastBc = bc; lastMc = mc; lastNeeds = needs; lastPlayer = player;
            float dPx = 0, dPy = 0, dPz = 0;
            char pDbg[80] = {};
            bool hasPos = player && readMonoBehaviourPos(player, dPx, dPy, dPz, pDbg, sizeof(pDbg));
            char b[240];
            snprintf(b, sizeof(b),
                "LOG:[ExtReader] p=0x%lx pos=%d(%.1f,%.1f,%.1f %s) mc=%d cam=0x%lx vp=0x%lx",
                static_cast<unsigned long>(player), hasPos ? 1 : 0, dPx, dPy, dPz, pDbg,
                mcCntDbg, static_cast<unsigned long>(cam), static_cast<unsigned long>(vpOffset));
            sendBridgeLine(b);
        }

        if (wpn && wpn != lastWpn) {
            lastWpn = wpn;
            readMem(wpn + OFF_WPN_MIN_DMG, baseMinDmg);
            readMem(wpn + OFF_WPN_MAX_DMG, baseMaxDmg);
        }

        // Unli Durable
        if (wpn && cfgBool("UNLI_DURABLE", true)) {
            int32_t zero = 0;
            int32_t sd = 0;
            if (readMem(wpn + OFF_WPN_SELF_DURAB_DMG, sd) && sd != 0) {
                writeMem(wpn + OFF_WPN_SELF_DURAB_DMG, zero);
            }
            int32_t dur = 0;
            if (readMem(wpn + OFF_WPN_DURABILITY, dur) && dur < 50) {
                int32_t full = 100;
                writeMem(wpn + OFF_WPN_DURABILITY, full);
            }
            if (!logDur) { logDur = true; sendBridgeLine("LOG:[SRPG] UNLI_DURABLE: AKTIF"); }
        }

        // MultiDmg / OneHitKill: boost both WeaponStorageData and AttackStorageData.DamageAddMod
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
                if (!logDmg && mult > 1.0f) {
                    logDmg = true;
                    char b[96];
                    snprintf(b, sizeof(b), "LOG:[SRPG] MULTIDMG: AKTIF (%d-%d, x%.0f)", targetMin, targetMax, mult);
                    sendBridgeLine(b);
                }
            }
        }

        // God Mode (Auto-Heal HP on PCFADMCMJKA)
        if (pcf && cfgBool("GOD_MODE", false)) {
            int32_t curHp = 0, maxHp = 0;
            if (readMem(pcf + OFF_PCF_CUR_HP, curHp) && readMem(pcf + OFF_PCF_MAX_HP, maxHp) &&
                maxHp > 0 && curHp < maxHp) {
                writeMem(pcf + OFF_PCF_CUR_HP, maxHp);
                if (!logGod) {
                    logGod = true;
                    char b[80];
                    snprintf(b, sizeof(b), "LOG:[SRPG] GOD_MODE: AKTIF (HP=%d)", maxHp);
                    sendBridgeLine(b);
                }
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
                    if (!logLoot) { logLoot = true; sendBridgeLine("LOG:[SRPG] FAST_LOOT: AKTIF (0.05s)"); }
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
                            char b[96];
                            snprintf(b, sizeof(b), "LOG:[SRPG] FAST_CRAFT: AKTIF (%.2f -> %.2f)", baseCraftConst, targetConst);
                            sendBridgeLine(b);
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
                    if (!logMove) { logMove = true; sendBridgeLine("LOG:[SRPG] FAST_MOVE: AKTIF (spd=12.0)"); }
                }
            }
        }
        // Crit Boost on WeaponStorageData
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
            if (!logCrit) { logCrit = true; sendBridgeLine("LOG:[SRPG] CRIT_BOOST: AKTIF (100% / 5x)"); }
        }
        if (wpn && cfgBool("ATTACK_RANGE", true)) {
            float tr = 0.0f, longRange = 8.0f;
            if (readMem(wpn + OFF_WPN_TARGET_RANGE, tr) && tr < 7.5f) {
                writeMem(wpn + OFF_WPN_TARGET_RANGE, longRange);
                if (!logRange) { logRange = true; sendBridgeLine("LOG:[SRPG] ATTACK_RANGE: AKTIF (8.0)"); }
            }
        }

        // MultiDmg, Fast Attack, Attack Range, No Satiety Drain on AttackStorageData
        if (player) {
            uintptr_t atk = 0;
            if (readMem(player + OFF_LO_ATTACK_DATA, atk) && atk) {
                float targetMod = cfgBool("ONE_HIT_KILL", false) ? 5000.0f
                                : (cfgBool("MULTIDMG", true) ? (cfgFloat("DAMAGE_MULT", 10.0f) * 50.0f) : 0.0f);
                float curMod = 0.0f;
                if (readMem(atk + OFF_ATK_DMG_ADD_MOD, curMod) && fabsf(curMod - targetMod) > 0.5f) {
                    writeMem(atk + OFF_ATK_DMG_ADD_MOD, targetMod);
                }

                if (cfgBool("FAST_ATTACK", true)) {
                    float t = 0.0f, tl = 0.0f, si = 0.0f;
                    float fastT = 0.15f, fastSi = 0.05f;
                    if (readMem(atk + OFF_ATK_TIME, t) && t > 0.16f) {
                        writeMem(atk + OFF_ATK_TIME, fastT);
                    }
                    if (readMem(atk + OFF_ATK_TIME_LOOP, tl) && tl > 0.16f) {
                        writeMem(atk + OFF_ATK_TIME_LOOP, fastT);
                    }
                    if (readMem(atk + OFF_ATK_SERIES_INTERVAL, si) && si > 0.06f) {
                        writeMem(atk + OFF_ATK_SERIES_INTERVAL, fastSi);
                    }
                }

                if (cfgBool("ATTACK_RANGE", true)) {
                    float ed = 0.0f, dd = 0.0f;
                    float longDist = 8.0f;
                    if (readMem(atk + OFF_ATK_EST_DIST, ed) && ed < 7.5f) {
                        writeMem(atk + OFF_ATK_EST_DIST, longDist);
                    }
                    if (readMem(atk + OFF_ATK_DASH_DIST, dd) && dd > 0.1f && dd < 7.5f) {
                        writeMem(atk + OFF_ATK_DASH_DIST, longDist);
                    }
                }

                if (cfgBool("NO_ATK_HUNGER", true)) {
                    float sat = 0.0f;
                    float zeroF = 0.0f;
                    if (readMem(atk + OFF_ATK_SATIETY_RED, sat) && sat > 0.001f) {
                        writeMem(atk + OFF_ATK_SATIETY_RED, zeroF);
                    }
                }
            }
        }

        // ESP via BattleController (MainCameraController, Camera, AltCamera) + MonstersController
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
                    char b[112];
                    snprintf(b, sizeof(b), "LOG:[ExtReader] VP locked cam=0x%lx vp=0x%lx pos=(%.1f,%.1f,%.1f)",
                             static_cast<unsigned long>(nc), static_cast<unsigned long>(vpOffset), px, py, pz);
                    sendBridgeLine(b);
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
    return 0;
}
