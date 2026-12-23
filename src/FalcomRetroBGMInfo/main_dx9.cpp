#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <shlwapi.h>
#pragma comment(lib, "shlwapi.lib")
#include <psapi.h>
#pragma comment(lib, "psapi.lib")
#include "universal_proxy_x86.h"

#include <d3d9.h>
#pragma comment(lib, "d3d9.lib")
#include <d3dx9tex.h>
#pragma comment(lib, "d3dx9.lib")

#include <MinHook.h>
#include <map>
#include <string>
#include <fstream>
#include <chrono>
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
#include "imgui_impl_dx9.h"
#include "bgm_path_utils.h"
#include "owner_thread_subclass.h"
#include "synchronized_snapshot.h"
#include "toast_ui.h"

// =============================================================
// CONFIGURATION SYSTEM
// =============================================================
enum class GameID {
    Unknown, XanaduNext, YsSeven, YsOrigin, YsVI, YsFelghana, SkyFC, SkySC, Sky3rd, Zwei2
};

struct GameConfig {
    std::string gameName;
    std::string windowTitlePart;
    std::vector<std::string> yamlFiles;
    bool useFileHook;
    bool useRvaHook;
    uintptr_t bgmFuncRVA;
    std::string signature;
};

struct ModConfig {
    bool ignoreCooldown = false;
    int showHotkey = VK_F2;
    int menuHotkey = VK_F1;
    float toastDuration = 5.0f;
    int cooldownHours = 5;
    bool showJapanese = true;
    float uiScale = toast_ui::DefaultScale;
    bool autoScale = false;
};

struct BgmInfo {
    std::string songName, japaneseName, disc, track, album, rawFileName;
};

// =============================================================
// GLOBALS
// =============================================================
GameConfig g_Config;
SynchronizedSnapshot<ModConfig> g_ModConfig;
GameID g_CurrentGame = GameID::Unknown;
static std::mutex g_LogMutex;
static std::mutex g_ConfigSaveMutex;
static HANDLE g_LogFileHandle = INVALID_HANDLE_VALUE;
static std::string g_modDirectory = "";
static bool g_IsGog = false;
static HMODULE g_ModuleHandle = nullptr;

static std::map<std::string, BgmInfo> g_bgmMap;
static BgmInfo g_currentBgmInfo;
static std::map<std::string, std::chrono::steady_clock::time_point> g_songLastShown;
static std::string g_lastTriggeredFile = "";
static std::mutex g_BgmMutex;

static float g_toastTimer = 0.0f;
static float g_toastCurrentX = -10000.0f;
static float g_lastDisplayWidth = 0.0f;
static float g_lastDisplayHeight = 0.0f;

static std::atomic<bool> g_imguiInitialized = false;
static std::atomic<bool> g_showMenu = false;
static bool g_isRemapping = false;
static std::recursive_mutex g_RendererMutex;
static HWND g_hWindow = nullptr;
static IDirect3DDevice9* g_pRendererDevice = nullptr;
static bool g_win32BackendInitialized = false;
static bool g_dx9BackendInitialized = false;
static constexpr UINT_PTR kBgmInfoSubclassId = 0x4642474D;
static bgm_window::OwnerThreadSubclass g_WindowSubclass;
static ImFont* g_pMenuFont = nullptr;
static ImFont* g_pToastFont = nullptr;
static LPDIRECT3DTEXTURE9 g_pToastTexture = nullptr;
static bool g_textureLoadAttempted = false;
static float g_TextureWidth = 0.0f;
static float g_TextureHeight = 0.0f;
static std::atomic<uint32_t> g_resetDepth = 0;
static std::atomic<uint64_t> g_resetGeneration = 0;
static std::atomic<uint64_t> g_successfulResetGeneration = 0;
static std::atomic<bool> g_dx9DeviceObjectsInvalidated = false;
static std::once_flag g_FileHookOnce;
static std::once_flag g_DeviceHookOnce;
static std::once_flag g_BgmWorkerOnce;

static std::thread g_workerThread;
static std::mutex g_bufferMutex;
static char g_bgmFilenameBuffer[MAX_PATH];
static std::atomic<bool> g_bNewBgmAvailable = false;
static std::atomic<bool> g_bWorkerThreadActive = true;
static std::atomic<bool> g_bWorkerThreadStarted = false;
static std::atomic<HANDLE> g_workerWakeEvent = nullptr;

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

// =============================================================
// UTILS
// =============================================================
std::string ResolveModDirectory() {
    char path[MAX_PATH];
    HMODULE hModule = NULL;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)&ResolveModDirectory, &hModule);
    GetModuleFileNameA(hModule, path, MAX_PATH);
    PathRemoveFileSpecA(path);
    return std::string(path);
}

void Log(const std::string& message) {
    std::string dir = g_modDirectory;
    if (dir.empty()) dir = ResolveModDirectory();
    std::lock_guard<std::mutex> lock(g_LogMutex);
    if (g_LogFileHandle == INVALID_HANDLE_VALUE) {
        const std::string path = dir + "\\mod_log.txt";
        g_LogFileHandle = CreateFileA(
            path.c_str(),
            FILE_APPEND_DATA,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            OPEN_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr
        );
    }
    if (g_LogFileHandle == INVALID_HANDLE_VALUE) {
        return;
    }
    
    auto time = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    char time_str[26];
    ctime_s(time_str, sizeof(time_str), &time);
    time_str[24] = '\0';
    
    const std::string line =
        "[" + std::string(time_str) + "] " + message + "\r\n";
    DWORD bytesWritten = 0;
    WriteFile(
        g_LogFileHandle,
        line.data(),
        static_cast<DWORD>(line.size()),
        &bytesWritten,
        nullptr
    );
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

void WCharToString(const WCHAR* wstr, char* buffer, size_t bufferSize) {
    if (!wstr || !buffer) return;
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, buffer, (int)bufferSize, NULL, NULL);
}

