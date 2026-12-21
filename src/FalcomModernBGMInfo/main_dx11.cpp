#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <shlwapi.h>
#pragma comment(lib, "shlwapi.lib")
#include <psapi.h>
#include "universal_proxy_x64.h"
#include <d3d11.h>
#include <dxgi1_4.h>
#pragma comment(lib, "d3d11.lib")
#include <DDSTextureLoader.h>

#include <MinHook.h>

#include <map>
#include <string>
#include <fstream>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <sstream>
#include <thread>
#include <algorithm>
#include <queue>
#include <mutex>
#include <atomic>
#include <vector>

#include <yaml-cpp/yaml.h>

#include <imgui.h>
#include <imgui_impl_win32.h>
#include <imgui_impl_dx11.h>
#include "bgm_path_utils.h"
#include "owner_thread_subclass.h"
#include "synchronized_snapshot.h"

extern LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam); // I don't know why it doesn't compile without this even though imgui_impl_win32.h and .cpp are included.

// =============================================================
// CONFIGURATION SYSTEM
// =============================================================
enum class GameID {
    Unknown,
    SkyRemake,
    CS1, CS2, CS3, CS4, Reverie,
    Ys8, Ys9, Celceta, Nayuta,
    TokyoXanadu
};

struct GameConfig {
    std::string gameName;
    std::string windowTitlePart;
    std::vector<std::string> yamlFiles;
    bool useOpus;
    bool useWav;
    uintptr_t soundManagerRVA;
};

struct ModConfig {
    bool ignoreCooldown = false;
    int showHotkey = VK_F2;
    int menuHotkey = VK_F1;
    float toastDuration = 5.0f;
    int cooldownHours = 5;
    bool showJapanese = true;
    float uiScale = 0.65f;
};

GameConfig g_Config;
SynchronizedSnapshot<ModConfig> g_ModConfig;
GameID g_CurrentGame = GameID::Unknown;
static std::mutex g_LogMutex;
static std::mutex g_ConfigSaveMutex;
static HANDLE g_LogFileHandle = INVALID_HANDLE_VALUE;
static HMODULE g_ModuleHandle = nullptr;

// =============================================================
// LOGGING & UTILS
// =============================================================
std::string GetModDirectory() {
    char path[MAX_PATH];
    HMODULE hModule = NULL;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)&GetModDirectory, &hModule);
    GetModuleFileNameA(hModule, path, MAX_PATH);
    PathRemoveFileSpecA(path);
    return std::string(path);
}

HANDLE GetLogFileHandleLocked() {
    if (g_LogFileHandle != INVALID_HANDLE_VALUE) {
        return g_LogFileHandle;
    }

    const std::string path = GetModDirectory() + "\\mod_log.txt";
    g_LogFileHandle = CreateFileA(
        path.c_str(),
        FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    return g_LogFileHandle;
}

void Log(const std::string& message) {
    std::lock_guard<std::mutex> lock(g_LogMutex);
    HANDLE logFile = GetLogFileHandleLocked();
    if (logFile == INVALID_HANDLE_VALUE) {
        return;
    }

    auto time = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    char time_str[26];
    ctime_s(time_str, sizeof(time_str), &time);
    time_str[24] = '\0';

    DWORD bytesWritten = 0;
    WriteFile(logFile, "[", 1, &bytesWritten, nullptr);
    WriteFile(logFile, time_str, 24, &bytesWritten, nullptr);
    WriteFile(logFile, "] ", 2, &bytesWritten, nullptr);
    WriteFile(logFile, message.data(), static_cast<DWORD>(message.size()), &bytesWritten, nullptr);
    WriteFile(logFile, "\r\n", 2, &bytesWritten, nullptr);
}

void FlushLog() {
    std::lock_guard<std::mutex> lock(g_LogMutex);
    if (g_LogFileHandle != INVALID_HANDLE_VALUE) {
        FlushFileBuffers(g_LogFileHandle);
    }
}

bool PinModuleForProcessLifetime() {
    HMODULE pinnedModule = nullptr;
    const BOOL pinned = GetModuleHandleExA(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_PIN,
        reinterpret_cast<LPCSTR>(&PinModuleForProcessLifetime),
        &pinnedModule
    );
    if (pinned) {
        g_ModuleHandle = pinnedModule;
    }
    return pinned != FALSE;
}

struct CoInitializeScope {
    bool initialized = false;

    ~CoInitializeScope() {
        if (initialized) {
            CoUninitialize();
        }
    }
};

void WCharToString(const WCHAR* wstr, char* buffer, size_t bufferSize) {
    if (!wstr || !buffer) return;
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, buffer, (int)bufferSize, NULL, NULL);
}

void SaveConfig() {
    std::string path = GetModDirectory() + "\\mod_config.yaml";
    try {
        {
            std::lock_guard<std::mutex> lock(g_ConfigSaveMutex);
            const ModConfig config = g_ModConfig.Load();
            YAML::Emitter out;
            out << YAML::BeginMap;
            out << YAML::Key << "IgnoreCooldown" << YAML::Value << config.ignoreCooldown;
            out << YAML::Key << "ShowHotkey" << YAML::Value << config.showHotkey;
            out << YAML::Key << "MenuHotkey" << YAML::Value << config.menuHotkey;
            out << YAML::Key << "ToastDuration" << YAML::Value << config.toastDuration;
            out << YAML::Key << "CooldownHours" << YAML::Value << config.cooldownHours;
            out << YAML::Key << "ShowJapanese" << YAML::Value << config.showJapanese;
            out << YAML::Key << "UIScale" << YAML::Value << config.uiScale;
            out << YAML::EndMap;
            const std::string serializedConfig = out.c_str();
            std::ofstream fout(
                path,
                std::ios::out | std::ios::trunc
            );
            fout.exceptions(
                std::ios::failbit | std::ios::badbit
            );
            fout << serializedConfig;
        }
        Log("Config saved to: " + path);
    } catch (const std::exception& e) {
        Log("Failed to save config: " + std::string(e.what()));
    }
}

void LoadConfig() {
    std::string path = GetModDirectory() + "\\mod_config.yaml";
    std::ifstream fin(path);
    if (!fin.is_open()) {
        Log("Config file not found, using defaults.");
        SaveConfig();
        return;
    }
    try {
        YAML::Node config = YAML::Load(fin);
        ModConfig loadedConfig = g_ModConfig.Load();
        if (config["IgnoreCooldown"]) loadedConfig.ignoreCooldown = config["IgnoreCooldown"].as<bool>();
        if (config["AlwaysShow"]) loadedConfig.ignoreCooldown = config["AlwaysShow"].as<bool>(); // Legacy support
        if (config["ShowHotkey"]) loadedConfig.showHotkey = config["ShowHotkey"].as<int>();
        if (config["MenuHotkey"]) loadedConfig.menuHotkey = config["MenuHotkey"].as<int>();
        if (config["ToastDuration"]) loadedConfig.toastDuration = config["ToastDuration"].as<float>();
        if (config["CooldownHours"]) loadedConfig.cooldownHours = config["CooldownHours"].as<int>();
        if (config["ShowJapanese"]) loadedConfig.showJapanese = config["ShowJapanese"].as<bool>();
        if (config["UIScale"]) loadedConfig.uiScale = config["UIScale"].as<float>();
        g_ModConfig.Store(loadedConfig);
        Log("Config loaded from: " + path);
    } catch (const std::exception& e) {
        Log("Failed to load config: " + std::string(e.what()));
    }
}

std::string GetKeyName(int vkCode) {
    if (vkCode == 0) return "None";
    switch (vkCode) {
        case VK_LBUTTON: return "Left Mouse"; case VK_RBUTTON: return "Right Mouse";
        case VK_MBUTTON: return "Middle Mouse"; case VK_BACK: return "Backspace";
        case VK_TAB: return "Tab"; case VK_RETURN: return "Enter";
        case VK_ESCAPE: return "Esc"; case VK_SPACE: return "Space";
    }
    char name[64];
    UINT scanCode = MapVirtualKeyA(vkCode, MAPVK_VK_TO_VSC);
    LONG lParamValue = (scanCode << 16);
    if ((vkCode >= 33 && vkCode <= 46) || (vkCode >= 91 && vkCode <= 93) || (vkCode >= 106 && vkCode <= 111) || (vkCode >= 144 && vkCode <= 145))
        lParamValue |= (1 << 24);
    if (GetKeyNameTextA(lParamValue, name, sizeof(name)) > 0) return std::string(name);
    std::stringstream ss; ss << "Key: 0x" << std::hex << vkCode; return ss.str();
}

