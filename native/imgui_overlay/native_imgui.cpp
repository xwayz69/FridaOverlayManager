#include <jni.h>
#include <errno.h>
#include <float.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include <android/keycodes.h>
#include <android/log.h>
#include <GLES3/gl3.h>

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_opengl3.h"

#include "Includes/InputBridge.h"
#include "Includes/LogoData.h"
#define LOGE(...) ((void)__android_log_print(ANDROID_LOG_ERROR, "MaximImGui", __VA_ARGS__))

namespace {

using namespace input_bridge;

pthread_mutex_t g_ContextMutex = PTHREAD_MUTEX_INITIALIZER;
jlong g_ActiveViewId = 0;
bool g_ContextCreated = false;
bool g_RendererInitialized = false;
bool g_TransparentOverlay = false;
bool g_TransparentSurface = false;
bool g_ClampWindowNextFrame = false;
int g_Width = 0;
int g_Height = 0;
float g_Scale = 2.0f;
double g_Time = 0.0;
char g_IniPath[512] = {0};

bool g_MenuVisible = true;
GLuint g_LogoTexture = 0;

struct CfgItem {
    std::string key;
    bool isBool;
    bool bVal;
    float fVal;
    float minVal;
    float maxVal;
};

std::mutex g_BridgeMutex;
std::vector<CfgItem> g_CfgItems;
std::deque<std::string> g_LogLines;
std::vector<std::string> g_OutEvents;
bool g_EspSnaplines = true;
bool g_EspSkeleton = true;
bool g_LogAutoScroll = true;

void pushEventLocked(const std::string& ev) {
    g_OutEvents.push_back(ev);
}

void CreateLogoTexture() {
    if (g_LogoTexture != 0) return;
    glGenTextures(1, &g_LogoTexture);
    glBindTexture(GL_TEXTURE_2D, g_LogoTexture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, kLogoWidth, kLogoHeight, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, kLogoRgba);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void DestroyLogoTexture() {
    if (g_LogoTexture != 0) {
        glDeleteTextures(1, &g_LogoTexture);
        g_LogoTexture = 0;
    }
}

void ApplyMaximTheme(ImGuiStyle& style) {
    ImGui::StyleColorsDark(&style);
    ImVec4* colors = style.Colors;

    const ImVec4 bgDark       = ImVec4(0.06f, 0.06f, 0.08f, 0.95f);
    const ImVec4 bgCard       = ImVec4(0.10f, 0.10f, 0.13f, 0.95f);
    const ImVec4 frameDark    = ImVec4(0.14f, 0.14f, 0.18f, 1.00f);
    const ImVec4 frameHover   = ImVec4(0.24f, 0.20f, 0.08f, 1.00f);
    const ImVec4 frameActive  = ImVec4(0.32f, 0.25f, 0.07f, 1.00f);
    const ImVec4 maximYellow  = ImVec4(1.00f, 0.84f, 0.00f, 1.00f);
    const ImVec4 maximAmber   = ImVec4(1.00f, 0.62f, 0.00f, 1.00f);
    const ImVec4 racingRed    = ImVec4(0.82f, 0.11f, 0.11f, 1.00f);
    const ImVec4 racingRedDim = ImVec4(0.45f, 0.07f, 0.07f, 0.95f);

    colors[ImGuiCol_Text]                  = ImVec4(0.97f, 0.97f, 0.98f, 1.00f);
    colors[ImGuiCol_TextDisabled]          = ImVec4(0.55f, 0.56f, 0.60f, 1.00f);
    colors[ImGuiCol_WindowBg]              = bgDark;
    colors[ImGuiCol_ChildBg]               = bgCard;
    colors[ImGuiCol_PopupBg]               = ImVec4(0.08f, 0.08f, 0.11f, 0.97f);
    colors[ImGuiCol_Border]                = ImVec4(1.00f, 0.80f, 0.00f, 0.60f);
    colors[ImGuiCol_BorderShadow]          = ImVec4(0.00f, 0.00f, 0.00f, 0.40f);
    colors[ImGuiCol_FrameBg]               = frameDark;
    colors[ImGuiCol_FrameBgHovered]        = frameHover;
    colors[ImGuiCol_FrameBgActive]         = frameActive;
    colors[ImGuiCol_TitleBg]               = racingRedDim;
    colors[ImGuiCol_TitleBgActive]         = racingRed;
    colors[ImGuiCol_TitleBgCollapsed]      = ImVec4(0.10f, 0.06f, 0.06f, 0.90f);
    colors[ImGuiCol_MenuBarBg]             = bgCard;
    colors[ImGuiCol_ScrollbarBg]           = ImVec4(0.05f, 0.05f, 0.07f, 0.80f);
    colors[ImGuiCol_ScrollbarGrab]         = ImVec4(0.35f, 0.30f, 0.12f, 1.00f);
    colors[ImGuiCol_ScrollbarGrabHovered]  = maximAmber;
    colors[ImGuiCol_ScrollbarGrabActive]   = maximYellow;
    colors[ImGuiCol_CheckMark]             = maximYellow;
    colors[ImGuiCol_SliderGrab]            = maximYellow;
    colors[ImGuiCol_SliderGrabActive]      = maximAmber;
    colors[ImGuiCol_Button]                = ImVec4(0.18f, 0.15f, 0.07f, 1.00f);
    colors[ImGuiCol_ButtonHovered]         = ImVec4(0.95f, 0.72f, 0.00f, 0.85f);
    colors[ImGuiCol_ButtonActive]          = racingRed;
    colors[ImGuiCol_Header]                = ImVec4(0.28f, 0.22f, 0.07f, 0.90f);
    colors[ImGuiCol_HeaderHovered]         = ImVec4(0.85f, 0.65f, 0.00f, 0.75f);
    colors[ImGuiCol_HeaderActive]          = racingRed;
    colors[ImGuiCol_Separator]             = ImVec4(0.85f, 0.16f, 0.12f, 0.55f);
    colors[ImGuiCol_SeparatorHovered]      = maximYellow;
    colors[ImGuiCol_SeparatorActive]       = maximAmber;
    colors[ImGuiCol_ResizeGrip]            = ImVec4(1.00f, 0.84f, 0.00f, 0.45f);
    colors[ImGuiCol_ResizeGripHovered]     = maximYellow;
    colors[ImGuiCol_ResizeGripActive]      = racingRed;
    colors[ImGuiCol_Tab]                   = ImVec4(0.16f, 0.13f, 0.08f, 1.00f);
    colors[ImGuiCol_TabHovered]            = ImVec4(0.85f, 0.65f, 0.00f, 0.80f);
    colors[ImGuiCol_TabSelected]           = racingRed;
    colors[ImGuiCol_TextSelectedBg]        = ImVec4(1.00f, 0.84f, 0.00f, 0.30f);

    style.WindowTitleAlign = ImVec2(0.5f, 0.5f);
    style.WindowBorderSize = 1.5f;
    style.FrameBorderSize  = 1.0f;
    style.FrameRounding    = 6.0f;
    style.GrabRounding     = 6.0f;
    style.WindowRounding   = 8.0f;
    style.TouchExtraPadding = ImVec2(4.0f, 4.0f);
}

void DestroyImGuiLocked() {
    input_bridge::ResetAll();
    DestroyLogoTexture();

    if (g_RendererInitialized) {
        ImGui_ImplOpenGL3_Shutdown();
        g_RendererInitialized = false;
    }
    if (g_ContextCreated) {
        ImGui::DestroyContext();
        g_ContextCreated = false;
    }
    g_ActiveViewId = 0;
}

double GetMonotonicTimeSeconds() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

void RenderUI() {
    if (!g_MenuVisible) {
        return;
    }

    float maxWinW = (g_Width > 0) ? ImMax(200.0f, (float)g_Width - 24.0f) : 340.0f * g_Scale;
    float maxWinH = (g_Height > 0) ? ImMax(180.0f, (float)g_Height - 32.0f) : 310.0f * g_Scale;
    ImVec2 defaultPos(18.0f * g_Scale, 28.0f * g_Scale);
    if (g_Width > 0 && defaultPos.x > (float)g_Width - 200.0f) defaultPos.x = 12.0f;
    if (g_Height > 0 && defaultPos.y > (float)g_Height - 180.0f) defaultPos.y = 16.0f;

    ImGui::SetNextWindowPos(defaultPos, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(
            ImVec2(ImMin(330.0f * g_Scale, maxWinW), ImMin(300.0f * g_Scale, maxWinH)),
            ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowCollapsed(false, ImGuiCond_Always);

    bool open = true;
    ImGui::Begin("MAXIM GIMANG INJEKTOR", &open, ImGuiWindowFlags_NoCollapse);
    if (!open) {
        g_MenuVisible = false;
        std::lock_guard<std::mutex> lk(g_BridgeMutex);
        pushEventLocked("MINIMIZE");
    }

    if (g_ClampWindowNextFrame && g_Width > 0 && g_Height > 0) {
        g_ClampWindowNextFrame = false;
        ImVec2 pos = ImGui::GetWindowPos();
        ImVec2 size = ImGui::GetWindowSize();
        float clampedW = ImMin(size.x, ImMax(200.0f, (float)g_Width - 16.0f));
        float clampedH = ImMin(size.y, ImMax(180.0f, (float)g_Height - 16.0f));
        if (clampedW != size.x || clampedH != size.y) {
            ImGui::SetWindowSize(ImVec2(clampedW, clampedH));
            size = ImVec2(clampedW, clampedH);
        }
        float minVisible = ImMin(48.0f * g_Scale, ImMin(size.x, size.y));
        float clampedX = ImClamp(pos.x, -size.x + minVisible, (float)g_Width - minVisible);
        float clampedY = ImClamp(pos.y, 0.0f, (float)g_Height - minVisible);
        if (clampedX != pos.x || clampedY != pos.y) {
            ImGui::SetWindowPos(ImVec2(clampedX, clampedY));
        }
    }

    // Header row with Maxim logo
    if (g_LogoTexture != 0) {
        ImGui::Image((ImTextureID)(uintptr_t)g_LogoTexture, ImVec2(24.0f * g_Scale, 24.0f * g_Scale));
        ImGui::SameLine();
    }
    ImGuiIO& io = ImGui::GetIO();
    ImGui::TextColored(ImVec4(1.0f, 0.84f, 0.0f, 1.0f), "MaximGimang  |  %.0f FPS", io.Framerate);
    ImGui::Separator();

    const float footerH = 38.0f * g_Scale;
    if (ImGui::BeginTabBar("##MaximTabs")) {
        if (ImGui::BeginTabItem("ESP")) {
            ImGui::BeginChild("##EspBody", ImVec2(0, -footerH), false);
            std::lock_guard<std::mutex> lk(g_BridgeMutex);
            for (auto& item : g_CfgItems) {
                if (item.key.rfind("ESP_", 0) != 0) continue;
                if (item.isBool) {
                    if (ImGui::Checkbox(item.key.c_str(), &item.bVal)) {
                        pushEventLocked("SET:" + item.key + "=" + (item.bVal ? "true" : "false"));
                    }
                } else {
                    if (ImGui::SliderFloat(item.key.c_str(), &item.fVal, item.minVal, item.maxVal, "%.1f")) {
                        char buf[64];
                        snprintf(buf, sizeof(buf), "%.2f", item.fVal);
                        pushEventLocked("SET:" + item.key + "=" + buf);
                    }
                }
            }
            if (ImGui::Checkbox("ESP_SNAPLINES", &g_EspSnaplines)) {
                pushEventLocked(std::string("ESP_SNAPLINES=") + (g_EspSnaplines ? "true" : "false"));
            }
            if (ImGui::Checkbox("ESP_SKELETON", &g_EspSkeleton)) {
                pushEventLocked(std::string("ESP_SKELETON=") + (g_EspSkeleton ? "true" : "false"));
            }
            ImGui::EndChild();
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Fitur")) {
            ImGui::BeginChild("##FiturBody", ImVec2(0, -footerH), false);
            std::lock_guard<std::mutex> lk(g_BridgeMutex);
            if (g_CfgItems.empty()) {
                ImGui::TextDisabled("Belum ada fitur terhubung.");
            }
            for (auto& item : g_CfgItems) {
                if (item.key.rfind("ESP_", 0) == 0) continue;
                if (item.isBool) {
                    if (ImGui::Checkbox(item.key.c_str(), &item.bVal)) {
                        pushEventLocked("SET:" + item.key + "=" + (item.bVal ? "true" : "false"));
                    }
                } else {
                    const char* fmt = (item.maxVal <= 2.0f) ? "%.2f" : "%.1f";
                    if (ImGui::SliderFloat(item.key.c_str(), &item.fVal, item.minVal, item.maxVal, fmt)) {
                        char buf[64];
                        snprintf(buf, sizeof(buf), "%.2f", item.fVal);
                        pushEventLocked("SET:" + item.key + "=" + buf);
                    }
                }
            }
            ImGui::EndChild();
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Log")) {
            ImGui::BeginChild("##LogBody", ImVec2(0, -footerH), false);
            {
                std::lock_guard<std::mutex> lk(g_BridgeMutex);
                if (ImGui::Button("Clear Log")) {
                    g_LogLines.clear();
                }
                ImGui::SameLine();
                ImGui::Checkbox("Auto-scroll", &g_LogAutoScroll);
                ImGui::Separator();
                ImGui::BeginChild("##LogScroll", ImVec2(0, 0), true, 0);
                for (const auto& l : g_LogLines) {
                    ImGui::TextWrapped("%s", l.c_str());
                }
                if (g_LogAutoScroll && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 10.0f) {
                    ImGui::SetScrollHereY(1.0f);
                }
                ImGui::EndChild();
            }
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }

    // Footer buttons: Apply | Minimize | Stop
    ImGui::Separator();
    float availW = ImGui::GetContentRegionAvail().x;
    float btnW = (availW - 12.0f * g_Scale) / 3.0f;
    if (ImGui::Button("Apply", ImVec2(btnW, 0))) {
        std::lock_guard<std::mutex> lk(g_BridgeMutex);
        pushEventLocked("APPLY");
    }
    ImGui::SameLine();
    if (ImGui::Button("Minimize", ImVec2(btnW, 0))) {
        g_MenuVisible = false;
        std::lock_guard<std::mutex> lk(g_BridgeMutex);
        pushEventLocked("MINIMIZE");
    }
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.75f, 0.12f, 0.12f, 1.0f));
    if (ImGui::Button("Stop", ImVec2(btnW, 0))) {
        std::lock_guard<std::mutex> lk(g_BridgeMutex);
        pushEventLocked("STOP");
    }
    ImGui::PopStyleColor();

    ImGui::End();
}

} // namespace

extern "C" {

JNIEXPORT void JNICALL
Java_com_aide_imgui_ImGuiGLSurfaceView_nativeSetMenuVisible(JNIEnv*, jclass, jboolean visible) {
    pthread_mutex_lock(&g_ContextMutex);
    g_MenuVisible = (visible == JNI_TRUE);
    pthread_mutex_unlock(&g_ContextMutex);
}

JNIEXPORT jboolean JNICALL
Java_com_aide_imgui_ImGuiGLSurfaceView_nativeIsMenuVisible(JNIEnv*, jclass) {
    pthread_mutex_lock(&g_ContextMutex);
    jboolean res = g_MenuVisible ? JNI_TRUE : JNI_FALSE;
    pthread_mutex_unlock(&g_ContextMutex);
    return res;
}

JNIEXPORT void JNICALL
Java_com_aide_imgui_ImGuiGLSurfaceView_nativeClearConfig(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lk(g_BridgeMutex);
    g_CfgItems.clear();
}

JNIEXPORT void JNICALL
Java_com_aide_imgui_ImGuiGLSurfaceView_nativePutConfig(JNIEnv* env, jclass, jstring jKey, jstring jVal) {
    if (!jKey || !jVal) return;
    const char* kRaw = env->GetStringUTFChars(jKey, nullptr);
    const char* vRaw = env->GetStringUTFChars(jVal, nullptr);
    if (kRaw && vRaw) {
        std::string key(kRaw);
        std::string val(vRaw);
        std::lock_guard<std::mutex> lk(g_BridgeMutex);
        CfgItem item{};
        item.key = key;
        if (val == "true" || val == "false") {
            item.isBool = true;
            item.bVal = (val == "true");
        } else {
            item.isBool = false;
            item.fVal = strtof(val.c_str(), nullptr);
            if (key.find("FOV") != std::string::npos || key.find("SMOOTH") != std::string::npos) {
                item.minVal = 0.05f;
                item.maxVal = 1.0f;
            } else if (key.find("DISTANCE") != std::string::npos) {
                item.minVal = 20.0f;
                item.maxVal = 500.0f;
            } else if (key.find("SPEED") != std::string::npos || key.find("ZOOM") != std::string::npos) {
                item.minVal = 0.5f;
                item.maxVal = 5.0f;
            } else {
                item.minVal = 1.0f;
                item.maxVal = 50.0f;
            }
        }
        bool updated = false;
        for (auto& existing : g_CfgItems) {
            if (existing.key == key) {
                existing = item;
                updated = true;
                break;
            }
        }
        if (!updated) g_CfgItems.push_back(item);
    }
    if (kRaw) env->ReleaseStringUTFChars(jKey, kRaw);
    if (vRaw) env->ReleaseStringUTFChars(jVal, vRaw);
}

JNIEXPORT void JNICALL
Java_com_aide_imgui_ImGuiGLSurfaceView_nativeAppendLog(JNIEnv* env, jclass, jstring jLine) {
    if (!jLine) return;
    const char* raw = env->GetStringUTFChars(jLine, nullptr);
    if (raw) {
        std::lock_guard<std::mutex> lk(g_BridgeMutex);
        g_LogLines.emplace_back(raw);
        while (g_LogLines.size() > 120) {
            g_LogLines.pop_front();
        }
        env->ReleaseStringUTFChars(jLine, raw);
    }
}

JNIEXPORT jstring JNICALL
Java_com_aide_imgui_ImGuiGLSurfaceView_nativePollEvents(JNIEnv* env, jclass) {
    std::string joined;
    {
        std::lock_guard<std::mutex> lk(g_BridgeMutex);
        for (size_t i = 0; i < g_OutEvents.size(); i++) {
            if (i > 0) joined.push_back('\n');
            joined += g_OutEvents[i];
        }
        g_OutEvents.clear();
    }
    return env->NewStringUTF(joined.c_str());
}

JNIEXPORT jintArray JNICALL
Java_com_aide_imgui_ImGuiGLSurfaceView_nativeGetLogoArgb(JNIEnv* env, jclass) {
    const int count = kLogoWidth * kLogoHeight;
    jintArray arr = env->NewIntArray(2 + count);
    if (!arr) return nullptr;
    std::vector<jint> buf(2 + count);
    buf[0] = kLogoWidth;
    buf[1] = kLogoHeight;
    for (int i = 0; i < count; i++) {
        uint8_t r = kLogoRgba[i * 4 + 0];
        uint8_t g = kLogoRgba[i * 4 + 1];
        uint8_t b = kLogoRgba[i * 4 + 2];
        uint8_t a = kLogoRgba[i * 4 + 3];
        buf[2 + i] = static_cast<jint>((a << 24) | (r << 16) | (g << 8) | b);
    }
    env->SetIntArrayRegion(arr, 0, 2 + count, buf.data());
    return arr;
}

JNIEXPORT void JNICALL
Java_com_aide_imgui_ImGuiGLSurfaceView_nativeInit(
        JNIEnv* env, jclass clazz, jlong viewId, jfloat density, jstring iniPath,
        jboolean transparentOverlay, jboolean transparentSurface) {
    (void)clazz;
    pthread_mutex_lock(&g_ContextMutex);

    if (g_ActiveViewId != 0 && g_ActiveViewId != viewId) {
        DestroyImGuiLocked();
    }
    g_ActiveViewId = viewId;
    g_TransparentOverlay = (transparentOverlay == JNI_TRUE);
    g_TransparentSurface = g_TransparentOverlay || (transparentSurface == JNI_TRUE);

    if (!g_ContextCreated) {
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();

        ImGuiIO& io = ImGui::GetIO();
        io.ConfigFlags |= ImGuiConfigFlags_IsTouchScreen;

        if (iniPath != nullptr) {
            const char* raw_path = env->GetStringUTFChars(iniPath, nullptr);
            if (raw_path != nullptr) {
                strncpy(g_IniPath, raw_path, sizeof(g_IniPath) - 1);
                g_IniPath[sizeof(g_IniPath) - 1] = '\0';
                env->ReleaseStringUTFChars(iniPath, raw_path);
                io.IniFilename = g_IniPath;
            }
        }

        g_Scale = (density >= 1.0f) ? (float)density : 1.0f;

        ImGuiStyle& style = ImGui::GetStyle();
        ApplyMaximTheme(style);
        style.ScaleAllSizes(g_Scale);
        style.FontScaleDpi = g_Scale;

        g_ContextCreated = true;
    }

    DestroyLogoTexture();
    if (g_RendererInitialized) {
        ImGui_ImplOpenGL3_Shutdown();
        g_RendererInitialized = false;
    }

    if (!ImGui_ImplOpenGL3_Init("#version 300 es")) {
        LOGE("ImGui_ImplOpenGL3_Init failed");
        pthread_mutex_unlock(&g_ContextMutex);
        return;
    }

    CreateLogoTexture();

    g_RendererInitialized = true;
    g_Time = 0.0;
    pthread_mutex_unlock(&g_ContextMutex);
}

JNIEXPORT void JNICALL
Java_com_aide_imgui_ImGuiGLSurfaceView_nativeResize(
        JNIEnv*, jclass, jlong viewId, jint width, jint height) {
    pthread_mutex_lock(&g_ContextMutex);
    if (g_ActiveViewId != viewId) {
        pthread_mutex_unlock(&g_ContextMutex);
        return;
    }
    g_Width = (width > 0) ? (int)width : 1;
    g_Height = (height > 0) ? (int)height : 1;
    g_ClampWindowNextFrame = true;
    glViewport(0, 0, g_Width, g_Height);
    pthread_mutex_unlock(&g_ContextMutex);
}

JNIEXPORT jboolean JNICALL
Java_com_aide_imgui_ImGuiGLSurfaceView_nativeRender(JNIEnv*, jclass, jlong viewId) {
    pthread_mutex_lock(&g_ContextMutex);
    if (g_ActiveViewId != viewId || !g_ContextCreated || !g_RendererInitialized || g_Width <= 0 || g_Height <= 0) {
        pthread_mutex_unlock(&g_ContextMutex);
        return JNI_FALSE;
    }

    input_bridge::ApplyPendingTextInput();

    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)g_Width, (float)g_Height);

    const double now = GetMonotonicTimeSeconds();
    io.DeltaTime = (g_Time > 0.0) ? (float)(now - g_Time) : (1.0f / 60.0f);
    if (io.DeltaTime <= 0.0f) io.DeltaTime = 1.0f / 60.0f;
    g_Time = now;

    ImGui_ImplOpenGL3_NewFrame();
    ImGui::NewFrame();

    RenderUI();
    input_bridge::UpdateTextInputSnapshot();

    ImGui::Render();
    input_bridge::UpdateHitRects();

    glViewport(0, 0, g_Width, g_Height);
    if (g_TransparentSurface) {
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    } else {
        glClearColor(0.05f, 0.05f, 0.07f, 1.0f);
    }
    glClear(GL_COLOR_BUFFER_BIT);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

    jboolean wantInput = io.WantTextInput ? JNI_TRUE : JNI_FALSE;
    pthread_mutex_unlock(&g_ContextMutex);
    return wantInput;
}

JNIEXPORT void JNICALL
Java_com_aide_imgui_ImGuiGLSurfaceView_nativeShutdown(JNIEnv*, jclass, jlong viewId) {
    pthread_mutex_lock(&g_ContextMutex);
    if (g_ActiveViewId != viewId) {
        pthread_mutex_unlock(&g_ContextMutex);
        return;
    }
    DestroyImGuiLocked();
    pthread_mutex_unlock(&g_ContextMutex);
}

JNIEXPORT jboolean JNICALL
Java_com_aide_imgui_ImGuiGLSurfaceView_nativeIsPointOnMenu(JNIEnv*, jclass, jfloat x, jfloat y) {
    return input_bridge::IsPointOnMenu(x, y) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_aide_imgui_ImGuiGLSurfaceView_nativeOnTouch(
        JNIEnv*, jclass, jlong viewId, jint action, jfloat x, jfloat y, jint toolType) {
    pthread_mutex_lock(&g_ContextMutex);
    if (g_ActiveViewId != viewId || !g_ContextCreated) {
        pthread_mutex_unlock(&g_ContextMutex);
        return;
    }
    ImGuiIO& io = ImGui::GetIO();
    input_bridge::OnTouch(io, (int)action, x, y, (int)toolType);
    pthread_mutex_unlock(&g_ContextMutex);
}

JNIEXPORT void JNICALL
Java_com_aide_imgui_ImGuiGLSurfaceView_nativeOnGenericMotion(
        JNIEnv*, jclass, jlong viewId, jint action, jfloat x, jfloat y,
        jfloat hScroll, jfloat vScroll, jint buttonState, jint toolType) {
    pthread_mutex_lock(&g_ContextMutex);
    if (g_ActiveViewId != viewId || !g_ContextCreated) {
        pthread_mutex_unlock(&g_ContextMutex);
        return;
    }
    ImGuiIO& io = ImGui::GetIO();
    input_bridge::OnGenericMotion(io, (int)action, x, y, hScroll, vScroll, (int)buttonState, (int)toolType);
    pthread_mutex_unlock(&g_ContextMutex);
}

JNIEXPORT void JNICALL
Java_com_aide_imgui_ImGuiGLSurfaceView_nativeOnKey(
        JNIEnv*, jclass, jlong viewId, jint keyCode, jboolean down, jint metaFlags) {
    pthread_mutex_lock(&g_ContextMutex);
    if (g_ActiveViewId != viewId || !g_ContextCreated) {
        pthread_mutex_unlock(&g_ContextMutex);
        return;
    }
    ImGuiIO& io = ImGui::GetIO();
    input_bridge::OnKey(io, (int)keyCode, down == JNI_TRUE, (int)metaFlags);
    pthread_mutex_unlock(&g_ContextMutex);
}

JNIEXPORT void JNICALL
Java_com_aide_imgui_ImGuiGLSurfaceView_nativeOnChar(
        JNIEnv*, jclass, jlong viewId, jint codePoint) {
    pthread_mutex_lock(&g_ContextMutex);
    if (g_ActiveViewId != viewId || !g_ContextCreated || codePoint <= 0) {
        pthread_mutex_unlock(&g_ContextMutex);
        return;
    }
    input_bridge::OnChar((unsigned int)codePoint);
    pthread_mutex_unlock(&g_ContextMutex);
}

JNIEXPORT jstring JNICALL
Java_com_aide_imgui_ImGuiGLSurfaceView_nativeGetInputText(JNIEnv* env, jclass) {
    std::string text = input_bridge::GetInputText();
    return env->NewStringUTF(text.c_str());
}

JNIEXPORT jint JNICALL
Java_com_aide_imgui_ImGuiGLSurfaceView_nativeGetInputCursor(JNIEnv*, jclass) {
    return (jint)input_bridge::GetInputCursor();
}

JNIEXPORT jint JNICALL
Java_com_aide_imgui_ImGuiGLSurfaceView_nativeGetInputFlags(JNIEnv*, jclass) {
    return (jint)input_bridge::GetInputFlags();
}

JNIEXPORT jlong JNICALL
Java_com_aide_imgui_ImGuiGLSurfaceView_nativeGetAckInputSeq(JNIEnv*, jclass) {
    return (jlong)input_bridge::GetAckInputSeq();
}

JNIEXPORT void JNICALL
Java_com_aide_imgui_ImGuiGLSurfaceView_nativeQueueTextEdit(
        JNIEnv* env, jclass, jlong seq, jint delStart, jint delLen, jstring insertText) {
    std::string inserted;
    if (insertText != nullptr) {
        const char* utf = env->GetStringUTFChars(insertText, nullptr);
        if (utf != nullptr) {
            inserted = utf;
            env->ReleaseStringUTFChars(insertText, utf);
        }
    }
    input_bridge::QueueTextEdit((uint64_t)seq, (int)delStart, (int)delLen, inserted);
}

JNIEXPORT void JNICALL
Java_com_aide_imgui_ImGuiGLSurfaceView_nativeSetInputSelection(JNIEnv*, jclass, jint selStart, jint selEnd) {
    input_bridge::SetInputSelection((int)selStart, (int)selEnd);
}

JNIEXPORT void JNICALL
Java_com_aide_imgui_ImGuiGLSurfaceView_nativeCommitInputText(JNIEnv*, jclass) {
    input_bridge::CommitInputText();
}

JNIEXPORT void JNICALL
Java_com_aide_imgui_ImGuiGLSurfaceView_nativeCancelInputText(JNIEnv*, jclass) {
    input_bridge::CancelInputText();
}

} // extern "C"
