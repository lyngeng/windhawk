// ==WindhawkMod==
// @id              win-d-per-monitor-exclude-apps
// @name            Win+D per monitor exclude apps
// @description     Press Win+D to only manage the windows on the monitor where the mouse is located and you can set exclude apps.
// @description:zh-CN   按下Win+D时 只最小化/还原鼠标所在显示器的窗口, 并且你可以设置不被最小化的app列表
// @version         1.0.20250805
// @author          easyatm, lg
// @github          https://github.com/easyatm
// @include         explorer.exe
// @compilerOptions -luser32 -lDwmapi
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# Win+D per monitor exclude apps

按下Win+D时 只最小化/还原鼠标所在显示器的窗口, 并且你可以设置不被最小化的app列表

When you press win+d, it only minimizes/restores the windows on the monitor
where the mouse cursor is located and you can set exclude apps.

## 排除应用列表(excluded apps)
你可以在设置中的`排除应用列表`集合中添加想要排除的应用进程名(不包含.exe后缀,多个应用程序使用`,`分隔),
这些应用的窗口将不会被最小化。

例如: `chrome,code,notepad`

You can add the process name of the application you want to exclude to the "Exclude Application List" collection in the settings (excluding the .exe suffix, multiple applications use `,` separated),
The windows of these applications will not be minimized.

For example: `chrome,code,notepad`
*/
// ==/WindhawkModReadme==
// ==WindhawkModSettings==
/*
- excludedApps: ""
  $name: 排除应用列表(excluded apps)
  $description: chrome,code,notepad
*/
// ==/WindhawkModSettings==

#include <TlHelp32.h>  // 用于获取进程名
#include <dwmapi.h>
#include <errhandlingapi.h>
#include <windhawk_api.h>
#include <windhawk_utils.h>
#include <windows.h>
#include <winsvc.h>
#include <format>
#include <list>
#include <map>
#include <set>
#include <string>
#include <vector>


static std::wstring ansi_unicode(std::string_view str) {
    if (str.empty())
        return L"";
    int size_needed =
        MultiByteToWideChar(CP_ACP, 0, &str[0], (int)str.size(), NULL, 0);
    std::wstring wstrTo(size_needed, 0);
    MultiByteToWideChar(CP_ACP, 0, &str[0], (int)str.size(), &wstrTo[0],
                        size_needed);
    return wstrTo;
}

using namespace std;
#define log(...) Wh_Log(L"%s", ansi_unicode(format(__VA_ARGS__)).c_str());

#define HOTKEY_ID_WIN_D 0x201

// 排除的进程列表
static std::set<std::string> excludedProcesses;

// 辅助函数：去除字符串首尾空格
std::string trim(const std::string& str) {
    size_t first = str.find_first_not_of(' ');
    if (first == std::string::npos) return "";
    
    size_t last = str.find_last_not_of(' ');
    return str.substr(first, (last - first + 1));
}

static void loadExcludedApps() {
    excludedProcesses.clear();
    const wchar_t* excludedAppsStr = Wh_GetStringSetting(L"excludedApps");
    
    if (excludedAppsStr && wcslen(excludedAppsStr) > 0) {
        // 转换为窄字符串（修复空字符问题）
        int size_needed = WideCharToMultiByte(CP_ACP, 0, excludedAppsStr, -1, NULL, 0, NULL, NULL);
        std::string excludedApps(size_needed, 0);
        WideCharToMultiByte(CP_ACP, 0, excludedAppsStr, -1, &excludedApps[0], size_needed, NULL, NULL);
        
        // 移除转换后字符串的结尾空字符
        if (!excludedApps.empty() && excludedApps.back() == '\0') {
            excludedApps.pop_back();
        }

        // 优化后的解析逻辑
        size_t start = 0;
        size_t end = 0;
        
        while ((end = excludedApps.find(',', start)) != std::string::npos) {
            // 提取子串并去除首尾空格
            std::string app = trim(excludedApps.substr(start, end - start));
            
            if (!app.empty()) {
                excludedProcesses.insert(app);
            }
            start = end + 1;
        }
        
        // 处理最后一个元素（无逗号结尾的情况）
        if (start < excludedApps.length()) {
            std::string app = trim(excludedApps.substr(start));
            if (!app.empty()) {
                excludedProcesses.insert(app);
            }
        }
    }
}

