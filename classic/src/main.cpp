#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef WINVER
#define WINVER 0x0601
#endif
#ifndef NTDDI_VERSION
#define NTDDI_VERSION 0x06010000
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <ole2.h>
#include <shlwapi.h>
#include <strsafe.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "resource.h"

static_assert(sizeof(void*) == 4, "RustyFiles Classic must be built for Win32 (x86).");

namespace {

const wchar_t kWindowClass[] = L"RustyFilesClassicWindow";
const UINT WM_APP_DIRECTORY_READY = WM_APP + 41;
const UINT WM_APP_DIRECTORY_FAILED = WM_APP + 43;
const UINT WM_APP_ICONS_READY = WM_APP + 42;
const int kToolbarHeight = 32;
const int kAddressHeight = 30;
const int kStatusHeight = 22;

struct FileItem {
    std::wstring name;
    std::wstring typeText;
    std::wstring sizeText;
    std::wstring modifiedText;
    bool isDirectory = false;
};

struct DirectoryResult {
    unsigned long long generation = 0;
    std::wstring path;
    std::vector<FileItem> items;
    size_t folderCount = 0;
    DWORD error = ERROR_SUCCESS;
};

struct InputDialogData {
    const wchar_t* title;
    const wchar_t* prompt;
    const wchar_t* initialValue;
    std::wstring* result;
};

HWND g_mainWindow = nullptr;
HWND g_listView = nullptr;
HWND g_addressEdit = nullptr;
HWND g_statusBar = nullptr;
HWND g_goButton = nullptr;
HIMAGELIST g_systemImages = nullptr;

std::wstring g_currentPath;
std::vector<std::wstring> g_history;
int g_historyIndex = -1;
std::vector<FileItem> g_items;
int g_folderIconIndex = 0;
int g_fileIconIndex = 0;
std::shared_ptr<std::atomic_bool> g_cancelEnumeration;
unsigned long long g_generation = 0;
size_t g_folderCount = 0;

std::wstring JoinPath(const std::wstring& left, const std::wstring& right) {
    if (left.empty()) return right;
    if (left.back() == L'\\' || left.back() == L'/') return left + right;
    return left + L"\\" + right;
}

std::wstring NormalizePath(const std::wstring& input) {
    wchar_t buffer[32768] = {};
    const DWORD length = GetFullPathNameW(input.c_str(), static_cast<DWORD>(_countof(buffer)), buffer, nullptr);
    if (length == 0 || length >= _countof(buffer)) return std::wstring();
    std::wstring path(buffer, length);
    while (path.size() > 3 && (path.back() == L'\\' || path.back() == L'/')) path.pop_back();
    return path;
}

std::wstring FormatSize(ULONGLONG size) {
    static const wchar_t* units[] = { L"B", L"KB", L"MB", L"GB", L"TB" };
    double value = static_cast<double>(size);
    unsigned int unit = 0;
    while (value >= 1024.0 && unit < 4) {
        value /= 1024.0;
        ++unit;
    }
    wchar_t buffer[64] = {};
    if (unit == 0) {
        swprintf_s(buffer, _countof(buffer), L"%llu %s", static_cast<unsigned long long>(size), units[unit]);
    } else {
        swprintf_s(buffer, _countof(buffer), L"%.1f %s", value, units[unit]);
    }
    return buffer;
}

std::wstring FormatModified(const FILETIME& fileTime) {
    FILETIME localTime = {};
    SYSTEMTIME systemTime = {};
    if (!FileTimeToLocalFileTime(&fileTime, &localTime) || !FileTimeToSystemTime(&localTime, &systemTime)) {
        return std::wstring();
    }

    wchar_t date[80] = {};
    wchar_t time[40] = {};
    GetDateFormatW(LOCALE_USER_DEFAULT, DATE_SHORTDATE, &systemTime, nullptr, date, _countof(date));
    GetTimeFormatW(LOCALE_USER_DEFAULT, TIME_NOSECONDS, &systemTime, nullptr, time, _countof(time));
    if (date[0] == L'\0') return time;
    if (time[0] == L'\0') return date;
    return std::wstring(date) + L" " + time;
}

std::wstring GetExtension(const std::wstring& name) {
    const wchar_t* dot = PathFindExtensionW(name.c_str());
    if (dot == nullptr || *dot == L'\0') return std::wstring();
    std::wstring extension(dot);
    CharLowerBuffW(&extension[0], static_cast<DWORD>(extension.size()));
    return extension;
}

void SetStatus(const std::wstring& message) {
    if (g_statusBar != nullptr) {
        SendMessageW(g_statusBar, SB_SETTEXTW, 0, reinterpret_cast<LPARAM>(message.c_str()));
    }
}

void UpdateStatus() {
    if (g_statusBar == nullptr || g_listView == nullptr) return;
    const int selected = ListView_GetSelectedCount(g_listView);
    const size_t folders = g_folderCount;
    const size_t files = g_items.size() - folders;
    wchar_t text[180] = {};
    if (selected > 0) {
        swprintf_s(text, _countof(text), L"%zu items  |  %zu folders  |  %zu files  |  %d selected", g_items.size(), folders, files, selected);
    } else {
        swprintf_s(text, _countof(text), L"%zu items  |  %zu folders  |  %zu files", g_items.size(), folders, files);
    }
    SetStatus(text);
}

void LayoutChildren(HWND window) {
    RECT client = {};
    GetClientRect(window, &client);
    const int width = client.right - client.left;
    const int height = client.bottom - client.top;

    int y = kToolbarHeight;
    MoveWindow(g_addressEdit, 72, y + 3, (std::max)(120, width - 132), 23, TRUE);
    MoveWindow(g_goButton, width - 54, y + 3, 48, 23, TRUE);

    const int listTop = kToolbarHeight + kAddressHeight;
    const int listHeight = (std::max)(80, height - listTop - kStatusHeight);
    MoveWindow(g_listView, 0, listTop, width, listHeight, TRUE);
    MoveWindow(g_statusBar, 0, height - kStatusHeight, width, kStatusHeight, TRUE);
}

void AddColumn(int index, const wchar_t* title, int width) {
    LVCOLUMNW column = {};
    column.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
    column.pszText = const_cast<LPWSTR>(title);
    column.cx = width;
    column.iSubItem = index;
    ListView_InsertColumn(g_listView, index, &column);
}

HWND CreateButton(HWND parent, int id, const wchar_t* label, int x, int width) {
    HWND button = CreateWindowExW(0, L"BUTTON", label,
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        x, 4, width, 24, parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
        GetModuleHandleW(nullptr), nullptr);
    SendMessageW(button, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
    return button;
}

HMENU CreateAppMenu() {
    HMENU menu = CreateMenu();
    HMENU file = CreatePopupMenu();
    HMENU edit = CreatePopupMenu();
    HMENU view = CreatePopupMenu();
    HMENU help = CreatePopupMenu();

    AppendMenuW(file, MF_STRING, ID_CMD_OPEN, L"Open\tEnter");
    AppendMenuW(file, MF_STRING, ID_CMD_NEW_FOLDER, L"New folder");
    AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(file, MF_STRING, ID_CMD_PROPERTIES, L"Properties");
    AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(file, MF_STRING, ID_CMD_EXIT, L"Exit");

    AppendMenuW(edit, MF_STRING, ID_CMD_CUT, L"Cut\tCtrl+X");
    AppendMenuW(edit, MF_STRING, ID_CMD_COPY, L"Copy\tCtrl+C");
    AppendMenuW(edit, MF_STRING, ID_CMD_PASTE, L"Paste\tCtrl+V");
    AppendMenuW(edit, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(edit, MF_STRING, ID_CMD_RENAME, L"Rename\tF2");
    AppendMenuW(edit, MF_STRING, ID_CMD_DELETE, L"Delete");
    AppendMenuW(edit, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(edit, MF_STRING, ID_CMD_SELECT_ALL, L"Select all\tCtrl+A");

    AppendMenuW(view, MF_STRING, ID_CMD_BACK, L"Back\tAlt+Left");
    AppendMenuW(view, MF_STRING, ID_CMD_FORWARD, L"Forward\tAlt+Right");
    AppendMenuW(view, MF_STRING, ID_CMD_UP, L"Up\tBackspace");
    AppendMenuW(view, MF_STRING, ID_CMD_REFRESH, L"Refresh\tF5");

    AppendMenuW(help, MF_STRING, ID_CMD_ABOUT, L"About RustyFiles Classic");

    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(file), L"File");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(edit), L"Edit");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(view), L"View");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(help), L"Help");
    return menu;
}

