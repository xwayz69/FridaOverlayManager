#include <arpa/inet.h>
#include <fcntl.h>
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
#include <unordered_set>
#include <vector>

namespace {

constexpr int BRIDGE_PORT = 27055;

// Dump2 (com.valofe.guardians 1.0.20) ARM64 offsets
constexpr uintptr_t OFF_SINGLETON_LEVEL_TYPEINFO = 0x58375D8;
constexpr uintptr_t OFF_IL2CPP_STATIC_FIELDS     = 0xB8;

// Level fields
constexpr uintptr_t OFF_LEVEL_BASE_GAME_MGR      = 0x20;
constexpr uintptr_t OFF_LEVEL_COMMANDER_MGR      = 0x38;

// BaseGameManager fields
constexpr uintptr_t OFF_BGM_PLAYER               = 0x20;
constexpr uintptr_t OFF_BGM_CAMERA_MAN           = 0x30;

// MKCameraMan fields
constexpr uintptr_t OFF_CAM_POS                  = 0x48;
constexpr uintptr_t OFF_CAM_ROT                  = 0x54;
constexpr uintptr_t OFF_CAM_FOV                  = 0x64;

// MKCommanderManager fields
constexpr uintptr_t OFF_CMGR_OUR_LIST            = 0x28;
constexpr uintptr_t OFF_CMGR_ENEMY_LIST          = 0x30;
constexpr uintptr_t OFF_CMGR_NEUTRAL_LIST        = 0x38;

// Commander / CharacterMovement / CharacterBattle / CharacterStat / Skill fields
constexpr uintptr_t OFF_CMD_STAT                 = 0x70;
constexpr uintptr_t OFF_CMD_BATTLE               = 0x78;
constexpr uintptr_t OFF_CMD_MOVEMENT             = 0x80;
constexpr uintptr_t OFF_CMD_PEER_INFO            = 0xF8;
constexpr uintptr_t OFF_MOV_DELTA                = 0x24;
constexpr uintptr_t OFF_MOV_PREV_POS             = 0x3C;
constexpr uintptr_t OFF_MOV_RUN_SPEED            = 0x58;
constexpr uintptr_t OFF_MOV_SPRINT_SPEED         = 0x5C;
constexpr uintptr_t OFF_MOV_SPEED                = 0x60;
constexpr uintptr_t OFF_BATTLE_HP                = 0x20;
constexpr uintptr_t OFF_BATTLE_SKILLS            = 0x48;
constexpr uintptr_t OFF_BATTLE_USING_SKILLS      = 0x58;
constexpr uintptr_t OFF_SKILL_REMAIN_CAST        = 0x28;
constexpr uintptr_t OFF_SKILL_REMAIN_COOL        = 0x2C;
constexpr uintptr_t OFF_SKILL_REMAIN_INPUT_COOL  = 0x30;
constexpr uintptr_t OFF_SKILL_REMAIN_ACTIVE_COOL = 0x34;
constexpr uintptr_t OFF_SKILL_COOL_TIME          = 0x5C;
constexpr uintptr_t OFF_STAT_FINAL               = 0x40;
constexpr uintptr_t OFF_STAT_BASE_DIC            = 0x48;
constexpr uintptr_t OFF_STATCALC_DIC             = 0x10;

struct Vec3 { float x, y, z; };
struct Quat { float x, y, z, w; };

int g_pid = 0;
int g_memFd = -1;

template <typename T>
bool readMem(uintptr_t addr, T& out) {
    if (g_memFd < 0 || addr < 0x10000000ULL || addr > 0x0000800000000000ULL) return false;
    return pread64(g_memFd, &out, sizeof(T), static_cast<off64_t>(addr)) == sizeof(T);
}

template <typename T>
bool writeMem(uintptr_t addr, const T& val) {
    if (g_memFd < 0 || addr < 0x10000000ULL || addr > 0x0000800000000000ULL) return false;
    return pwrite64(g_memFd, &val, sizeof(T), static_cast<off64_t>(addr)) == sizeof(T);
}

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

uintptr_t findLibIl2cppBase(int pid) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/maps", pid);
    FILE* fp = fopen(path, "r");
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
        g_cfg[key] = json.substr(v1 + 1, v2 - v1 - 1);
        pos = v2 + 1;
    }
}

std::atomic<int> g_pendingTpCmd{0}; // 1=TP_FORWARD, 2=TP_TARGET
void sendBridgeLine(const std::string& line);