// 根据窗口句柄获取进程名
static std::string getProcessNameByHWND(HWND hWnd) {
    if (!hWnd)
        return "";

    DWORD processId = 0;
    GetWindowThreadProcessId(hWnd, &processId);

    HANDLE hSnapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnapshot == INVALID_HANDLE_VALUE)
        return "";

    PROCESSENTRY32 processEntry;
    processEntry.dwSize = sizeof(PROCESSENTRY32);

    if (Process32First(hSnapshot, &processEntry)) {
        do {
            if (processEntry.th32ProcessID == processId) {
                CloseHandle(hSnapshot);

                // 将WCHAR转换为std::string
                int size_needed = WideCharToMultiByte(
                    CP_ACP, 0, processEntry.szExeFile, -1, NULL, 0, NULL, NULL);
                std::string exeName(size_needed, 0);
                WideCharToMultiByte(CP_ACP, 0, processEntry.szExeFile, -1,
                                    &exeName[0], size_needed, NULL, NULL);

                // 移除.exe后缀
                size_t dotPos = exeName.find_last_of('.');
                if (dotPos != std::string::npos)
                    return exeName.substr(0, dotPos);
                return exeName;
            }
        } while (Process32Next(hSnapshot, &processEntry));
    }

    CloseHandle(hSnapshot);
    return "";
}

class WindShowDesktop {
    struct WndInfo {
        HWND wnd = nullptr;
        std::string cls;
        HWND ownerWnd = nullptr;
    };
    inline static std::map<HMONITOR, std::list<WndInfo>> mapWnd;

    static void activeWnd(HWND hWnd) {
        if (hWnd == nullptr)
            return;

        HWND hForeWnd = nullptr;
        DWORD dwForeId;
        DWORD dwCurId;
        hForeWnd = GetForegroundWindow();
        dwCurId = GetCurrentThreadId();
        dwForeId = GetWindowThreadProcessId(hForeWnd, nullptr);
        AttachThreadInput(dwCurId, dwForeId, TRUE);
        SetWindowPos(hWnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE);
        SetWindowPos(hWnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE);
        SetForegroundWindow(hWnd);
        AttachThreadInput(dwCurId, dwForeId, FALSE);
    }

    static HWND getDesktopWnd() {
        HWND hWnd = nullptr;

        do {
            HWND hWnd = ::FindWindowA("Progman", "Program Manager");
            if (::FindWindowExA(hWnd, nullptr, "SHELLDLL_DefView", nullptr) !=
                nullptr) {
                return hWnd;
            }

            break;
        } while (true);

        hWnd = nullptr;
        do {
            hWnd = ::FindWindowExA(nullptr, hWnd, "WorkerW", nullptr);
            if (hWnd == nullptr)
                break;

            if (::FindWindowExA(hWnd, nullptr, "SHELLDLL_DefView", nullptr) !=
                nullptr)
                return hWnd;
        } while (true);
        return nullptr;
    }

    static HMONITOR getCurrentMonitor() {
        POINT pos = {0};
        if (!GetCursorPos(&pos)) {
            return nullptr;
        }
        return MonitorFromPoint(pos, MONITOR_DEFAULTTONEAREST);
    }

    static bool isInvisibleWin10BackgroundAppWindow(HWND hWnd) {
        int cloakedVal;
        HRESULT hRes = DwmGetWindowAttribute(hWnd, DWMWA_CLOAKED, &cloakedVal,
                                             sizeof(cloakedVal));
        if (hRes != S_OK)
            cloakedVal = 0;
        return cloakedVal != 0;
    }

    static bool showOwnerWnd(HMONITOR hMonitor, bool isActive) {
        auto& listWnd = mapWnd[hMonitor];
        HWND hLastWnd = nullptr;
        for (auto it = listWnd.begin(); it != listWnd.end();) {
            auto curIt = it++;
            if (curIt->ownerWnd) {
                ShowOwnedPopups(curIt->ownerWnd, true);
                hLastWnd = curIt->wnd;
                listWnd.erase(curIt);
            }
        }
        if (hLastWnd && isActive)
            activeWnd(hLastWnd);
        return hLastWnd != nullptr;
    }

    static std::string getWindowClassName(HWND hwnd) {
        char className[256];
        GetClassNameA(hwnd, className, sizeof(className));
        return std::string(className);
    }

