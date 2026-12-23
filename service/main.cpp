// Filet-Explorer's index service.
//   (no arguments)                         started by Windows as a service
//   --console <folder> <user SID> <stop file>   runs until the file appears
#include <windows.h>

#include <exception>
#include <filesystem>

#include "service/server.h"

namespace {

constexpr wchar_t kService[] = L"FiletExplorerIndex";
SERVICE_STATUS_HANDLE g_handle;
HANDLE g_stop;

void state(DWORD s, DWORD error = 0) {
    SERVICE_STATUS st{};
    st.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    st.dwCurrentState = s;
    st.dwControlsAccepted = s == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_PRESHUTDOWN : 0;
    st.dwWin32ExitCode = error;
    st.dwWaitHint = s == SERVICE_STOP_PENDING ? 30000 : 0;
    SetServiceStatus(g_handle, &st);
}

DWORD WINAPI control(DWORD code, DWORD, void*, void*) {
    if (code == SERVICE_CONTROL_STOP || code == SERVICE_CONTROL_PRESHUTDOWN) {
        state(SERVICE_STOP_PENDING);
        SetEvent(g_stop);
        return NO_ERROR;
    }
    return code == SERVICE_CONTROL_INTERROGATE ? NO_ERROR : ERROR_CALL_NOT_IMPLEMENTED;
}

std::wstring setting(const wchar_t* name) {
    wchar_t v[512];
    DWORD n = sizeof v;
    return RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Filet-Explorer", name, RRF_RT_REG_SZ, nullptr, v, &n) ? L"" : v;
}

// Should it end all the same, why is written down beside the index.
std::wstring g_why;
[[noreturn]] void lastWords() {
    const char* what = "unknown";
    if (auto e = std::current_exception()) {
        try {
            std::rethrow_exception(e);
        } catch (const std::exception& x) {
            what = x.what();
        } catch (...) {
        }
    }
    HANDLE f = CreateFileW(g_why.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD n;
    if (f != INVALID_HANDLE_VALUE) WriteFile(f, what, (DWORD)strlen(what), &n, nullptr), CloseHandle(f);
    abort();
}

void WINAPI serviceMain(DWORD, wchar_t**) {
    g_handle = RegisterServiceCtrlHandlerExW(kService, control, nullptr);
    if (!g_handle) return;
    g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    auto folder = setting(L"DataFolder"), user = setting(L"UserSid");
    if (folder.empty() || user.empty()) return state(SERVICE_STOPPED, ERROR_BAD_CONFIGURATION);
    g_why = folder + L"\\last-crash.txt";
    std::set_terminate(lastWords);
    state(SERVICE_RUNNING);
    bool ok;
    {
        service::Index index(folder);
        ok = service::serve(index, user, g_stop);
    }
    state(SERVICE_STOPPED, ok ? 0 : ERROR_PIPE_BUSY);
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    // Nothing here needs a DLL from anywhere but Windows' own folder.
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (argc == 5 && !wcscmp(argv[1], L"--console")) {
        std::filesystem::path stopFile = argv[4];
        g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        std::thread watch([&] {
            std::error_code e;
            while (!std::filesystem::exists(stopFile, e) && WaitForSingleObject(g_stop, 200) == WAIT_TIMEOUT) {}
            SetEvent(g_stop);
        });
        bool ok;
        {
            service::Index index(argv[2]);
            ok = service::serve(index, argv[3], g_stop);
        }
        SetEvent(g_stop);
        watch.join();
        return ok ? 0 : 1;
    }
    SERVICE_TABLE_ENTRYW table[] = {{const_cast<wchar_t*>(kService), serviceMain}, {nullptr, nullptr}};
    return StartServiceCtrlDispatcherW(table) ? 0 : 1;
}