void CreateControls(HWND window) {
    CreateButton(window, ID_CMD_BACK, L"< Back", 6, 58);
    CreateButton(window, ID_CMD_FORWARD, L"Forward >", 68, 72);
    CreateButton(window, ID_CMD_UP, L"Up", 144, 42);
    CreateButton(window, ID_CMD_REFRESH, L"Refresh", 190, 62);
    CreateButton(window, ID_CMD_NEW_FOLDER, L"New folder", 256, 82);
    CreateButton(window, ID_CMD_CUT, L"Cut", 342, 48);
    CreateButton(window, ID_CMD_COPY, L"Copy", 394, 52);
    CreateButton(window, ID_CMD_PASTE, L"Paste", 450, 56);
    CreateButton(window, ID_CMD_DELETE, L"Delete", 510, 58);

    HWND addressLabel = CreateWindowExW(0, L"STATIC", L"Address:", WS_CHILD | WS_VISIBLE,
        8, kToolbarHeight + 7, 58, 18, window, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(addressLabel, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);

    g_addressEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
        72, kToolbarHeight + 3, 500, 23, window,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(3001)), GetModuleHandleW(nullptr), nullptr);
    SendMessageW(g_addressEdit, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);

    g_goButton = CreateWindowExW(0, L"BUTTON", L"Go", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        580, kToolbarHeight + 3, 48, 23, window,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_CMD_GO)), GetModuleHandleW(nullptr), nullptr);
    SendMessageW(g_goButton, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);

    g_listView = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SHOWSELALWAYS | LVS_OWNERDATA,
        0, kToolbarHeight + kAddressHeight, 800, 400, window,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(4001)), GetModuleHandleW(nullptr), nullptr);
    ListView_SetExtendedListViewStyle(g_listView,
        LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_LABELTIP | LVS_EX_DOUBLEBUFFER);

    AddColumn(0, L"Name", 380);
    AddColumn(1, L"Type", 150);
    AddColumn(2, L"Size", 110);
    AddColumn(3, L"Date modified", 170);

    g_statusBar = CreateWindowExW(0, STATUSCLASSNAMEW, L"",
        WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP,
        0, 0, 0, 0, window, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (g_statusBar != nullptr) {
        int statusParts[] = { -1 };
        SendMessageW(g_statusBar, SB_SETPARTS, 1, reinterpret_cast<LPARAM>(statusParts));
        SendMessageW(g_statusBar, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
        SetStatus(L"Ready");
    }
}


void StartShellIconInitialization(HWND window) {
    try {
        std::thread([window]() {
            const HRESULT comResult = OleInitialize(nullptr);
            if (FAILED(comResult)) return;

            SHFILEINFOW shellInfo = {};
            const HIMAGELIST images = reinterpret_cast<HIMAGELIST>(SHGetFileInfoW(L"C:\\", 0,
                &shellInfo, sizeof(shellInfo), SHGFI_SYSICONINDEX | SHGFI_SMALLICON));
            int folderIcon = 0;
            int fileIcon = 0;
            if (images != nullptr) {
                SHFILEINFOW iconInfo = {};
                if (SHGetFileInfoW(L"folder", FILE_ATTRIBUTE_DIRECTORY, &iconInfo, sizeof(iconInfo),
                    SHGFI_SYSICONINDEX | SHGFI_SMALLICON | SHGFI_USEFILEATTRIBUTES) != 0) {
                    folderIcon = iconInfo.iIcon;
                }
                iconInfo = {};
                if (SHGetFileInfoW(L"file", FILE_ATTRIBUTE_NORMAL, &iconInfo, sizeof(iconInfo),
                    SHGFI_SYSICONINDEX | SHGFI_SMALLICON | SHGFI_USEFILEATTRIBUTES) != 0) {
                    fileIcon = iconInfo.iIcon;
                }
                PostMessageW(window, WM_APP_ICONS_READY, reinterpret_cast<WPARAM>(images),
                    MAKELPARAM(folderIcon, fileIcon));
            }
            OleUninitialize();
        }).detach();
    } catch (...) {
        // Icons are optional; the file list remains usable without the system image list.
    }
}

int GetIconIndex(const FileItem& item) {
    return item.isDirectory ? g_folderIconIndex : g_fileIconIndex;
}

void SetListItemCount() {
    if (g_listView == nullptr) return;
    const int count = static_cast<int>((std::min)(g_items.size(), static_cast<size_t>(0x7ffffffe)));
    ListView_SetItemCountEx(g_listView, count, LVSICF_NOINVALIDATEALL | LVSICF_NOSCROLL);
    UpdateStatus();
}

void StartDirectoryEnumeration(HWND window, const std::wstring& path) {
    if (g_cancelEnumeration) g_cancelEnumeration->store(true);
    std::shared_ptr<std::atomic_bool> cancel;

    const unsigned long long generation = ++g_generation;
    ListView_SetItemCountEx(g_listView, 0, LVSICF_NOINVALIDATEALL | LVSICF_NOSCROLL);
    g_items.clear();
    g_folderCount = 0;
    SetStatus(L"Loading folder...");

    try {
        cancel = std::make_shared<std::atomic_bool>(false);
        g_cancelEnumeration = cancel;
        std::thread([window, path, generation, cancel]() {
            try {
                DirectoryResult result;
                result.generation = generation;
                result.path = path;

                const DWORD attributes = GetFileAttributesW(path.c_str());
                if (attributes == INVALID_FILE_ATTRIBUTES) {
                    result.error = GetLastError();
                } else if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                    result.error = ERROR_DIRECTORY;
                } else {
                    const std::wstring pattern = JoinPath(path, L"*");
                    WIN32_FIND_DATAW data = {};
                    HANDLE find = FindFirstFileW(pattern.c_str(), &data);
                    if (find == INVALID_HANDLE_VALUE) {
                        const DWORD error = GetLastError();
                        if (error != ERROR_FILE_NOT_FOUND) result.error = error;
                    } else {
                        do {
                            if (cancel->load()) break;
                            if (wcscmp(data.cFileName, L".") == 0 || wcscmp(data.cFileName, L"..") == 0) continue;

                            FileItem item;
                            item.name = data.cFileName;
                            item.isDirectory = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                            const std::wstring extension = item.isDirectory ? std::wstring() : GetExtension(item.name);
                            item.typeText = item.isDirectory ? L"File folder" : (extension.empty() ? L"File" : extension);
                            const ULONGLONG size = (static_cast<ULONGLONG>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
                            item.sizeText = item.isDirectory ? std::wstring() : FormatSize(size);
                            item.modifiedText = FormatModified(data.ftLastWriteTime);
                            result.items.push_back(std::move(item));
                        } while (FindNextFileW(find, &data));
                        const DWORD finalError = GetLastError();
                        FindClose(find);
                        if (finalError != ERROR_NO_MORE_FILES && !cancel->load()) result.error = finalError;
                    }
                }

                if (cancel->load()) return;
                if (result.error == ERROR_SUCCESS) {
                    std::sort(result.items.begin(), result.items.end(), [](const FileItem& left, const FileItem& right) {
                        if (left.isDirectory != right.isDirectory) return left.isDirectory;
                        const int comparison = CompareStringOrdinal(left.name.c_str(), -1, right.name.c_str(), -1, TRUE);
                        if (comparison == CSTR_EQUAL) return left.name < right.name;
                        return comparison == CSTR_LESS_THAN;
                    });
                    result.folderCount = static_cast<size_t>(std::count_if(result.items.begin(), result.items.end(),
                        [](const FileItem& item) { return item.isDirectory; }));
                }

                if (cancel->load()) return;
                DirectoryResult* posted = new DirectoryResult(std::move(result));
                if (!PostMessageW(window, WM_APP_DIRECTORY_READY, static_cast<WPARAM>(generation), reinterpret_cast<LPARAM>(posted))) {
                    delete posted;
                }
            } catch (...) {
                if (!cancel->load()) {
                    PostMessageW(window, WM_APP_DIRECTORY_FAILED, static_cast<WPARAM>(generation), ERROR_NOT_ENOUGH_MEMORY);
                }
            }
        }).detach();
    } catch (...) {
        if (cancel) cancel->store(true);
        SetStatus(L"Could not start the folder reader.");
        MessageBoxW(window, L"Windows could not start the background folder reader.", L"RustyFiles Classic", MB_ICONERROR | MB_OK);
    }
}

void NavigateTo(const std::wstring& input, bool addHistory) {
    const std::wstring path = NormalizePath(input);
    if (path.empty()) {
        if (g_addressEdit != nullptr) SetWindowTextW(g_addressEdit, g_currentPath.c_str());
        MessageBoxW(g_mainWindow, L"The path is invalid or too long.", L"RustyFiles Classic", MB_ICONWARNING | MB_OK);
        return;
    }

    if (addHistory) {
        if (g_historyIndex < 0 || _wcsicmp(g_history[g_historyIndex].c_str(), path.c_str()) != 0) {
            if (g_historyIndex + 1 < static_cast<int>(g_history.size())) {
                g_history.erase(g_history.begin() + g_historyIndex + 1, g_history.end());
            }
            g_history.push_back(path);
            g_historyIndex = static_cast<int>(g_history.size()) - 1;
        }
    }

    g_currentPath = path;
    SetWindowTextW(g_addressEdit, g_currentPath.c_str());
    SetWindowTextW(g_mainWindow, (L"RustyFiles Classic - " + g_currentPath).c_str());
    StartDirectoryEnumeration(g_mainWindow, g_currentPath);
}

void NavigateHistory(int offset) {
    const int target = g_historyIndex + offset;
    if (target < 0 || target >= static_cast<int>(g_history.size())) return;
    g_historyIndex = target;
    NavigateTo(g_history[g_historyIndex], false);
}

void NavigateUp() {
    if (g_currentPath.empty()) return;
    wchar_t parent[32768] = {};
    StringCchCopyW(parent, _countof(parent), g_currentPath.c_str());
    if (PathRemoveFileSpecW(parent)) NavigateTo(parent, true);
}

std::vector<std::wstring> GetSelectedPaths() {
    std::vector<std::wstring> paths;
    int index = -1;
    while ((index = ListView_GetNextItem(g_listView, index, LVNI_SELECTED)) != -1) {
        if (index >= 0 && static_cast<size_t>(index) < g_items.size()) paths.push_back(JoinPath(g_currentPath, g_items[index].name));
    }
    return paths;
}

INT_PTR CALLBACK InputDialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    InputDialogData* data = reinterpret_cast<InputDialogData*>(GetWindowLongPtrW(dialog, DWLP_USER));
    switch (message) {
    case WM_INITDIALOG: {
        data = reinterpret_cast<InputDialogData*>(lParam);
        SetWindowLongPtrW(dialog, DWLP_USER, reinterpret_cast<LONG_PTR>(data));
        SetWindowTextW(dialog, data->title);
        SetDlgItemTextW(dialog, IDC_INPUT_PROMPT, data->prompt);
        SetDlgItemTextW(dialog, IDC_INPUT_VALUE, data->initialValue ? data->initialValue : L"");
        SendDlgItemMessageW(dialog, IDC_INPUT_VALUE, EM_SETSEL, 0, -1);
        SetFocus(GetDlgItem(dialog, IDC_INPUT_VALUE));
        return FALSE;
    }
    case WM_COMMAND:
        if (LOWORD(wParam) == IDOK && data != nullptr) {
            wchar_t value[32768] = {};
            GetDlgItemTextW(dialog, IDC_INPUT_VALUE, value, _countof(value));
            *data->result = value;
            EndDialog(dialog, IDOK);
            return TRUE;
        }
        if (LOWORD(wParam) == IDCANCEL) {
            EndDialog(dialog, IDCANCEL);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

bool AskForText(const wchar_t* title, const wchar_t* prompt, const wchar_t* initial, std::wstring& value) {
    InputDialogData data = { title, prompt, initial, &value };
    return DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_INPUT), g_mainWindow,
        InputDialogProc, reinterpret_cast<LPARAM>(&data)) == IDOK;
}

void Refresh() {
    if (!g_currentPath.empty()) StartDirectoryEnumeration(g_mainWindow, g_currentPath);
}

void CreateNewFolder() {
    if (g_currentPath.empty()) return;
    std::wstring name;
    if (!AskForText(L"Create folder", L"Enter the new folder name:", L"New folder", name)) return;
    if (name.empty() || name.find_first_of(L"\\/:*?\"<>|") != std::wstring::npos) {
        MessageBoxW(g_mainWindow, L"Enter a valid folder name.", L"RustyFiles Classic", MB_ICONWARNING | MB_OK);
        return;
    }
    const std::wstring target = JoinPath(g_currentPath, name);
    if (!CreateDirectoryW(target.c_str(), nullptr)) {
        const DWORD error = GetLastError();
        wchar_t message[256] = {};
        swprintf_s(message, _countof(message), L"Windows could not create the folder. Error: %lu", error);
        MessageBoxW(g_mainWindow, message, L"RustyFiles Classic", MB_ICONERROR | MB_OK);
        return;
    }
    Refresh();
}

void RenameSelected() {
    const auto selected = GetSelectedPaths();
    if (selected.size() != 1) return;
    const std::wstring oldPath = selected.front();
    const int selectedIndex = ListView_GetNextItem(g_listView, -1, LVNI_SELECTED);
    if (selectedIndex < 0 || static_cast<size_t>(selectedIndex) >= g_items.size()) return;
    const wchar_t* fileName = g_items[static_cast<size_t>(selectedIndex)].name.c_str();
    std::wstring name;
    if (!AskForText(L"Rename", L"Enter the new name:", fileName, name)) return;
    if (name.empty() || name.find_first_of(L"\\/:*?\"<>|") != std::wstring::npos) {
        MessageBoxW(g_mainWindow, L"Enter a valid file or folder name.", L"RustyFiles Classic", MB_ICONWARNING | MB_OK);
        return;
    }
    const std::wstring newPath = JoinPath(g_currentPath, name);
    if (!MoveFileW(oldPath.c_str(), newPath.c_str())) {
        const DWORD error = GetLastError();
        wchar_t message[256] = {};
        swprintf_s(message, _countof(message), L"Windows could not rename the item. Error: %lu", error);
        MessageBoxW(g_mainWindow, message, L"RustyFiles Classic", MB_ICONERROR | MB_OK);
        return;
    }
    Refresh();
}

bool SetClipboardFileList(const std::vector<std::wstring>& paths, bool cut) {
    if (paths.empty()) return false;
    std::vector<wchar_t> names;
    for (const auto& path : paths) {
        names.insert(names.end(), path.begin(), path.end());
        names.push_back(L'\0');
    }
    names.push_back(L'\0');

    const SIZE_T bytes = sizeof(DROPFILES) + names.size() * sizeof(wchar_t);
    HGLOBAL dropMemory = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
    if (dropMemory == nullptr) return false;
    DROPFILES* drop = static_cast<DROPFILES*>(GlobalLock(dropMemory));
    if (drop == nullptr) {
        GlobalFree(dropMemory);
        return false;
    }
    drop->pFiles = sizeof(DROPFILES);
    drop->fWide = TRUE;
    memcpy(reinterpret_cast<BYTE*>(drop) + sizeof(DROPFILES), names.data(), names.size() * sizeof(wchar_t));
    GlobalUnlock(dropMemory);

    if (!OpenClipboard(g_mainWindow)) {
        GlobalFree(dropMemory);
        return false;
    }
    EmptyClipboard();
    bool success = SetClipboardData(CF_HDROP, dropMemory) != nullptr;
    if (success) {
        const UINT preferredEffect = RegisterClipboardFormatW(L"Preferred DropEffect");
        if (preferredEffect != 0) {
            HGLOBAL effectMemory = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DWORD));
            if (effectMemory != nullptr) {
                DWORD* effect = static_cast<DWORD*>(GlobalLock(effectMemory));
                if (effect != nullptr) {
                    *effect = cut ? DROPEFFECT_MOVE : DROPEFFECT_COPY;
                    GlobalUnlock(effectMemory);
                    if (SetClipboardData(preferredEffect, effectMemory) == nullptr) GlobalFree(effectMemory);
                } else {
                    GlobalFree(effectMemory);
                }
            }
        }
    } else {
        GlobalFree(dropMemory);
    }
    CloseClipboard();
    return success;
}

