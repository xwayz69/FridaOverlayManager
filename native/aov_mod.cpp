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

// com.garena.game.kgid ARM64 offsets (from com.garena.game.kgid_dump)
constexpr uintptr_t OFF_KYRIOS_SLOT        = 0xA496040;
constexpr uintptr_t OFF_CAMERASYS_SLOT     = 0xA4F78B0;
constexpr uintptr_t OFF_IL2CPP_STATIC      = 0xB8;

// KyriosFramework fields
constexpr uintptr_t OFF_KF_PLAYER_CENTER   = 0x48;
constexpr uintptr_t OFF_KF_HOST_LOGIC      = 0x50;

// VHostLogic fields
constexpr uintptr_t OFF_VHOST_PLAYER       = 0x08;

// GamePlayerCenter fields
constexpr uintptr_t OFF_GPC_PLAYER_LIST    = 0x20;

// Player / PlayerBase fields
constexpr uintptr_t OFF_PLAYER_ID          = 0x08;
constexpr uintptr_t OFF_PLAYER_CAMP        = 0x30;
constexpr uintptr_t OFF_PLAYER_CAPTAIN     = 0x1A0; // PoolObjHandle<ActorLinker> at 0x198 (+0x08 _handleObj)

// ActorLinker fields
constexpr uintptr_t OFF_ACTOR_LOCATION     = 0x18C; // VInt3 (x, y, z in mm)
constexpr uintptr_t OFF_ACTOR_BVISIBLE     = 0x1DD;
constexpr uintptr_t OFF_ACTOR_FORCE_VIS    = 0x200;
constexpr uintptr_t OFF_ACTOR_CAMP         = 0x22C;
constexpr uintptr_t OFF_ACTOR_VIS_ARR      = 0x508; // bool[] per camp (0x18 + camp - 1)

// CameraSystem fields
constexpr uintptr_t OFF_CAMSYS_MOBA_CAM    = 0x18;
constexpr uintptr_t OFF_CAMSYS_MAIN_CAM    = 0x108;

// Moba_Camera fields
constexpr uintptr_t OFF_MOBACAM_ZOOM_AMT   = 0x90;
constexpr uintptr_t OFF_MOBACAM_ZOOM_RATE  = 0x98;
constexpr uintptr_t OFF_MOBACAM_DIRTY      = 0xDC;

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
        if (strstr(line, "libil2cpp.so")) {
            unsigned long start = 0, off = 0;
            char perms[8]{};
            if (sscanf(line, "%lx-%*lx %7s %lx", &start, perms, &off) == 3) {
                if (!firstBase) firstBase = static_cast<uintptr_t>(start);
                if (off == 0) {
                    lastZeroBase = static_cast<uintptr_t>(start);
                }
                if (perms[2] == 'x' && lastZeroBase != 0) {
                    fclose(fp);
                    return lastZeroBase;
                }
            }
        }
    }
    fclose(fp);
    return lastZeroBase ? lastZeroBase : firstBase;
}

