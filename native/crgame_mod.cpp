#include <arpa/inet.h>
#include <dlfcn.h>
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

inline bool isValidPtr(uintptr_t p) {
    return p > 0x10000000ULL && p < 0x0000800000000000ULL;
}

template <typename T>
inline T rd(uintptr_t addr) {
    return *reinterpret_cast<const volatile T*>(addr);
}

template <typename T>
inline void wr(uintptr_t addr, const T& val) {
    *reinterpret_cast<volatile T*>(addr) = val;
}

// IL2CPP C API function pointers
typedef void* (*fn_il2cpp_domain_get)();
typedef const void** (*fn_il2cpp_domain_get_assemblies)(const void* domain, size_t* size);
typedef const void* (*fn_il2cpp_assembly_get_image)(const void* assembly);
typedef const char* (*fn_il2cpp_image_get_name)(const void* image);
typedef void* (*fn_il2cpp_class_from_name)(const void* image, const char* ns, const char* name);
typedef void* (*fn_il2cpp_class_get_field_from_name)(void* klass, const char* name);
typedef void (*fn_il2cpp_field_static_get_value)(void* field, void* value);
typedef const char* (*fn_il2cpp_class_get_name)(void* klass);
typedef void* (*fn_il2cpp_object_get_class)(void* obj);
typedef void* (*fn_il2cpp_thread_attach)(void* domain);

fn_il2cpp_domain_get p_domain_get = nullptr;
fn_il2cpp_domain_get_assemblies p_domain_get_assemblies = nullptr;
fn_il2cpp_assembly_get_image p_assembly_get_image = nullptr;
fn_il2cpp_image_get_name p_image_get_name = nullptr;
fn_il2cpp_class_from_name p_class_from_name = nullptr;
fn_il2cpp_class_get_field_from_name p_class_get_field_from_name = nullptr;
fn_il2cpp_field_static_get_value p_field_static_get_value = nullptr;
fn_il2cpp_class_get_name p_class_get_name = nullptr;
fn_il2cpp_object_get_class p_object_get_class = nullptr;
fn_il2cpp_thread_attach p_thread_attach = nullptr;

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
                sendBridgeLine("LOG:[CRGame] Config synced from UI!");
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
                sendBridgeLine("LOG:[CRGame] Native .so connected!");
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

bool initIl2cppApi() {
    void* h = dlopen("libil2cpp.so", RTLD_NOLOAD);
    if (!h) return false;
    p_domain_get = reinterpret_cast<fn_il2cpp_domain_get>(dlsym(h, "il2cpp_domain_get"));
    p_domain_get_assemblies = reinterpret_cast<fn_il2cpp_domain_get_assemblies>(dlsym(h, "il2cpp_domain_get_assemblies"));
    p_assembly_get_image = reinterpret_cast<fn_il2cpp_assembly_get_image>(dlsym(h, "il2cpp_assembly_get_image"));
    p_image_get_name = reinterpret_cast<fn_il2cpp_image_get_name>(dlsym(h, "il2cpp_image_get_name"));
    p_class_from_name = reinterpret_cast<fn_il2cpp_class_from_name>(dlsym(h, "il2cpp_class_from_name"));
    p_class_get_field_from_name = reinterpret_cast<fn_il2cpp_class_get_field_from_name>(dlsym(h, "il2cpp_class_get_field_from_name"));
    p_field_static_get_value = reinterpret_cast<fn_il2cpp_field_static_get_value>(dlsym(h, "il2cpp_field_static_get_value"));
    p_class_get_name = reinterpret_cast<fn_il2cpp_class_get_name>(dlsym(h, "il2cpp_class_get_name"));
    p_object_get_class = reinterpret_cast<fn_il2cpp_object_get_class>(dlsym(h, "il2cpp_object_get_class"));
    p_thread_attach = reinterpret_cast<fn_il2cpp_thread_attach>(dlsym(h, "il2cpp_thread_attach"));
    return p_domain_get && p_domain_get_assemblies && p_assembly_get_image &&
           p_image_get_name && p_class_from_name && p_class_get_field_from_name &&
           p_field_static_get_value && p_class_get_name && p_object_get_class;
}