void CopyOrCut(bool cut) {
    const auto paths = GetSelectedPaths();
    if (paths.empty()) return;
    if (!SetClipboardFileList(paths, cut)) {
        MessageBoxW(g_mainWindow, L"The selected items could not be copied to the clipboard.", L"RustyFiles Classic", MB_ICONERROR | MB_OK);
        return;
    }
    SetStatus(cut ? L"Ready to move the selected items." : L"Selected items copied.");
}

bool RunShellOperation(UINT operation, const std::vector<std::wstring>& sources, const std::wstring* destination) {
    if (sources.empty()) return false;
    std::vector<wchar_t> from;
    for (const auto& path : sources) {
        from.insert(from.end(), path.begin(), path.end());
        from.push_back(L'\0');
    }
    from.push_back(L'\0');

    std::vector<wchar_t> to;
    if (destination != nullptr) {
        to.insert(to.end(), destination->begin(), destination->end());
        to.push_back(L'\0');
        to.push_back(L'\0');
    }

    SHFILEOPSTRUCTW fileOperation = {};
    fileOperation.hwnd = g_mainWindow;
    fileOperation.wFunc = operation;
    fileOperation.pFrom = from.data();
    fileOperation.pTo = destination != nullptr ? to.data() : nullptr;
    fileOperation.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMMKDIR | FOF_RENAMEONCOLLISION;
    const int error = SHFileOperationW(&fileOperation);
    if (error != 0) {
        wchar_t message[256] = {};
        swprintf_s(message, _countof(message), L"The file operation failed. Error: %d", error);
        MessageBoxW(g_mainWindow, message, L"RustyFiles Classic", MB_ICONERROR | MB_OK);
        return false;
    }
    if (fileOperation.fAnyOperationsAborted) return false;
    return true;
}