// Resolve MonoSingleton<T>::_instance from MethodInfo slot
uintptr_t readMonoSingleton(uintptr_t il2cppBase, uintptr_t slotOff) {
    uintptr_t slot = 0, method = 0, klass = 0, staticFields = 0, inst = 0;
    if (!readMem(il2cppBase + slotOff, slot) || !slot) return 0;
    if (!readMem(slot, method) || !method) return 0;
    if (!readMem(method + 0x20, klass) || !klass) return 0;
    if (!readMem(klass + OFF_IL2CPP_STATIC, staticFields) || !staticFields) return 0;
    if (!readMem(staticFields + 0x00, inst) || !inst) return 0;
    return inst;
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
                sendBridgeLine("LOG:[ExtReader] Connected (AOV no-inject)");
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

struct Mat4 { float m[16]; };

bool projectWorld(const Mat4& vp, float x, float y, float z, float& outNx, float& outNy) {
    // Unity column-major Matrix4x4: m[0..3]=col0, m[4..7]=col1, m[8..11]=col2, m[12..15]=col3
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

uintptr_t findViewProjOffset(uintptr_t nativeCam, float hx, float hy, float hz, std::string& outLog) {
    if (!nativeCam || (fabsf(hx) < 0.01f && fabsf(hz) < 0.01f)) return 0;
    struct Cand { uintptr_t off; float scale; };
    std::vector<Cand> cands;
    for (uintptr_t off = 0x40; off <= 0x800; off += 4) {
        Mat4 mat{};
        if (!readMem(nativeCam + off, mat)) continue;
        // Reject view/affine matrices whose bottom row is (0, 0, 0, 1)
        if (fabsf(mat.m[3]) < 1e-4f && fabsf(mat.m[7]) < 1e-4f && fabsf(mat.m[11]) < 1e-4f) continue;
        float fx = 0, fy = 0, hxs = 0, hys = 0;
        if (!projectWorld(mat, hx, hy, hz, fx, fy) ||
            !projectWorld(mat, hx, hy + 2.0f, hz, hxs, hys)) continue;
        // Host hero should be near screen center, and head must project cleanly above feet
        if (fx < 0.30f || fx > 0.70f || fy < 0.30f || fy > 0.75f) continue;
        if (hys >= fy - 0.025f || (fy - hys) > 0.25f || fabsf(hxs - fx) > 0.08f) continue;

        // Verify +10m in X and +10m in Z move meaningfully & independently on screen
        float x10 = 0, y10 = 0, z10x = 0, z10y = 0;
        if (!projectWorld(mat, hx + 10.0f, hy, hz, x10, y10) ||
            !projectWorld(mat, hx, hy, hz + 10.0f, z10x, z10y)) continue;
        float dx1 = x10 - fx, dy1 = y10 - fy;
        float dx2 = z10x - fx, dy2 = z10y - fy;
        float d1 = sqrtf(dx1 * dx1 + dy1 * dy1);
        float d2 = sqrtf(dx2 * dx2 + dy2 * dy2);
        float cross = fabsf(dx1 * dy2 - dy1 * dx2);
        if (d1 > 0.08f && d1 < 0.85f && d2 > 0.08f && d2 < 0.85f && cross > 0.01f) {
            cands.push_back({off, d1 + d2});
            if (cands.size() >= 8) break;
        }
    }
    if (cands.empty()) return 0;
    // Prefer candidate with smallest screen-space scale (zoomed render VP over unzoomed culling VP)
    // and on ties prefer the later offset.
    Cand best = cands[0];
    char buf[256];
    int pos = snprintf(buf, sizeof(buf), "LOG:[ExtReader] VP cands(%zu):", cands.size());
    for (const auto& c : cands) {
        pos += snprintf(buf + pos, sizeof(buf) - pos, " 0x%lx(%.2f)",
                        static_cast<unsigned long>(c.off), c.scale);
        if (c.scale <= best.scale + 0.005f) {
            best = c;
        }
    }
    outLog = buf;
    return best.off;
}

struct HeroInfo {
    uintptr_t actor;
    int32_t camp;
    float x, y, z;
};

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
    bool loggedMatch = false;
    bool loggedVp = false;
    uintptr_t vpOffset = 0;
    uintptr_t lastNativeCam = 0;
    float lastZoomApplied = -1.0f;
    uint32_t vpDelayFrames = 0;
    uint32_t diagTicks = 0;

    while (true) {
        usleep(16667); // ~60 Hz
        diagTicks++;

        uintptr_t kf = readMonoSingleton(il2cppBase, OFF_KYRIOS_SLOT);
        uintptr_t camSys = readMonoSingleton(il2cppBase, OFF_CAMERASYS_SLOT);
        if (!kf) {
            loggedMatch = false;
            continue;
        }

        uintptr_t gpc = 0, hostLogic = 0, hostPlayer = 0, listView = 0, innerList = 0, items = 0;
        int32_t count = 0;
        uint32_t hostId = 0;
        int32_t hostCamp = 0;
        uintptr_t hostActor = 0;
        readMem(kf + OFF_KF_PLAYER_CENTER, gpc);
        if (readMem(kf + OFF_KF_HOST_LOGIC, hostLogic) && hostLogic) {
            if (readMem(hostLogic + OFF_VHOST_PLAYER, hostPlayer) && hostPlayer) {
                readMem(hostPlayer + OFF_PLAYER_ID, hostId);
                readMem(hostPlayer + OFF_PLAYER_CAMP, hostCamp);
                readMem(hostPlayer + OFF_PLAYER_CAPTAIN, hostActor);
            }
        }
        if (gpc) {
            if (readMem(gpc + OFF_GPC_PLAYER_LIST, listView) && listView) {
                if (readMem(listView + 0x08, innerList) && innerList) {
                    readMem(innerList + 0x08, items);
                    readMem(innerList + 0x10, count);
                }
            }
        }

        if (!loggedRoot || (!loggedMatch && diagTicks % 300 == 0)) {
            loggedRoot = true;
            uintptr_t p0 = 0, a0 = 0;
            uint32_t pid0 = 0;
            int32_t c0 = 0;
            if (items && count > 0 && readMem(items + 0x18, p0) && p0) {
                readMem(p0 + OFF_PLAYER_ID, pid0);
                readMem(p0 + OFF_PLAYER_CAMP, c0);
                readMem(p0 + OFF_PLAYER_CAPTAIN, a0);
            }
            char b[180];
            snprintf(b, sizeof(b),
                "LOG:[ExtReader] kf=0x%lx cam=0x%lx hp=0x%lx(c=%d,a=0x%lx) cnt=%d p0=0x%lx(c=%d,a=0x%lx)",
                static_cast<unsigned long>(kf), static_cast<unsigned long>(camSys),
                static_cast<unsigned long>(hostPlayer), hostCamp, static_cast<unsigned long>(hostActor),
                count, static_cast<unsigned long>(p0), c0, static_cast<unsigned long>(a0));
            sendBridgeLine(b);
        }

        if (!gpc || !innerList || !items || count <= 0 || count > 20) {
            loggedMatch = false;
            sendBridgeLine("ESP:[]");
            continue;
        }

        float hx = 0, hy = 0, hz = 0;
        bool hasHost = (hostCamp != 0);
        if (hostActor) {
            int32_t vx = 0, vy = 0, vz = 0;
            readMem(hostActor + OFF_ACTOR_LOCATION + 0, vx);
            readMem(hostActor + OFF_ACTOR_LOCATION + 4, vy);
            readMem(hostActor + OFF_ACTOR_LOCATION + 8, vz);
            hx = static_cast<float>(vx) * 0.001f;
            hy = static_cast<float>(vy) * 0.001f;
            hz = static_cast<float>(vz) * 0.001f;
        }
        std::vector<HeroInfo> heroes;
        heroes.reserve(count);

        for (int32_t i = 0; i < count; i++) {
            uintptr_t player = 0;
            if (!readMem(items + 0x18 + static_cast<uintptr_t>(i) * 8, player) || !player) continue;
            uint32_t pid = 0;
            int32_t camp = 0;
            uintptr_t actor = 0;
            readMem(player + OFF_PLAYER_ID, pid);
            readMem(player + OFF_PLAYER_CAMP, camp);
            readMem(player + OFF_PLAYER_CAPTAIN, actor);
            if (!actor) continue;

            int32_t vx = 0, vy = 0, vz = 0;
            readMem(actor + OFF_ACTOR_LOCATION + 0, vx);
            readMem(actor + OFF_ACTOR_LOCATION + 4, vy);
            readMem(actor + OFF_ACTOR_LOCATION + 8, vz);
            float fx = static_cast<float>(vx) * 0.001f;
            float fy = static_cast<float>(vy) * 0.001f;
            float fz = static_cast<float>(vz) * 0.001f;

            if (!hostActor && pid == hostId && hostId != 0) {
                hostCamp = camp;
                hx = fx; hy = fy; hz = fz;
                hasHost = true;
            }
            heroes.push_back({actor, camp, fx, fy, fz});
        }

        if (heroes.empty()) {
            sendBridgeLine("ESP:[]");
            continue;
        }

        bool maphack = cfgBool("MAPHACK", true);
        if (maphack && hasHost) {
            uint8_t one = 1;
            int32_t campIdx = hostCamp - 1;
            for (const auto& h : heroes) {
                if (h.camp != hostCamp) {
                    uint8_t vis = 0, fvis = 0;
                    if (readMem(h.actor + OFF_ACTOR_BVISIBLE, vis) && vis == 0) {
                        writeMem(h.actor + OFF_ACTOR_BVISIBLE, one);
                    }
                    if (readMem(h.actor + OFF_ACTOR_FORCE_VIS, fvis) && fvis == 0) {
                        writeMem(h.actor + OFF_ACTOR_FORCE_VIS, one);
                    }
                    if (campIdx >= 0 && campIdx < 8) {
                        uintptr_t visArr = 0;
                        int32_t arrLen = 0;
                        if (readMem(h.actor + OFF_ACTOR_VIS_ARR, visArr) && visArr &&
                            readMem(visArr + 0x10, arrLen) && campIdx < arrLen) {
                            uint8_t cv = 0;
                            if (readMem(visArr + 0x18 + campIdx, cv) && cv == 0) {
                                writeMem(visArr + 0x18 + campIdx, one);
                            }
                        }
                    }
                }
            }
        }

        float targetZoom = cfgBool("CAM_ZOOM", true) ? cfgFloat("CAM_ZOOM_RATE", 1.5f) : 1.0f;
        if (targetZoom < 1.0f) targetZoom = 1.0f;
        if (targetZoom > 3.0f) targetZoom = 3.0f;
        if (fabsf(targetZoom - lastZoomApplied) > 0.02f) {
            lastZoomApplied = targetZoom;
            vpOffset = 0;
            loggedVp = false;
            vpDelayFrames = 5; // wait a few frames for Moba_Camera to update VP matrix
        }
        if (cfgBool("CAM_ZOOM", true) && camSys) {
            uintptr_t mobaCam = 0;
            if (readMem(camSys + OFF_CAMSYS_MOBA_CAM, mobaCam) && mobaCam) {
                float curZoom = 0.0f;
                if (readMem(mobaCam + OFF_MOBACAM_ZOOM_RATE, curZoom) && fabsf(curZoom - targetZoom) > 0.01f) {
                    writeMem(mobaCam + OFF_MOBACAM_ZOOM_RATE, targetZoom);
                    uint8_t dirty = 1;
                    writeMem(mobaCam + OFF_MOBACAM_DIRTY, dirty);
                }
            }
        }

        if (!cfgBool("ESP_OVERLAY", true) || !camSys) {
            sendBridgeLine("ESP:[]");
            continue;
        }

        uintptr_t mainCam = 0, nativeCam = 0;
        if (!readMem(camSys + OFF_CAMSYS_MAIN_CAM, mainCam) || !mainCam) {
            sendBridgeLine("ESP:[]");
            continue;
        }
        if (!readMem(mainCam + 0x08, nativeCam) || nativeCam < 0x10000000ULL) {
            readMem(mainCam + 0x10, nativeCam);
        }
        if (!nativeCam) {
            sendBridgeLine("ESP:[]");
            continue;
        }

        if (nativeCam != lastNativeCam) {
            lastNativeCam = nativeCam;
            vpOffset = 0;
            loggedVp = false;
            vpDelayFrames = 5;
        }
        if (vpDelayFrames > 0) {
            vpDelayFrames--;
        }
        std::string vpCandLog;
        if (vpOffset == 0 && vpDelayFrames == 0 && hasHost) {
            vpOffset = findViewProjOffset(nativeCam, hx, hy, hz, vpCandLog);
        }
        if (!loggedMatch && hasHost) {
            loggedMatch = true;
            char b[160];
            snprintf(b, sizeof(b), "LOG:[ExtReader] Match camp=%d pos=(%.1f,%.1f,%.1f) nCam=0x%lx vpOff=0x%lx",
                     hostCamp, hx, hy, hz, static_cast<unsigned long>(nativeCam), static_cast<unsigned long>(vpOffset));
            sendBridgeLine(b);
        }
        if (vpOffset != 0 && !loggedVp) {
            loggedVp = true;
            if (!vpCandLog.empty()) sendBridgeLine(vpCandLog);
            char b[96];
            snprintf(b, sizeof(b), "LOG:[ExtReader] VP locked nCam=0x%lx vpOff=0x%lx",
                     static_cast<unsigned long>(nativeCam), static_cast<unsigned long>(vpOffset));
            sendBridgeLine(b);
        }
        if (vpOffset == 0) {
            sendBridgeLine("ESP:[]");
            continue;
        }

        Mat4 vp{};
        if (!readMem(nativeCam + vpOffset, vp)) {
            sendBridgeLine("ESP:[]");
            continue;
        }

        bool skipTeam = cfgBool("ESP_SKIP_TEAM", true);
        float maxDist = cfgFloat("ESP_MAX_DISTANCE", 200.0f);

        std::string out = "ESP:[";
        bool first = true;
        char item[200];
        for (const auto& h : heroes) {
            if (skipTeam && hasHost && h.camp == hostCamp) continue;
            float dx = h.x - hx, dy = h.y - hy, dz = h.z - hz;
            float dist = sqrtf(dx * dx + dy * dy + dz * dz);
            if (hasHost && dist > maxDist) continue;

            float fx = 0, fy = 0, hxScreen = 0, hyScreen = 0;
            if (!projectWorld(vp, h.x, h.y, h.z, fx, fy)) continue;
            if (!projectWorld(vp, h.x, h.y + 2.0f, h.z, hxScreen, hyScreen)) continue;

            float boxH = fabsf(fy - hyScreen);
            if (boxH < 0.05f) boxH = 0.05f;
            if (boxH > 0.30f) boxH = 0.30f;
            float boxW = boxH * 0.55f;
            float cy = (fy + hyScreen) * 0.5f;

            if (fx >= -1.2f && fx <= 2.2f && cy >= -1.2f && cy <= 2.2f) {
                const char* col = (hasHost && h.camp == hostCamp) ? "#38BDF8" : "#EF4444";
                int n = snprintf(item, sizeof(item),
                    "%s{\"norm\":true,\"x\":%.4f,\"y\":%.4f,\"w\":%.4f,\"h\":%.4f,\"color\":\"%s\",\"label\":\"Enemy [%dm]\"}",
                    first ? "" : ",", fx, cy, boxW, boxH, col, static_cast<int>(dist));
                if (n > 0) out.append(item, n);
                first = false;
            }
        }
        out.push_back(']');
        sendBridgeLine(out);
    }
    return 0;
}
