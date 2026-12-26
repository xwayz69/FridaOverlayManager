#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <jni.h>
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

namespace {

constexpr int BRIDGE_PORT = 27055;

std::atomic<bool> g_started{false};
std::atomic<bool> g_autoDumped{false};

std::mutex g_sockMutex;
int g_sockFd = -1;

std::mutex g_cfgMutex;
std::unordered_map<std::string, std::string> g_cfg;

bool cfgBool(const char* key, bool defVal) {
    std::lock_guard<std::mutex> lk(g_cfgMutex);
    auto it = g_cfg.find(key);
    if (it == g_cfg.end()) return defVal;
    return it->second == "true" || it->second == "1";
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
    uintptr_t base = 0;
    while (fgets(line, sizeof(line), fp)) {
        if (strstr(line, modName)) {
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

// Minimal IL2CPP C-API types resolved dynamically on demand
struct Il2CppDomain;
struct Il2CppAssembly;
struct Il2CppImage;
struct Il2CppClass;
struct FieldInfo;
struct MethodInfo {
    uintptr_t methodPointer;
};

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
    if (!il2cppBase) {
        sendLog("[LibToolBridge] libil2cpp.so belum ter-load!");
        return;
    }
    if (!g_il2cpp.resolve()) {
        sendLog("[LibToolBridge] Gagal resolve API il2cpp_* (mungkin stripped/obfuscated)");
        return;
    }
    Il2CppDomain* domain = g_il2cpp.domain_get();
    if (!domain) {
        sendLog("[LibToolBridge] il2cpp_domain_get() == null (belum siap)");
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
        sendLog("[LibToolBridge] Tidak ada assembly ditemukan (asmCount=0)");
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
                    const char* fname = g_il2cpp.field_get_name(f);
                    size_t foff = g_il2cpp.field_get_offset(f);
                    fprintf(fp, "  // field: %s +0x%zx\n", fname ? fname : "?", foff);
                }
            }
            if (g_il2cpp.class_get_methods && g_il2cpp.method_get_name) {
                void* mIter = nullptr;
                const MethodInfo* m = nullptr;
                while ((m = g_il2cpp.class_get_methods(klass, &mIter)) != nullptr) {
                    const char* mname = g_il2cpp.method_get_name(m);
                    uintptr_t rva = (m->methodPointer > il2cppBase) ? (m->methodPointer - il2cppBase) : 0;
                    fprintf(fp, "  // method: %s RVA=0x%lx\n",
                            mname ? mname : "?", static_cast<unsigned long>(rva));
                }
            }
            fprintf(fp, "} }\n\n");
        }
    }

    fclose(fp);
    sendLog("[LibToolBridge] Dump selesai! %zu classes -> %s", totalClasses, outPath.c_str());
}

void probeClassSafe(const std::string& targetName, uintptr_t il2cppBase) {
    if (!il2cppBase || !g_il2cpp.resolve()) {
        sendLog("[LibToolBridge] Probe gagal: il2cpp belum siap");
        return;
    }
    Il2CppDomain* domain = g_il2cpp.domain_get();
    if (!domain) {
        sendLog("[LibToolBridge] Probe gagal: domain null");
        return;
    }
    size_t asmCount = 0;
    const Il2CppAssembly** asms = g_il2cpp.domain_get_assemblies(domain, &asmCount);
    if (!asms) return;

    int hits = 0;
    for (size_t i = 0; i < asmCount && hits < 3; i++) {
        const Il2CppImage* img = g_il2cpp.assembly_get_image(asms[i]);
        if (!img) continue;
        size_t clsCount = g_il2cpp.image_get_class_count(img);
        for (size_t c = 0; c < clsCount && hits < 3; c++) {
            const Il2CppClass* klass = g_il2cpp.image_get_class(img, c);
            if (!klass) continue;
            const char* name = g_il2cpp.class_get_name(klass);
            if (!name || strcmp(name, targetName.c_str()) != 0) continue;
            hits++;
            sendLog("[Probe] Found %s", name);
            if (g_il2cpp.class_get_fields && g_il2cpp.field_get_name && g_il2cpp.field_get_offset) {
                void* fIter = nullptr;
                FieldInfo* f = nullptr;
                int fc = 0;
                while ((f = g_il2cpp.class_get_fields(klass, &fIter)) != nullptr && fc < 12) {
                    sendLog("  F: %s +0x%zx", g_il2cpp.field_get_name(f), g_il2cpp.field_get_offset(f));
                    fc++;
                }
            }
            if (g_il2cpp.class_get_methods && g_il2cpp.method_get_name) {
                void* mIter = nullptr;
                const MethodInfo* m = nullptr;
                int mc = 0;
                while ((m = g_il2cpp.class_get_methods(klass, &mIter)) != nullptr && mc < 12) {
                    uintptr_t rva = (m->methodPointer > il2cppBase) ? (m->methodPointer - il2cppBase) : 0;
                    sendLog("  M: %s RVA=0x%lx", g_il2cpp.method_get_name(m), static_cast<unsigned long>(rva));
                    mc++;
                }
            }
        }
    }
    if (hits == 0) sendLog("[Probe] Class '%s' tidak ditemukan", targetName.c_str());
}