void Paste() {
    if (g_currentPath.empty() || !IsClipboardFormatAvailable(CF_HDROP)) return;
    if (!OpenClipboard(g_mainWindow)) return;
    HDROP drop = static_cast<HDROP>(GetClipboardData(CF_HDROP));
    std::vector<std::wstring> sources;
    if (drop != nullptr) {
        const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < count; ++i) {
            const UINT length = DragQueryFileW(drop, i, nullptr, 0);
            std::vector<wchar_t> path(length + 1, L'\0');
            if (DragQueryFileW(drop, i, path.data(), length + 1) > 0) sources.emplace_back(path.data());
        }
    }
    DWORD effect = DROPEFFECT_COPY;
    const UINT preferredEffect = RegisterClipboardFormatW(L"Preferred DropEffect");
    if (preferredEffect != 0) {
        HGLOBAL effectMemory = static_cast<HGLOBAL>(GetClipboardData(preferredEffect));
        if (effectMemory != nullptr) {
            const DWORD* storedEffect = static_cast<const DWORD*>(GlobalLock(effectMemory));
            if (storedEffect != nullptr) {
                effect = *storedEffect;
                GlobalUnlock(effectMemory);
            }
        }
    }
    CloseClipboard();

    if (sources.empty()) return;
    const UINT operation = (effect & DROPEFFECT_MOVE) != 0 ? FO_MOVE : FO_COPY;
    if (RunShellOperation(operation, sources, &g_currentPath)) Refresh();
}