void SignalBgmWorker() {
    HANDLE wakeEvent = g_workerWakeEvent.load();
    if (wakeEvent) {
        SetEvent(wakeEvent);
    }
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

// Only mapped tracks are queued, so sound effects opened around a BGM change
// can't replace the pending name before the worker reads it.
bool PublishPendingBgmFilename(const char* filename) {
    if (!filename || !FindBgmEntry(filename)) {
        return false;
    }

    bool published = false;
    {
        std::lock_guard<std::mutex> lock(g_bufferMutex);
        if (strcpy_s(
                g_bgmFilenameBuffer,
                MAX_PATH,
                filename) == 0) {
            g_bNewBgmAvailable = true;
            published = true;
        }
    }
    if (published) {
        SignalBgmWorker();
    }
    return published;
}

bool PublishPendingBgmFilename(const wchar_t* filename) {
    if (!filename) {
        return false;
    }

    char convertedFilename[MAX_PATH] = {};
    WCharToString(
        filename,
        convertedFilename,
        MAX_PATH
    );
    if (convertedFilename[0] == '\0') {
        return false;
    }
    return PublishPendingBgmFilename(convertedFilename);
}

void SaveConfig() {
    std::string path = g_modDirectory + "\\mod_config.yaml";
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
            out << YAML::Key << "AutoScale" << YAML::Value << config.autoScale;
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
    } catch (...) {}
}

