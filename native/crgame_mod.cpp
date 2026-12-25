#include <arpa/inet.h>
#include <fcntl.h>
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

namespace {

constexpr int BRIDGE_PORT = 27055;
constexpr int64_t FP_ONE = 4294967296LL; // 1LL << 32

// Dump3 (com.moco.crgame) ARM64 offsets
constexpr uintptr_t OFF_GAMEMAIN_TYPEINFO    = 0x6E83A50;
constexpr uintptr_t OFF_IL2CPP_STATIC_FIELDS = 0xB8;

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

void handleBridgeCommand(const std::string& line) {
    if (line.rfind("CFG:", 0) == 0 || line.rfind("CMD:SET:", 0) == 0) {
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
                sendBridgeLine("LOG:[ExtReader] Connected (CRGame no-inject)");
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
            if (key == 6002) { // CurrentEnergy_LV3
                int64_t maxVal = 0;
                if (!readMem(bc + 0x18, maxVal) || maxVal <= 0) maxVal = 100LL * FP_ONE;
                if (setBoundedFp(bc, maxVal)) modified++;
            } else if (key == 3044) { // EnergyRecovery_LV3
                if (setBoundedFp(bc, 100LL * FP_ONE)) modified++;
            }
        }

        if (unliSprint) {
            if (key == 6001) { // CurrentStamina_LV3
                int64_t maxVal = 0;
                if (!readMem(bc + 0x18, maxVal) || maxVal <= 0) maxVal = 100LL * FP_ONE;
                if (setBoundedFp(bc, maxVal)) modified++;
            } else if (key == 3034 || key == 3035 || key == 3036 ||
                       key == 3037 || key == 3038 || key == 3039) { // Stamina & StaminaRecovery
                if (setBoundedFp(bc, 100LL * FP_ONE)) modified++;
            } else if (key == 3024 || key == 3030) { // SprintSpeedHasBallReal / SprintSpeedNoBallReal
                if (setBoundedFp(bc, 12LL * FP_ONE)) modified++;
            }
        }

        if (autoShoot) {
            if (key == 2005 || key == 2007 || key == 2013) { // ShootAccuracy
                if (setBoundedFp(bc, 100LL * FP_ONE)) modified++;
            } else if (key == 3005 || key == 3007 || key == 3012 || key == 3009) { // Scatter/Decrease -> 0
                if (setBoundedFp(bc, 0, true)) modified++;
            } else if (key == 3006 || key == 3008) { // ShootStrengthRatio
                if (setBoundedFp(bc, 2LL * FP_ONE)) modified++;
            }
        }
    }
    return modified;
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

    bool loggedBase = false;
    bool loggedRoot = false;
    bool loggedMatch = false;
    uint32_t diagTicks = 0;

    while (true) {
        usleep(33000); // ~30 Hz
        diagTicks++;

        uintptr_t gmTypeInfo = 0, gmStatic = 0, master = 0;
        readMem(il2cppBase + OFF_GAMEMAIN_TYPEINFO, gmTypeInfo);
        if (gmTypeInfo) readMem(gmTypeInfo + OFF_IL2CPP_STATIC_FIELDS, gmStatic);
        if (gmStatic) readMem(gmStatic + 0x00, master);

        if (!loggedBase || (diagTicks % 150 == 0 && !loggedRoot)) {
            loggedBase = true;
            char b[140];
            snprintf(b, sizeof(b), "LOG:[ExtReader] base=0x%lx ti=0x%lx st=0x%lx m=0x%lx",
                static_cast<unsigned long>(il2cppBase),
                static_cast<unsigned long>(gmTypeInfo),
                static_cast<unsigned long>(gmStatic),
                static_cast<unsigned long>(master));
            sendBridgeLine(b);
        }

        if (!gmTypeInfo || !gmStatic || !master) continue;

        if (!loggedRoot) {
            loggedRoot = true;
            sendBridgeLine("LOG:[ExtReader] GameMain + Master active (safe mode)");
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

        static bool loggedEntSearch = false;
        if (!loggedEntSearch) {
            loggedEntSearch = true;
            char b[128];
            snprintf(b, sizeof(b), "LOG:[ExtReader] Match localId=%u ents=%d", localEntityId, size);
            sendBridgeLine(b);
        }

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
                    if (!loggedMatch && modCount > 0) {
                        loggedMatch = true;
                        char b[112];
                        snprintf(b, sizeof(b), "LOG:[ExtReader] CRGame Player#%u active (%d attrs)", localEntityId, modCount);
                        sendBridgeLine(b);
                    }
                    break;
                }
            }
            break;
        }
    }
    return 0;
}