void DeleteSelected() {
    const auto paths = GetSelectedPaths();
    if (paths.empty()) return;
    if (RunShellOperation(FO_DELETE, paths, nullptr)) Refresh();
}

void OpenSelected() {
    const int selected = ListView_GetNextItem(g_listView, -1, LVNI_SELECTED);
    if (selected < 0 || static_cast<size_t>(selected) >= g_items.size()) return;
    const FileItem& item = g_items[static_cast<size_t>(selected)];
    const std::wstring path = JoinPath(g_currentPath, item.name);
    if (item.isDirectory) {
        NavigateTo(path, true);
        return;
    }
    const HINSTANCE result = ShellExecuteW(g_mainWindow, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(result) <= 32) {
        MessageBoxW(g_mainWindow, L"Windows could not open this item.", L"RustyFiles Classic", MB_ICONERROR | MB_OK);
    }
}

void ShowProperties() {
    const auto paths = GetSelectedPaths();
    if (paths.size() != 1) return;
    SHObjectProperties(g_mainWindow, SHOP_FILEPATH, paths.front().c_str(), nullptr);
}

void SelectAll() {
    ListView_SetItemState(g_listView, -1, LVIS_SELECTED, LVIS_SELECTED);
    UpdateStatus();
}

void ShowAbout() {
    MessageBoxW(g_mainWindow,
        L"RustyFiles Classic\nA lightweight file manager built with native Windows controls.\n\n32-bit edition for Windows 7 SP1 and Windows 10.",
        L"About RustyFiles Classic", MB_ICONINFORMATION | MB_OK);
}