void LoadConfig() {
    std::string path = g_modDirectory + "\\mod_config.yaml";
    std::ifstream fin(path);
    if (!fin.is_open()) {
        SaveConfig();
        return;
    }
    try {
        YAML::Node config = YAML::Load(fin);
        ModConfig loadedConfig = g_ModConfig.Load();
        if (config["IgnoreCooldown"]) loadedConfig.ignoreCooldown = config["IgnoreCooldown"].as<bool>();
        if (config["AlwaysShow"]) loadedConfig.ignoreCooldown = config["AlwaysShow"].as<bool>();
        if (config["ShowHotkey"]) loadedConfig.showHotkey = config["ShowHotkey"].as<int>();
        if (config["MenuHotkey"]) loadedConfig.menuHotkey = config["MenuHotkey"].as<int>();
        if (config["ToastDuration"]) loadedConfig.toastDuration = config["ToastDuration"].as<float>();
        if (config["CooldownHours"]) loadedConfig.cooldownHours = config["CooldownHours"].as<int>();
        if (config["ShowJapanese"]) loadedConfig.showJapanese = config["ShowJapanese"].as<bool>();
        if (config["UIScale"]) loadedConfig.uiScale = toast_ui::NormalizeScale(config["UIScale"].as<float>());
        if (config["AutoScale"]) loadedConfig.autoScale = config["AutoScale"].as<bool>();
        g_ModConfig.Store(loadedConfig);
    } catch (...) {}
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
// MEMORY SCANNER
// =============================================================
namespace MemoryScanner {
    uintptr_t Scan(const std::string& pattern) {
        if (pattern.empty()) return 0;
        
        HMODULE hModule = GetModuleHandle(NULL);
        MODULEINFO mi;
        if (!GetModuleInformation(GetCurrentProcess(), hModule, &mi, sizeof(mi))) return 0;
        
        uint8_t* baseAddr = (uint8_t*)mi.lpBaseOfDll;
        size_t imageSize = mi.SizeOfImage;
        
        std::vector<int> bytes;
        std::stringstream ss(pattern);
        std::string word;
        while (ss >> word) {
            if (word == "?" || word == "??") bytes.push_back(-1);
            else bytes.push_back(std::stoi(word, nullptr, 16));
        }
        if (bytes.empty()) return 0;
        
        uint8_t* currentAddr = baseAddr;
        while (currentAddr < baseAddr + imageSize) {
            MEMORY_BASIC_INFORMATION mbi;
            if (!VirtualQuery(currentAddr, &mbi, sizeof(mbi))) break;
            
            if (mbi.State == MEM_COMMIT && 
                (mbi.Protect == PAGE_EXECUTE_READ || mbi.Protect == PAGE_EXECUTE_READWRITE || mbi.Protect == PAGE_READONLY || mbi.Protect == PAGE_READWRITE)) {
                
                uint8_t* regionStart = (uint8_t*)mbi.BaseAddress;
                size_t regionSize = mbi.RegionSize;
                
                if (regionStart < baseAddr) {
                    size_t diff = baseAddr - regionStart;
                    if (regionSize > diff) { regionSize -= diff; regionStart = baseAddr; } else regionSize = 0;
                }
                if (regionStart + regionSize > baseAddr + imageSize) {
                    regionSize = (baseAddr + imageSize) - regionStart;
                }

                if (regionSize >= bytes.size()) {
                    for (size_t i = 0; i <= regionSize - bytes.size(); i++) {
                        bool found = true;
                        for (size_t j = 0; j < bytes.size(); j++) {
                            if (bytes[j] != -1 && regionStart[i + j] != (uint8_t)bytes[j]) {
                                found = false;
                                break;
                            }
                        }
                        if (found) return (uintptr_t)(regionStart + i);
                    }
                }
            }
            currentAddr = (uint8_t*)mbi.BaseAddress + mbi.RegionSize;
        }
        return 0;
    }
}

// Global thread-local guard to prevent recursion crashes in fopen/Log
static thread_local bool g_InHookExecution = false;

bool __stdcall TryExtract(DWORD addr) {
    if (addr < 0x10000 || addr > 0x7FFFFFFF) return false;
    
    char* p = (char*)addr;
    __try {
        if (p[0] < 32 || p[0] > 126) return false;
        size_t l = 0;
        while (l < MAX_PATH && p[l] != 0) l++;
        if (l < 4) return false;
        
        if (tolower(p[l-1]) == 'g' && tolower(p[l-2]) == 'g' && tolower(p[l-3]) == 'o' && p[l-4] == '.') {
            return PublishPendingBgmFilename(p);
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
    return false;
}

// =============================================================
// CRT HOOKS
// =============================================================
typedef FILE* (__cdecl* PFN_FOPEN)(const char*, const char*);
static PFN_FOPEN g_pfnOriginalFopenUCRT = nullptr;
static PFN_FOPEN g_pfnOriginalFopenMSVCRT = nullptr;

FILE* __cdecl Detour_Fopen_UCRT(const char* filename, const char* mode) {
    if (g_InHookExecution) return g_pfnOriginalFopenUCRT(filename, mode);
    g_InHookExecution = true;
    if (filename) TryExtract((DWORD)filename);
    FILE* res = g_pfnOriginalFopenUCRT(filename, mode);
    g_InHookExecution = false;
    return res;
}

FILE* __cdecl Detour_Fopen_MSVCRT(const char* filename, const char* mode) {
    if (g_InHookExecution) return g_pfnOriginalFopenMSVCRT(filename, mode);
    g_InHookExecution = true;
    if (filename) TryExtract((DWORD)filename);
    FILE* res = g_pfnOriginalFopenMSVCRT(filename, mode);
    g_InHookExecution = false;
    return res;
}

// =============================================================
// GAME DETECTION
// =============================================================
void DetectAndConfigure() {
    char exePath[MAX_PATH];
    GetModuleFileNameA(NULL, exePath, MAX_PATH);
    std::string exe = exePath;
    std::transform(exe.begin(), exe.end(), exe.begin(), ::tolower);

    HANDLE hFile = CreateFileA(exePath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    DWORD size = 0;
    if (hFile != INVALID_HANDLE_VALUE) {
        size = GetFileSize(hFile, NULL);
        CloseHandle(hFile);
    }

    if (exe.find("xanadu.exe") != std::string::npos) {
        g_CurrentGame = GameID::XanaduNext;
        g_Config.gameName = "Xanadu Next";
        g_Config.yamlFiles.push_back("BgmMap_XanaduNext.yaml");
        g_Config.useRvaHook = true;
        if (size == 1259008) { // GOG
            g_IsGog = true;
            g_Config.bgmFuncRVA = 0xDB990;
            g_Config.signature = ""; 
        } else { // Steam
            g_IsGog = false;
            g_Config.bgmFuncRVA = 0xC9B60;
            g_Config.signature = ""; 
        }
    }
    else if (exe.find("ys7.exe") != std::string::npos) {
        g_CurrentGame = GameID::YsSeven;
        g_Config.gameName = "Ys Seven";
        g_Config.yamlFiles.push_back("BgmMap_Ys7.yaml");
        g_Config.useRvaHook = true;
        g_Config.useFileHook = false;
        if (size == 2300928) { // GOG
            g_IsGog = true;
            g_Config.bgmFuncRVA = 0xEC6E0;
            g_Config.signature = "";
        } else if (size == 2429296) { // Steam
            g_IsGog = false;
            g_Config.bgmFuncRVA = 0x1445E0;
            g_Config.signature = "";
        }
    }
    else if (exe.find("yso_win.exe") != std::string::npos) {
        g_CurrentGame = GameID::YsOrigin;
        g_Config.gameName = "Ys Origin";
        g_Config.yamlFiles.push_back("BgmMap_YsOrigin.yaml");
        g_Config.useFileHook = true;
    }
    else if (exe.find("ys6_win_dx9.exe") != std::string::npos) {
        g_CurrentGame = GameID::YsVI;
        g_Config.gameName = "Ys VI";
        g_Config.yamlFiles.push_back("BgmMap_Ys6.yaml");
        g_Config.useFileHook = true;
    }
    else if (exe.find("ysf_win_dx9.exe") != std::string::npos) {
        g_CurrentGame = GameID::YsFelghana;
        g_Config.gameName = "Ys: Felghana";
        g_Config.yamlFiles.push_back("BgmMap_YsFelghana.yaml");
        g_Config.useFileHook = true;
    }
    else if (exe.find("zwei2pdx9.exe") != std::string::npos) {
        g_CurrentGame = GameID::Zwei2;
        g_Config.gameName = "Zwei II";
        g_Config.yamlFiles.push_back("BgmMap_Zwei2.yaml");
        g_Config.useFileHook = true;
    }
    else if (exe.find("ed6_win") != std::string::npos) {
        if (exe.find("win2") != std::string::npos) {
            g_CurrentGame = GameID::SkySC;
            g_Config.gameName = "Trails SC";
            g_Config.yamlFiles.push_back("BgmMap_SkySC.yaml");
        }
        else if (exe.find("win3") != std::string::npos) {
            g_CurrentGame = GameID::Sky3rd;
            g_Config.gameName = "Trails 3rd";
            g_Config.yamlFiles.push_back("BgmMap_Sky3rd.yaml");
        }
        else {
            g_CurrentGame = GameID::SkyFC;
            g_Config.gameName = "Trails FC";
            g_Config.yamlFiles.push_back("BgmMap_SkyFC.yaml");
        }
        g_Config.useFileHook = true;
    }
    else {
        g_CurrentGame = GameID::Unknown;
        g_Config.gameName = "Unknown Game";
        g_Config.yamlFiles.push_back("BgmMap.yaml");
        g_Config.useFileHook = true;
    }
    Log("Detected: " + g_Config.gameName);
}

// =============================================================
// INPUT & WNDPROC
// =============================================================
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
    if (uMsg == WM_KEYDOWN || uMsg == WM_SYSKEYDOWN) {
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

// =============================================================
// GRAPHICS HOOKS
// =============================================================
typedef HRESULT(WINAPI* PFN_ENDSCENE)(IDirect3DDevice9* pDevice);
static PFN_ENDSCENE g_pfnOriginalEndScene = nullptr;
typedef HRESULT(WINAPI* PFN_RESET)(IDirect3DDevice9* pDevice, D3DPRESENT_PARAMETERS* pPresentationParameters);
static PFN_RESET g_pfnOriginalReset = nullptr;
typedef IDirect3D9* (WINAPI* PFN_DIRECT3DCREATE9)(UINT SDKVersion);
static PFN_DIRECT3DCREATE9 g_pfnOriginalDirect3DCreate9 = nullptr;
typedef HRESULT(WINAPI* PFN_CREATEDEVICE)(IDirect3D9* pD3D, UINT Adapter, D3DDEVTYPE DeviceType, HWND hFocusWindow, DWORD BehaviorFlags, D3DPRESENT_PARAMETERS* pPresentationParameters, IDirect3DDevice9** ppReturnedDeviceInterface);
static PFN_CREATEDEVICE g_pfnOriginalCreateDevice = nullptr;

typedef HANDLE(WINAPI* PFN_CREATEFILEW)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
typedef HANDLE(WINAPI* PFN_CREATEFILEA)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
static PFN_CREATEFILEW g_pfnOriginalCreateFileW = nullptr;
static PFN_CREATEFILEA g_pfnOriginalCreateFileA = nullptr;
HANDLE WINAPI Detour_CreateFileW(LPCWSTR lpFileName, DWORD dwAccess, DWORD dwShare, LPSECURITY_ATTRIBUTES lpSec, DWORD dwDisp, DWORD dwFlags, HANDLE hTemplate);
HANDLE WINAPI Detour_CreateFileA(LPCSTR lpFileName, DWORD dwAccess, DWORD dwShare, LPSECURITY_ATTRIBUTES lpSec, DWORD dwDisp, DWORD dwFlags, HANDLE hTemplate);
void BgmWorkerThread();

bool EnsureBgmWorkerStarted() {
    std::call_once(g_BgmWorkerOnce, []() {
        if (!g_workerWakeEvent.load()) {
            Log("BGM worker event is unavailable; worker was not started.");
            return;
        }

        g_bWorkerThreadActive = true;
        g_workerThread = std::thread(BgmWorkerThread);
        g_workerThread.detach();
        g_bWorkerThreadStarted = true;
    });
    return g_bWorkerThreadStarted.load();
}

void LoadDdsTexture(IDirect3DDevice9* pDevice) {
    if (g_textureLoadAttempted) {
        return;
    }
    g_textureLoadAttempted = true;

    std::string path = g_modDirectory + "\\assets/bgm_info.dds";
    if (SUCCEEDED(D3DXCreateTextureFromFileA(pDevice, path.c_str(), &g_pToastTexture))) {
        D3DSURFACE_DESC desc;
        g_pToastTexture->GetLevelDesc(0, &desc);
        g_TextureWidth = (float)desc.Width;
        g_TextureHeight = (float)desc.Height;
    }
}

void EnsureFileHooks() {
    if (!g_Config.useFileHook) {
        return;
    }

    std::call_once(g_FileHookOnce, []() {
        if (!EnsureBgmWorkerStarted()) {
            return;
        }
        HMODULE kernel32 = GetModuleHandleA("kernel32.dll");
        if (!kernel32) {
            return;
        }
        MH_CreateHook(
            GetProcAddress(kernel32, "CreateFileW"),
            &Detour_CreateFileW,
            reinterpret_cast<LPVOID*>(&g_pfnOriginalCreateFileW)
        );
        MH_CreateHook(
            GetProcAddress(kernel32, "CreateFileA"),
            &Detour_CreateFileA,
            reinterpret_cast<LPVOID*>(&g_pfnOriginalCreateFileA)
        );
        MH_EnableHook(MH_ALL_HOOKS);
    });
}

bool HasRendererResourcesLocked() {
    return
        g_pRendererDevice ||
        g_win32BackendInitialized ||
        g_dx9BackendInitialized ||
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

    if (g_dx9BackendInitialized) {
        ImGui_ImplDX9_Shutdown();
        g_dx9BackendInitialized = false;
    }
    if (g_win32BackendInitialized) {
        ImGui_ImplWin32_Shutdown();
        g_win32BackendInitialized = false;
    }
    if (g_pToastTexture) {
        g_pToastTexture->Release();
        g_pToastTexture = nullptr;
    }
    if (ImGui::GetCurrentContext()) {
        ImGui::DestroyContext();
    }
    if (g_pRendererDevice) {
        g_pRendererDevice->Release();
        g_pRendererDevice = nullptr;
    }

    g_pMenuFont = nullptr;
    g_pToastFont = nullptr;
    g_textureLoadAttempted = false;
    g_TextureWidth = 0.0f;
    g_TextureHeight = 0.0f;
    g_lastDisplayWidth = 0.0f;
    g_lastDisplayHeight = 0.0f;
    g_dx9DeviceObjectsInvalidated = false;
    g_successfulResetGeneration = 0;
    g_hWindow = nullptr;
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
                g_pRendererDevice))) {
        g_imguiInitialized = true;
        return true;
    }

    LogSubclassFailureLocked();
    if (g_WindowSubclass.CanDisposeRenderer() &&
        HasRendererResourcesLocked()) {
        FinalizeRendererShutdownLocked();
    }
    return false;
}

bool InitializeRendererLocked(
    IDirect3DDevice9* pDevice,
    HWND window
) {
    if (!pDevice || !window) {
        return false;
    }

    g_hWindow = window;
    g_pRendererDevice = pDevice;
    g_pRendererDevice->AddRef();
    
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouse;
    io.ConfigFlags |= ImGuiConfigFlags_NoKeyboard;
    
    std::string f1 = g_modDirectory + "\\assets/mod_font.otf";
    std::string f2 = g_modDirectory + "\\assets/mod_font_japanese.ttf";
    const ImWchar* r = io.Fonts->GetGlyphRangesJapanese();
    
    g_pMenuFont = io.Fonts->AddFontFromFileTTF(f1.c_str(), 18.0f);
    if (g_pMenuFont) { ImFontConfig cfg1; cfg1.MergeMode = true; io.Fonts->AddFontFromFileTTF(f2.c_str(), 18.0f, &cfg1, r); }
    g_pToastFont = io.Fonts->AddFontFromFileTTF(f1.c_str(), 28.0f);
    if (g_pToastFont) { ImFontConfig cfg2; cfg2.MergeMode = true; io.Fonts->AddFontFromFileTTF(f2.c_str(), 28.0f, &cfg2, r); }
    
    LoadDdsTexture(pDevice);
    if (!ImGui_ImplWin32_Init(g_hWindow)) {
        FinalizeRendererShutdownLocked();
        return false;
    }
    g_win32BackendInitialized = true;
    if (!ImGui_ImplDX9_Init(pDevice)) {
        FinalizeRendererShutdownLocked();
        return false;
    }
    g_dx9BackendInitialized = true;

    const std::uintptr_t rendererToken =
        reinterpret_cast<std::uintptr_t>(pDevice);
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
    IDirect3DDevice9* pDevice,
    HWND window
) {
    const bool sameOwnership =
        g_pRendererDevice == pDevice &&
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
            reinterpret_cast<std::uintptr_t>(pDevice))) {
        LogSubclassFailureLocked();
        return false;
    }
    return InitializeRendererLocked(pDevice, window);
}