void handleIncomingCommand(const std::string& cmd, const std::string& pkg, uintptr_t il2cppBase) {
    if (cmd.rfind("CMD:SET:", 0) == 0) {
        std::string kv = cmd.substr(8);
        size_t eq = kv.find('=');
        if (eq != std::string::npos) {
            std::string k = kv.substr(0, eq);
            std::string v = kv.substr(eq + 1);
            std::lock_guard<std::mutex> lk(g_cfgMutex);
            g_cfg[k] = v;
        }
    } else if (cmd == "CMD:STATUS") {
        bool apiOk = (il2cppBase != 0) && g_il2cpp.resolve();
        sendLog("[LibToolBridge] pid=%d pkg=%s il2cpp=0x%lx api=%s",
                static_cast<int>(getpid()), pkg.c_str(),
                static_cast<unsigned long>(il2cppBase), apiOk ? "READY" : "WAIT");
    } else if (cmd == "CMD:DUMP_IL2CPP") {
        dumpIl2cppSafe(pkg, il2cppBase);
    } else if (cmd.rfind("CMD:PROBE_CLASS:", 0) == 0) {
        probeClassSafe(cmd.substr(16), il2cppBase);
    }
}

int connectBridge() {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    struct timeval tv{};
    tv.tv_sec = 0;
    tv.tv_usec = 200000; // 200ms recv timeout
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
    // Let the loader and game initialize cleanly before doing anything
    sleep(2);

    std::string pkg = getSelfPackage();
    if (pkg.rfind("com.google.android.gms", 0) == 0 ||
        pkg.rfind("com.android.vending", 0) == 0 ||
        pkg.rfind("com.sherrytse.parallel", 0) == 0) {
        return nullptr;
    }

    uintptr_t lastIl2cpp = 0;
    std::string rxBuf;

    while (true) {
        uintptr_t il2cppBase = findSelfModuleBase("libil2cpp.so");
        if (il2cppBase == 0) {
            usleep(500000);
            continue;
        }

        {
            std::lock_guard<std::mutex> lk(g_sockMutex);
            if (g_sockFd < 0) {
                g_sockFd = connectBridge();
                if (g_sockFd >= 0) {
                    std::string hello = "LOG:[LibToolBridge] Connected! pid=" +
                                        std::to_string(getpid()) + " pkg=" + pkg +
                                        " il2cpp=0x";
                    char hex[32];
                    snprintf(hex, sizeof(hex), "%lx", static_cast<unsigned long>(il2cppBase));
                    hello += hex;
                    hello += "\n";
                    send(g_sockFd, hello.data(), hello.size(), MSG_NOSIGNAL);
                    lastIl2cpp = il2cppBase;
                    rxBuf.clear();
                }
            }
        }

        if (il2cppBase != 0 && il2cppBase != lastIl2cpp) {
            lastIl2cpp = il2cppBase;
            sendLog("[LibToolBridge] libil2cpp.so detected at 0x%lx",
                    static_cast<unsigned long>(il2cppBase));
        }

        if (il2cppBase != 0 && cfgBool("AUTO_DUMP", false) && !g_autoDumped.exchange(true)) {
            dumpIl2cppSafe(pkg, il2cppBase);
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
                    if (!line.empty()) {
                        handleIncomingCommand(line, pkg, il2cppBase);
                    }
                }
            } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                std::lock_guard<std::mutex> lk(g_sockMutex);
                if (g_sockFd == curFd) {
                    close(g_sockFd);
                    g_sockFd = -1;
                }
            }
        } else {
            usleep(1000000); // 1s retry when MaximGimang Injektor is not listening yet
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
