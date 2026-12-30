// Audio Analyzer: lists the sampling rate, bit depth and bitrate of every audio file in a folder.

#include "audio_info.hpp"

#include <windows.h>
#include <commctrl.h>
#include <shlwapi.h>
#include <shobjidl.h>

#include <algorithm>
#include <atomic>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {

enum ControlId { kFolderEdit = 100, kBrowse, kRun, kExport, kList };
constexpr UINT_PTR kValidateTimer = 1;
constexpr UINT_PTR kProgressTimer = 2;
constexpr UINT kScanDone = WM_APP + 1;

struct Song {
    fs::path path;
    std::optional<AudioInfo> info;
};

struct App {
    HWND window{}, label{}, edit{}, browse{}, run{}, status{}, progress{}, list{}, summary{}, save{}, tooltip{};
    HFONT font{};
    UINT dpi = 96;

    fs::path folder; // last validated folder, empty if not usable
    std::wstring runHint;
    std::vector<Song> songs;
    bool hasResults = false;

    std::thread scan;
    std::atomic<size_t> scanned{0};
    std::atomic<bool> cancel{false};
    bool scanning = false;
};

App app;

int px(int v) { return MulDiv(v, static_cast<int>(app.dpi), 96); }

std::wstring windowText(HWND w) {
    std::wstring s(static_cast<size_t>(GetWindowTextLengthW(w)) + 1, L'\0');
    s.resize(static_cast<size_t>(GetWindowTextW(w, s.data(), static_cast<int>(s.size()))));
    return s;
}

std::string toUtf8(const std::wstring& s) {
    const int len = static_cast<int>(s.size());
    std::string out(static_cast<size_t>(WideCharToMultiByte(CP_UTF8, 0, s.data(), len, nullptr, 0, nullptr, nullptr)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), len, out.data(), static_cast<int>(out.size()), nullptr, nullptr);
    return out;
}

void showError(const std::wstring& text) {
    MessageBoxW(app.window, text.c_str(), L"Audio Analyzer", MB_OK | MB_ICONERROR);
}

// ---------------------------------------------------------------------- Folder

// Translates a Linux path typed by a WSL user into one that Windows can open.
std::wstring fromWslPath(const std::wstring& path) {
    if (path.rfind(L"/mnt/", 0) == 0 && path.size() >= 6 && (path.size() == 6 || path[6] == L'/')) {
        return std::wstring(1, path[5]) + L":\\" + (path.size() > 7 ? path.substr(7) : L"");
    }
    // The distribution name comes from where this program is stored.
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const std::wstring self = exe;
    for (const std::wstring root : {L"\\\\wsl.localhost\\", L"\\\\wsl$\\"}) {
        if (StrCmpNIW(self.c_str(), root.c_str(), static_cast<int>(root.size())) == 0) {
            return self.substr(0, self.find(L'\\', root.size())) + path;
        }
    }
    return path;
}

fs::path typedFolder() {
    std::wstring s = windowText(app.edit);
    // Explorer's "Copy as path" adds quotes.
    const wchar_t* trim = L" \t\r\n\"";
    const size_t first = s.find_first_not_of(trim);
    if (first == std::wstring::npos) return {};
    s = s.substr(first, s.find_last_not_of(trim) - first + 1);
    if (s[0] == L'/') s = fromWslPath(s);
    return fs::path(s).make_preferred();
}

// std::filesystem in MinGW does not treat network paths (\\\\server\\share) as absolute.
bool isExistingFolder(const fs::path& path) {
    const DWORD attributes = PathIsRelativeW(path.c_str()) ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring countText(size_t n) {
    return std::to_wstring(n) + (n == 1 ? L" audio file" : L" audio files");
}

// ------------------------------------------------------------------------- UI

void updateControls() {
    const bool canRun = !app.folder.empty() && !app.scanning;
    // Disabling the focused control would leave the keyboard without a target.
    if (!canRun && GetFocus() == app.run) SetFocus(app.list);
    EnableWindow(app.run, canRun);
    EnableWindow(app.save, app.hasResults && !app.scanning);
    EnableWindow(app.edit, !app.scanning);
    EnableWindow(app.browse, !app.scanning);

    TTTOOLINFOW tool{};
    tool.cbSize = sizeof(tool);
    tool.hwnd = app.window;
    tool.uId = kRun;
    tool.lpszText = app.runHint.data();
    SendMessageW(app.tooltip, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&tool));
}

void clearResults() {
    app.songs.clear();
    app.hasResults = false;
    ListView_DeleteAllItems(app.list);
    SetWindowTextW(app.summary, L"");
}