// =============================================================
// GAME DETECTION
// =============================================================
void DetectAndConfigure() {
    char exePath[MAX_PATH];
    GetModuleFileNameA(NULL, exePath, MAX_PATH);
    std::string exe = exePath;
    std::transform(exe.begin(), exe.end(), exe.begin(), ::tolower);

    g_Config.useOpus = false;
    g_Config.useWav = false;
    g_Config.soundManagerRVA = 0;

    if (exe.find("sora_1st.exe") != std::string::npos) g_CurrentGame = GameID::SkyRemake;
    else if (exe.find("ed8.exe") != std::string::npos) g_CurrentGame = GameID::CS1;
    else if (exe.find("ed8jp.exe") != std::string::npos) g_CurrentGame = GameID::CS1;
    else if (exe.find("ed8_2_pc_us.exe") != std::string::npos) g_CurrentGame = GameID::CS2;
    else if (exe.find("ed8_2_pc_jp.exe") != std::string::npos) g_CurrentGame = GameID::CS2;
    else if (exe.find("ed8_3_pc.exe") != std::string::npos) g_CurrentGame = GameID::CS3;
    else if (exe.find("ed8_3_pc_jp.exe") != std::string::npos) g_CurrentGame = GameID::CS3;
    else if (exe.find("ed8_4_pc.exe") != std::string::npos) g_CurrentGame = GameID::CS4;
    else if (exe.find("ed8_4_pc_jp.exe") != std::string::npos) g_CurrentGame = GameID::CS4;
    else if (exe.find("hnk.exe") != std::string::npos) g_CurrentGame = GameID::Reverie;
    else if (exe.find("ys8.exe") != std::string::npos) g_CurrentGame = GameID::Ys8;
    else if (exe.find("ys9.exe") != std::string::npos) g_CurrentGame = GameID::Ys9;
    else if (exe.find("ys9_jp.exe") != std::string::npos) g_CurrentGame = GameID::Ys9;
    else if (exe.find("ysc_dx11.exe") != std::string::npos) g_CurrentGame = GameID::Celceta;
    else if (exe.find("nys.exe") != std::string::npos) g_CurrentGame = GameID::Nayuta;
    else if (exe.find("tokyoxanadu.exe") != std::string::npos) g_CurrentGame = GameID::TokyoXanadu;

    switch (g_CurrentGame) {
        case GameID::CS1:
            g_Config.gameName = "Trails of Cold Steel I";
            g_Config.windowTitlePart = "Cold Steel";
            g_Config.yamlFiles.push_back("BgmMap_CS1.yaml");
            g_Config.useWav = true;
            break;
        case GameID::CS2:
            g_Config.gameName = "Trails of Cold Steel II";
            g_Config.windowTitlePart = "Cold Steel II";
            g_Config.yamlFiles.push_back("BgmMap_CS2.yaml");
            g_Config.useWav = true;
            break;
        case GameID::CS3:
            g_Config.gameName = "Trails of Cold Steel III";
            g_Config.windowTitlePart = "Cold Steel III";
            g_Config.yamlFiles.push_back("BgmMap_CS3.yaml");
            g_Config.useOpus = true;
            break;
        case GameID::CS4:
            g_Config.gameName = "Trails of Cold Steel IV";
            g_Config.windowTitlePart = "Cold Steel IV";
            g_Config.yamlFiles.push_back("BgmMap_Opus.yaml");
            g_Config.yamlFiles.push_back("BgmMap_Wav.yaml");
            g_Config.useOpus = true; g_Config.useWav = true;
            break;
        case GameID::Reverie:
            g_Config.gameName = "Trails into Reverie";
            g_Config.windowTitlePart = "Reverie";
            g_Config.yamlFiles.push_back("BgmMap_Reverie.yaml");
            g_Config.useOpus = true;
            break;
        case GameID::Ys8:
            g_Config.gameName = "Ys VIII";
            g_Config.windowTitlePart = "Lacrimosa of DANA";
            g_Config.yamlFiles.push_back("BgmMap_Ys8.yaml");
            g_Config.useOpus = true;
            break;
        case GameID::Ys9:
            g_Config.gameName = "Ys IX";
            g_Config.windowTitlePart = "Monstrum Nox";
            g_Config.yamlFiles.push_back("BgmMap_Ys9.yaml");
            g_Config.useOpus = true;
            break;
        case GameID::Celceta:
            g_Config.gameName = "Ys: Memories of Celceta";
            g_Config.windowTitlePart = "Celceta";
            g_Config.yamlFiles.push_back("BgmMap_Celceta.yaml");
            g_Config.useWav = true; g_Config.useOpus = true;
            break;
        case GameID::Nayuta:
            g_Config.gameName = "Nayuta no Kiseki";
            g_Config.windowTitlePart = "Boundless Trails";
            g_Config.yamlFiles.push_back("BgmMap_Nayuta.yaml");
            g_Config.useOpus = true;
            break;
        case GameID::TokyoXanadu:
            g_Config.gameName = "Tokyo Xanadu eX+";
            g_Config.windowTitlePart = "Tokyo Xanadu";
            g_Config.yamlFiles.push_back("BgmMap_TokyoXanadu.yaml");
            g_Config.useOpus = true;
            g_Config.useWav = false;
            break;
        case GameID::SkyRemake:
            g_Config.gameName = "Trails in the Sky (Remake)";
            g_Config.windowTitlePart = "Trails in the Sky";
            g_Config.yamlFiles.push_back("BgmMap_Sky.yaml");
            g_Config.soundManagerRVA = 0x586200; // 1.08
            break;
        default:
            g_Config.gameName = "Unknown Game";
            g_Config.windowTitlePart = "";
            g_Config.yamlFiles.push_back("BgmMap.yaml");
            g_Config.useOpus = true; g_Config.useWav = true;
            break;
    }
    Log("DETECTED GAME: " + g_Config.gameName);
}

// =============================================================
// GLOBALS
// =============================================================
struct BgmInfo {
    std::string songName;
    std::string japaneseName;
    std::string version;
    std::string disc;
    std::string track;
    std::string album;
    std::string rawFileName;
};

static std::map<std::string, BgmInfo> g_bgmMap;
static BgmInfo g_currentBgmInfo;
static std::map<std::string, std::chrono::steady_clock::time_point> g_songLastShown;
static std::string g_lastTriggeredFile = "";
static std::mutex g_BgmMutex;

static float g_toastTimer = 0.0f;
static float g_toastCurrentX = -10000.0f;
static float g_lastDisplayWidth = 0.0f;
static float g_lastDisplayHeight = 0.0f;
static float g_backBufferWidth = 0.0f;
static float g_backBufferHeight = 0.0f;
static IDXGISwapChain* g_pBackBufferSizeSwapChain = nullptr;
static uint64_t g_backBufferSizeGeneration = 0;