HWND ResolveDeviceWindow(IDirect3DDevice9* pDevice) {
    IDirect3DSwapChain9* swapChain = nullptr;
    if (SUCCEEDED(pDevice->GetSwapChain(0, &swapChain)) &&
        swapChain) {
        D3DPRESENT_PARAMETERS presentParameters = {};
        const HRESULT result =
            swapChain->GetPresentParameters(&presentParameters);
        swapChain->Release();
        if (SUCCEEDED(result) &&
            presentParameters.hDeviceWindow) {
            return presentParameters.hDeviceWindow;
        }
    }

    D3DDEVICE_CREATION_PARAMETERS creationParameters = {};
    if (SUCCEEDED(pDevice->GetCreationParameters(
            &creationParameters))) {
        return creationParameters.hFocusWindow;
    }
    return nullptr;
}

HRESULT WINAPI My_EndScene(IDirect3DDevice9* pDevice) {
    if (g_resetDepth.load() != 0) {
        return g_pfnOriginalEndScene(pDevice);
    }

    const HWND deviceWindow = ResolveDeviceWindow(pDevice);
    if (!deviceWindow) {
        return g_pfnOriginalEndScene(pDevice);
    }

    IDirect3DSurface9* pCurrentRT = nullptr;
    IDirect3DSurface9* pBackBuffer = nullptr;
    bool isBackBuffer = false;
    D3DSURFACE_DESC backBufferDesc = {};
    if (SUCCEEDED(pDevice->GetRenderTarget(0, &pCurrentRT)) && pCurrentRT) {
        if (SUCCEEDED(pDevice->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &pBackBuffer)) && pBackBuffer) {
            isBackBuffer = (pCurrentRT == pBackBuffer);
            if (isBackBuffer && FAILED(pBackBuffer->GetDesc(&backBufferDesc))) {
                backBufferDesc = {};
            }
            pBackBuffer->Release();
        }
        pCurrentRT->Release();
    }
    if (!isBackBuffer) return g_pfnOriginalEndScene(pDevice);

    std::unique_lock<std::recursive_mutex> rendererLock(g_RendererMutex);
    if (g_resetDepth.load() != 0 ||
        !EnsureRendererLocked(
            pDevice,
            deviceWindow)) {
        rendererLock.unlock();
        return g_pfnOriginalEndScene(pDevice);
    }
    if (g_dx9DeviceObjectsInvalidated.load()) {
        const uint64_t currentResetGeneration =
            g_resetGeneration.load();
        if (g_successfulResetGeneration.load() !=
            currentResetGeneration) {
            rendererLock.unlock();
            return g_pfnOriginalEndScene(pDevice);
        }
        if (!ImGui_ImplDX9_CreateDeviceObjects()) {
            rendererLock.unlock();
            return g_pfnOriginalEndScene(pDevice);
        }
        g_textureLoadAttempted = false;
        g_dx9DeviceObjectsInvalidated = false;
    }
    if (!g_pToastTexture && !g_textureLoadAttempted) {
        LoadDdsTexture(pDevice);
    }
    
    ModConfig config = g_ModConfig.Load();
    bool saveConfigRequested = false;
    ImGui_ImplDX9_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGuiIO& io = ImGui::GetIO();
    if (backBufferDesc.Width > 0 && backBufferDesc.Height > 0) {
        io.DisplaySize = ImVec2((float)backBufferDesc.Width, (float)backBufferDesc.Height);
    }
    if (io.DisplaySize.x != g_lastDisplayWidth || io.DisplaySize.y != g_lastDisplayHeight) {
        g_lastDisplayWidth = io.DisplaySize.x;
        g_lastDisplayHeight = io.DisplaySize.y;
        std::lock_guard<std::mutex> lock(g_BgmMutex);
        if (g_toastCurrentX != -10000.0f && g_toastTimer > 0.0f) g_toastCurrentX = -10000.0f;
    }
    ImGui::NewFrame();
    g_isRemapping = false;
    
    bool showMenu = g_showMenu.load();
    if (showMenu) {
        ImGui::SetNextWindowSize(ImVec2(400, 300), ImGuiCond_FirstUseEver);
        if (ImGui::Begin("Falcom BGM Info Settings", &showMenu)) {
            ImGui::Checkbox("Ignore Cooldown (Always Show)", &config.ignoreCooldown);
            ImGui::Checkbox("Show Japanese Name", &config.showJapanese);
            ImGui::SliderFloat("Toast Duration", &config.toastDuration, 1.0f, 20.0f, "%.1f seconds");
            ImGui::Checkbox("Auto Scale (1080p reference)", &config.autoScale);
            ImGui::SliderFloat("Toast Scale", &config.uiScale, toast_ui::MinScale, toast_ui::MaxScale, "%.2f");
            if (config.autoScale) {
                ImGui::Text("Resolution multiplier: %.2fx", toast_ui::ResolutionMultiplier(true, io.DisplaySize.y));
            }
            int h = config.cooldownHours;
            if (ImGui::SliderInt("Cooldown (Hours)", &h, 0, 24)) config.cooldownHours = h;
            ImGui::Separator();
            ImGui::Text("Hotkeys:");
            auto DrawRemapper = [&](const char* label, int& key) {
                std::string kn = GetKeyName(key);
                char buf[128]; sprintf_s(buf, "%s###%s_btn", kn.c_str(), label);
                if (ImGui::Button(buf, ImVec2(140, 0))) ImGui::OpenPopup(label);
                ImGui::SameLine(); ImGui::Text("%s", label);
                if (ImGui::BeginPopup(label)) {
                    g_isRemapping = true;
                    ImGui::Text("Press any key...");
                    for (int i = 1; i < 256; i++) {
                        if (GetAsyncKeyState(i) & 0x8000) {
                            if (i != VK_LBUTTON && i != VK_RBUTTON) {
                                key = i; ImGui::CloseCurrentPopup(); g_isRemapping = false; break;
                            }
                        }
                    }
                    if (ImGui::Button("Cancel")) { ImGui::CloseCurrentPopup(); g_isRemapping = false; }
                    ImGui::EndPopup();
                }
            };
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
            io.ConfigFlags |= ImGuiConfigFlags_NoMouse | ImGuiConfigFlags_NoKeyboard;
            io.MouseDrawCursor = false;
            saveConfigRequested = true;
        }
    }
    
    const float resolutionScale = toast_ui::ResolutionMultiplier(config.autoScale, io.DisplaySize.y);
    const float UI = toast_ui::EffectiveScale(config.uiScale, config.autoScale, io.DisplaySize.y);
    const float SP = 10.0f * resolutionScale, TX = 20.0f * UI, TY = 15.0f * UI, RO = 8.0f * UI;
    {
        std::lock_guard<std::mutex> lock(g_BgmMutex);
        if ((g_toastTimer > 0.0f || g_toastCurrentX != -10000.0f) && !g_currentBgmInfo.songName.empty()) {
            toast_ui::FontScope toastFont(g_pToastFont, UI);
            ImVec2 s1 = ImGui::CalcTextSize(g_currentBgmInfo.songName.c_str());
            float LH = ImGui::GetFontSize();
            std::string dt = (!g_currentBgmInfo.disc.empty() || !g_currentBgmInfo.track.empty()) ? "Disc " + g_currentBgmInfo.disc + ", Track " + g_currentBgmInfo.track : "";
            ImVec2 s2 = (config.showJapanese && !g_currentBgmInfo.japaneseName.empty()) ? ImGui::CalcTextSize(g_currentBgmInfo.japaneseName.c_str()) : ImVec2(0,0);
            float TW = std::max({s1.x, s2.x, ImGui::CalcTextSize(dt.c_str()).x, ImGui::CalcTextSize(g_currentBgmInfo.album.c_str()).x});
            int LC = 0; if (!g_currentBgmInfo.songName.empty()) LC++; if (config.showJapanese && !g_currentBgmInfo.japaneseName.empty()) LC++; if (!dt.empty()) LC++; if (!g_currentBgmInfo.album.empty()) LC++;
            float TH = LH * (float)LC + (LH * 0.2f * (LC - 1)), TTH = TH + (TY * 2.0f), NIW = TTH, BW = TW + (TX * 2.0f), TTW = NIW + BW;
            float target = toast_ui::OnscreenX(io.DisplaySize.x, TTW, SP);
            if (g_toastCurrentX == -10000.0f) g_toastCurrentX = io.DisplaySize.x + SP;
            float delta = io.DeltaTime;
            if (g_toastTimer > 0.0f) {
                if (g_toastCurrentX > target) g_toastCurrentX -= 1500.0f * resolutionScale * delta;
                if (g_toastCurrentX < target) g_toastCurrentX = target;
                g_toastTimer -= delta;
            } else {
                if (g_toastCurrentX < io.DisplaySize.x + SP) g_toastCurrentX += 1500.0f * resolutionScale * delta;
                else g_toastCurrentX = -10000.0f;
            }
            if (g_toastCurrentX != -10000.0f) {
                ImDrawList* dl = ImGui::GetForegroundDrawList();
                ImVec2 p_box(g_toastCurrentX + NIW, SP);
                dl->AddRectFilled(p_box, ImVec2(p_box.x + BW, SP + TTH), IM_COL32(0, 0, 0, 140), RO);
                if (g_pToastTexture) dl->AddImage((void*)g_pToastTexture, ImVec2(g_toastCurrentX, SP), ImVec2(g_toastCurrentX + NIW, SP + TTH));
                float cY = SP + (TTH - TH) * 0.5f;
                auto DrawLine = [&](const std::string& s, ImU32 col) {
                    if (!s.empty()) { dl->AddText(ImVec2(p_box.x + TX, cY), col, s.c_str()); cY += LH * 1.2f; }
                };
                DrawLine(g_currentBgmInfo.songName, IM_COL32_WHITE);
                if (config.showJapanese) DrawLine(g_currentBgmInfo.japaneseName, IM_COL32(200, 200, 200, 255));
                DrawLine(dt, IM_COL32(180, 180, 180, 255));
                DrawLine(g_currentBgmInfo.album, IM_COL32(180, 180, 180, 255));
            }
        }
    }
    ImGui::EndFrame();
    ImGui::Render();
    ImDrawData* drawData = ImGui::GetDrawData();
    if (drawData && drawData->TotalVtxCount > 0) {
        DWORD previousSrgbWriteEnable = FALSE;
        const bool hasSrgbState = SUCCEEDED(pDevice->GetRenderState(D3DRS_SRGBWRITEENABLE, &previousSrgbWriteEnable));
        pDevice->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
        ImGui_ImplDX9_RenderDrawData(drawData);
        if (hasSrgbState) {
            pDevice->SetRenderState(D3DRS_SRGBWRITEENABLE, previousSrgbWriteEnable);
        }
    }
    rendererLock.unlock();
    if (saveConfigRequested) {
        SaveConfig();
    }
    return g_pfnOriginalEndScene(pDevice);
}