void ShowContextMenu(HWND source, LPARAM position) {
    if (source != g_listView) return;
    POINT point = { GET_X_LPARAM(position), GET_Y_LPARAM(position) };
    if (point.x == -1 && point.y == -1) {
        RECT rect = {};
        GetWindowRect(g_listView, &rect);
        point.x = rect.left + 40;
        point.y = rect.top + 40;
    } else {
        POINT clientPoint = point;
        ScreenToClient(g_listView, &clientPoint);
        LVHITTESTINFO hit = {};
        hit.pt = clientPoint;
        const int row = ListView_SubItemHitTest(g_listView, &hit);
        if (row >= 0 && (ListView_GetItemState(g_listView, row, LVIS_SELECTED) & LVIS_SELECTED) == 0) {
            ListView_SetItemState(g_listView, -1, 0, LVIS_SELECTED);
            ListView_SetItemState(g_listView, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        }
    }

    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, ID_CMD_OPEN, L"Open");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_CMD_CUT, L"Cut");
    AppendMenuW(menu, MF_STRING, ID_CMD_COPY, L"Copy");
    AppendMenuW(menu, MF_STRING, ID_CMD_PASTE, L"Paste");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_CMD_RENAME, L"Rename");
    AppendMenuW(menu, MF_STRING, ID_CMD_DELETE, L"Delete");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_CMD_PROPERTIES, L"Properties");
    SetForegroundWindow(g_mainWindow);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, point.x, point.y, 0, g_mainWindow, nullptr);
    DestroyMenu(menu);
}