void validateFolder() {
    KillTimer(app.window, kValidateTimer);
    if (app.scanning) return;

    const fs::path folder = typedFolder();
    std::wstring status;
    fs::path valid;
    if (folder.empty()) {
        app.runHint = L"Select a folder that contains audio files to enable this button.";
        status = L"Select a folder that contains audio files.";
    } else if (!isExistingFolder(folder)) {
        app.runHint = status = L"Folder not found. Enter the full path.";
    } else if (const size_t count = listAudioFiles(folder).size(); count == 0) {
        app.runHint = status = L"No audio files in this folder.";
    } else {
        valid = folder;
        app.runHint = L"";
        status = countText(count) + L" found.";
    }

    // Never leave results on screen that belong to another folder.
    if (valid != app.folder) clearResults();
    app.folder = valid;
    SetWindowTextW(app.status, status.c_str());
    updateControls();
}

void browseFolder() {
    IFileOpenDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return;
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    dialog->SetTitle(L"Select the folder with the audio files");
    if (!app.folder.empty()) {
        IShellItem* start = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(app.folder.c_str(), nullptr, IID_PPV_ARGS(&start)))) {
            dialog->SetFolder(start);
            start->Release();
        }
    }
    IShellItem* item = nullptr;
    if (SUCCEEDED(dialog->Show(app.window)) && SUCCEEDED(dialog->GetResult(&item))) {
        PWSTR path = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
            SetWindowTextW(app.edit, path);
            CoTaskMemFree(path);
            validateFolder();
            if (IsWindowEnabled(app.run)) SetFocus(app.run);
        }
        item->Release();
    }
    dialog->Release();
}

// ----------------------------------------------------------------------- Scan

void startScan() {
    validateFolder(); // the folder may have changed since it was selected
    if (app.folder.empty()) return;

    clearResults();
    for (auto& path : listAudioFiles(app.folder)) app.songs.push_back({std::move(path), std::nullopt});
    std::sort(app.songs.begin(), app.songs.end(), [](const Song& a, const Song& b) {
        return StrCmpLogicalW(a.path.filename().c_str(), b.path.filename().c_str()) < 0;
    });

    app.scanned = 0;
    app.scanning = true;
    app.runHint = L"Analysis in progress.";
    updateControls();
    SendMessageW(app.progress, PBM_SETRANGE32, 0, static_cast<LPARAM>(app.songs.size()));
    SendMessageW(app.progress, PBM_SETPOS, 0, 0);
    ShowWindow(app.progress, SW_SHOW);
    SetWindowTextW(app.status, L"Analyzing…");
    SetTimer(app.window, kProgressTimer, 50, nullptr);

    // The UI does not touch app.songs until kScanDone arrives.
    app.scan = std::thread([] {
        std::atomic<size_t> next{0};
        const auto work = [&next] {
            for (size_t i; !app.cancel && (i = next++) < app.songs.size(); ++app.scanned) {
                app.songs[i].info = readAudioInfo(app.songs[i].path);
            }
        };
        const size_t count = std::min<size_t>(std::clamp(std::thread::hardware_concurrency(), 2u, 16u), app.songs.size());
        std::vector<std::thread> workers;
        for (size_t i = 1; i < count; ++i) workers.emplace_back(work);
        work();
        for (auto& worker : workers) worker.join();
        PostMessageW(app.window, kScanDone, 0, 0);
    });
}

std::wstring depthLabel(const AudioInfo& info) {
    switch (info.kind) {
    case SampleKind::Integer: return std::to_wstring(info.bitDepth) + L"-bit";
    case SampleKind::Float: return std::to_wstring(info.bitDepth) + L"-bit float";
    case SampleKind::Lossy: return L"N/A (lossy)";
    case SampleKind::Unknown: break;
    }
    return L"Unknown";
}