HRESULT WINAPI Detour_Reset(IDirect3DDevice9* pDevice, D3DPRESENT_PARAMETERS* pPresentationParameters) {
    bool rendererReset = false;
    {
        std::lock_guard<std::recursive_mutex> lock(g_RendererMutex);
        if (g_pRendererDevice == pDevice &&
            g_dx9BackendInitialized) {
            rendererReset = true;
            g_resetDepth.fetch_add(1);
            g_resetGeneration.fetch_add(1);
            if (g_pToastTexture) {
                g_pToastTexture->Release();
                g_pToastTexture = nullptr;
            }
            g_textureLoadAttempted = true;
            ImGui_ImplDX9_InvalidateDeviceObjects();
            g_dx9DeviceObjectsInvalidated = true;
        }
    }

    const HRESULT result =
        g_pfnOriginalReset(pDevice, pPresentationParameters);

    if (rendererReset) {
        const uint64_t completedGeneration =
            g_resetGeneration.fetch_add(1) + 1;
        if (SUCCEEDED(result)) {
            g_successfulResetGeneration = completedGeneration;
        }
        g_resetDepth.fetch_sub(1);
    }
    return result;
}

// =============================================================
// BGM PROCESSING
// =============================================================
bool IsTarget(const char* filename) {
    return bgm_path::IsRetroAudioFile(filename);
}