static std::atomic<bool> g_imguiInitialized = false;
static std::atomic<bool> g_showMenu = false;
static bool g_isRemapping = false;
static std::recursive_mutex g_RendererMutex;
static HWND g_hWindow = nullptr;
static IDXGISwapChain* g_pRendererSwapChain = nullptr;
static ID3D11Device* g_pd3dDevice = nullptr;
static ID3D11DeviceContext* g_pd3dDeviceContext = nullptr;
static ID3D11RenderTargetView* g_pd3dRenderTargetView = nullptr;
static IDXGISwapChain* g_pRenderTargetSwapChain = nullptr;
static std::mutex g_RenderTargetMutex;
static std::atomic<bool> g_canCacheRenderTarget = false;
static std::atomic<bool> g_resizeInProgress = false;
static std::atomic<uint64_t> g_renderTargetGeneration = 0;
static uint64_t g_cachedRenderTargetGeneration = 0;
static bool g_win32BackendInitialized = false;
static bool g_dx11BackendInitialized = false;
static constexpr UINT_PTR kBgmInfoSubclassId = 0x4642474D;
static bgm_window::OwnerThreadSubclass g_WindowSubclass;
static ImFont* g_pMenuFont = nullptr;
static ImFont* g_pToastFont = nullptr;
static ID3D11ShaderResourceView* g_pToastTexture = nullptr;
static ID3D11Resource* g_pToastResource = nullptr;
static float g_TextureWidth = 0.0f;
static float g_TextureHeight = 0.0f;
static std::thread g_workerThread;
static std::mutex g_bufferMutex;
static char g_bgmFilenameBuffer[MAX_PATH];
static std::atomic<bool> g_bNewBgmAvailable = false;
static std::atomic<bool> g_bWorkerThreadActive = true;
static std::atomic<HANDLE> g_workerWakeEvent = nullptr;
static std::atomic<bool> g_shutdownRequested = false;

// =============================================================
// YAML PARSER
// =============================================================
std::vector<std::string> SplitString(const std::string& s, char delimiter) {
    std::vector<std::string> tokens;
    std::string token;
    std::istringstream tokenStream(s);
    while (std::getline(tokenStream, token, delimiter)) tokens.push_back(token);
    return tokens;
}

void LoadMapFile(const std::string& filename) {
    std::string modDir = GetModDirectory();
    std::string yamlPath = modDir + "\\assets\\" + filename;
    std::ifstream file(yamlPath);
    if (!file.is_open()) {
        Log("LoadMapFile: " + filename + " not found.");
        return;
    }

    try {
        YAML::Node config = YAML::Load(file);
        for (const auto& node : config) {
            std::string filepath = node.first.as<std::string>();
            std::string value = node.second.as<std::string>();
            BgmInfo info;
            info.rawFileName = filepath;

            std::vector<std::string> parts = SplitString(value, '|');

            if (g_CurrentGame == GameID::SkyRemake) {
                if (parts.size() >= 1) info.songName = parts[0];
                if (parts.size() >= 2) info.japaneseName = parts[1];
                if (parts.size() >= 3) info.version = parts[2];
                if (parts.size() >= 4) info.disc = parts[3];
                if (parts.size() >= 5) info.track = parts[4];
            } else {
                if (parts.size() >= 1) info.songName = parts[0];
                if (parts.size() >= 2) info.japaneseName = parts[1];
                if (parts.size() >= 3) info.disc = parts[2];
                if (parts.size() >= 4) info.track = parts[3];
                if (parts.size() >= 5) info.album = parts[4];
            }

            if (info.japaneseName == info.songName || info.japaneseName == " ") info.japaneseName = "";
            g_bgmMap[bgm_path::NormalizeLookupPath(filepath)] = info;
        }
        Log("Loaded: " + filename);
    } catch (const YAML::Exception& e) {
        Log("YAML Error: " + std::string(e.what()));
    }
}

void LoadBgmMap() {
    g_bgmMap.clear();
    for (const auto& file : g_Config.yamlFiles) LoadMapFile(file);
    Log("Total entries: " + std::to_string(g_bgmMap.size()));
}

// =============================================================
// GRAPHICS HOOKS (DirectX 11 & ImGui)
// =============================================================
typedef HRESULT(WINAPI* PFN_PRESENT)(IDXGISwapChain* pSwapChain, UINT SyncInterval, UINT Flags);
static PFN_PRESENT g_pfnOriginalPresent = nullptr;
typedef HRESULT(WINAPI* PFN_RESIZEBUFFERS)(IDXGISwapChain* pSwapChain, UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat, UINT SwapChainFlags);
static PFN_RESIZEBUFFERS g_pfnOriginalResizeBuffers = nullptr;
typedef HRESULT(WINAPI* PFN_RESIZEBUFFERS1)(IDXGISwapChain3* pSwapChain, UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT Format, UINT SwapChainFlags, const UINT* pCreationNodeMask, IUnknown* const* ppPresentQueue);
static PFN_RESIZEBUFFERS1 g_pfnOriginalResizeBuffers1 = nullptr;
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

void ReleaseRenderTargetLocked() {
    if (g_pd3dRenderTargetView) {
        g_pd3dRenderTargetView->Release();
        g_pd3dRenderTargetView = nullptr;
    }
    g_pRenderTargetSwapChain = nullptr;
    g_cachedRenderTargetGeneration = 0;
}

HRESULT CreateRenderTargetView(
    IDXGISwapChain* pSwapChain,
    ID3D11Device* device,
    ID3D11RenderTargetView** renderTargetView
) {
    if (!pSwapChain || !device || !renderTargetView) {
        return E_INVALIDARG;
    }

    *renderTargetView = nullptr;
    ID3D11Texture2D* backBuffer = nullptr;
    HRESULT result = pSwapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&backBuffer));
    if (FAILED(result)) {
        return result;
    }

    result = device->CreateRenderTargetView(backBuffer, nullptr, renderTargetView);
    backBuffer->Release();
    return result;
}

bool UpdateBackBufferSizeLocked(IDXGISwapChain* pSwapChain) {
    if (!pSwapChain || g_resizeInProgress.load()) {
        return false;
    }

    const uint64_t generation =
        g_renderTargetGeneration.load();
    ID3D11Texture2D* backBuffer = nullptr;
    const HRESULT result = pSwapChain->GetBuffer(
        0,
        __uuidof(ID3D11Texture2D),
        reinterpret_cast<void**>(&backBuffer)
    );
    if (FAILED(result) || !backBuffer) {
        return false;
    }

    D3D11_TEXTURE2D_DESC description = {};
    backBuffer->GetDesc(&description);
    backBuffer->Release();
    if (g_resizeInProgress.load() ||
        generation != g_renderTargetGeneration.load() ||
        description.Width == 0 ||
        description.Height == 0) {
        return false;
    }

    g_backBufferWidth =
        static_cast<float>(description.Width);
    g_backBufferHeight =
        static_cast<float>(description.Height);
    g_pBackBufferSizeSwapChain = pSwapChain;
    g_backBufferSizeGeneration = generation;
    return true;
}

bool EnsureCachedRenderTargetLocked(IDXGISwapChain* pSwapChain) {
    if (g_resizeInProgress.load()) {
        return false;
    }

    const uint64_t generation = g_renderTargetGeneration.load();
    if (g_pd3dRenderTargetView &&
        g_pRenderTargetSwapChain == pSwapChain &&
        g_cachedRenderTargetGeneration == generation) {
        return true;
    }

    ReleaseRenderTargetLocked();
    ID3D11RenderTargetView* renderTargetView = nullptr;
    if (FAILED(CreateRenderTargetView(pSwapChain, g_pd3dDevice, &renderTargetView))) {
        return false;
    }

    if (g_resizeInProgress.load() || generation != g_renderTargetGeneration.load()) {
        renderTargetView->Release();
        return false;
    }

    g_pd3dRenderTargetView = renderTargetView;
    g_pRenderTargetSwapChain = pSwapChain;
    g_cachedRenderTargetGeneration = generation;
    return true;
}