void finishScan() {
    app.scan.join();
    KillTimer(app.window, kProgressTimer);
    ShowWindow(app.progress, SW_HIDE);
    app.scanning = false;
    app.hasResults = true;
    app.runHint = L"";

    size_t unknown = 0;
    SendMessageW(app.list, WM_SETREDRAW, FALSE, 0);
    for (size_t i = 0; i < app.songs.size(); ++i) {
        const Song& song = app.songs[i];
        std::wstring name = song.path.filename().wstring();
        std::wstring rate = song.info ? std::to_wstring(song.info->sampleRate) + L" Hz" : L"Not recognized";
        std::wstring depth = song.info ? depthLabel(*song.info) : L"";
        std::wstring bitrate;
        if (song.info) bitrate = song.info->bitrate ? std::to_wstring(toKbps(song.info->bitrate)) + L" kbps" : L"Unknown";
        if (!song.info) ++unknown;
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = static_cast<int>(i);
        item.pszText = name.data();
        const int row = ListView_InsertItem(app.list, &item);
        ListView_SetItemText(app.list, row, 1, rate.data());
        ListView_SetItemText(app.list, row, 2, depth.data());
        ListView_SetItemText(app.list, row, 3, bitrate.data());
    }
    SendMessageW(app.list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(app.list, nullptr, TRUE);

    std::wstring summary = countText(app.songs.size());
    if (unknown) summary += L", " + std::to_wstring(unknown) + L" not recognized";
    SetWindowTextW(app.summary, summary.c_str());
    SetWindowTextW(app.status, L"Analysis complete.");
    updateControls();
}

// ------------------------------------------------------------------------ CSV

bool writeFile(const wchar_t* path, const std::string& data) {
    const HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(file, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) && written == data.size();
    return CloseHandle(file) && ok;
}

void exportCsv() {
    IFileSaveDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return;
    const COMDLG_FILTERSPEC filter{L"CSV (*.csv)", L"*.csv"};
    dialog->SetFileTypes(1, &filter);
    dialog->SetDefaultExtension(L"csv");
    dialog->SetFileName(L"audio-analysis.csv");

    IShellItem* item = nullptr;
    if (SUCCEEDED(dialog->Show(app.window)) && SUCCEEDED(dialog->GetResult(&item))) {
        // Excel splits columns on the regional list separator (";" in Brazil).
        wchar_t separator[8]{};
        GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SLIST, separator, 8);

        std::vector<CsvRow> rows;
        for (const Song& song : app.songs) rows.push_back({toUtf8(song.path.filename().wstring()), song.info});
        PWSTR path = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
            if (writeFile(path, toCsv(rows, separator[0] == L';' ? ';' : ','))) {
                SetWindowTextW(app.status, L"CSV exported.");
            } else {
                showError(L"Could not save the CSV. Check whether it is open in another program.");
            }
            CoTaskMemFree(path);
        }
        item->Release();
    }
    dialog->Release();
}

// --------------------------------------------------------------------- Window

void layout() {
    RECT client;
    GetClientRect(app.window, &client);
    const int margin = px(16), gap = px(8), rowHeight = px(28), buttonWidth = px(120);
    const int width = client.right - 2 * margin;
    const int right = client.right - margin;

    int y = margin;
    MoveWindow(app.label, margin, y, width, px(18), TRUE);
    y += px(22);
    MoveWindow(app.edit, margin, y, width - buttonWidth - gap, rowHeight, TRUE);
    MoveWindow(app.browse, right - buttonWidth, y, buttonWidth, rowHeight, TRUE);
    y += rowHeight + gap;
    const RECT run{margin, y, margin + buttonWidth, y + rowHeight};
    MoveWindow(app.run, run.left, run.top, buttonWidth, rowHeight, TRUE);
    const int statusX = run.right + px(12), progressWidth = px(160);
    MoveWindow(app.status, statusX, y, std::max(0, right - progressWidth - gap - statusX), rowHeight, TRUE);
    MoveWindow(app.progress, right - progressWidth, y + px(8), progressWidth, px(12), TRUE);
    y += rowHeight + px(12);

    const int bottom = client.bottom - margin - rowHeight;
    MoveWindow(app.list, margin, y, width, std::max(0, bottom - px(12) - y), TRUE);
    MoveWindow(app.summary, margin, bottom, width - buttonWidth - gap, rowHeight, TRUE);
    MoveWindow(app.save, right - buttonWidth, bottom, buttonWidth, rowHeight, TRUE);

    const int rateWidth = px(120), depthWidth = px(110), bitrateWidth = px(90);
    ListView_SetColumnWidth(app.list, 1, rateWidth);
    ListView_SetColumnWidth(app.list, 2, depthWidth);
    ListView_SetColumnWidth(app.list, 3, bitrateWidth);
    const int scrollbar = GetSystemMetricsForDpi(SM_CXVSCROLL, app.dpi);
    const int fixedWidth = rateWidth + depthWidth + bitrateWidth + scrollbar + px(4);
    ListView_SetColumnWidth(app.list, 0, std::max(px(100), width - fixedWidth));

    // A disabled button gets no mouse messages; they go to the parent window
    // instead, so the hint is attached to the button's area of the parent.
    TTTOOLINFOW tool{};
    tool.cbSize = sizeof(tool);
    tool.hwnd = app.window;
    tool.uId = kRun;
    tool.rect = run;
    SendMessageW(app.tooltip, TTM_NEWTOOLRECTW, 0, reinterpret_cast<LPARAM>(&tool));
}

void updateFont() {
    NONCLIENTMETRICSW metrics{};
    metrics.cbSize = sizeof(metrics);
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, app.dpi);
    const HFONT font = CreateFontIndirectW(&metrics.lfMessageFont);
    for (HWND w : {app.label, app.edit, app.browse, app.run, app.status, app.list, app.summary, app.save, app.tooltip}) {
        SendMessageW(w, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    }
    if (app.font) DeleteObject(app.font);
    app.font = font;
}