const void* findImageByName(const char* targetName) {
    void* domain = p_domain_get();
    if (!domain) return nullptr;
    size_t count = 0;
    const void** assemblies = p_domain_get_assemblies(domain, &count);
    if (!assemblies) return nullptr;
    for (size_t i = 0; i < count; i++) {
        const void* img = p_assembly_get_image(assemblies[i]);
        if (!img) continue;
        const char* name = p_image_get_name(img);
        if (name && strstr(name, targetName)) return img;
    }
    return nullptr;
}

// BoundedCollection<FixedPoint64> layout (ProjectCR.Core.Runtime)
// 0x10: m_Min (int64), 0x18: m_Max (int64), 0x20: m_BaseValue (int64)
// 0x48: m_CachedValue (int64), 0x50: m_IsDirty (uint8)
void setBoundedFp(uintptr_t bc, int64_t val, bool setMinMaxZero = false) {
    if (!isValidPtr(bc)) return;
    if (setMinMaxZero) {
        wr<int64_t>(bc + 0x10, 0);
    }
    wr<int64_t>(bc + 0x20, val);
    wr<int64_t>(bc + 0x48, val);
    wr<uint8_t>(bc + 0x50, 0);
}

// Dictionary<int, BoundedCollection<FixedPoint64>>
// entries at +0x18, count at +0x20
// Entry: int32 hashCode (+0x00), int32 next (+0x04), int32 key (+0x08), int32 pad (+0x0C), uintptr_t value (+0x10) -> size 24
int applyPlayerAttributes(uintptr_t attrComp, bool autoShoot, bool unliStam, bool antiTackle) {
    if (!isValidPtr(attrComp)) return 0;
    uintptr_t dict = rd<uintptr_t>(attrComp + 0x28); // m_BoundedCollections
    if (!isValidPtr(dict)) return 0;
    uintptr_t entries = rd<uintptr_t>(dict + 0x18);
    int32_t count = rd<int32_t>(dict + 0x20);
    if (!isValidPtr(entries) || count <= 0 || count > 256) return 0;

    int modified = 0;
    for (int32_t i = 0; i < count; i++) {
        uintptr_t e = entries + 0x20 + static_cast<uintptr_t>(i) * 24;
        int32_t hash = rd<int32_t>(e + 0x00);
        if (hash < 0) continue;
        int32_t key = rd<int32_t>(e + 0x08);
        uintptr_t bc = rd<uintptr_t>(e + 0x10);
        if (!isValidPtr(bc)) continue;

        if (unliStam) {
            if (key == 6001 || key == 6002) { // CurrentStamina_LV3 / CurrentEnergy_LV3
                int64_t maxVal = rd<int64_t>(bc + 0x18);
                if (maxVal <= 0) maxVal = 100LL * FP_ONE;
                setBoundedFp(bc, maxVal);
                modified++;
            } else if (key == 3037 || key == 3038 || key == 3039 || key == 3044) { // Stamina/Energy Recovery
                setBoundedFp(bc, 100LL * FP_ONE);
                modified++;
            }
        }

        if (autoShoot) {
            if (key == 2005 || key == 2007 || key == 2013) { // ShootAccuracy FA/SA/TA
                setBoundedFp(bc, 100LL * FP_ONE);
                modified++;
            } else if (key == 3005 || key == 3007 || key == 3012 || key == 3009) { // Scatter Angle / AccuDecrease -> 0
                setBoundedFp(bc, 0, true);
                modified++;
            } else if (key == 3006 || key == 3008) { // Shoot Strength Ratio
                setBoundedFp(bc, 2LL * FP_ONE);
                modified++;
            }
        }

        if (antiTackle) {
            if (key == 2002 || key == 2003 || key == 2004 || key == 2024 || key == 2025 ||
                key == 3004 || key == 3014 || key == 3016 || key == 3040 || key == 3045) {
                setBoundedFp(bc, 999LL * FP_ONE);
                modified++;
            } else if (key == 3002 || key == 3015 || key == 3017 || key == 3049) { // HardReduceTime
                setBoundedFp(bc, 10LL * FP_ONE);
                modified++;
            } else if (key == 3003) { // DribbleDecrease -> 0
                setBoundedFp(bc, 0, true);
                modified++;
            }
        }
    }
    return modified;
}

