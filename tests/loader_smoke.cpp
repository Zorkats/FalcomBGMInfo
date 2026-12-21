// Synthetic host for testing the real Modern DLL via a background LoadLibrary.
// Never name this host after a supported game: it has no game code/RVAs.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <cwchar>
#include <cstdlib>
#include <iterator>

struct LoadResult {
    const wchar_t* path;
    HMODULE module = nullptr;
    DWORD error = 0;
};

DWORD WINAPI LoadPlugin(LPVOID context) {
    auto& result = *static_cast<LoadResult*>(context);
    result.module = LoadLibraryW(result.path);
    if (!result.module) result.error = GetLastError();
    return 0;
}

// Hooks/workers are process-lifetime by design. Stop the isolated test host
// without waiting on DLL teardown, including when a loader lock is held.
[[noreturn]] void Finish(int code, const char* message) {
    (code ? std::cerr : std::cout) << message << std::endl;
    TerminateProcess(GetCurrentProcess(), code);
    std::abort();
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 3) return 2;
    const std::filesystem::path path = std::filesystem::absolute(argv[1]);
    const auto log = path.parent_path() / L"mod_log.txt";
    std::error_code ec;
    std::filesystem::remove(log, ec);
    if (ec) return 2;

    LoadResult result{path.c_str()};
    HANDLE thread = CreateThread(nullptr, 0, LoadPlugin, &result, 0, nullptr);
    if (!thread) return 2;
    if (WaitForSingleObject(thread, 20000) != WAIT_OBJECT_0)
        Finish(1, "LoadLibrary did not return (possible loader-lock hang)");
    CloseHandle(thread);
    if (!result.module) {
        std::cerr << "LoadLibrary error: " << result.error << std::endl;
        Finish(1, "DLL failed to load");
    }

    // Verify a known proxy still forwards calls to its real system library.
    if (std::wcscmp(argv[2], L"version") == 0) {
        using SizeFn = DWORD (WINAPI *)(LPCWSTR, LPDWORD);
        auto size = reinterpret_cast<SizeFn>(GetProcAddress(result.module, "GetFileVersionInfoSizeW"));
        wchar_t systemDir[MAX_PATH];
        if (!GetSystemDirectoryW(systemDir, MAX_PATH)) Finish(1, "GetSystemDirectory failed");
        const auto kernel = std::filesystem::path(systemDir) / L"kernel32.dll";
        DWORD ignored = 0;
        if (!size || size(kernel.c_str(), &ignored) == 0)
            Finish(1, "version.dll proxy did not forward GetFileVersionInfoSizeW");
    }

    // Wait for the actual initialization callback to run outside DllMain.
    for (int retry = 0; retry < 200; ++retry) {
        std::ifstream stream(log, std::ios::binary);
        if (stream) {
            const std::string contents{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
            if (contents.find("Hook thread started.") != std::string::npos)
                Finish(0, "LoadLibrary returned and hook thread started");
        }
        Sleep(100);
    }
    Finish(1, "Initialization thread did not reach its first log message");
}