bool IsTargetW(const wchar_t* filename) {
    return bgm_path::IsRetroAudioFile(filename);
}

void __stdcall NoteCreateFileW(LPCWSTR f) {
    if (f && IsTargetW(f)) {
        PublishPendingBgmFilename(f);
    }
}

void __stdcall NoteCreateFileA(LPCSTR f) {
    if (f && IsTarget(f)) {
        PublishPendingBgmFilename(f);
    }
}

// The CreateFile detours must end in a tail jump to the original, so the caller's
// return address reaches whatever hook runs next. SpecialK's CreateFile hooks let its
// own HID opens pass through by checking the calling module. A real call frame here
// made those opens look foreign, and SpecialK recursed until the stack overflowed.
// MSVC never tail-calls __stdcall on x86, so the jump is written by hand: the helper
// pops its copy of the filename, which leaves the caller's frame exactly as it arrived.
__declspec(naked) HANDLE WINAPI Detour_CreateFileW(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE) {
    __asm {
        push dword ptr [esp + 4]
        call NoteCreateFileW
        jmp dword ptr [g_pfnOriginalCreateFileW]
    }
}

__declspec(naked) HANDLE WINAPI Detour_CreateFileA(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE) {
    __asm {
        push dword ptr [esp + 4]
        call NoteCreateFileA
        jmp dword ptr [g_pfnOriginalCreateFileA]
    }
}