LRESULT CALLBACK WndProc(
    HWND hWnd,
    UINT uMsg,
    WPARAM wParam,
    LPARAM lParam,
    UINT_PTR subclassId,
    DWORD_PTR referenceData
) {
    static_cast<void>(subclassId);
    static_cast<void>(referenceData);
    if (g_WindowSubclass.HandleControlMessage(hWnd, uMsg)) {
        return 0;
    }
    if (uMsg == WM_NCDESTROY) {
        g_imguiInitialized = false;
        g_WindowSubclass.NotifyDestroyed(hWnd);
        return DefSubclassProc(hWnd, uMsg, wParam, lParam);
    }

    const ModConfig config = g_ModConfig.Load();
    if (uMsg == WM_KEYDOWN) {
        if (wParam == config.menuHotkey) {
            const bool showMenu = !g_showMenu.load();
            g_showMenu = showMenu;
            {
                std::lock_guard<std::recursive_mutex> lock(g_RendererMutex);
                if (g_imguiInitialized.load() && ImGui::GetCurrentContext()) {
                    ImGuiIO& io = ImGui::GetIO();
                    if (showMenu) {
                        io.ConfigFlags &= ~ImGuiConfigFlags_NoMouse;
                        io.ConfigFlags &= ~ImGuiConfigFlags_NoKeyboard;
                        io.MouseDrawCursor = true;
                    } else {
                        io.ConfigFlags |= ImGuiConfigFlags_NoMouse;
                        io.ConfigFlags |= ImGuiConfigFlags_NoKeyboard;
                        io.MouseDrawCursor = false;
                    }
                }
            }
            if (!showMenu) {
                SaveConfig();
            }
            return 0;
        }
        if (wParam == config.showHotkey && !g_showMenu.load()) {
            std::lock_guard<std::mutex> lock(g_BgmMutex);
            g_toastTimer = config.toastDuration;
            g_toastCurrentX = -10000.0f;
            return 0;
        }
    }

    if (g_showMenu.load()) {
        std::lock_guard<std::recursive_mutex> lock(g_RendererMutex);
        if (g_imguiInitialized.load()) {
            ImGui_ImplWin32_WndProcHandler(hWnd, uMsg, wParam, lParam);
        }
    }

    // Keep the window-procedure chain intact so other overlays can observe their input.
    return DefSubclassProc(hWnd, uMsg, wParam, lParam);
}

// A resize fails while anyone still holds a view on the back buffer, so the
// cached view is released before every resize. DXGI can implement one resize
// call on top of the other, so the hooks may nest on one thread; only the
// outermost call releases the view and clears the in-progress flag.
static thread_local int t_resizeDepth = 0;

template <typename ResizeCall>
HRESULT ResizeWithoutCachedRenderTarget(IDXGISwapChain* pSwapChain, ResizeCall&& resize) {
    if (t_resizeDepth++ == 0) {
        g_resizeInProgress = true;
        g_renderTargetGeneration.fetch_add(1);
        std::lock_guard<std::mutex> lock(g_RenderTargetMutex);
        if (pSwapChain == g_pRenderTargetSwapChain) {
            ReleaseRenderTargetLocked();
        }
    }

    const HRESULT result = resize();
    if (--t_resizeDepth == 0) {
        g_renderTargetGeneration.fetch_add(1);
        g_resizeInProgress = false;
    }
    return result;
}

HRESULT WINAPI My_ResizeBuffers(
    IDXGISwapChain* pSwapChain,
    UINT BufferCount,
    UINT Width,
    UINT Height,
    DXGI_FORMAT NewFormat,
    UINT SwapChainFlags
) {
    return ResizeWithoutCachedRenderTarget(pSwapChain, [&]() {
        return g_pfnOriginalResizeBuffers(pSwapChain, BufferCount, Width, Height, NewFormat, SwapChainFlags);
    });
}

// Flip-model swap chains can resize through ResizeBuffers1 instead, which
// SpecialK and other overlays use when they change the back-buffer format.
HRESULT WINAPI My_ResizeBuffers1(
    IDXGISwapChain3* pSwapChain,
    UINT BufferCount,
    UINT Width,
    UINT Height,
    DXGI_FORMAT Format,
    UINT SwapChainFlags,
    const UINT* pCreationNodeMask,
    IUnknown* const* ppPresentQueue
) {
    return ResizeWithoutCachedRenderTarget(pSwapChain, [&]() {
        return g_pfnOriginalResizeBuffers1(
            pSwapChain, BufferCount, Width, Height, Format, SwapChainFlags, pCreationNodeMask, ppPresentQueue);
    });
}

bool HasRendererResourcesLocked() {
    return
        g_pRendererSwapChain ||
        g_pd3dDevice ||
        g_pd3dDeviceContext ||
        g_win32BackendInitialized ||
        g_dx11BackendInitialized ||
        ImGui::GetCurrentContext();
}

void LogSubclassFailureLocked() {
    bgm_window::SubclassPhase failedPhase;
    DWORD errorCode = ERROR_SUCCESS;
    if (!g_WindowSubclass.ConsumeFailure(failedPhase, errorCode)) {
        return;
    }

    const char* operation =
        failedPhase == bgm_window::SubclassPhase::RemoveFailed
            ? "removal"
            : "installation";
    Log(
        std::string("Owner-thread window subclass ") +
        operation +
        " failed with Win32 error " +
        std::to_string(errorCode) +
        ". The operation will not be retried for this window."
    );
}

void FinalizeRendererShutdownLocked() {
    g_imguiInitialized = false;

    {
        std::lock_guard<std::mutex> lock(g_RenderTargetMutex);
        ReleaseRenderTargetLocked();
    }

    if (g_dx11BackendInitialized) {
        ImGui_ImplDX11_Shutdown();
        g_dx11BackendInitialized = false;
    }
    if (g_win32BackendInitialized) {
        ImGui_ImplWin32_Shutdown();
        g_win32BackendInitialized = false;
    }

    if (g_pToastTexture) {
        g_pToastTexture->Release();
        g_pToastTexture = nullptr;
    }
    if (g_pToastResource) {
        g_pToastResource->Release();
        g_pToastResource = nullptr;
    }

    if (ImGui::GetCurrentContext()) {
        ImGui::DestroyContext();
    }

    g_pMenuFont = nullptr;
    g_pToastFont = nullptr;
    g_TextureWidth = 0.0f;
    g_TextureHeight = 0.0f;
    g_lastDisplayWidth = 0.0f;
    g_lastDisplayHeight = 0.0f;
    g_backBufferWidth = 0.0f;
    g_backBufferHeight = 0.0f;
    g_pBackBufferSizeSwapChain = nullptr;
    g_backBufferSizeGeneration = 0;
    g_hWindow = nullptr;

    if (g_pd3dDeviceContext) {
        g_pd3dDeviceContext->Release();
        g_pd3dDeviceContext = nullptr;
    }
    if (g_pd3dDevice) {
        g_pd3dDevice->Release();
        g_pd3dDevice = nullptr;
    }
    if (g_pRendererSwapChain) {
        g_pRendererSwapChain->Release();
        g_pRendererSwapChain = nullptr;
    }
}

bool ShutdownRendererLocked() {
    g_imguiInitialized = false;

    const bgm_window::SubclassPhase phase = g_WindowSubclass.Phase();
    if (phase == bgm_window::SubclassPhase::Installed ||
        phase == bgm_window::SubclassPhase::InstallQueued) {
        g_WindowSubclass.RequestRemove();
    }

    LogSubclassFailureLocked();
    if (!g_WindowSubclass.CanDisposeRenderer()) {
        return false;
    }

    if (HasRendererResourcesLocked()) {
        FinalizeRendererShutdownLocked();
    }
    return true;
}

bool CompleteRendererActivationLocked() {
    if (g_WindowSubclass.IsInstalledFor(
            g_hWindow,
            reinterpret_cast<std::uintptr_t>(
                g_pRendererSwapChain))) {
        if (!g_imguiInitialized.exchange(true)) {
            Log("Renderer initialization finished successfully.");
        }
        return true;
    }

    LogSubclassFailureLocked();
    if (g_WindowSubclass.CanDisposeRenderer() &&
        HasRendererResourcesLocked()) {
        FinalizeRendererShutdownLocked();
    }
    return false;
}