void handleBridgeCommand(const std::string& line) {
    if (line.rfind("CFG_JSON:", 0) == 0) {
        parseCfgJsonLine(line.substr(9));
    } else if (line.rfind("CFG:", 0) == 0 || line.rfind("CMD:SET:", 0) == 0) {
        std::string kv = (line.rfind("CMD:SET:", 0) == 0) ? line.substr(8) : line.substr(4);
        size_t eq = kv.find('=');
        if (eq != std::string::npos) {
            bool firstCfg = false;
            {
                std::lock_guard<std::mutex> lk(g_cfgMutex);
                firstCfg = g_cfg.empty();
                g_cfg[kv.substr(0, eq)] = kv.substr(eq + 1);
            }
            if (firstCfg) {
                sendBridgeLine("LOG:[ExtReader] Config synced from UI!");
            }
        }
    } else if (line == "CMD:TP_FORWARD") {
        g_pendingTpCmd.store(1);
    } else if (line == "CMD:TP_TARGET") {
        g_pendingTpCmd.store(2);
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
                sendBridgeLine("LOG:[ExtReader] Connected (Guardians no-inject)");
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

bool worldToScreen(const Vec3& target, const Vec3& camPos, const Quat& q, float fovDeg, float aspect, float& outNx, float& outNy) {
    Vec3 d{target.x - camPos.x, target.y - camPos.y, target.z - camPos.z};
    float qx = -q.x, qy = -q.y, qz = -q.z, qw = q.w;
    float tx = 2.0f * (qy * d.z - qz * d.y);
    float ty = 2.0f * (qz * d.x - qx * d.z);
    float tz = 2.0f * (qx * d.y - qy * d.x);
    float cx = d.x + qw * tx + (qy * tz - qz * ty);
    float cy = d.y + qw * ty + (qz * tx - qx * tz);
    float cz = d.z + qw * tz + (qx * ty - qy * tx);

    if (cz <= 0.2f) return false;
    float tanHalf = tanf((fovDeg > 5.0f && fovDeg < 150.0f ? fovDeg : 50.0f) * 0.5f * 3.14159265f / 180.0f);
    float ndcY = cy / (cz * tanHalf);
    float ndcX = cx / (cz * tanHalf * aspect);
    outNx = 0.5f + ndcX * 0.5f;
    outNy = 0.5f - ndcY * 0.5f;
    return true;
}

struct DictEntry {
    int32_t hashCode;
    int32_t next;
    int32_t key;
    float value;
};
static_assert(sizeof(DictEntry) == 16, "DictEntry size");

struct DictPtrEntry {
    int32_t hashCode;
    int32_t next;
    int32_t key;
    int32_t pad;
    uintptr_t value;
};
static_assert(sizeof(DictPtrEntry) == 24, "DictPtrEntry size");

uintptr_t g_lastStatCalc = 0;
std::unordered_map<uint64_t, float> g_baseStatValues;
bool g_loggedDmg = false;
bool g_loggedAtkSpd = false;
bool g_loggedMoveSpdStat = false;
bool g_loggedDmgStat = false;
bool g_loggedNoDmgStat = false;
bool g_loggedEvadeStat = false;
bool g_loggedHpRegenStat = false;
bool g_loggedBattleInv = false;
bool g_loggedBattleEvade = false;
bool g_loggedGuardian = false;
uint64_t g_lastGuardianEnd = 0;

uintptr_t g_lastMov = 0;
float g_baseRunSpeed = 0.0f;
float g_baseSprintSpeed = 0.0f;
float g_baseSpeed = 0.0f;
bool g_loggedSpeed = false;

void applySpeedMod(uintptr_t localPlayer) {
    bool on = cfgBool("SPEED_HACK", false);
    float mult = cfgFloat("SPEED_MULT", 1.25f);
    if (mult < 1.0f) mult = 1.0f;
    if (mult > 2.5f) mult = 2.5f;

    uintptr_t mov = 0;
    if (!readMem(localPlayer + OFF_CMD_MOVEMENT, mov) || !mov) return;

    float curRun = 0.0f, curSprint = 0.0f, curSpd = 0.0f;
    readMem(mov + OFF_MOV_RUN_SPEED, curRun);
    readMem(mov + OFF_MOV_SPRINT_SPEED, curSprint);
    readMem(mov + OFF_MOV_SPEED, curSpd);

    if (mov != g_lastMov) {
        g_lastMov = mov;
        g_baseRunSpeed = curRun;
        g_baseSprintSpeed = curSprint;
        g_baseSpeed = curSpd;
    }

    int wrote = 0;
    if (g_baseRunSpeed > 0.1f && g_baseRunSpeed < 50.0f) {
        float target = on ? (g_baseRunSpeed * mult) : g_baseRunSpeed;
        if (fabsf(curRun - target) > 0.02f && writeMem(mov + OFF_MOV_RUN_SPEED, target)) wrote++;
    }
    if (g_baseSprintSpeed > 0.1f && g_baseSprintSpeed < 50.0f) {
        float target = on ? (g_baseSprintSpeed * mult) : g_baseSprintSpeed;
        if (fabsf(curSprint - target) > 0.02f && writeMem(mov + OFF_MOV_SPRINT_SPEED, target)) wrote++;
    }
    if (g_baseSpeed > 0.1f && g_baseSpeed < 50.0f) {
        float target = on ? (g_baseSpeed * mult) : g_baseSpeed;
        if (fabsf(curSpd - target) > 0.02f && writeMem(mov + OFF_MOV_SPEED, target)) wrote++;
    }
    if (!g_loggedSpeed && wrote > 0) {
        g_loggedSpeed = true;
        float rb = 0.0f;
        readMem(mov + OFF_MOV_RUN_SPEED, rb);
        char b[112];
        snprintf(b, sizeof(b), "LOG:[ExtReader] Speed x%.2f applied (run=%.2f readback=%.2f)", mult, g_baseRunSpeed * mult, rb);
        sendBridgeLine(b);
    }
}

int editStatDic(uintptr_t statDic, uint64_t tag, bool dmgOn, float mult, bool noDmgOn, bool critOn, bool atkSpdOn, float atkSpdMult, bool spdOn, float spdMult, bool evadeOn, bool hpRegenOn, bool luckOn) {
    if (!statDic) return 0;
    uintptr_t entries = 0;
    int32_t count = 0;
    if (!readMem(statDic + 0x18, entries) || !entries) return 0;
    if (!readMem(statDic + 0x20, count) || count <= 0 || count > 128) return 0;
    int wrote = 0;
    for (int32_t i = 0; i < count; i++) {
        uintptr_t entryAddr = entries + 0x20 + static_cast<uintptr_t>(i) * sizeof(DictEntry);
        DictEntry e{};
        if (!readMem(entryAddr, e)) continue;
        if (e.hashCode < 0) continue;
        if (e.key == 11 || e.key == 180 || e.key == 212) {
            uint64_t mapKey = (tag << 16) | static_cast<uint32_t>(e.key);
            if (g_baseStatValues.find(mapKey) == g_baseStatValues.end()) {
                g_baseStatValues[mapKey] = e.value;
            }
            float baseVal = g_baseStatValues[mapKey];
            float targetVal = dmgOn ? (baseVal + 250.0f) : baseVal;
            if (fabsf(e.value - targetVal) > 0.01f) {
                if (writeMem(entryAddr + 0x0C, targetVal)) wrote++;
            }
            if (dmgOn && !g_loggedDmgStat && e.key == 11) {
                g_loggedDmgStat = true;
                float rb = 0.0f;
                readMem(entryAddr + 0x0C, rb);
                char b[112];
                snprintf(b, sizeof(b), "LOG:[ExtReader] Dmg(%d) %.1f->%.1f (rb=%.1f)", e.key, baseVal, targetVal, rb);
                sendBridgeLine(b);
            }
        } else if (e.key == 12 || e.key == 152 || e.key == 108 ||
                   e.key == 161 || e.key == 163 || e.key == 165 || e.key == 211) {
            uint64_t mapKey = (tag << 16) | static_cast<uint32_t>(e.key);
            if (g_baseStatValues.find(mapKey) == g_baseStatValues.end()) {
                g_baseStatValues[mapKey] = e.value;
            }
            float baseVal = g_baseStatValues[mapKey];
            float targetVal = dmgOn ? (baseVal + 2.50f) : baseVal;
            if (fabsf(e.value - targetVal) > 0.01f) {
                if (writeMem(entryAddr + 0x0C, targetVal)) wrote++;
            }
        } else if (e.key == 191) {
            uint64_t mapKey = (tag << 16) | static_cast<uint32_t>(e.key);
            if (g_baseStatValues.find(mapKey) == g_baseStatValues.end()) {
                g_baseStatValues[mapKey] = e.value;
            }
            float baseVal = g_baseStatValues[mapKey];
            float targetVal = evadeOn ? (baseVal + 250.0f) : baseVal;
            if (fabsf(e.value - targetVal) > 0.01f) {
                if (writeMem(entryAddr + 0x0C, targetVal)) wrote++;
            }
            if (evadeOn && !g_loggedEvadeStat) {
                g_loggedEvadeStat = true;
                float rb = 0.0f;
                readMem(entryAddr + 0x0C, rb);
                char b[112];
                snprintf(b, sizeof(b), "LOG:[ExtReader] Evade(%d) %.2f->%.2f (rb=%.2f)", e.key, baseVal, targetVal, rb);
                sendBridgeLine(b);
            }
        } else if (e.key == 192 || e.key == 224) {
            uint64_t mapKey = (tag << 16) | static_cast<uint32_t>(e.key);
            if (g_baseStatValues.find(mapKey) == g_baseStatValues.end()) {
                g_baseStatValues[mapKey] = e.value;
            }
            float baseVal = g_baseStatValues[mapKey];
            float targetVal = evadeOn ? (baseVal + 2.50f) : baseVal;
            if (fabsf(e.value - targetVal) > 0.01f) {
                if (writeMem(entryAddr + 0x0C, targetVal)) wrote++;
            }
        } else if (e.key == 142) {
            uint64_t mapKey = (tag << 16) | static_cast<uint32_t>(e.key);
            if (g_baseStatValues.find(mapKey) == g_baseStatValues.end()) {
                g_baseStatValues[mapKey] = e.value;
            }
            float baseVal = g_baseStatValues[mapKey];
            float targetVal = hpRegenOn ? (baseVal + 2.50f) : baseVal;
            if (fabsf(e.value - targetVal) > 0.01f) {
                if (writeMem(entryAddr + 0x0C, targetVal)) wrote++;
            }
            if (hpRegenOn && !g_loggedHpRegenStat) {
                g_loggedHpRegenStat = true;
                float rb = 0.0f;
                readMem(entryAddr + 0x0C, rb);
                char b[112];
                snprintf(b, sizeof(b), "LOG:[ExtReader] HpRegen(142) %.2f->%.2f (rb=%.2f)", baseVal, targetVal, rb);
                sendBridgeLine(b);
            }
        } else if (e.key == 126) {
            uint64_t mapKey = (tag << 16) | static_cast<uint32_t>(e.key);
            if (g_baseStatValues.find(mapKey) == g_baseStatValues.end()) {
                g_baseStatValues[mapKey] = e.value;
            }
            float baseVal = g_baseStatValues[mapKey];
            float targetVal = noDmgOn ? (baseVal + 5000.0f) : baseVal;
            if (fabsf(e.value - targetVal) > 0.01f) {
                if (writeMem(entryAddr + 0x0C, targetVal)) wrote++;
            }
        } else if (e.key == 127) {
            uint64_t mapKey = (tag << 16) | static_cast<uint32_t>(e.key);
            if (g_baseStatValues.find(mapKey) == g_baseStatValues.end()) {
                g_baseStatValues[mapKey] = e.value;
            }
            float baseVal = g_baseStatValues[mapKey];
            float targetVal = noDmgOn ? (baseVal + 2.50f) : baseVal;
            if (fabsf(e.value - targetVal) > 0.01f) {
                if (writeMem(entryAddr + 0x0C, targetVal)) wrote++;
            }
        } else if (e.key == 21 || e.key == 22 || e.key == 153) {
            uint64_t mapKey = (tag << 16) | static_cast<uint32_t>(e.key);
            if (g_baseStatValues.find(mapKey) == g_baseStatValues.end()) {
                g_baseStatValues[mapKey] = e.value;
            }
            float baseVal = g_baseStatValues[mapKey];
            float targetVal = baseVal;
            if (noDmgOn) {
                targetVal = (e.key == 153) ? 0.0f : ((e.key == 21) ? (baseVal + 5000.0f) : (baseVal + 2.50f));
            }
            if (fabsf(e.value - targetVal) > 0.01f) {
                if (writeMem(entryAddr + 0x0C, targetVal)) wrote++;
            }
            if (noDmgOn && !g_loggedNoDmgStat && e.key == 21) {
                g_loggedNoDmgStat = true;
                float rb = 0.0f;
                readMem(entryAddr + 0x0C, rb);
                char b[112];
                snprintf(b, sizeof(b), "LOG:[ExtReader] NoDmg(%d) %.1f->%.1f (rb=%.1f)", e.key, baseVal, targetVal, rb);
                sendBridgeLine(b);
            }
        } else if (e.key == 220 || e.key == 221 || e.key == 222 || e.key == 223) {
            uint64_t mapKey = (tag << 16) | static_cast<uint32_t>(e.key);
            if (g_baseStatValues.find(mapKey) == g_baseStatValues.end()) {
                g_baseStatValues[mapKey] = e.value;
            }
            float baseVal = g_baseStatValues[mapKey];
            float targetVal = luckOn ? (baseVal + 2.50f) : baseVal;
            if (fabsf(e.value - targetVal) > 0.01f) {
                if (writeMem(entryAddr + 0x0C, targetVal)) wrote++;
            }
        } else if (e.key == 107) {
            uint64_t mapKey = (tag << 16) | static_cast<uint32_t>(e.key);
            if (g_baseStatValues.find(mapKey) == g_baseStatValues.end()) {
                g_baseStatValues[mapKey] = e.value;
            }
            float baseVal = g_baseStatValues[mapKey];
            float targetVal = critOn ? (baseVal + 2.50f) : baseVal;
            if (fabsf(e.value - targetVal) > 0.01f) {
                if (writeMem(entryAddr + 0x0C, targetVal)) wrote++;
            }
        } else if (e.key == 131) {
            uint64_t mapKey = (tag << 16) | static_cast<uint32_t>(e.key);
            if (g_baseStatValues.find(mapKey) == g_baseStatValues.end()) {
                g_baseStatValues[mapKey] = e.value;
            }
            float baseVal = g_baseStatValues[mapKey];
            float targetVal = baseVal;
            if (atkSpdOn) {
                targetVal = (baseVal >= 10.0f) ? (baseVal * atkSpdMult) : (baseVal + (atkSpdMult - 1.0f));
            }
            if (fabsf(e.value - targetVal) > 0.01f) {
                if (writeMem(entryAddr + 0x0C, targetVal)) wrote++;
            }
            if (atkSpdOn && !g_loggedAtkSpd) {
                g_loggedAtkSpd = true;
                float rb = 0.0f;
                readMem(entryAddr + 0x0C, rb);
                char b[112];
                snprintf(b, sizeof(b), "LOG:[ExtReader] AtkSpd(131) %.3f->%.3f (rb=%.3f)", baseVal, targetVal, rb);
                sendBridgeLine(b);
            }
        } else if (e.key == 135) {
            uint64_t mapKey = (tag << 16) | static_cast<uint32_t>(e.key);
            if (g_baseStatValues.find(mapKey) == g_baseStatValues.end()) {
                g_baseStatValues[mapKey] = e.value;
            }
            float baseVal = g_baseStatValues[mapKey];
            float targetVal = baseVal;
            if (spdOn) {
                targetVal = (baseVal >= 10.0f) ? (baseVal * spdMult) : (baseVal + (spdMult - 1.0f));
            }
            if (fabsf(e.value - targetVal) > 0.01f) {
                if (writeMem(entryAddr + 0x0C, targetVal)) wrote++;
            }
            if (spdOn && !g_loggedMoveSpdStat) {
                g_loggedMoveSpdStat = true;
                float rb = 0.0f;
                readMem(entryAddr + 0x0C, rb);
                char b[112];
                snprintf(b, sizeof(b), "LOG:[ExtReader] MoveSpd(135) %.3f->%.3f (rb=%.3f)", baseVal, targetVal, rb);
                sendBridgeLine(b);
            }
        }
    }
    return wrote;
}

void applyStatsMod(uintptr_t localPlayer) {
    bool dmgOn = cfgBool("MULTIPLE_DMG", false);
    bool noDmgOn = cfgBool("NO_DAMAGE", false);
    bool critOn = cfgBool("ALWAYS_CRIT", false);
    bool atkSpdOn = cfgBool("ATK_SPEED", false);
    bool spdOn = cfgBool("SPEED_HACK", false);
    bool evadeOn = cfgBool("EVADE_BOOST", true);
    bool hpRegenOn = cfgBool("HP_REGEN_BOOST", true);
    bool unliGuardianOn = cfgBool("UNLI_GUARDIAN", true);
    bool luckOn = cfgBool("LUCK_DROP_BOOST", true);
    float mult = cfgFloat("DAMAGE_MULT", 10.0f);
    if (mult < 1.0f) mult = 1.0f;
    if (mult > 100.0f) mult = 100.0f;
    float atkSpdMult = cfgFloat("ATK_SPEED_MULT", 2.5f);
    if (atkSpdMult < 1.0f) atkSpdMult = 1.0f;
    if (atkSpdMult > 5.0f) atkSpdMult = 5.0f;
    float spdMult = cfgFloat("SPEED_MULT", 1.25f);
    if (spdMult < 1.0f) spdMult = 1.0f;
    if (spdMult > 2.5f) spdMult = 2.5f;

    float motionSpd = 0.0f;
    if (readMem(localPlayer + 0x150, motionSpd) && motionSpd > 0.2f && motionSpd < 10.0f) {
        float targetMotion = atkSpdOn ? atkSpdMult : 1.0f;
        if (fabsf(motionSpd - targetMotion) > 0.02f) {
            writeMem(localPlayer + 0x150, targetMotion);
        }
    }

    uintptr_t battle = 0;
    if (readMem(localPlayer + OFF_CMD_BATTLE, battle) && battle) {
        if (noDmgOn) {
            uint8_t inv = 0;
            if (readMem(battle + 0xF2, inv) && inv != 1) {
                uint8_t one = 1;
                writeMem(battle + 0xF1, one);
                writeMem(battle + 0xF2, one);
                writeMem(battle + 0x112, one);
                writeMem(battle + 0x113, one);
            }
            if (!g_loggedBattleInv) {
                g_loggedBattleInv = true;
                uint8_t rb = 0;
                readMem(battle + 0xF2, rb);
                char b[96];
                snprintf(b, sizeof(b), "LOG:[ExtReader] Battle Invincible=1 (rb=%u)", rb);
                sendBridgeLine(b);
            }
        }
        if (evadeOn) {
            float evadePt = 0.0f;
            if (readMem(battle + 0x3C, evadePt) && evadePt < 100.0f) {
                float fullEvade = 999.0f;
                writeMem(battle + 0x3C, fullEvade);
            }
            if (!g_loggedBattleEvade) {
                g_loggedBattleEvade = true;
                float rb = 0.0f;
                readMem(battle + 0x3C, rb);
                char b[96];
                snprintf(b, sizeof(b), "LOG:[ExtReader] Battle EvadePt=%.1f", rb);
                sendBridgeLine(b);
            }
        }
        if (unliGuardianOn) {
            uintptr_t statPtr = 0;
            float rpMax = 1000.0f;
            if (readMem(localPlayer + OFF_CMD_STAT, statPtr) && statPtr) {
                float m = 0.0f;
                if (readMem(statPtr + 0x58, m) && m > 1.0f && m < 100000.0f) rpMax = m;
            }
            float rpCur = 0.0f;
            if (readMem(battle + 0x98, rpCur) && rpCur < rpMax - 0.5f) {
                writeMem(battle + 0x98, rpMax);
            }
            uint8_t tfState = 0;
            uint64_t endTicks = 0;
            if (readMem(localPlayer + 0xF4, tfState) && tfState == 1 && readMem(localPlayer + 0x280, endTicks) && endTicks != 0) {
                if (endTicks != g_lastGuardianEnd) {
                    uint64_t kindMask = endTicks & 0xC000000000000000ULL;
                    uint64_t ticks = (endTicks & 0x3FFFFFFFFFFFFFFFULL) + 36000000000ULL; // +1 hour
                    uint64_t newEnd = kindMask | (ticks & 0x3FFFFFFFFFFFFFFFULL);
                    if (writeMem(localPlayer + 0x280, newEnd)) {
                        g_lastGuardianEnd = newEnd;
                    }
                }
            }
            if (!g_loggedGuardian) {
                g_loggedGuardian = true;
                float rb = 0.0f;
                readMem(battle + 0x98, rb);
                char b[96];
                snprintf(b, sizeof(b), "LOG:[ExtReader] UnliGuardian rp=%.1f/%.1f", rb, rpMax);
                sendBridgeLine(b);
            }
        }
    }

    uintptr_t stat = 0, finalStat = 0, statDic = 0, baseDic = 0, catDic = 0, catBaseDic = 0;
    if (!readMem(localPlayer + OFF_CMD_STAT, stat) || !stat) return;
    readMem(stat + 0x38, catDic);
    readMem(stat + OFF_STAT_FINAL, finalStat);
    readMem(stat + OFF_STAT_BASE_DIC, baseDic);
    if (finalStat) readMem(finalStat + OFF_STATCALC_DIC, statDic);

    if (catDic) {
        uintptr_t entries = 0;
        int32_t count = 0;
        if (readMem(catDic + 0x18, entries) && entries && readMem(catDic + 0x20, count) && count > 0 && count <= 32) {
            for (int32_t i = 0; i < count; i++) {
                DictPtrEntry pe{};
                if (!readMem(entries + 0x20 + static_cast<uintptr_t>(i) * sizeof(DictPtrEntry), pe)) continue;
                if (pe.hashCode >= 0 && pe.key == 1 && pe.value) { // StatCategory.Base == 1
                    readMem(pe.value + OFF_STATCALC_DIC, catBaseDic);
                    break;
                }
            }
        }
    }

    if (stat != g_lastStatCalc) {
        g_lastStatCalc = stat;
        g_baseStatValues.clear();
    }

    int w1 = editStatDic(statDic, 1, dmgOn, mult, noDmgOn, critOn, atkSpdOn, atkSpdMult, spdOn, spdMult, evadeOn, hpRegenOn, luckOn);
    int w2 = editStatDic(baseDic, 2, dmgOn, mult, noDmgOn, critOn, atkSpdOn, atkSpdMult, spdOn, spdMult, evadeOn, hpRegenOn, luckOn);
    int w3 = editStatDic(catBaseDic, 3, dmgOn, mult, noDmgOn, critOn, atkSpdOn, atkSpdMult, spdOn, spdMult, evadeOn, hpRegenOn, luckOn);
    if (!g_loggedDmg && (w1 > 0 || w2 > 0 || w3 > 0)) {
        g_loggedDmg = true;
        char b[112];
        snprintf(b, sizeof(b), "LOG:[ExtReader] Stats updated (final=%d base=%d catBase=%d)", w1, w2, w3);
        sendBridgeLine(b);
    }
}

void clearSkillListCd(uintptr_t listPtr) {
    if (!listPtr) return;
    uintptr_t items = 0;
    int32_t size = 0;
    if (!readMem(listPtr + 0x10, items) || !items) return;
    if (!readMem(listPtr + 0x18, size) || size <= 0 || size > 32) return;
    float zero = 0.0f;
    for (int32_t i = 0; i < size; i++) {
        uintptr_t skill = 0;
        if (!readMem(items + 0x20 + static_cast<uintptr_t>(i) * 8, skill) || !skill) continue;
        float rem = 0.0f;
        if (readMem(skill + OFF_SKILL_REMAIN_CAST, rem) && rem > 0.01f) {
            writeMem(skill + OFF_SKILL_REMAIN_CAST, zero);
        }
        if (readMem(skill + OFF_SKILL_REMAIN_COOL, rem) && rem > 0.01f) {
            writeMem(skill + OFF_SKILL_REMAIN_COOL, zero);
        }
        if (readMem(skill + OFF_SKILL_REMAIN_INPUT_COOL, rem) && rem > 0.01f) {
            writeMem(skill + OFF_SKILL_REMAIN_INPUT_COOL, zero);
        }
        if (readMem(skill + OFF_SKILL_REMAIN_ACTIVE_COOL, rem) && rem > 0.01f) {
            writeMem(skill + OFF_SKILL_REMAIN_ACTIVE_COOL, zero);
        }
        if (readMem(skill + OFF_SKILL_COOL_TIME, rem) && rem > 0.01f) {
            writeMem(skill + OFF_SKILL_COOL_TIME, zero);
        }
    }
}

void applyNoCooldown(uintptr_t localPlayer) {
    if (!cfgBool("NO_CD", false)) return;
    uintptr_t battle = 0, skills = 0, usingSkills = 0;
    if (!readMem(localPlayer + OFF_CMD_BATTLE, battle) || !battle) return;
    readMem(battle + OFF_BATTLE_SKILLS, skills);
    readMem(battle + OFF_BATTLE_USING_SKILLS, usingSkills);
    clearSkillListCd(skills);
    clearSkillListCd(usingSkills);
}

enum TargetKind { KIND_ENEMY = 0, KIND_NEUTRAL = 1, KIND_PLAYER = 2 };

struct EspTarget {
    uintptr_t ptr;
    TargetKind kind;
};

void collectContainer(uintptr_t listPtr, TargetKind kind, std::vector<EspTarget>& out, std::unordered_set<uintptr_t>& seen) {
    if (!listPtr) return;
    uintptr_t items = 0;
    int32_t size = 0;
    if (!readMem(listPtr + 0x10, items) || !items) return;
    if (!readMem(listPtr + 0x18, size) || size <= 0 || size > 96) return;
    for (int32_t i = 0; i < size; i++) {
        uintptr_t ent = 0;
        if (readMem(items + 0x20 + static_cast<uintptr_t>(i) * 8, ent) && ent) {
            if (seen.insert(ent).second) out.push_back({ent, kind});
        }
    }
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

    char logBuf[160];
    snprintf(logBuf, sizeof(logBuf), "LOG:[ExtReader] Attached pid=%d base=0x%lx", g_pid, static_cast<unsigned long>(il2cppBase));
    sendBridgeLine(logBuf);

    bool loggedActive = false;
    while (true) {
        usleep(20000); // 50 FPS external loop

        uintptr_t typeInfo = 0, staticFields = 0, level = 0;
        if (!readMem(il2cppBase + OFF_SINGLETON_LEVEL_TYPEINFO, typeInfo) || !typeInfo) continue;
        if (!readMem(typeInfo + OFF_IL2CPP_STATIC_FIELDS, staticFields) || !staticFields) continue;
        if (!readMem(staticFields, level) || !level) continue;

        uintptr_t bgm = 0, cmdMgr = 0;
        if (!readMem(level + OFF_LEVEL_BASE_GAME_MGR, bgm) || !bgm) continue;
        if (!readMem(level + OFF_LEVEL_COMMANDER_MGR, cmdMgr) || !cmdMgr) continue;

        uintptr_t localPlayer = 0, camMan = 0;
        readMem(bgm + OFF_BGM_PLAYER, localPlayer);
        readMem(bgm + OFF_BGM_CAMERA_MAN, camMan);
        if (!localPlayer || !camMan) continue;

        if (!loggedActive) {
            loggedActive = true;
            sendBridgeLine("LOG:[ExtReader] Level + LocalPlayer active (safe mode)");
        }

        applyStatsMod(localPlayer);
        applyNoCooldown(localPlayer);
        applySpeedMod(localPlayer);

        if (!cfgBool("ESP_OVERLAY", true)) {
            sendBridgeLine("ESP:[]");
            continue;
        }

        Vec3 camPos{};
        Quat camRot{};
        float camFov = 50.0f;
        readMem(camMan + OFF_CAM_POS, camPos);
        readMem(camMan + OFF_CAM_ROT, camRot);
        readMem(camMan + OFF_CAM_FOV, camFov);

        float customFov = cfgFloat("CAM_FOV", 0.0f);
        if (customFov >= 30.0f && customFov <= 120.0f) {
            if (fabsf(camFov - customFov) > 0.2f) {
                if (writeMem(camMan + OFF_CAM_FOV, customFov)) {
                    camFov = customFov;
                }
            }
            static bool s_loggedFov = false;
            int fovPatched = 0;
            uintptr_t arrPtrs[2] = {0, 0};
            readMem(camMan + 0x30, arrPtrs[0]);
            readMem(camMan + 0x38, arrPtrs[1]);
            for (uintptr_t arr : arrPtrs) {
                if (!arr) continue;
                int32_t len = 0;
                if (!readMem(arr + 0x18, len) || len <= 0 || len > 32) continue;
                for (int32_t i = 0; i < len; i++) {
                    uintptr_t setting = 0;
                    if (!readMem(arr + 0x20 + static_cast<uintptr_t>(i) * 8, setting) || !setting) continue;
                    char cname[32]{};
                    if (readEntityClassName(setting, cname, sizeof(cname)) && strcmp(cname, "MKCameraSettingFov") == 0) {
                        float curDef = 0.0f;
                        if (readMem(setting + 0x28, curDef) && fabsf(curDef - customFov) > 0.2f) {
                            writeMem(setting + 0x20, customFov);
                            writeMem(setting + 0x24, customFov);
                            writeMem(setting + 0x28, customFov);
                            fovPatched++;
                        }
                    }
                }
            }
            if (!s_loggedFov && fovPatched > 0) {
                s_loggedFov = true;
                char b[96];
                snprintf(b, sizeof(b), "LOG:[ExtReader] CamFOV=%.1f applied (settings=%d)", customFov, fovPatched);
                sendBridgeLine(b);
            }
        }

        uintptr_t localMov = 0;
        Vec3 myPos{};
        if (readMem(localPlayer + OFF_CMD_MOVEMENT, localMov) && localMov) {
            readMem(localMov + OFF_MOV_PREV_POS, myPos);
        }

        std::vector<EspTarget> targets;
        std::unordered_set<uintptr_t> seen;
        uintptr_t enemyList = 0, neutralList = 0, ourList = 0, allList = 0;
        readMem(cmdMgr + OFF_CMGR_ENEMY_LIST, enemyList);
        collectContainer(enemyList, KIND_ENEMY, targets, seen);
        bool espPlayer = cfgBool("ESP_PLAYER", true);
        bool espNpc = cfgBool("ESP_NPC", false);
        if (espPlayer || espNpc) {
            readMem(cmdMgr + OFF_CMGR_NEUTRAL_LIST, neutralList);
            collectContainer(neutralList, KIND_NEUTRAL, targets, seen);
            readMem(cmdMgr + OFF_CMGR_OUR_LIST, ourList);
            collectContainer(ourList, KIND_PLAYER, targets, seen);
        }
        if (espPlayer) {
            readMem(cmdMgr + 0x20, allList);
            collectContainer(allList, KIND_PLAYER, targets, seen);
        }

        if (targets.empty()) {
            sendBridgeLine("ESP:[]");
            continue;
        }

        float maxDist = cfgFloat("ESP_MAX_DISTANCE", 150.0f);
        float aspect = 2400.0f / 1080.0f;

        bool hasNearestEnemy = false;
        float nearestEnemyDist = 99999.0f;
        Vec3 nearestEnemyPos{};

        std::string out = "ESP:[";
        bool first = true;
        char item[200];
        for (const EspTarget& t : targets) {
            uintptr_t ent = t.ptr;
            if (ent == localPlayer) continue;

            int kind = t.kind;
            if (kind != KIND_ENEMY) {
                char klassName[32]{};
                bool hasKlass = readEntityClassName(ent, klassName, sizeof(klassName));
                uintptr_t peerInfo = 0;
                readMem(ent + OFF_CMD_PEER_INFO, peerInfo);

                bool isPlayer = hasKlass ? (strcmp(klassName, "Player") == 0) : (peerInfo != 0);
                bool isNpc = hasKlass ? (strcmp(klassName, "NonPlayer") == 0) : (peerInfo == 0);
                bool isMob = hasKlass && (strcmp(klassName, "Monster") == 0);
                if (isMob) {
                    kind = KIND_ENEMY;
                } else if (isPlayer) {
                    if (!espPlayer) continue;
                    kind = KIND_PLAYER;
                } else if (isNpc) {
                    if (!espNpc) continue;
                    kind = KIND_NEUTRAL;
                } else {
                    continue;
                }
            }

            uintptr_t battle = 0;
            int32_t hp = 0;
            if (readMem(ent + OFF_CMD_BATTLE, battle) && battle) {
                if (readMem(battle + OFF_BATTLE_HP, hp) && hp <= 0) continue;
            }

            uintptr_t mov = 0;
            Vec3 feet{};
            if (!readMem(ent + OFF_CMD_MOVEMENT, mov) || !mov) continue;
            if (!readMem(mov + OFF_MOV_PREV_POS, feet)) continue;

            float dx = feet.x - myPos.x;
            float dy = feet.y - myPos.y;
            float dz = feet.z - myPos.z;
            float dist = sqrtf(dx * dx + dy * dy + dz * dz);
            if (dist > maxDist || dist < 0.2f) continue;

            if (kind == KIND_ENEMY && dist < nearestEnemyDist) {
                nearestEnemyDist = dist;
                nearestEnemyPos = feet;
                hasNearestEnemy = true;
            }

            float fx = 0, fy = 0, hx = 0, hy = 0;
            Vec3 head{feet.x, feet.y + 1.85f, feet.z};
            if (!worldToScreen(feet, camPos, camRot, camFov, aspect, fx, fy)) continue;
            if (!worldToScreen(head, camPos, camRot, camFov, aspect, hx, hy)) continue;

            float boxH = fabsf(fy - hy);
            if (boxH < 0.05f) boxH = 0.05f;
            if (boxH > 0.30f) boxH = 0.30f;
            float boxW = boxH * 0.55f;
            float cy = (fy + hy) * 0.5f;

            if (fx >= -0.1f && fx <= 1.1f && cy >= -0.1f && cy <= 1.1f) {
                const char* col = (kind == KIND_PLAYER) ? "#38BDF8" : ((kind == KIND_NEUTRAL) ? "#FBBF24" : "#EF4444");
                const char* tag = (kind == KIND_PLAYER) ? "Player" : ((kind == KIND_NEUTRAL) ? "NPC" : "Enemy");
                int n = snprintf(item, sizeof(item),
                    "%s{\"norm\":true,\"x\":%.4f,\"y\":%.4f,\"w\":%.4f,\"h\":%.4f,\"color\":\"%s\",\"label\":\"%s %d [%dm]\"}",
                    first ? "" : ",", fx, cy, boxW, boxH, col, tag, hp, static_cast<int>(dist));
                if (n > 0) out.append(item, n);
                first = false;
            }
        }
        out += "]";
        sendBridgeLine(out);

        int tp = g_pendingTpCmd.exchange(0);
        if (tp == 1 && localMov) {
            // Forward along camera XZ direction
            float qx = camRot.x, qy = camRot.y, qz = camRot.z, qw = camRot.w;
            float fx = 2.0f * (qx * qz + qw * qy);
            float fz = 1.0f - 2.0f * (qx * qx + qy * qy);
            float flen = sqrtf(fx * fx + fz * fz);
            if (flen > 0.01f) {
                Vec3 delta{(fx / flen) * 4.0f, 0.0f, (fz / flen) * 4.0f};
                writeMem(localMov + OFF_MOV_DELTA, delta);
                sendBridgeLine("LOG:[ExtReader] TP Maju (+4m)");
            }
        } else if (tp == 2 && localMov && hasNearestEnemy) {
            float dx = nearestEnemyPos.x - myPos.x;
            float dz = nearestEnemyPos.z - myPos.z;
            float len = sqrtf(dx * dx + dz * dz);
            if (len > 1.5f) {
                float step = (len - 1.5f > 8.0f) ? 8.0f : (len - 1.5f);
                Vec3 delta{(dx / len) * step, 0.0f, (dz / len) * step};
                writeMem(localMov + OFF_MOV_DELTA, delta);
                char b[64];
                snprintf(b, sizeof(b), "LOG:[ExtReader] TP Target (%.1fm)", step);
                sendBridgeLine(b);
            }
        }
    }

    return 0;
}