void ProcessBgmTrigger(const std::string& fn) {
    if (fn == g_lastTriggeredFile) return;
    g_lastTriggeredFile = fn;
    
    const auto* entry = FindBgmEntry(fn.c_str());
    if (!entry) return;

    const ModConfig config = g_ModConfig.Load();
    std::lock_guard<std::mutex> lock(g_BgmMutex);
    g_currentBgmInfo = entry->second;

    const auto now = std::chrono::steady_clock::now();
    const auto lastShown = g_songLastShown.find(entry->second.songName);
    const bool cooldownExpired =
        lastShown != g_songLastShown.end() &&
        std::chrono::duration_cast<std::chrono::hours>(now - lastShown->second).count() >=
            config.cooldownHours;
    const bool show = config.ignoreCooldown ||
                      lastShown == g_songLastShown.end() ||
                      cooldownExpired;
    if (show) {
        g_toastTimer = config.toastDuration;
        g_songLastShown[entry->second.songName] = now;
        g_toastCurrentX = -10000.0f;
    }
}

void BgmWorkerThread() {
    while (g_bWorkerThreadActive) {
        HANDLE wakeEvent = g_workerWakeEvent.load();
        if (!wakeEvent ||
            WaitForSingleObject(wakeEvent, INFINITE) !=
                WAIT_OBJECT_0) {
            break;
        }
        if (!g_bWorkerThreadActive) {
            break;
        }

        std::string f;
        {
            std::lock_guard<std::mutex> lock(g_bufferMutex);
            if (g_bNewBgmAvailable) {
                f = g_bgmFilenameBuffer;
                g_bNewBgmAvailable = false;
            }
        }
        if (!f.empty()) {
            ProcessBgmTrigger(f);
        }
    }
}

// =============================================================
// XANADU & YS7 HOOKS (RVA)
// =============================================================
static void* g_pfnOriginalPlayBgm = nullptr;
static void* g_pfnOriginalInternalFopen = nullptr;

std::string GetXanaduFilename(int id) {
    switch(id) {
        case 0: return "XANA000.dec"; case 1: return "XANA001.dec"; case 2: return "XANA002.dec"; case 3: return "XANA003.dec";
        case 4: return "XANA004.dec"; case 5: return "XANA010.dec"; case 6: return "XANA020.dec"; case 7: return "XANA030.dec";
        case 8: return "XANA040.dec"; case 9: return "XANA050.dec"; case 10: return "XANA060.dec"; case 11: return "XANA070.dec";
        case 12: return "XANA080.dec"; case 13: return "XANA090.dec"; case 14: return "XANA100.dec"; case 15: return "XANA110.dec";
        case 16: return "XANA200.dec"; case 17: return "XANA210.dec"; case 18: return "XANA300.dec"; case 19: return "XANA310.dec";
        case 20: return "XANA320.dec"; case 21: return "XANA330.dec"; case 22: return "XANA340.dec"; case 23: return "XANA350.dec";
        default: return "";
    }
}

void __stdcall ProcessXanaduLogic(int id_ecx, int id_stack) {
    int id = g_IsGog ? id_stack : id_ecx;
    std::string fn = GetXanaduFilename(id);
    if (!fn.empty()) {
        const ModConfig config = g_ModConfig.Load();
        for (auto& e : g_bgmMap) {
            if (e.first.find(fn) != std::string::npos) {
                std::lock_guard<std::mutex> lock(g_BgmMutex);
                g_currentBgmInfo = e.second;
                g_toastTimer = config.toastDuration;
                g_toastCurrentX = -10000.0f;
                break;
            }
        }
    }
}

void __declspec(naked) Detour_Xanadu() {
    __asm {
        pushad
        pushfd
        mov eax, [esp + 40] // Arg 1 from original stack (id_stack)
        push eax
        push ecx // id_ecx
        call ProcessXanaduLogic
        popfd
        popad
        jmp [g_pfnOriginalPlayBgm]
    }
}

void __declspec(naked) Detour_Fopen() {
    __asm {
        pushad
        pushfd
        mov eax, [esp + 40] // Filename pointer from stack
        push eax
        call TryExtract
        test al, al
        jnz _done
        push ecx
        call TryExtract
    _done:
        popfd
        popad
        jmp [g_pfnOriginalInternalFopen]
    }
}