bool InitializeRendererLocked(IDXGISwapChain* pSwapChain, ID3D11Device* device) {
    if (!pSwapChain || !device) {
        return false;
    }

    DXGI_SWAP_CHAIN_DESC swapChainDesc = {};
    if (FAILED(pSwapChain->GetDesc(&swapChainDesc)) || !swapChainDesc.OutputWindow) {
        Log("ERROR: No valid window handle, skipping renderer initialization");
        return false;
    }

    Log("Renderer initialization starting...");
    g_hWindow = swapChainDesc.OutputWindow;
    g_pRendererSwapChain = pSwapChain;
    g_pRendererSwapChain->AddRef();
    g_pd3dDevice = device;
    g_pd3dDevice->AddRef();
    g_pd3dDevice->GetImmediateContext(&g_pd3dDeviceContext);
    if (!g_pd3dDeviceContext) {
        FinalizeRendererShutdownLocked();
        return false;
    }

    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = NULL;
    if (g_showMenu.load()) {
        io.MouseDrawCursor = true;
    } else {
        io.ConfigFlags |= ImGuiConfigFlags_NoMouse;
        io.ConfigFlags |= ImGuiConfigFlags_NoKeyboard;
        io.MouseDrawCursor = false;
    }

    const std::string modDirectory = GetModDirectory();
    const std::string primaryFont = modDirectory + "\\assets\\mod_font.otf";
    const std::string japaneseFont = modDirectory + "\\assets\\mod_font_japanese.ttf";
    const ImWchar* ranges = io.Fonts->GetGlyphRangesJapanese();

    g_pMenuFont = io.Fonts->AddFontFromFileTTF(primaryFont.c_str(), 18.0f);
    if (g_pMenuFont) {
        ImFontConfig menuFontConfig;
        menuFontConfig.MergeMode = true;
        io.Fonts->AddFontFromFileTTF(japaneseFont.c_str(), 18.0f, &menuFontConfig, ranges);
    }

    g_pToastFont = io.Fonts->AddFontFromFileTTF(primaryFont.c_str(), 28.0f);
    if (g_pToastFont) {
        ImFontConfig toastFontConfig;
        toastFontConfig.MergeMode = true;
        io.Fonts->AddFontFromFileTTF(japaneseFont.c_str(), 28.0f, &toastFontConfig, ranges);
    }
    io.Fonts->Build();

    const std::string texturePath = modDirectory + "\\assets\\bgm_info.dds";
    const std::wstring texturePathWide(texturePath.begin(), texturePath.end());
    HRESULT textureResult = DirectX::CreateDDSTextureFromFile(
        g_pd3dDevice,
        texturePathWide.c_str(),
        &g_pToastResource,
        &g_pToastTexture
    );
    if (SUCCEEDED(textureResult) && g_pToastResource) {
        ID3D11Texture2D* texture = nullptr;
        if (SUCCEEDED(g_pToastResource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&texture)))) {
            D3D11_TEXTURE2D_DESC textureDesc = {};
            texture->GetDesc(&textureDesc);
            g_TextureWidth = static_cast<float>(textureDesc.Width);
            g_TextureHeight = static_cast<float>(textureDesc.Height);
            texture->Release();
        }
    }

    if (!ImGui_ImplWin32_Init(g_hWindow)) {
        Log("ImGui Win32 backend initialization failed.");
        FinalizeRendererShutdownLocked();
        return false;
    }
    g_win32BackendInitialized = true;

    if (!ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext)) {
        Log("ImGui DX11 backend initialization failed.");
        FinalizeRendererShutdownLocked();
        return false;
    }
    g_dx11BackendInitialized = true;

    const std::uintptr_t rendererToken =
        reinterpret_cast<std::uintptr_t>(pSwapChain);
    if (!g_WindowSubclass.RequestInstall(
            g_hWindow,
            rendererToken) &&
        !g_WindowSubclass.IsInstalledFor(
            g_hWindow,
            rendererToken)) {
        LogSubclassFailureLocked();
        if (g_WindowSubclass.CanDisposeRenderer()) {
            FinalizeRendererShutdownLocked();
        }
        return false;
    }
    return CompleteRendererActivationLocked();
}

bool EnsureRendererLocked(
    IDXGISwapChain* pSwapChain,
    ID3D11Device* device,
    HWND window
) {
    const bool sameOwnership =
        g_pRendererSwapChain == pSwapChain &&
        g_pd3dDevice == device &&
        g_hWindow == window;

    if (sameOwnership && HasRendererResourcesLocked()) {
        return CompleteRendererActivationLocked();
    }

    if (HasRendererResourcesLocked() &&
        !ShutdownRendererLocked()) {
        return false;
    }

    if (g_WindowSubclass.IsInstallBlockedFor(
            window,
            reinterpret_cast<std::uintptr_t>(pSwapChain))) {
        LogSubclassFailureLocked();
        return false;
    }
    return InitializeRendererLocked(pSwapChain, device);
}

void DrawRemapper(const char* label, int& key) {
    std::string kn = GetKeyName(key);
    char buf[128];
    sprintf_s(buf, "%s###%s_btn", kn.c_str(), label);

    if (ImGui::Button(buf, ImVec2(140, 0))) ImGui::OpenPopup(label);
    ImGui::SameLine();
    ImGui::Text("%s", label);

    if (ImGui::BeginPopup(label)) {
        g_isRemapping = true;
        ImGui::Text("Press any key...");
        for (int i = 1; i < 256; i++) {
            if (GetAsyncKeyState(i) & 0x8000) {
                if (i != VK_LBUTTON && i != VK_RBUTTON) {
                    key = i;
                    ImGui::CloseCurrentPopup();
                    g_isRemapping = false;
                    break;
                }
            }
        }
        if (ImGui::Button("Cancel")) {
            ImGui::CloseCurrentPopup();
            g_isRemapping = false;
        }
        ImGui::EndPopup();
    }
}