void HandleCommand(HWND window, int command) {
    switch (command) {
    case ID_CMD_BACK: NavigateHistory(-1); break;
    case ID_CMD_FORWARD: NavigateHistory(1); break;
    case ID_CMD_UP: NavigateUp(); break;
    case ID_CMD_REFRESH: Refresh(); break;
    case ID_CMD_NEW_FOLDER: CreateNewFolder(); break;
    case ID_CMD_CUT: CopyOrCut(true); break;
    case ID_CMD_COPY: CopyOrCut(false); break;
    case ID_CMD_PASTE: Paste(); break;
    case ID_CMD_DELETE: DeleteSelected(); break;
    case ID_CMD_RENAME: RenameSelected(); break;
    case ID_CMD_OPEN: OpenSelected(); break;
    case ID_CMD_PROPERTIES: ShowProperties(); break;
    case ID_CMD_SELECT_ALL: SelectAll(); break;
    case ID_CMD_EXIT: DestroyWindow(window); break;
    case ID_CMD_ABOUT: ShowAbout(); break;
    case ID_CMD_FOCUS_ADDRESS:
        SetFocus(g_addressEdit);
        SendMessageW(g_addressEdit, EM_SETSEL, 0, -1);
        break;
    case ID_CMD_GO: {
        const int length = GetWindowTextLengthW(g_addressEdit);
        std::vector<wchar_t> text(static_cast<size_t>(length) + 1, L'\0');
        GetWindowTextW(g_addressEdit, text.data(), length + 1);
        NavigateTo(text.data(), true);
        break;
    }
    }
}

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_CREATE: {
        g_mainWindow = window;
        SetMenu(window, CreateAppMenu());
        CreateControls(window);
        if (g_addressEdit == nullptr || g_goButton == nullptr || g_listView == nullptr || g_statusBar == nullptr) {
            return -1;
        }
        StartShellIconInitialization(window);
        LayoutChildren(window);
        wchar_t current[32768] = {};
        const DWORD length = GetCurrentDirectoryW(_countof(current), current);
        NavigateTo(length > 0 && length < _countof(current) ? current : L"C:\\", true);
        return 0;
    }
    case WM_SIZE:
        LayoutChildren(window);
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO* info = reinterpret_cast<MINMAXINFO*>(lParam);
        info->ptMinTrackSize.x = 620;
        info->ptMinTrackSize.y = 360;
        return 0;
    }
    case WM_COMMAND:
        if (HIWORD(wParam) == BN_CLICKED || HIWORD(wParam) == 0) {
            HandleCommand(window, LOWORD(wParam));
            return 0;
        }
        if (LOWORD(wParam) == 3001 && HIWORD(wParam) == EN_SETFOCUS) return 0;
        break;
    case WM_NOTIFY: {
        NMHDR* header = reinterpret_cast<NMHDR*>(lParam);
        if (header->hwndFrom == g_listView && header->code == LVN_GETDISPINFOW) {
            NMLVDISPINFOW* info = reinterpret_cast<NMLVDISPINFOW*>(lParam);
            if (info->item.iItem < 0 || static_cast<size_t>(info->item.iItem) >= g_items.size()) return 0;
            const FileItem& item = g_items[info->item.iItem];
            if ((info->item.mask & LVIF_TEXT) != 0 && info->item.pszText != nullptr) {
                const std::wstring* value = &item.name;
                switch (info->item.iSubItem) {
                case 1: value = &item.typeText; break;
                case 2: value = &item.sizeText; break;
                case 3: value = &item.modifiedText; break;
                }
                lstrcpynW(info->item.pszText, value->c_str(), info->item.cchTextMax);
            }
            if ((info->item.mask & LVIF_IMAGE) != 0 && info->item.iSubItem == 0) {
                info->item.iImage = GetIconIndex(item);
            }
            return 0;
        }
        if (header->hwndFrom == g_listView && header->code == LVN_ITEMACTIVATE) {
            OpenSelected();
            return 0;
        }
        if (header->hwndFrom == g_listView && header->code == LVN_ITEMCHANGED) {
            UpdateStatus();
            return 0;
        }
        break;
    }
    case WM_CONTEXTMENU:
        ShowContextMenu(reinterpret_cast<HWND>(wParam), lParam);
        return 0;
    case WM_APP_ICONS_READY:
        g_systemImages = reinterpret_cast<HIMAGELIST>(wParam);
        g_folderIconIndex = LOWORD(lParam);
        g_fileIconIndex = HIWORD(lParam);
        if (g_systemImages != nullptr && g_listView != nullptr) {
            ListView_SetImageList(g_listView, g_systemImages, LVSIL_SMALL);
            InvalidateRect(g_listView, nullptr, TRUE);
        }
        return 0;
    case WM_APP_DIRECTORY_FAILED:
        if (static_cast<unsigned long long>(wParam) == g_generation) {
            SetStatus(L"Not enough memory to read this folder.");
            MessageBoxW(window, L"The folder contains too much data for available memory, or Windows could not allocate memory.",
                L"RustyFiles Classic", MB_ICONWARNING | MB_OK);
        }
        return 0;
    case WM_APP_DIRECTORY_READY: {
        DirectoryResult* result = reinterpret_cast<DirectoryResult*>(lParam);
        if (result == nullptr) return 0;
        if (result->generation != g_generation) {
            delete result;
            return 0;
        }
        if (result->error != ERROR_SUCCESS) {
            const DWORD error = result->error;
            delete result;
            wchar_t messageText[256] = {};
            swprintf_s(messageText, _countof(messageText), L"Could not read this folder. Windows error: %lu", error);
            SetStatus(messageText);
            MessageBoxW(window, messageText, L"RustyFiles Classic", MB_ICONWARNING | MB_OK);
            return 0;
        }
        g_folderCount = result->folderCount;
        g_items.swap(result->items);
        delete result;
        SetListItemCount();
        return 0;
    }
    case WM_DESTROY:
        if (g_cancelEnumeration) g_cancelEnumeration->store(true);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

} // namespace

