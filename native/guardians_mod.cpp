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

#include <mutex>
#include <string>
#include <unordered_map>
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
constexpr uintptr_t OFF_CMGR_ENEMY_LIST          = 0x30;

// Commander / CharacterMovement / CharacterBattle / CharacterStat fields
constexpr uintptr_t OFF_CMD_STAT                 = 0x70;
constexpr uintptr_t OFF_CMD_BATTLE               = 0x78;
constexpr uintptr_t OFF_CMD_MOVEMENT             = 0x80;
constexpr uintptr_t OFF_MOV_PREV_POS             = 0x3C;
constexpr uintptr_t OFF_BATTLE_HP                = 0x20;
constexpr uintptr_t OFF_STAT_FINAL               = 0x40;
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
    // Rotate (target - camPos) by conjugate(q) into Unity camera space (+Z forward, +X right, +Y up)
    Vec3 d{target.x - camPos.x, target.y - camPos.y, target.z - camPos.z};
    float qx = -q.x, qy = -q.y, qz = -q.z, qw = q.w;
    // t = 2 * cross(q.xyz, d)
    float tx = 2.0f * (qy * d.z - qz * d.y);
    float ty = 2.0f * (qz * d.x - qx * d.z);
    float tz = 2.0f * (qx * d.y - qy * d.x);
    // v' = d + qw * t + cross(q.xyz, t)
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

uintptr_t g_lastStatCalc = 0;
std::unordered_map<int32_t, float> g_baseStatValues;

void applyMultipleDamage(uintptr_t localPlayer) {
    bool enabled = cfgBool("MULTIPLE_DMG", false);
    float mult = cfgFloat("DAMAGE_MULT", 5.0f);
    if (mult < 1.0f) mult = 1.0f;
    if (mult > 100.0f) mult = 100.0f;

    uintptr_t stat = 0, finalStat = 0, statDic = 0;
    if (!readMem(localPlayer + OFF_CMD_STAT, stat) || !stat) return;
    if (!readMem(stat + OFF_STAT_FINAL, finalStat) || !finalStat) return;
    if (!readMem(finalStat + OFF_STATCALC_DIC, statDic) || !statDic) return;

    if (finalStat != g_lastStatCalc) {
        g_lastStatCalc = finalStat;
        g_baseStatValues.clear();
    }

    uintptr_t entries = 0;
    int32_t count = 0;
    if (!readMem(statDic + 0x18, entries) || !entries) return;
    if (!readMem(statDic + 0x20, count) || count <= 0 || count > 128) return;

    for (int32_t i = 0; i < count; i++) {
        uintptr_t entryAddr = entries + 0x20 + static_cast<uintptr_t>(i) * sizeof(DictEntry);
        DictEntry e{};
        if (!readMem(entryAddr, e)) continue;
        if (e.hashCode < 0) continue;
        if (e.key == 11 || e.key == 12 || e.key == 152) {
            if (g_baseStatValues.find(e.key) == g_baseStatValues.end()) {
                g_baseStatValues[e.key] = e.value;
            }
            float baseVal = g_baseStatValues[e.key];
            float targetVal = enabled ? (baseVal * mult) : baseVal;
            if (fabsf(e.value - targetVal) > 0.01f) {
                writeMem(entryAddr + 0x0C, targetVal);
            }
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

        applyMultipleDamage(localPlayer);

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

        uintptr_t localMov = 0;
        Vec3 myPos{};
        if (readMem(localPlayer + OFF_CMD_MOVEMENT, localMov) && localMov) {
            readMem(localMov + OFF_MOV_PREV_POS, myPos);
        }

        uintptr_t enemyList = 0, items = 0;
        int32_t size = 0;
        if (!readMem(cmdMgr + OFF_CMGR_ENEMY_LIST, enemyList) || !enemyList) continue;
        if (!readMem(enemyList + 0x10, items) || !items) continue;
        if (!readMem(enemyList + 0x18, size) || size <= 0 || size > 64) {
            sendBridgeLine("ESP:[]");
            continue;
        }

        float maxDist = cfgFloat("ESP_MAX_DISTANCE", 150.0f);
        float aspect = 2400.0f / 1080.0f;

        std::string out = "ESP:[";
        bool first = true;
        char item[200];
        for (int32_t i = 0; i < size; i++) {
            uintptr_t ent = 0;
            if (!readMem(items + 0x20 + static_cast<uintptr_t>(i) * 8, ent) || !ent) continue;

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
                int n = snprintf(item, sizeof(item),
                    "%s{\"norm\":true,\"x\":%.4f,\"y\":%.4f,\"w\":%.4f,\"h\":%.4f,\"color\":\"#EF4444\",\"label\":\"HP %d [%dm]\"}",
                    first ? "" : ",", fx, cy, boxW, boxH, hp, static_cast<int>(dist));
                if (n > 0) out.append(item, n);
                first = false;
            }
        }
        out += "]";
        sendBridgeLine(out);
    }

    return 0;
}