bool RenderOverlayLocked(IDXGISwapChain* pSwapChain) {
    ModConfig config = g_ModConfig.Load();
    bool saveConfigRequested = false;
    ImGui_ImplWin32_NewFrame();

    ImGuiIO& io = ImGui::GetIO();
    const uint64_t renderTargetGeneration =
        g_renderTargetGeneration.load();
    const bool backBufferSizeStale =
        g_pBackBufferSizeSwapChain != pSwapChain ||
        g_backBufferSizeGeneration != renderTargetGeneration ||
        g_backBufferWidth <= 0.0f ||
        g_backBufferHeight <= 0.0f ||
        !g_canCacheRenderTarget.load();
    if (backBufferSizeStale) {
        UpdateBackBufferSizeLocked(pSwapChain);
    }
    if (g_backBufferWidth > 0.0f &&
        g_backBufferHeight > 0.0f) {
        io.DisplaySize = ImVec2(
            g_backBufferWidth,
            g_backBufferHeight
        );
    }

    if (io.DisplaySize.x != g_lastDisplayWidth || io.DisplaySize.y != g_lastDisplayHeight) {
        g_lastDisplayWidth = io.DisplaySize.x;
        g_lastDisplayHeight = io.DisplaySize.y;
        std::lock_guard<std::mutex> lock(g_BgmMutex);
        if (g_toastCurrentX != -10000.0f && g_toastTimer > 0.0f) {
            g_toastCurrentX = -10000.0f;
        }
    }

    ImGui_ImplDX11_NewFrame();
    ImGui::NewFrame();

    g_isRemapping = false; // Reset remapping flag every frame

    bool showMenu = g_showMenu.load();
    if (showMenu) {
        ImGui::SetNextWindowSize(ImVec2(400, 300), ImGuiCond_FirstUseEver);
        if (ImGui::Begin("Falcom BGM Info Settings", &showMenu)) {
            ImGui::Checkbox("Ignore Cooldown (Always Show)", &config.ignoreCooldown);
            ImGui::Checkbox("Show Japanese Name", &config.showJapanese);
            ImGui::SliderFloat("Toast Duration", &config.toastDuration, 1.0f, 20.0f, "%.1f seconds");
            ImGui::SliderFloat("UI Scale", &config.uiScale, 0.3f, 2.0f, "%.2f");

            int h = config.cooldownHours;
            if (ImGui::SliderInt("Cooldown (Hours)", &h, 0, 24)) {
                config.cooldownHours = h;
            }

            ImGui::Separator();
            ImGui::Text("Hotkeys:");
            DrawRemapper("Menu Hotkey", config.menuHotkey);
            DrawRemapper("Show Info Hotkey", config.showHotkey);

            if (ImGui::Button("Reset Cooldowns")) { std::lock_guard<std::mutex> lock(g_BgmMutex); g_songLastShown.clear(); }
            if (ImGui::Button("Save Configuration")) {
                saveConfigRequested = true;
            }
        }
        ImGui::End();

        g_ModConfig.Store(config);
        g_showMenu = showMenu;
        if (!showMenu) {
            io.ConfigFlags |= ImGuiConfigFlags_NoMouse;
            io.ConfigFlags |= ImGuiConfigFlags_NoKeyboard;
            io.MouseDrawCursor = false;
            saveConfigRequested = true;
        }
    }

    const float UI_SCALE = config.uiScale;
    const float SCREEN_PADDING = 10.0f;
    const float TEXT_PADDING_X = 20.0f * UI_SCALE;
    const float TEXT_PADDING_Y = 15.0f * UI_SCALE;

    {
        std::lock_guard<std::mutex> lock(g_BgmMutex);
        if ((g_toastTimer > 0.0f || g_toastCurrentX != -10000.0f) && !g_currentBgmInfo.songName.empty()) {
            std::string line1 = g_currentBgmInfo.songName;
            std::string line2 = "";
            if (config.showJapanese && !g_currentBgmInfo.japaneseName.empty()) {
                line2 = "(" + g_currentBgmInfo.japaneseName + ")";
            }
            std::string line3 = g_currentBgmInfo.version;
            std::string line4 = "";
            if (!g_currentBgmInfo.disc.empty() || !g_currentBgmInfo.track.empty()) {
                line4 = "Disc " + g_currentBgmInfo.disc + ", Track " + g_currentBgmInfo.track;
            }
            std::string line5 = g_currentBgmInfo.album;

            bool fontPushed = false;
            if (g_pToastFont && g_pToastFont->IsLoaded()) {
                ImGui::PushFont(g_pToastFont);
                fontPushed = true;
            }

            ImVec2 s1 = ImGui::CalcTextSize(line1.c_str());
            ImVec2 s2 = ImGui::CalcTextSize(line2.c_str());
            ImVec2 s3 = ImGui::CalcTextSize(line3.c_str());
            ImVec2 s4 = ImGui::CalcTextSize(line4.c_str());
            ImVec2 s5 = ImGui::CalcTextSize(line5.c_str());

            float text_width = std::max({s1.x, s2.x, s3.x, s4.x, s5.x});
            float line_height = s1.y > 0 ? s1.y : 28.0f;

            if (text_width < 50.0f) {
                size_t maxLen = std::max({line1.length(), line2.length(), line3.length(), line4.length(), line5.length()});
                text_width = std::max(text_width, (float)maxLen * 8.0f);
            }

            int line_count = 0;
            if (!line1.empty()) line_count++;
            if (!line2.empty()) line_count++;
            if (!line3.empty()) line_count++;
            if (!line4.empty()) line_count++;
            if (!line5.empty()) line_count++;

            float text_height = line_height * (float)line_count + (line_height * 0.2f * (line_count - 1));
            float total_height = text_height + (TEXT_PADDING_Y * 2.0f);
            float note_icon_width = total_height;
            float box_width = text_width + (TEXT_PADDING_X * 2.0f);
            float total_width = note_icon_width + box_width;

            float screen_width = io.DisplaySize.x;
            float top_y = SCREEN_PADDING;

            float maxWidth = screen_width * 0.8f;
            float effectiveWidth = std::min(total_width, maxWidth);

            float target_onscreen_x = screen_width - effectiveWidth - SCREEN_PADDING;
            if (target_onscreen_x < SCREEN_PADDING) target_onscreen_x = SCREEN_PADDING;
            float target_offscreen_x = screen_width + SCREEN_PADDING;

            if (g_toastCurrentX == -10000.0f) {
                g_toastCurrentX = target_offscreen_x;
            }

            float deltaTime = io.DeltaTime;
            float animSpeed = 1500.0f;

            if (g_toastTimer > 0.0f) {
                if (g_toastCurrentX > target_onscreen_x) {
                    g_toastCurrentX -= animSpeed * deltaTime;
                    if (g_toastCurrentX < target_onscreen_x) g_toastCurrentX = target_onscreen_x;
                }
                g_toastTimer -= deltaTime;
            } else {
                if (g_toastCurrentX < target_offscreen_x) {
                    g_toastCurrentX += animSpeed * deltaTime;
                } else {
                    g_toastCurrentX = -10000.0f;
                }
            }

            if (g_toastCurrentX != -10000.0f) {
                ImDrawList* dl = ImGui::GetForegroundDrawList();
                float y = top_y;

                dl->AddRectFilled(
                    ImVec2(g_toastCurrentX + note_icon_width, y),
                    ImVec2(g_toastCurrentX + total_width, y + total_height),
                    IM_COL32(0, 0, 0, 180), 8.0f
                );

                if (g_pToastTexture) {
                    dl->AddImage(
                        (void*)g_pToastTexture,
                        ImVec2(g_toastCurrentX, y),
                        ImVec2(g_toastCurrentX + note_icon_width, y + total_height)
                    );
                }

                float ty = y + TEXT_PADDING_Y;
                auto DrawLine = [&](const std::string& s, ImU32 color) {
                    if (!s.empty()) {
                        dl->AddText(ImVec2(g_toastCurrentX + note_icon_width + TEXT_PADDING_X, ty), color, s.c_str());
                        ty += line_height * 1.2f;
                    }
                };

                DrawLine(line1, IM_COL32_WHITE);
                DrawLine(line2, IM_COL32(200, 200, 200, 255));
                DrawLine(line3, IM_COL32(180, 180, 180, 255));
                DrawLine(line4, IM_COL32(180, 180, 180, 255));
                DrawLine(line5, IM_COL32(180, 180, 180, 255));
            }

            if (fontPushed) ImGui::PopFont();
        }
    }

    ImGui::Render();

    ImDrawData* drawData = ImGui::GetDrawData();
    if (drawData && drawData->TotalVtxCount > 0) {
        std::lock_guard<std::mutex> lock(g_RenderTargetMutex);
        ID3D11RenderTargetView* renderTargetView = nullptr;
        bool releaseRenderTarget = false;

        if (g_resizeInProgress.load()) {
            renderTargetView = nullptr;
        } else if (g_canCacheRenderTarget.load()) {
            if (EnsureCachedRenderTargetLocked(pSwapChain)) {
                renderTargetView = g_pd3dRenderTargetView;
            }
        } else if (SUCCEEDED(CreateRenderTargetView(pSwapChain, g_pd3dDevice, &renderTargetView))) {
            releaseRenderTarget = true;
        }

        if (renderTargetView) {
            ID3D11RenderTargetView* previousRenderTargets[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
            ID3D11DepthStencilView* previousDepthStencil = nullptr;
            g_pd3dDeviceContext->OMGetRenderTargets(
                D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,
                previousRenderTargets,
                &previousDepthStencil
            );
            g_pd3dDeviceContext->OMSetRenderTargets(1, &renderTargetView, nullptr);
            ImGui_ImplDX11_RenderDrawData(drawData);
            g_pd3dDeviceContext->OMSetRenderTargets(
                D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT,
                previousRenderTargets,
                previousDepthStencil
            );

            for (ID3D11RenderTargetView* previousRenderTarget : previousRenderTargets) {
                if (previousRenderTarget) {
                    previousRenderTarget->Release();
                }
            }
            if (previousDepthStencil) {
                previousDepthStencil->Release();
            }
        }

        if (releaseRenderTarget && renderTargetView) {
            renderTargetView->Release();
        }
    }

    return saveConfigRequested;
}

HRESULT WINAPI My_Present(IDXGISwapChain* pSwapChain, UINT SyncInterval, UINT Flags) {
    static std::atomic<int> frameCount = 0;
    const int currentFrame = frameCount.fetch_add(1) + 1;
    if (currentFrame <= 3) {
        Log("Present called, frame " + std::to_string(currentFrame));
    }

    ID3D11Device* presentDevice = nullptr;
    const HRESULT deviceResult = pSwapChain->GetDevice(
        __uuidof(ID3D11Device),
        reinterpret_cast<void**>(&presentDevice)
    );
    DXGI_SWAP_CHAIN_DESC swapChainDesc = {};
    const HRESULT descriptionResult =
        pSwapChain->GetDesc(&swapChainDesc);
    bool saveConfigRequested = false;

    {
        std::lock_guard<std::recursive_mutex> lock(g_RendererMutex);
        if (g_resizeInProgress.load()) {
            saveConfigRequested = false;
        } else if (g_shutdownRequested.load()) {
            ShutdownRendererLocked();
        } else if (SUCCEEDED(deviceResult) &&
                   SUCCEEDED(descriptionResult) &&
                   swapChainDesc.OutputWindow &&
                   EnsureRendererLocked(
                       pSwapChain,
                       presentDevice,
                       swapChainDesc.OutputWindow)) {
            saveConfigRequested = RenderOverlayLocked(pSwapChain);
        }
    }

    if (presentDevice) {
        presentDevice->Release();
    }
    if (saveConfigRequested) {
        SaveConfig();
    }

    return g_pfnOriginalPresent(pSwapChain, SyncInterval, Flags);
}

// =============================================================
// FILE SYSTEM HOOKS
// =============================================================
void SignalBgmWorker() {
    HANDLE wakeEvent = g_workerWakeEvent.load();
    if (wakeEvent) {
        SetEvent(wakeEvent);
    }
}

bool IsTargetFile(const char* filename) {
    return bgm_path::IsModernAudioFile(filename, g_Config.useWav, g_Config.useOpus);
}

bool IsTargetFileW(const wchar_t* filename) {
    return bgm_path::IsModernAudioFile(filename, g_Config.useWav, g_Config.useOpus);
}

// The map is filled before any hook is enabled and never changes afterwards,
// so hook threads can read it concurrently without a lock.
const std::pair<const std::string, BgmInfo>* FindBgmEntry(const char* path) {
    for (const auto& entry : g_bgmMap) {
        if (bgm_path::EndsWithPath(path, entry.first.c_str())) {
            return &entry;
        }
    }
    return nullptr;
}

// Hands a filename to the worker. The newest name always wins: games open
// sound effects and probe sibling files around a BGM change, and keeping the
// first name instead dropped the real track when the worker was still busy.
void PublishBgmFilename(const char* path) {
    {
        std::lock_guard<std::mutex> lock(g_bufferMutex);
        if (strcpy_s(g_bgmFilenameBuffer, MAX_PATH, path) != 0) {
            return;
        }
        g_bNewBgmAvailable = true;
    }
    SignalBgmWorker();
}

// File hooks only queue mapped tracks, so unrelated audio can't replace a pending BGM name.
void PublishMappedBgmFilename(const char* path) {
    if (FindBgmEntry(path)) {
        PublishBgmFilename(path);
    }
}

// Kept out of line so Detour_CreateFileW has no stack buffer and stays a tail call.
__declspec(noinline) void PublishMappedBgmFilenameW(LPCWSTR lpFileName) {
    char path[MAX_PATH] = {};
    WCharToString(lpFileName, path, MAX_PATH);
    if (path[0] != '\0') {
        PublishMappedBgmFilename(path);
    }
}

// The CreateFile detours must end in a tail jump to the original, so the caller's
// return address reaches whatever hook runs next. SpecialK's CreateFileW hook lets its
// own HID opens pass through by checking the calling module. A real call frame here
// made those opens look foreign, and SpecialK recursed until the stack overflowed.
typedef HANDLE(WINAPI* PFN_CREATEFILEW)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
static PFN_CREATEFILEW g_pfnOriginalCreateFileW = nullptr;
HANDLE WINAPI Detour_CreateFileW(LPCWSTR lpFileName, DWORD dwAccess, DWORD dwShare, LPSECURITY_ATTRIBUTES lpSec, DWORD dwDisp, DWORD dwFlags, HANDLE hTemplate) {
    if (lpFileName && IsTargetFileW(lpFileName)) {
        PublishMappedBgmFilenameW(lpFileName);
    }
    return g_pfnOriginalCreateFileW(lpFileName, dwAccess, dwShare, lpSec, dwDisp, dwFlags, hTemplate);
}

typedef HANDLE(WINAPI* PFN_CREATEFILEA)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
static PFN_CREATEFILEA g_pfnOriginalCreateFileA = nullptr;
HANDLE WINAPI Detour_CreateFileA(LPCSTR lpFileName, DWORD dwAccess, DWORD dwShare, LPSECURITY_ATTRIBUTES lpSec, DWORD dwDisp, DWORD dwFlags, HANDLE hTemplate) {
    if (lpFileName && IsTargetFile(lpFileName)) {
        PublishMappedBgmFilename(lpFileName);
    }
    return g_pfnOriginalCreateFileA(lpFileName, dwAccess, dwShare, lpSec, dwDisp, dwFlags, hTemplate);
}

// The Sky remake SoundManager only receives BGM names, so it publishes without the map filter.
typedef void(__fastcall* PFN_SOUNDMANAGER)(uintptr_t rcx, const char* rdx_filename, uintptr_t r8, uintptr_t r9);
static PFN_SOUNDMANAGER g_pfnOriginalSoundManager = nullptr;
void __fastcall My_SoundManager(uintptr_t rcx, const char* rdx_filename, uintptr_t r8, uintptr_t r9) {
    if (rdx_filename) {
        PublishBgmFilename(rdx_filename);
    }
    g_pfnOriginalSoundManager(rcx, rdx_filename, r8, r9);
}

// =============================================================
// BGM PROCESSING
// =============================================================
void ProcessBgmTrigger(const std::string& s_filename) {
    if (s_filename == g_lastTriggeredFile) return;

    g_lastTriggeredFile = s_filename;
    Log("Processing: " + s_filename);

    const auto* entry = FindBgmEntry(s_filename.c_str());
    if (!entry) return;

    Log("MATCH FOUND for: " + entry->first);

    const ModConfig config = g_ModConfig.Load();
    std::lock_guard<std::mutex> lock(g_BgmMutex);
    g_currentBgmInfo = entry->second;

    std::string songKey = g_currentBgmInfo.songName;
    bool shouldShow = false;

    if (config.ignoreCooldown) {
        shouldShow = true;
    } else {
        auto it = g_songLastShown.find(songKey);
        if (it == g_songLastShown.end()) {
            shouldShow = true;
        } else {
            auto now = std::chrono::steady_clock::now();
            auto hours = std::chrono::duration_cast<std::chrono::hours>(now - it->second).count();
            if (hours >= config.cooldownHours) shouldShow = true;
        }
    }

    if (shouldShow) {
        g_toastTimer = config.toastDuration;
        g_songLastShown[songKey] = std::chrono::steady_clock::now();
        g_toastCurrentX = -10000.0f;
    }
}

void BgmWorkerThread() {
    Log("BGM Worker Thread started.");
    while (g_bWorkerThreadActive) {
        HANDLE wakeEvent = g_workerWakeEvent.load();
        if (wakeEvent) {
            WaitForSingleObject(wakeEvent, INFINITE);
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (!g_bWorkerThreadActive) {
            break;
        }
        if (g_bNewBgmAvailable) {
            std::string fname;
            {
                std::lock_guard<std::mutex> lock(g_bufferMutex);
                fname = g_bgmFilenameBuffer;
                g_bNewBgmAvailable = false;
            }
            ProcessBgmTrigger(fname);
        }
    }
    Log("BGM Worker Thread shutting down.");
    FlushLog();
}

// =============================================================
// HOOK INITIALIZATION
// =============================================================
struct DxgiHookAddresses {
    uintptr_t present = 0;
    uintptr_t resizeBuffers = 0;
    // Zero when the system has no IDXGISwapChain3 (before Windows 10), so no ResizeBuffers1 exists.
    uintptr_t resizeBuffers1 = 0;
};

// Hooks one resize entry point. Returns false if it exists but couldn't be hooked.
template <typename Detour, typename Original>
bool HookResizeEntry(uintptr_t address, Detour detour, Original* original, const char* name) {
    if (!address) {
        return true;
    }
    LPVOID target = reinterpret_cast<LPVOID>(address);
    if (MH_CreateHook(target, reinterpret_cast<LPVOID>(detour), reinterpret_cast<LPVOID*>(original)) != MH_OK) {
        Log(std::string(name) + " hook could not be created.");
        return false;
    }
    const MH_STATUS status = MH_EnableHook(target);
    if (status != MH_OK && status != MH_ERROR_ENABLED) {
        Log(std::string(name) + " hook could not be enabled.");
        return false;
    }
    return true;
}

DxgiHookAddresses FindDxgiHookAddresses(HWND hWnd) {
    DXGI_SWAP_CHAIN_DESC sd;
    ZeroMemory(&sd, sizeof(sd));
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    ID3D11Device* pDevice = nullptr;
    IDXGISwapChain* pSwapChain = nullptr;

    HRESULT hr = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &sd, &pSwapChain, &pDevice, NULL, NULL);

    DxgiHookAddresses addresses;
    if (SUCCEEDED(hr)) {
        void** pVTable = *(void***)pSwapChain;
        addresses.present = reinterpret_cast<uintptr_t>(pVTable[8]);
        addresses.resizeBuffers = reinterpret_cast<uintptr_t>(pVTable[13]);
        IDXGISwapChain3* pSwapChain3 = nullptr;
        if (SUCCEEDED(pSwapChain->QueryInterface(__uuidof(IDXGISwapChain3), reinterpret_cast<void**>(&pSwapChain3)))) {
            void** pVTable3 = *(void***)pSwapChain3;
            addresses.resizeBuffers1 = reinterpret_cast<uintptr_t>(pVTable3[39]);
            pSwapChain3->Release();
        }
        pSwapChain->Release();
        pDevice->Release();
    } else {
        std::stringstream ss;
        ss << "D3D11CreateDeviceAndSwapChain failed! HRESULT: 0x" << std::hex << hr;
        Log(ss.str());
    }

    return addresses;
}

void InitializeHooks() {
    // Guard against multiple initializations
    static bool s_bInitialized = false;
    if (s_bInitialized) {
        Log("InitializeHooks already called, skipping duplicate initialization.");
        return;
    }
    s_bInitialized = true;

    // Process-lifetime proxy policy: callbacks and detached workers retain code
    // addresses indefinitely. Pin after loader-lock exit; explicit dynamic
    // unloading is intentionally unsupported and process shutdown owns handles.
    if (!PinModuleForProcessLifetime()) {
        Log("Failed to pin the proxy module; hooks were not installed.");
        FlushLog();
        return;
    }
    g_WindowSubclass.Configure(
        g_ModuleHandle,
        WndProc,
        kBgmInfoSubclassId
    );

    Log("Hook thread started.");

    DetectAndConfigure();
    LoadConfig();

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    CoInitializeScope coInitializeScope{SUCCEEDED(hr)};
    if (FAILED(hr)) {
        Log("CoInitializeEx failed! HR: " + std::to_string(hr));
    } else {
        Log("CoInitializeEx successful.");
    }

    // Don't block for the game window here; renderer initialization gets it from the active swap chain.
    // Create a temporary window for vtable discovery
    HWND hTempWnd = CreateWindowExA(0, "STATIC", "TempD3D11Window", 0, 0, 0, 1, 1, NULL, NULL, NULL, NULL);
    if (!hTempWnd) {
        Log("Failed to create temporary window for hook discovery");
        FlushLog();
        return;
    }

    MH_STATUS mhStatus = MH_Initialize();
    if (mhStatus != MH_OK && mhStatus != MH_ERROR_ALREADY_INITIALIZED) {
        Log("MH_Initialize failed with status: " + std::to_string(mhStatus));
        DestroyWindow(hTempWnd);
        FlushLog();
        return;
    }
    Log("MH_Initialize successful.");

    LoadBgmMap();

    g_bWorkerThreadActive = true;
    g_workerWakeEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_workerThread = std::thread(BgmWorkerThread);
    g_workerThread.detach();

    if (g_Config.soundManagerRVA != 0) {
        uintptr_t base = (uintptr_t)GetModuleHandle(NULL);
        LPVOID pSoundManagerAddr = (LPVOID)(base + g_Config.soundManagerRVA);
        if (MH_CreateHook(pSoundManagerAddr, &My_SoundManager, (LPVOID*)&g_pfnOriginalSoundManager) != MH_OK) {
            Log("MH_CreateHook for SoundManager failed!");
        } else {
            Log("MH_CreateHook for SoundManager successful.");
        }
    } else {
        HMODULE hKernel32 = GetModuleHandleA("kernel32.dll");
        if (hKernel32) {
            void* pCreateFileW = (void*)GetProcAddress(hKernel32, "CreateFileW");
            if (pCreateFileW) {
                MH_CreateHook(pCreateFileW, &Detour_CreateFileW, (LPVOID*)&g_pfnOriginalCreateFileW);
                Log("Hooked CreateFileW");
            }

            void* pCreateFileA = (void*)GetProcAddress(hKernel32, "CreateFileA");
            if (pCreateFileA) {
                if (MH_CreateHook(pCreateFileA, &Detour_CreateFileA, (LPVOID*)&g_pfnOriginalCreateFileA) != MH_OK) {
                    Log("Failed to hook CreateFileA!");
                } else {
                    Log("Hooked CreateFileA successfully.");
                }
            }
        }
    }

    // Gamepad blocking removed as requested
    DxgiHookAddresses hookAddresses = FindDxgiHookAddresses(hTempWnd);
    DestroyWindow(hTempWnd);  // Done with temp window

    // Holding a view across frames is only safe when every resize entry point releases it first.
    if (hookAddresses.resizeBuffers) {
        const bool resizeHooked = HookResizeEntry(
            hookAddresses.resizeBuffers, &My_ResizeBuffers, &g_pfnOriginalResizeBuffers, "ResizeBuffers");
        const bool resize1Hooked = HookResizeEntry(
            hookAddresses.resizeBuffers1, &My_ResizeBuffers1, &g_pfnOriginalResizeBuffers1, "ResizeBuffers1");
        if (resizeHooked && resize1Hooked) {
            g_canCacheRenderTarget = true;
            Log(hookAddresses.resizeBuffers1
                    ? "ResizeBuffers and ResizeBuffers1 hooks enabled; render-target caching active."
                    : "ResizeBuffers hook enabled (no ResizeBuffers1 on this system); render-target caching active.");
        } else {
            Log("Using per-frame render targets.");
        }
    }

    if (hookAddresses.present) {
        std::stringstream ss;
        ss << "FindDxgiHookAddresses successful. Present found at: 0x" << std::hex << hookAddresses.present;
        Log(ss.str());
        if (MH_CreateHook(reinterpret_cast<LPVOID>(hookAddresses.present), &My_Present, reinterpret_cast<LPVOID*>(&g_pfnOriginalPresent)) != MH_OK) {
            Log("MH_CreateHook for Present failed!");
        } else {
            Log("MH_CreateHook for Present successful.");
        }
    } else {
        Log("FindDxgiHookAddresses FAILED to find Present!");
    }

    if (MH_EnableHook(MH_ALL_HOOKS) != MH_OK) {
        Log("MH_EnableHook(MH_ALL_HOOKS) failed!");
        g_bWorkerThreadActive = false;
        SignalBgmWorker();
        return;
    }
    Log("All hooks enabled.");
}

// =============================================================
// DLL ENTRY POINT
// =============================================================
// Windows serializes DLL_THREAD_ATTACH notifications with DLL_PROCESS_ATTACH.
// A std::thread constructor may wait for the new thread to start, which can
// deadlock a dynamic LoadLibrary call while this DLL holds the loader lock.
DWORD WINAPI InitializeHooksThread(LPVOID) {
    InitializeHooks();
    return 0;
}

BOOL WINAPI DllMain(HMODULE hModule, DWORD fdwReason, LPVOID lpReserved) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        g_ModuleHandle = hModule;
        DisableThreadLibraryCalls(hModule);
        DetectProxyType(hModule);
        // Queue initialization without waiting for the worker or invoking the
        // C++ thread startup handshake. The thread entry runs after DllMain
        // releases the loader lock. Closing the handle does not stop the thread.
        if (HANDLE thread = CreateThread(nullptr, 0, InitializeHooksThread, nullptr, 0, nullptr)) {
            CloseHandle(thread);
        } else {
            OutputDebugStringA("Falcom BGM Info: failed to start initialization thread.\n");
        }
    }
    else if (fdwReason == DLL_PROCESS_DETACH) {
        g_shutdownRequested = true;
        g_bWorkerThreadActive = false;
        SignalBgmWorker();
    }

    return TRUE;
}