void LoadBgmMap() {
    g_bgmMap.clear();
    for (const auto& fn : g_Config.yamlFiles) {
        std::string p = g_modDirectory + "\\assets\\" + fn;
        std::ifstream f(p);
        if (!f.is_open()) continue;
        try {
            YAML::Node cfg = YAML::Load(f);
            for (const auto& n : cfg) {
                std::string path = n.first.as<std::string>();
                std::string val = n.second.as<std::string>();
                BgmInfo i; i.rawFileName = path;
                std::vector<std::string> pts; std::stringstream ss(val); std::string t;
                while (std::getline(ss, t, '|')) pts.push_back(t);
                if (pts.size() >= 1) i.songName = pts[0];
                if (pts.size() >= 2) i.japaneseName = pts[1];
                if (pts.size() >= 3) i.disc = pts[2];
                if (pts.size() >= 4) i.track = pts[3];
                if (pts.size() >= 5) i.album = pts[4];
                // " " marks a track with no Japanese title, same as the DX11 parser.
                if (i.japaneseName == i.songName || i.japaneseName == " ") i.japaneseName = "";
                g_bgmMap[bgm_path::NormalizeLookupPath(path)] = i;
            }
        } catch (...) {}
    }
}

HRESULT WINAPI Detour_CreateDevice(IDirect3D9* pD3D, UINT a, D3DDEVTYPE dt, HWND hw, DWORD b, D3DPRESENT_PARAMETERS* pp, IDirect3DDevice9** r) {
    HRESULT hr = g_pfnOriginalCreateDevice(pD3D, a, dt, hw, b, pp, r);
    if (SUCCEEDED(hr) && r && *r) {
        IDirect3DDevice9* createdDevice = *r;
        std::call_once(g_DeviceHookOnce, [createdDevice]() {
            void** vt = *(void***)createdDevice;
            MH_CreateHook((LPVOID)vt[42], &My_EndScene, (LPVOID*)&g_pfnOriginalEndScene);
            MH_CreateHook((LPVOID)vt[16], &Detour_Reset, (LPVOID*)&g_pfnOriginalReset);
            MH_EnableHook(MH_ALL_HOOKS);
        });
    }
    return hr;
}

IDirect3D9* WINAPI Detour_D3DCreate9(UINT v) {
    IDirect3D9* p = g_pfnOriginalDirect3DCreate9(v);
    if (p) {
        void** vt = *(void***)p;
        MH_CreateHook((LPVOID)vt[16], &Detour_CreateDevice, (LPVOID*)&g_pfnOriginalCreateDevice);
        MH_EnableHook(MH_ALL_HOOKS);
    }
    uintptr_t target = 0;
    if (g_Config.useRvaHook) target = (uintptr_t)GetModuleHandle(NULL) + g_Config.bgmFuncRVA;
    if (target) {
        if (g_CurrentGame != GameID::XanaduNext) {
            if (!EnsureBgmWorkerStarted()) {
                Log("RVA BGM hook skipped because the worker could not start.");
                target = 0;
            }
        }
        if (target) {
            void* detourFunc = (g_CurrentGame == GameID::XanaduNext) ? (void*)Detour_Xanadu : (void*)Detour_Fopen;
            void** originalFunc = (g_CurrentGame == GameID::XanaduNext) ? &g_pfnOriginalPlayBgm : &g_pfnOriginalInternalFopen;
            if (MH_CreateHook((LPVOID)target, detourFunc, originalFunc) == MH_OK) MH_EnableHook((LPVOID)target);
        }
    }
    MH_RemoveHook((LPVOID)g_pfnOriginalDirect3DCreate9);
    return p;
}

void InitializeHooks() {
    // Process-lifetime proxy policy: callbacks and detached workers retain code
    // addresses indefinitely. Pin after loader-lock exit; explicit dynamic
    // unloading is intentionally unsupported and process shutdown owns handles.
    if (!PinModuleForProcessLifetime()) {
        Log("Failed to pin the proxy module; hooks were not installed.");
        return;
    }
    g_WindowSubclass.Configure(
        g_ModuleHandle,
        WndProc,
        kBgmInfoSubclassId
    );

    DetectAndConfigure();
    LoadConfig();
    LoadBgmMap();

    HANDLE wakeEvent =
        CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (wakeEvent) {
        g_workerWakeEvent = wakeEvent;
    } else {
        Log(
            "Failed to create the BGM worker event; "
            "file and RVA BGM detection will remain disabled."
        );
    }

    MH_Initialize();
    EnsureFileHooks();

    HMODULE d3d = GetModuleHandleA("d3d9.dll");
    while (!d3d) { std::this_thread::sleep_for(std::chrono::milliseconds(100)); d3d = GetModuleHandleA("d3d9.dll"); }
    void* pC = (void*)GetProcAddress(d3d, "Direct3DCreate9");
    if (pC) { MH_CreateHook(pC, &Detour_D3DCreate9, (LPVOID*)&g_pfnOriginalDirect3DCreate9); MH_EnableHook(pC); }
    
    HMODULE hUcrt = GetModuleHandleA("ucrtbase.dll");
    if (hUcrt) {
        void* p = GetProcAddress(hUcrt, "fopen");
        if (p) { if (MH_CreateHook(p, &Detour_Fopen_UCRT, (LPVOID*)&g_pfnOriginalFopenUCRT) == MH_OK) MH_EnableHook(p); }
    }
    HMODULE hMsvcrt = GetModuleHandleA("msvcrt.dll");
    if (hMsvcrt) {
        void* p = GetProcAddress(hMsvcrt, "fopen");
        if (p) { if (MH_CreateHook(p, &Detour_Fopen_MSVCRT, (LPVOID*)&g_pfnOriginalFopenMSVCRT) == MH_OK) MH_EnableHook(p); }
    }
    MH_EnableHook(MH_ALL_HOOKS);
}

BOOL WINAPI DllMain(HMODULE h, DWORD r, LPVOID res) {
    if (r == DLL_PROCESS_ATTACH) {
        g_ModuleHandle = h;
        g_modDirectory = ResolveModDirectory();
        DisableThreadLibraryCalls(h);
        DetectProxyType(h);
        std::thread(InitializeHooks).detach();
    } else if (r == DLL_PROCESS_DETACH) {
        g_bWorkerThreadActive = false;
        SignalBgmWorker();
    }
    return TRUE;
}