void* modWorkerThread(void*) {
    while (!initIl2cppApi()) {
        sleep(1);
    }
    if (p_thread_attach && p_domain_get) {
        p_thread_attach(p_domain_get());
    }
    sendBridgeLine("LOG:[CRGame] IL2CPP API ready");

    void* gameMainMasterField = nullptr;
    bool loggedMatch = false;

    while (true) {
        usleep(50000); // 20 Hz

        if (!gameMainMasterField) {
            const void* coreUnityImg = findImageByName("ProjectCR.CoreUnity.Runtime");
            if (coreUnityImg) {
                void* gmKlass = p_class_from_name(coreUnityImg, "ProjectCR.CoreUnity.Runtime", "GameMain");
                if (gmKlass) {
                    gameMainMasterField = p_class_get_field_from_name(gmKlass, "<Master>k__BackingField");
                }
            }
            if (!gameMainMasterField) continue;
        }

        uintptr_t master = 0;
        p_field_static_get_value(gameMainMasterField, &master);
        if (!isValidPtr(master)) {
            loggedMatch = false;
            continue;
        }

        uintptr_t currentGame = rd<uintptr_t>(master + 0x38); // CRGameMode
        if (!isValidPtr(currentGame)) {
            loggedMatch = false;
            continue;
        }

        uintptr_t logicWorld = rd<uintptr_t>(currentGame + 0x10);
        uintptr_t viewWorld = rd<uintptr_t>(currentGame + 0x18);
        if (!isValidPtr(logicWorld) || !isValidPtr(viewWorld)) continue;

        uintptr_t inputSys = rd<uintptr_t>(viewWorld + 0x48);
        uintptr_t entitySys = rd<uintptr_t>(logicWorld + 0x40);
        if (!isValidPtr(inputSys) || !isValidPtr(entitySys)) continue;

        uint32_t localEntityId = rd<uint32_t>(inputSys + 0x24); // m_CurrentInputEntityId
        if (localEntityId == 0) continue;

        uintptr_t entitiesList = rd<uintptr_t>(entitySys + 0x30); // m_EntitiesCollection
        if (!isValidPtr(entitiesList)) continue;

        uintptr_t items = rd<uintptr_t>(entitiesList + 0x10);
        int32_t size = rd<int32_t>(entitiesList + 0x18);
        if (!isValidPtr(items) || size <= 0 || size > 256) continue;

        bool autoShoot = cfgBool("AUTO_SHOOT_GOAL", true);
        bool unliStam = cfgBool("UNLI_STAMINA_SKILL", true);
        bool antiTackle = cfgBool("ANTI_TACKLE_BALL", true);

        for (int32_t i = 0; i < size; i++) {
            uintptr_t ent = rd<uintptr_t>(items + 0x20 + static_cast<uintptr_t>(i) * 8);
            if (!isValidPtr(ent)) continue;
            uint32_t entId = rd<uint32_t>(ent + 0x28); // LogicEntityBase.ID
            if (entId != localEntityId) continue;

            uintptr_t compList = rd<uintptr_t>(ent + 0x18); // m_ComponentsCollection
            if (!isValidPtr(compList)) break;
            uintptr_t cItems = rd<uintptr_t>(compList + 0x10);
            int32_t cSize = rd<int32_t>(compList + 0x18);
            if (!isValidPtr(cItems) || cSize <= 0 || cSize > 128) break;

            for (int32_t c = 0; c < cSize; c++) {
                uintptr_t comp = rd<uintptr_t>(cItems + 0x20 + static_cast<uintptr_t>(c) * 8);
                if (!isValidPtr(comp)) continue;
                void* klass = p_object_get_class(reinterpret_cast<void*>(comp));
                if (!klass) continue;
                const char* cname = p_class_get_name(klass);
                if (cname && strcmp(cname, "PlayerAttributeComponent") == 0) {
                    int modCount = applyPlayerAttributes(comp, autoShoot, unliStam, antiTackle);
                    if (!loggedMatch && modCount > 0) {
                        loggedMatch = true;
                        char b[112];
                        snprintf(b, sizeof(b), "LOG:[CRGame] LocalPlayer#%u active (%d attrs)", localEntityId, modCount);
                        sendBridgeLine(b);
                    }
                    break;
                }
            }
            break;
        }
    }
    return nullptr;
}

__attribute__((constructor))
void onModLoaded() {
    pthread_t t1, t2;
    pthread_create(&t1, nullptr, bridgeThread, nullptr);
    pthread_detach(t1);
    pthread_create(&t2, nullptr, modWorkerThread, nullptr);
    pthread_detach(t2);
}

} // namespace