HWND addControl(const wchar_t* type, const wchar_t* text, DWORD style, int id = 0, DWORD exStyle = 0) {
    return CreateWindowExW(exStyle, type, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, app.window,
                           reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
}

void createControls() {
    app.label = addControl(WC_STATICW, L"Audio folder:", 0);
    app.edit = addControl(WC_EDITW, L"", WS_TABSTOP | ES_AUTOHSCROLL, kFolderEdit, WS_EX_CLIENTEDGE);
    app.browse = addControl(WC_BUTTONW, L"&Browse…", WS_TABSTOP, kBrowse);
    app.run = addControl(WC_BUTTONW, L"&Run", WS_TABSTOP | BS_DEFPUSHBUTTON, kRun);
    app.status = addControl(WC_STATICW, L"", SS_CENTERIMAGE | SS_ENDELLIPSIS);
    app.progress = addControl(PROGRESS_CLASSW, L"", 0);
    ShowWindow(app.progress, SW_HIDE);
    app.list = addControl(WC_LISTVIEWW, L"", WS_TABSTOP | LVS_REPORT | LVS_SHOWSELALWAYS, kList, WS_EX_CLIENTEDGE);
    app.summary = addControl(WC_STATICW, L"", SS_CENTERIMAGE | SS_ENDELLIPSIS);
    app.save = addControl(WC_BUTTONW, L"&Export CSV…", WS_TABSTOP, kExport);
    SendMessageW(app.edit, EM_SETLIMITTEXT, 32767, 0);

    ListView_SetExtendedListViewStyle(app.list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
    std::wstring titles[] = {L"Song", L"Sampling rate", L"Bit depth", L"Bitrate"};
    for (int i = 0; i < 4; ++i) {
        LVCOLUMNW column{};
        column.mask = LVCF_TEXT | LVCF_FMT;
        column.fmt = i == 0 ? LVCFMT_LEFT : LVCFMT_RIGHT;
        column.pszText = titles[i].data();
        ListView_InsertColumn(app.list, i, &column);
    }

    app.tooltip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP, 0, 0,
                                  0, 0, app.window, nullptr, GetModuleHandleW(nullptr), nullptr);
    TTTOOLINFOW tool{};
    tool.cbSize = sizeof(tool);
    tool.uFlags = TTF_SUBCLASS;
    tool.hwnd = app.window;
    tool.uId = kRun;
    tool.lpszText = app.runHint.data();
    SendMessageW(app.tooltip, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
}

LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_CREATE:
        app.window = window;
        app.dpi = GetDpiForWindow(window);
        createControls();
        updateFont();
        validateFolder();
        return 0;
    case WM_SIZE:
        layout();
        return 0;
    case WM_DPICHANGED: {
        app.dpi = HIWORD(wParam);
        updateFont();
        const RECT& r = *reinterpret_cast<RECT*>(lParam);
        SetWindowPos(window, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
        layout();
        return 0;
    }
    case WM_GETMINMAXINFO:
        reinterpret_cast<MINMAXINFO*>(lParam)->ptMinTrackSize = {px(560), px(360)};
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case kFolderEdit:
            // Wait for a pause in typing before touching the disk.
            if (HIWORD(wParam) == EN_CHANGE) SetTimer(window, kValidateTimer, 250, nullptr);
            break;
        case kBrowse: browseFolder(); break;
        case kRun: startScan(); break;
        case kExport: exportCsv(); break;
        }
        return 0;
    case WM_TIMER:
        if (wParam == kValidateTimer) validateFolder();
        if (wParam == kProgressTimer) SendMessageW(app.progress, PBM_SETPOS, app.scanned.load(), 0);
        return 0;
    case kScanDone:
        finishScan();
        return 0;
    case WM_DESTROY:
        app.cancel = true;
        if (app.scan.joinable()) app.scan.join();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) return 1;
    const INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_LISTVIEW_CLASSES | ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES | ICC_BAR_CLASSES};
    InitCommonControlsEx(&controls);

    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.lpfnWndProc = windowProc;
    windowClass.hInstance = instance;
    windowClass.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    windowClass.lpszClassName = L"AudioAnalyzer";
    RegisterClassExW(&windowClass);

    const UINT dpi = GetDpiForSystem();
    const HWND window = CreateWindowExW(0, L"AudioAnalyzer", L"Audio Analyzer", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                                        CW_USEDEFAULT, CW_USEDEFAULT, MulDiv(860, dpi, 96), MulDiv(560, dpi, 96), nullptr,
                                        nullptr, instance, nullptr);
    if (!window) return 1;
    ShowWindow(window, show);
    SetFocus(app.edit);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (IsDialogMessageW(window, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    CoUninitialize();
    return 0;
}