int APIENTRY wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR, int showCommand) {
    const HRESULT oleResult = OleInitialize(nullptr);
    if (FAILED(oleResult)) return 3;

    INITCOMMONCONTROLSEX controls = {};
    controls.dwSize = sizeof(controls);
    controls.dwICC = ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES | ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&controls);

    WNDCLASSEXW windowClass = {};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.style = CS_HREDRAW | CS_VREDRAW;
    windowClass.lpfnWndProc = WindowProc;
    windowClass.hInstance = instance;
    windowClass.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    windowClass.hIconSm = LoadIconW(nullptr, IDI_APPLICATION);
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    windowClass.lpszClassName = kWindowClass;
    if (!RegisterClassExW(&windowClass)) {
        OleUninitialize();
        return 1;
    }

    HWND window = CreateWindowExW(0, kWindowClass, L"RustyFiles Classic",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, 980, 650,
        nullptr, nullptr, instance, nullptr);
    if (window == nullptr) {
        OleUninitialize();
        return 2;
    }

    ACCEL acceleratorEntries[] = {
        { static_cast<BYTE>(FVIRTKEY | FCONTROL), static_cast<WORD>('C'), ID_CMD_COPY },
        { static_cast<BYTE>(FVIRTKEY | FCONTROL), static_cast<WORD>('X'), ID_CMD_CUT },
        { static_cast<BYTE>(FVIRTKEY | FCONTROL), static_cast<WORD>('V'), ID_CMD_PASTE },
        { static_cast<BYTE>(FVIRTKEY | FCONTROL), static_cast<WORD>('A'), ID_CMD_SELECT_ALL },
        { static_cast<BYTE>(FVIRTKEY | FCONTROL), static_cast<WORD>('L'), ID_CMD_FOCUS_ADDRESS },
        { static_cast<BYTE>(FVIRTKEY | FALT), VK_LEFT, ID_CMD_BACK },
        { static_cast<BYTE>(FVIRTKEY | FALT), VK_RIGHT, ID_CMD_FORWARD },
        { static_cast<BYTE>(FVIRTKEY), VK_BACK, ID_CMD_UP },
        { static_cast<BYTE>(FVIRTKEY), VK_RETURN, ID_CMD_OPEN },
        { static_cast<BYTE>(FVIRTKEY), VK_F2, ID_CMD_RENAME },
        { static_cast<BYTE>(FVIRTKEY), VK_F5, ID_CMD_REFRESH },
        { static_cast<BYTE>(FVIRTKEY), VK_DELETE, ID_CMD_DELETE }
    };
    HACCEL accelerators = CreateAcceleratorTableW(acceleratorEntries, _countof(acceleratorEntries));

    ShowWindow(window, showCommand);
    UpdateWindow(window);

    MSG message = {};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        if (GetFocus() == g_addressEdit && message.message == WM_KEYDOWN && message.wParam == VK_RETURN) {
            SendMessageW(window, WM_COMMAND, MAKEWPARAM(ID_CMD_GO, BN_CLICKED), 0);
            continue;
        }
        const bool addressHasFocus = GetFocus() == g_addressEdit;
        if (addressHasFocus || accelerators == nullptr || !TranslateAcceleratorW(window, accelerators, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }

    if (accelerators != nullptr) DestroyAcceleratorTable(accelerators);
    OleUninitialize();
    return static_cast<int>(message.wParam);
}
