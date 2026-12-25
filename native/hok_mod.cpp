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

namespace {

constexpr int BRIDGE_PORT = 27055;

// com.levelinfinite.sgameGlobal ARM64 offsets (from com.levelinfinite.sgameGlobal_dump)
constexpr uintptr_t OFF_ACTORMGR_SLOT   = 0xF88FF98; // Singleton<ActorManager>_TypeInfo
constexpr uintptr_t OFF_CAMERASYS_SLOT  = 0xF891B08; // MonoSingleton<CameraSystem>_TypeInfo
constexpr uintptr_t OFF_GPC_SLOT        = 0xF892400; // Singleton<GamePlayerCenter>_TypeInfo
constexpr uintptr_t OFF_IL2CPP_STATIC   = 0xB8;

// GamePlayerCenter & Player fields
constexpr uintptr_t OFF_GPC_HOST_PLAYER = 0x60;
constexpr uintptr_t OFF_PLAYER_CAMP     = 0x7C;

// ActorManager & TinyValueList<PoolObjHandle<ActorLinker>> fields
constexpr uintptr_t OFF_AM_HERO_ACTORS  = 0x18;
constexpr uintptr_t OFF_LIST_ITEMS      = 0x08;
constexpr uintptr_t OFF_LIST_SIZE       = 0x10;

// ActorLinker fields
constexpr uintptr_t OFF_ACTOR_LOGIC_VIS = 0x565;
constexpr uintptr_t OFF_ACTOR_MESH_VIS  = 0x566;
constexpr uintptr_t OFF_ACTOR_AGE_VIS   = 0x590;
constexpr uintptr_t OFF_ACTOR_CAMP      = 0x5C4;

// CameraSystem & Moba_Camera fields
constexpr uintptr_t OFF_CAMSYS_MOBA_CAM = 0x28;
constexpr uintptr_t OFF_CAMSYS_MAIN_CAM = 0x58;
constexpr uintptr_t OFF_MOBACAM_ORIG_FOV= 0x18;
constexpr uintptr_t OFF_MOBACAM_ZOOM_AMT= 0xA0;
constexpr uintptr_t OFF_MOBACAM_ADD_ZOOM= 0xA4;
constexpr uintptr_t OFF_MOBACAM_DIRTY   = 0x1C8;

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

uintptr_t readSingleton(uintptr_t il2cppBase, uintptr_t slotRva, uintptr_t* outSlot = nullptr, uintptr_t* outKlass = nullptr, uintptr_t* outSf = nullptr) {
    uintptr_t p0 = 0;
    if (!readMem(il2cppBase + slotRva, p0) || !p0 || p0 < 0x100000000ULL) return 0;
    if (outSlot) *outSlot = p0;
    // p0 is MethodInfo* -> klass at +0x20 (Unity 2021.2+) or +0x18 -> static_fields at +0xB8
    for (uintptr_t kOff : {uintptr_t(0x20), uintptr_t(0x18)}) {
        uintptr_t klass = 0;
        if (readMem(p0 + kOff, klass) && klass) {
            uintptr_t sf = 0;
            if (readMem(klass + OFF_IL2CPP_STATIC, sf) && sf) {
                uintptr_t inst = 0;
                if (readMem(sf, inst) && inst) {
                    if (outKlass) *outKlass = klass;
                    if (outSf) *outSf = sf;
                    return inst;
                }
            }
        }
    }
    return 0;
}

std::mutex g_cfgMutex;
std::unordered_map<std::string, std::string> g_cfg = {
    {"MAPHACK", "true"},
    {"CAM_ZOOM", "true"},
    {"CAM_ZOOM_RATE", "1.5"},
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
                sendBridgeLine("LOG:[ExtReader] Connected (HoK Global no-inject)");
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

    bool loggedRoot = false;
    bool loggedZoom = false;
    bool loggedMaphack = false;
    float baseZoomAmt = 0.0f;
    float baseFov = 0.0f;
    uintptr_t fovOffset = 0;
    uintptr_t lastNativeCam = 0;
    uint32_t ticks = 0;
    uint32_t matchTicks = 0;

    while (true) {
        usleep(16667); // ~60 Hz
        ticks++;

        uintptr_t gS = 0, gK = 0, gSf = 0;
        uintptr_t aS = 0, aK = 0, aSf = 0;
        uintptr_t cS = 0, cK = 0, cSf = 0;
        uintptr_t gpc = readSingleton(il2cppBase, OFF_GPC_SLOT, &gS, &gK, &gSf);
        uintptr_t actorMgr = readSingleton(il2cppBase, OFF_ACTORMGR_SLOT, &aS, &aK, &aSf);
        uintptr_t camSys = readSingleton(il2cppBase, OFF_CAMERASYS_SLOT, &cS, &cK, &cSf);

        uintptr_t hostPlayer = 0;
        int32_t hostCamp = 0;
        if (gpc && readMem(gpc + OFF_GPC_HOST_PLAYER, hostPlayer) && hostPlayer) {
            readMem(hostPlayer + OFF_PLAYER_CAMP, hostCamp);
        }

        uintptr_t heroList = 0, items = 0;
        int32_t count = 0;
        if (actorMgr && readMem(actorMgr + OFF_AM_HERO_ACTORS, heroList) && heroList) {
            readMem(heroList + OFF_LIST_ITEMS, items);
            readMem(heroList + OFF_LIST_SIZE, count);
        }

        if (!loggedRoot || (!loggedMaphack && ticks % 300 == 0)) {
            loggedRoot = true;
            uintptr_t mobaCamDbg = 0;
            if (camSys) readMem(camSys + OFF_CAMSYS_MOBA_CAM, mobaCamDbg);
            char b[256];
            snprintf(b, sizeof(b),
                "LOG:[ExtReader] base=0x%lx gpc=0x%lx(s=0x%lx) am=0x%lx(s=0x%lx) cam=0x%lx(s=0x%lx) moba=0x%lx camp=%d cnt=%d",
                static_cast<unsigned long>(il2cppBase),
                static_cast<unsigned long>(gpc), static_cast<unsigned long>(gS),
                static_cast<unsigned long>(actorMgr), static_cast<unsigned long>(aS),
                static_cast<unsigned long>(camSys), static_cast<unsigned long>(cS),
                static_cast<unsigned long>(mobaCamDbg), hostCamp, count);
            sendBridgeLine(b);
        }

        if (hostCamp != 0 && items && count > 0 && count <= 20) {
            matchTicks++;
        } else {
            matchTicks = 0;
            loggedZoom = false;
            loggedMaphack = false;
            baseZoomAmt = 0.0f;
            baseFov = 0.0f;
            fovOffset = 0;
        }

        // 1) Camera Zoom at ~2s after match start (60 Hz * 120 = 2s)
        if (matchTicks > 120 && camSys) {
            uintptr_t mobaCam = 0;
            if (readMem(camSys + OFF_CAMSYS_MOBA_CAM, mobaCam) && mobaCam) {
                float curZoomAmt = 0.0f, origFov = 0.0f;
                readMem(mobaCam + OFF_MOBACAM_ZOOM_AMT, curZoomAmt);
                readMem(mobaCam + OFF_MOBACAM_ORIG_FOV, origFov);
                if (baseZoomAmt <= 0.01f && curZoomAmt > 0.01f && curZoomAmt < 200.0f) {
                    baseZoomAmt = curZoomAmt;
                }
                if (baseFov <= 0.01f && origFov >= 20.0f && origFov <= 80.0f) {
                    baseFov = origFov;
                }

                uintptr_t mainCam = 0, nativeCam = 0;
                if (readMem(camSys + OFF_CAMSYS_MAIN_CAM, mainCam) && mainCam) {
                    if (!readMem(mainCam + 0x08, nativeCam) || untagPtr(nativeCam) < 0x10000000ULL) {
                        readMem(mainCam + 0x10, nativeCam);
                    }
                }
                if (nativeCam != lastNativeCam) {
                    lastNativeCam = nativeCam;
                    fovOffset = 0;
                }
                if (nativeCam && fovOffset == 0 && baseFov >= 20.0f && baseFov <= 80.0f) {
                    for (uintptr_t off = 0x40; off <= 0x400; off += 4) {
                        float v = 0.0f;
                        if (readMem(nativeCam + off, v) && fabsf(v - baseFov) < 0.05f) {
                            fovOffset = off;
                            break;
                        }
                    }
                }

                float zoomRate = cfgBool("CAM_ZOOM", true) ? cfgFloat("CAM_ZOOM_RATE", 1.5f) : 1.0f;
                if (zoomRate < 1.0f) zoomRate = 1.0f;
                if (zoomRate > 3.0f) zoomRate = 3.0f;

                if (!loggedZoom) {
                    loggedZoom = true;
                    char zb[160];
                    snprintf(zb, sizeof(zb), "LOG:[ExtReader] Zoom init baseZ=%.2f origFov=%.1f fovOff=0x%lx rate=%.2f",
                             baseZoomAmt, baseFov, static_cast<unsigned long>(fovOffset), zoomRate);
                    sendBridgeLine(zb);
                }

                if (baseZoomAmt > 0.01f) {
                    float targetZoomAmt = baseZoomAmt * zoomRate;
                    if (fabsf(curZoomAmt - targetZoomAmt) > 0.05f) {
                        writeMem(mobaCam + OFF_MOBACAM_ZOOM_AMT, targetZoomAmt);
                        uint8_t dirty = 1;
                        writeMem(mobaCam + OFF_MOBACAM_DIRTY, dirty);
                    }
                }
                if (nativeCam && fovOffset != 0 && baseFov >= 20.0f) {
                    float targetFov = baseFov * (1.0f + (zoomRate - 1.0f) * 0.45f);
                    if (targetFov > 85.0f) targetFov = 85.0f;
                    float curFov = 0.0f;
                    if (readMem(nativeCam + fovOffset, curFov) && fabsf(curFov - targetFov) > 0.1f) {
                        writeMem(nativeCam + fovOffset, targetFov);
                    }
                }
            }
        }

        // 2) Maphack at ~3s after match start (only _logicVisible & _meshVisible)
        if (cfgBool("MAPHACK", true) && matchTicks > 180) {
            uintptr_t elemBase = 0x20;
            uintptr_t testA = 0, testB = 0;
            int32_t cA = 0, cB = 0;
            if (readMem(items + 0x20, testA) && untagPtr(testA) > 0x1000000000ULL &&
                readMem(testA + OFF_ACTOR_CAMP, cA) && (cA == 1 || cA == 2)) {
                elemBase = 0x20;
            } else if (readMem(items + 0x28, testB) && untagPtr(testB) > 0x1000000000ULL &&
                       readMem(testB + OFF_ACTOR_CAMP, cB) && (cB == 1 || cB == 2)) {
                elemBase = 0x28;
            }

            if (!loggedMaphack) {
                loggedMaphack = true;
                char b[160];
                snprintf(b, sizeof(b), "LOG:[ExtReader] Maphack start camp=%d heroes=%d off=0x%lx a0=0x%lx",
                         hostCamp, count, static_cast<unsigned long>(elemBase),
                         static_cast<unsigned long>(elemBase == 0x20 ? testA : testB));
                sendBridgeLine(b);
            }
            uint8_t one = 1;
            for (int32_t i = 0; i < count; i++) {
                uintptr_t actor = 0;
                if (!readMem(items + elemBase + static_cast<uintptr_t>(i) * 16, actor) ||
                    untagPtr(actor) < 0x1000000000ULL) continue;
                int32_t camp = 0;
                if (!readMem(actor + OFF_ACTOR_CAMP, camp) || (camp != 1 && camp != 2) || camp == hostCamp) continue;

                uint8_t lv = 0, mv = 0;
                if (readMem(actor + OFF_ACTOR_LOGIC_VIS, lv) && lv == 0) {
                    writeMem(actor + OFF_ACTOR_LOGIC_VIS, one);
                }
                if (readMem(actor + OFF_ACTOR_MESH_VIS, mv) && mv == 0) {
                    writeMem(actor + OFF_ACTOR_MESH_VIS, one);
                }
            }
        }
    }
    return 0;
}