   public:
    static bool showDesktop() {
#define MIN_SIZE_WND (100 * 100)

        HWND hDesktop = getDesktopWnd();
        HMONITOR hMonitor = getCurrentMonitor();

        if (!hDesktop || !hMonitor)
            return false;

        auto enumMonitorWnd = [&](HWND hDesktop, HMONITOR hMonitor) {
            std::vector<WndInfo> vec;
            HWND hWndCcc = hDesktop;

            while (hWndCcc) {
                hWndCcc = GetNextWindow(hWndCcc, GW_HWNDPREV);

                if (!::IsWindowVisible(hWndCcc) || IsIconic(hWndCcc) ||
                    isInvisibleWin10BackgroundAppWindow(hWndCcc)) {
                    continue;
                }

                // 获取窗口所属进程名
                std::string processName = getProcessNameByHWND(hWndCcc);
                // 检查是否在排除列表中
                if (excludedProcesses.find(processName) !=
                    excludedProcesses.end()) {
                    log("排除窗口: %s (进程: %s)",
                        getWindowClassName(hWndCcc).c_str(),
                        processName.c_str());
                    continue;
                }

                auto wndClass = getWindowClassName(hWndCcc);

                // 处理需要忽略的类名.
                {
                    static std::set<std::string> ignoredClass = {
                        "Shell_SecondaryTrayWnd", "Shell_TrayWnd", "WorkerW",
                        "SysShadow", "TaskListThumbnailWnd"};
                    if (ignoredClass.find(wndClass) != ignoredClass.end()) {
                        continue;
                    }
                }

                RECT rct = {0};
                if (!::GetWindowRect(hWndCcc, &rct))
                    continue;

                if (MonitorFromRect(&rct, MONITOR_DEFAULTTONEAREST) != hMonitor)
                    continue;

                if ((rct.bottom - rct.top) * (rct.right - rct.left) <
                    MIN_SIZE_WND)
                    continue;

                if ((rct.bottom - rct.top) < 50 || (rct.right - rct.left) < 50)
                    continue;

                vec.push_back(
                    {hWndCcc, wndClass, ::GetWindow(hWndCcc, GW_OWNER)});
            }
            return vec;
        };

        auto vecCur = enumMonitorWnd(hDesktop, hMonitor);
        auto& listWnd = mapWnd[hMonitor];

        if (!vecCur.empty()) {
            for (auto it = listWnd.begin(); it != listWnd.end();) {
                auto curIt = it++;
                if (!curIt->ownerWnd)
                    listWnd.erase(curIt);
            }

            for (auto& rc : vecCur) {
                if (!IsWindowVisible(rc.wnd) || IsIconic(rc.wnd))
                    continue;

                if (rc.ownerWnd)
                    ShowOwnedPopups(rc.ownerWnd, false);
                else
                    ::ShowWindow(rc.wnd, SW_MINIMIZE);

                listWnd.emplace_back(std::move(rc));
            }

            activeWnd(hDesktop);
        } else {
            HWND hLastWnd = nullptr;

            for (auto it = listWnd.begin(); it != listWnd.end(); it++) {
                auto& rc = *it;
                if (!::IsWindow(rc.wnd))
                    continue;

                if (rc.ownerWnd) {
                    ShowOwnedPopups(rc.ownerWnd, true);
                } else {
                    ::ShowWindow(rc.wnd, SW_SHOWNOACTIVATE);
                    hLastWnd = rc.wnd;
                }

                SetWindowPos(rc.wnd, HWND_TOPMOST, 0, 0, 0, 0,
                             SWP_NOSIZE | SWP_NOMOVE);
                SetWindowPos(rc.wnd, HWND_NOTOPMOST, 0, 0, 0, 0,
                             SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE);
            }

            listWnd.clear();
            activeWnd(hLastWnd);
        }

        return true;
    }
};

void (*__cdecl HandleGlobalHotkey_Original)(unsigned __int64, __int64);
void __cdecl HandleGlobalHotkey_Hook(unsigned __int64 param,
                                     __int64 hotkey_id) {
    if (hotkey_id == HOTKEY_ID_WIN_D) {
        WindShowDesktop::showDesktop();
        return;
    }
    log("hotkey id: {:x}", hotkey_id);
    HandleGlobalHotkey_Original(param, hotkey_id);
}

BOOL Wh_ModInit() {
    Wh_Log(L"init");
    loadExcludedApps();

    // explorer.exe
    WindhawkUtils::SYMBOL_HOOK symbolHooks[] = {
        {
            {LR"(protected: void __cdecl CTray::_HandleGlobalHotkey(unsigned __int64,__int64))"},
            (void**)&HandleGlobalHotkey_Original,
            (void*)HandleGlobalHotkey_Hook,
        },
    };

    HMODULE hExplorer = GetModuleHandle(L"explorer.exe");
    if (!hExplorer) {
        log("GetModuleHandle(explorer.exe) error:{}", ::GetLastError());
        return false;
    }

    if (!WindhawkUtils::HookSymbols(hExplorer, symbolHooks,
                                    ARRAYSIZE(symbolHooks))) {
        log("HookSymbols error");
        return false;
    }

    return true;
}

// The mod is being unloaded, free all allocated resources.
void Wh_ModUninit() {
    Wh_Log(L"Uninit");
}

// The mod setting were changed, reload them.
void Wh_ModSettingsChanged() {
    Wh_Log(L"SettingsChanged");
    loadExcludedApps();
}