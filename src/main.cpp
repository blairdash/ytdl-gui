// ytdl-gui - a small native Windows GUI for yt-dlp. MIT licensed.
#define UNICODE
#define _UNICODE
#include <windows.h>
#include <commctrl.h>
#include <shlobj.h>
#include <shellapi.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <filesystem>
#include <string>
#include <vector>
#include <cstdint>
#include "version.h"
namespace fs = std::filesystem;

enum { ID_URL = 101, ID_PASTE, ID_DIR, ID_BROWSE, ID_MODE, ID_QUAL, ID_GO, ID_CANCEL, ID_BAR, ID_LOG, ID_STATUS, ID_UPDATE };
enum { WM_LOGLINE = WM_APP + 1, WM_PROGRESS, WM_DONE, WM_APPUPDATE, WM_UPDATED };

static HWND hUrl, hDir, hMode, hQual, hGo, hCancel, hBar, hLog, hStatus, hMain, hUpdate;
static HANDLE gProc = nullptr; static HANDLE gJob = nullptr; static volatile bool gCancel = false; static int gPhase = 0; static bool gSilent = false;

static std::wstring W(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0); MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n); return w;
}
static std::wstring Text(HWND h) { int n = GetWindowTextLengthW(h); std::wstring s(n + 1, 0); GetWindowTextW(h, s.data(), n + 1); s.resize(n); return s; }
static std::wstring Quote(const std::wstring& a) {
    std::wstring r = L"\""; size_t bs = 0;
    for (wchar_t c : a) {
        if (c == L'\\') { bs++; continue; }
        if (c == L'"') { r.append(bs * 2 + 1, L'\\'); r += L'"'; bs = 0; continue; }
        r.append(bs, L'\\'); bs = 0; r += c;
    }
    r.append(bs * 2, L'\\'); return r + L"\"";
}
static bool IsYouTube(std::wstring u) {
    for (auto& c : u) c = (wchar_t)towlower(c);
    for (const wchar_t* p : {L"https://www.youtube.com/", L"https://youtube.com/", L"https://m.youtube.com/", L"https://music.youtube.com/", L"https://youtu.be/"})
        if (u.rfind(p, 0) == 0) return true;
    return false;
}
static fs::path FindYtDlp() {
    wchar_t b[MAX_PATH]; GetModuleFileNameW(nullptr, b, MAX_PATH);
    fs::path local = fs::path(b).parent_path() / L"yt-dlp.exe"; if (fs::exists(local)) return local;
    if (SearchPathW(nullptr, L"yt-dlp.exe", nullptr, MAX_PATH, b, nullptr)) return b;
    return {};
}
static void AppendLog(const std::wstring& line) {
    int n = GetWindowTextLengthW(hLog); SendMessageW(hLog, EM_SETSEL, n, n);
    std::wstring l = line + L"\r\n"; SendMessageW(hLog, EM_REPLACESEL, FALSE, (LPARAM)l.c_str());
}
static void SetBusy(bool busy) {
    EnableWindow(hGo, !busy); EnableWindow(hCancel, busy); EnableWindow(hUrl, !busy); EnableWindow(hDir, !busy);
    EnableWindow(hMode, !busy); EnableWindow(hQual, !busy); EnableWindow(hUpdate, !busy);
}

struct Job { std::wstring cmd; };
static DWORD WINAPI Worker(LPVOID p) {
    Job* job = (Job*)p;
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE}; HANDLE rd = nullptr, wr = nullptr;
    CreatePipe(&rd, &wr, &sa, 0); SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{}; si.cb = sizeof si; si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    si.hStdOutput = wr; si.hStdError = wr; si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    HANDLE hJob = CreateJobObjectW(nullptr, nullptr);   // lets Cancel kill yt-dlp AND the child processes it starts (ffmpeg, PyInstaller child)
    if (hJob) { JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{}; li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE; SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &li, sizeof li); }
    int code = -1;
    if (CreateProcessW(nullptr, job->cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi)) {
        gProc = pi.hProcess; if (hJob) { AssignProcessToJobObject(hJob, pi.hProcess); gJob = hJob; } ResumeThread(pi.hThread); CloseHandle(wr); wr = nullptr;
        std::string buf; char tmp[4096]; DWORD got;
        while (ReadFile(rd, tmp, sizeof tmp, &got, nullptr) && got) {
            buf.append(tmp, got); size_t pos;
            while ((pos = buf.find_first_of("\r\n")) != std::string::npos) {
                std::string line = buf.substr(0, pos); buf.erase(0, pos + 1);
                if (line.empty()) continue;
                size_t pc = line.find('%');
                if (line.rfind("[download]", 0) == 0 && pc != std::string::npos && pc > 0) {
                    size_t s = pc; while (s > 0 && (isdigit((unsigned char)line[s - 1]) || line[s - 1] == '.')) s--;
                    PostMessageW(hMain, WM_PROGRESS, (WPARAM)(atof(line.substr(s, pc - s).c_str()) * 10), 0);
                    if (line.find("100%") == std::string::npos) continue;
                }
                PostMessageW(hMain, WM_LOGLINE, 0, (LPARAM)new std::wstring(W(line)));
            }
        }
        if (!buf.empty()) PostMessageW(hMain, WM_LOGLINE, 0, (LPARAM)new std::wstring(W(buf)));   // last line without a newline
        WaitForSingleObject(pi.hProcess, INFINITE); DWORD ec = 1; GetExitCodeProcess(pi.hProcess, &ec); code = (int)ec;
        gProc = nullptr; gJob = nullptr; CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    } else PostMessageW(hMain, WM_LOGLINE, 0, (LPARAM)new std::wstring(L"Could not start yt-dlp."));
    if (wr) CloseHandle(wr); CloseHandle(rd); if (hJob) CloseHandle(hJob);
    PostMessageW(hMain, WM_DONE, gCancel ? -2 : code, 0);
    delete job; return 0;
}

// ---------------- updater: yt-dlp (yt-dlp -U) and ytdl-gui itself (GitHub releases) ----------------
static bool HttpGet(const std::wstring& url, std::string* out, HANDLE file) {
    URL_COMPONENTSW uc{}; uc.dwStructSize = sizeof uc; wchar_t host[256], path[2048];
    uc.lpszHostName = host; uc.dwHostNameLength = 256; uc.lpszUrlPath = path; uc.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) return false;
    HINTERNET s = WinHttpOpen(L"ytdl-gui/" APP_VERSION_W, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0);
    if (!s) return false;
    bool ok = false; HINTERNET c = WinHttpConnect(s, host, uc.nPort, 0), r = nullptr;
    if (c) r = WinHttpOpenRequest(c, L"GET", path, nullptr, nullptr, nullptr, uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    if (r && WinHttpSendRequest(r, nullptr, 0, nullptr, 0, 0, 0) && WinHttpReceiveResponse(r, nullptr)) {
        DWORD code = 0, sz = sizeof code; WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &code, &sz, nullptr);
        if (code == 200) {
            ok = true; DWORD n = 0; static thread_local char buf[16384];
            while (WinHttpReadData(r, buf, sizeof buf, &n) && n) {
                if (file) { DWORD w = 0; if (!WriteFile(file, buf, n, &w, nullptr) || w != n) { ok = false; break; } }
                else out->append(buf, n);
            }
        }
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    WinHttpCloseHandle(s); return ok;
}
static std::vector<int> Ver(const std::string& s) {
    std::vector<int> v; size_t i = (!s.empty() && (s[0] == 'v' || s[0] == 'V')) ? 1 : 0; int cur = 0; bool any = false;
    for (; i <= s.size(); i++) {
        if (i < s.size() && isdigit((unsigned char)s[i])) { cur = cur * 10 + (s[i] - '0'); any = true; }
        else { if (any) v.push_back(cur); cur = 0; any = false; if (i >= s.size() || s[i] != '.') break; }
    }
    return v;
}
static bool Newer(const std::string& a, const std::string& b) {   // is a newer than b?
    std::vector<int> x = Ver(a), y = Ver(b); size_t n = x.size() > y.size() ? x.size() : y.size(); x.resize(n); y.resize(n);
    for (size_t i = 0; i < n; i++) if (x[i] != y[i]) return x[i] > y[i];
    return false;
}
static std::string JsonStr(const std::string& j, const std::string& key, size_t from = 0) {
    size_t p = j.find("\"" + key + "\"", from); if (p == std::string::npos) return "";
    p = j.find(':', p); if (p == std::string::npos) return ""; p = j.find('"', p); if (p == std::string::npos) return "";
    std::string out;
    for (size_t e = p + 1; e < j.size() && j[e] != '"'; e++) {
        if (j[e] == '\\' && e + 1 < j.size()) { e++; char c = j[e]; out += c == 'n' ? '\n' : c == 'r' ? '\r' : c == 't' ? '\t' : c; }
        else out += j[e];
    }
    return out;
}struct Rel { std::string tag, url, sha; };
static bool LatestRelease(Rel& r) {
    std::string j; if (!HttpGet(L"https://api.github.com/repos/blairdash/ytdl-gui/releases/latest", &j, nullptr)) return false;
    r.tag = JsonStr(j, "tag_name"); std::string body = JsonStr(j, "body");
    const std::string prefix = "https://github.com/blairdash/ytdl-gui/releases/download/";
    for (size_t p = 0; (p = j.find("\"browser_download_url\"", p)) != std::string::npos; p += 10) {
        std::string u = JsonStr(j, "browser_download_url", p);
        if (u.rfind(prefix, 0) == 0 && u.find("ytdl-gui-setup") != std::string::npos && u.size() > 4 && u.compare(u.size() - 4, 4, ".exe") == 0) { r.url = u; break; }
    }
    size_t h = body.find("SHA-256");   // release notes contain: "SHA-256 of ytdl-gui-setup-X.exe: <64 hex>"
    if (h != std::string::npos) {
        size_t c = body.find(':', h);
        if (c != std::string::npos) { size_t s = c + 1; while (s < body.size() && isspace((unsigned char)body[s])) s++; size_t e = s; while (e < body.size() && isxdigit((unsigned char)body[e])) e++; if (e - s == 64) r.sha = body.substr(s, 64); }
    }
    return !r.tag.empty() && !r.url.empty();
}
static std::string Sha256File(const std::wstring& path) {
    std::string hex; HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return hex;
    BCRYPT_ALG_HANDLE a = nullptr; BCRYPT_HASH_HANDLE h = nullptr; UCHAR d[32];
    if (BCryptOpenAlgorithmProvider(&a, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 && BCryptCreateHash(a, &h, nullptr, 0, nullptr, 0, 0) == 0) {
        static thread_local UCHAR buf[65536]; DWORD n = 0; bool ok = true;
        while (ReadFile(f, buf, sizeof buf, &n, nullptr) && n) if (BCryptHashData(h, buf, n, 0) != 0) { ok = false; break; }
        if (ok && BCryptFinishHash(h, d, sizeof d, 0) == 0) { static const char* hx = "0123456789abcdef"; for (UCHAR b : d) { hex += hx[b >> 4]; hex += hx[b & 15]; } }
    }
    if (h) BCryptDestroyHash(h);
    if (a) BCryptCloseAlgorithmProvider(a, 0);
    CloseHandle(f); return hex;
}
static DWORD WINAPI CheckWorker(LPVOID) {   // asks GitHub for the latest release
    Rel* r = new Rel;
    if (!LatestRelease(*r)) { delete r; PostMessageW(hMain, WM_APPUPDATE, 0, 0); }
    else if (Newer(r->tag, APP_VERSION)) PostMessageW(hMain, WM_APPUPDATE, 2, (LPARAM)r);
    else { delete r; PostMessageW(hMain, WM_APPUPDATE, 1, 0); }
    return 0;
}
static DWORD WINAPI DownloadWorker(LPVOID p) {   // downloads the installer and checks it against the checksum in the release notes
    Rel* r = (Rel*)p; wchar_t tmp[MAX_PATH]; GetTempPathW(MAX_PATH, tmp);
    std::wstring path = std::wstring(tmp) + L"ytdl-gui-setup-" + W(r->tag) + L".exe", err; bool ok = false;
    if (r->sha.empty()) err = L"This release has no published checksum, so the update was not installed.";
    else {
        HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) err = L"Could not save the installer to the temp folder.";
        else {
            bool got = HttpGet(W(r->url), nullptr, f); CloseHandle(f);
            if (!got) err = L"Download failed.";
            else if (_stricmp(Sha256File(path).c_str(), r->sha.c_str()) != 0) err = L"Checksum did not match - the download was discarded.";
            else ok = true;
        }
        if (!ok) DeleteFileW(path.c_str());
    }
    PostMessageW(hMain, WM_UPDATED, ok, (LPARAM)new std::wstring(ok ? path : err)); delete r; return 0;
}
static void StartUpdate() {
    SetWindowTextW(hLog, L""); SendMessageW(hBar, PBM_SETPOS, 0, 0); gCancel = false; gSilent = false; SetBusy(true);
    fs::path y = FindYtDlp();
    if (y.empty()) {
        AppendLog(L"yt-dlp.exe not found - skipping the yt-dlp update."); SetWindowTextW(hStatus, L"Checking for ytdl-gui updates...");
        if (HANDLE t = CreateThread(nullptr, 0, CheckWorker, nullptr, 0, nullptr)) CloseHandle(t); else SetBusy(false);
        return;
    }
    gPhase = 1; SetWindowTextW(hStatus, L"Updating yt-dlp...");
    HANDLE t = CreateThread(nullptr, 0, Worker, new Job{Quote(y.wstring()) + L" -U"}, 0, nullptr); if (t) CloseHandle(t); else { gPhase = 0; SetBusy(false); }
}
static void StartDownload() {
    std::wstring url = Text(hUrl), dir = Text(hDir);
    auto trim = [](std::wstring& s) { while (!s.empty() && iswspace(s.back())) s.pop_back(); size_t i = 0; while (i < s.size() && iswspace(s[i])) i++; s.erase(0, i); };
    trim(url); trim(dir);
    if (dir.empty()) { MessageBoxW(hMain, L"Choose a folder to save to.", L"ytdl-gui", MB_ICONINFORMATION); return; }
    if (!IsYouTube(url)) { MessageBoxW(hMain, L"Enter a YouTube link (https://youtube.com/... or https://youtu.be/...).", L"ytdl-gui", MB_ICONINFORMATION); return; }
    fs::path y = FindYtDlp();
    if (y.empty()) { MessageBoxW(hMain, L"yt-dlp.exe was not found.\nPut it next to ytdl-gui.exe or on your PATH.\nGet it from github.com/yt-dlp/yt-dlp/releases", L"ytdl-gui", MB_ICONWARNING); return; }
    std::error_code ec; fs::create_directories(dir, ec);
    if (ec) { MessageBoxW(hMain, L"Could not create the save folder.", L"ytdl-gui", MB_ICONWARNING); return; }
    bool audio = SendMessageW(hMode, CB_GETCURSEL, 0, 0) == 1; int q = (int)SendMessageW(hQual, CB_GETCURSEL, 0, 0);
    static const int heights[] = {0, 2160, 1440, 1080, 720, 480, 360};
    std::wstring cmd = Quote(y.wstring()) + L" --no-playlist --newline --encoding utf-8 -P " + Quote(dir) + L" -o " + Quote(L"%(title).150B [%(id)s].%(ext)s");
    if (audio) cmd += L" -x --audio-format mp3";
    else {
        int h = heights[q < 0 ? 0 : q];
        std::wstring f = h ? L"bv*[height<=" + std::to_wstring(h) + L"]+ba/b[height<=" + std::to_wstring(h) + L"]" : L"bv*+ba/b";
        cmd += L" -f " + Quote(f) + L" --merge-output-format mp4";
    }
    {   // Use the Deno / ffmpeg the installer put next to the exe; otherwise fall back to PATH (and Node for YouTube).
        wchar_t eb[MAX_PATH]; GetModuleFileNameW(nullptr, eb, MAX_PATH);
        fs::path here = fs::path(eb).parent_path(); wchar_t tb[MAX_PATH];
        if (fs::exists(here / L"deno.exe")) cmd += L" --js-runtimes " + Quote(L"deno:" + (here / L"deno.exe").wstring());
        else if (!SearchPathW(nullptr, L"deno.exe", nullptr, MAX_PATH, tb, nullptr) && SearchPathW(nullptr, L"node.exe", nullptr, MAX_PATH, tb, nullptr)) cmd += L" --js-runtimes node";
        if (fs::exists(here / L"ffmpeg.exe")) cmd += L" --ffmpeg-location " + Quote(here.wstring());
    }
    cmd += L" " + Quote(url);
    SetWindowTextW(hLog, L""); SendMessageW(hBar, PBM_SETPOS, 0, 0); SetWindowTextW(hStatus, L"Downloading..."); gCancel = false; SetBusy(true);
    HANDLE t = CreateThread(nullptr, 0, Worker, new Job{cmd}, 0, nullptr); if (t) CloseHandle(t);
}

static void Browse() {
    BROWSEINFOW bi{}; bi.hwndOwner = hMain; bi.lpszTitle = L"Save videos to:"; bi.ulFlags = BIF_NEWDIALOGSTYLE | BIF_RETURNONLYFSDIRS;
    if (PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi)) { wchar_t p[MAX_PATH]; if (SHGetPathFromIDListW(pidl, p)) SetWindowTextW(hDir, p); CoTaskMemFree(pidl); }
}
static void Paste() {
    if (!OpenClipboard(hMain)) return;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) { if (auto s = (const wchar_t*)GlobalLock(h)) { std::wstring t = s; GlobalUnlock(h);
        while (!t.empty() && iswspace(t.back())) t.pop_back(); SetWindowTextW(hUrl, t.c_str()); } }
    CloseClipboard();
}

static HWND Mk(const wchar_t* cls, const wchar_t* txt, DWORD style, int x, int y, int w, int h, int id, DWORD ex = 0) {
    HWND c = CreateWindowExW(ex, cls, txt, WS_CHILD | WS_VISIBLE | style, x, y, w, h, hMain, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(c, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE); return c;
}
static LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE: {
        hMain = h;
        Mk(L"STATIC", L"YouTube link:", 0, 12, 14, 90, 18, 0);
        hUrl = Mk(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, 105, 10, 400, 24, ID_URL, WS_EX_CLIENTEDGE);
        Mk(L"BUTTON", L"Paste", WS_TABSTOP, 515, 10, 65, 24, ID_PASTE);
        Mk(L"STATIC", L"Save to:", 0, 12, 48, 90, 18, 0);
        wchar_t* dl = nullptr; std::wstring def = L"."; if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, nullptr, &dl))) { def = (fs::path(dl) / L"YouTube").wstring(); CoTaskMemFree(dl); }
        hDir = Mk(L"EDIT", def.c_str(), WS_TABSTOP | ES_AUTOHSCROLL, 105, 44, 400, 24, ID_DIR, WS_EX_CLIENTEDGE);
        Mk(L"BUTTON", L"Browse...", WS_TABSTOP, 515, 44, 65, 24, ID_BROWSE);
        Mk(L"STATIC", L"Format:", 0, 12, 82, 90, 18, 0);
        hMode = Mk(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST, 105, 78, 140, 120, ID_MODE);
        SendMessageW(hMode, CB_ADDSTRING, 0, (LPARAM)L"Video (MP4)"); SendMessageW(hMode, CB_ADDSTRING, 0, (LPARAM)L"Audio only (MP3)"); SendMessageW(hMode, CB_SETCURSEL, 0, 0);
        Mk(L"STATIC", L"Max quality:", 0, 270, 82, 80, 18, 0);
        hQual = Mk(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST, 355, 78, 150, 160, ID_QUAL);
        for (auto s : {L"Best", L"2160p (4K)", L"1440p", L"1080p", L"720p", L"480p", L"360p"}) SendMessageW(hQual, CB_ADDSTRING, 0, (LPARAM)s);
        SendMessageW(hQual, CB_SETCURSEL, 0, 0);
        hGo = Mk(L"BUTTON", L"Download", WS_TABSTOP | BS_DEFPUSHBUTTON, 12, 116, 100, 30, ID_GO);
        hCancel = Mk(L"BUTTON", L"Cancel", WS_TABSTOP, 120, 116, 80, 30, ID_CANCEL); EnableWindow(hCancel, FALSE);
        hUpdate = Mk(L"BUTTON", L"Check for updates", WS_TABSTOP, 208, 116, 130, 30, ID_UPDATE);
        hBar = Mk(PROGRESS_CLASSW, L"", PBS_SMOOTH, 12, 156, 568, 18, ID_BAR); SendMessageW(hBar, PBM_SETRANGE32, 0, 1000);
        hStatus = Mk(L"STATIC", FindYtDlp().empty() ? L"yt-dlp.exe not found - put it next to this app." : L"Ready.", 0, 12, 180, 568, 18, ID_STATUS);
        hLog = Mk(L"EDIT", L"", WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, 12, 204, 568, 190, ID_LOG, WS_EX_CLIENTEDGE); SendMessageW(hLog, EM_LIMITTEXT, 4000000, 0);
        gSilent = true; if (HANDLE t = CreateThread(nullptr, 0, CheckWorker, nullptr, 0, nullptr)) CloseHandle(t);   // quiet check at startup
        return 0; }
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case ID_GO: StartDownload(); break;
        case ID_PASTE: Paste(); break;
        case ID_BROWSE: Browse(); break;
        case ID_UPDATE: StartUpdate(); break;
        case ID_CANCEL: gCancel = true; if (gJob) TerminateJobObject(gJob, 1); else if (gProc) TerminateProcess(gProc, 1); break;
        }
        return 0;
    case WM_LOGLINE: { std::wstring* s = (std::wstring*)l; AppendLog(*s); delete s; return 0; }
    case WM_PROGRESS: SendMessageW(hBar, PBM_SETPOS, w, 0); SetWindowTextW(hStatus, (L"Downloading... " + std::to_wstring((int)(w / 10)) + L"%").c_str()); return 0;
    case WM_APPUPDATE: {
        Rel* rel = (Rel*)l;
        if (gSilent) {
            if (w == 2 && IsWindowEnabled(hGo)) SetWindowTextW(hStatus, (L"Update available: ytdl-gui " + W(rel->tag) + L" - click Check for updates.").c_str());
            delete rel; return 0;
        }
        if (w == 0) { AppendLog(L"Could not check for ytdl-gui updates (no connection?)."); SetWindowTextW(hStatus, L"Could not check for updates."); SetBusy(false); }
        else if (w == 1) { AppendLog(L"ytdl-gui " APP_VERSION_W L" is the latest version."); SetWindowTextW(hStatus, L"Up to date."); SetBusy(false); }
        else {
            std::wstring msg = L"ytdl-gui " + W(rel->tag) + L" is available (you have " APP_VERSION_W L").\nDownload and install it now?";
            if (MessageBoxW(hMain, msg.c_str(), L"ytdl-gui", MB_YESNO | MB_ICONQUESTION) == IDYES) {
                SetWindowTextW(hStatus, L"Downloading update...");
                if (HANDLE t = CreateThread(nullptr, 0, DownloadWorker, rel, 0, nullptr)) { CloseHandle(t); rel = nullptr; }
                else { SetBusy(false); }
            } else { SetWindowTextW(hStatus, L"Update skipped."); SetBusy(false); }
        }
        delete rel; return 0; }
    case WM_UPDATED: {
        std::wstring* s = (std::wstring*)l;
        if (w) {
            HINSTANCE r = ShellExecuteW(hMain, L"open", s->c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            if ((INT_PTR)r > 32) { delete s; DestroyWindow(hMain); return 0; }   // close so the installer can replace the exe
            AppendLog(L"Could not start the installer: " + *s);
        } else AppendLog(L"Update failed: " + *s);
        SetWindowTextW(hStatus, L"Update failed - see the log."); SetBusy(false); delete s; return 0; }
    case WM_DONE:
        if (gPhase == 1) {   // finished "yt-dlp -U"; now look for a newer ytdl-gui
            gPhase = 0;
            if ((int)w == -2) { SetBusy(false); SetWindowTextW(hStatus, L"Cancelled."); return 0; }
            AppendLog((int)w == 0 ? L"yt-dlp update finished." : L"yt-dlp update did not finish - see above.");
            SetWindowTextW(hStatus, L"Checking for ytdl-gui updates...");
            if (HANDLE t = CreateThread(nullptr, 0, CheckWorker, nullptr, 0, nullptr)) CloseHandle(t); else SetBusy(false);
            return 0;
        }
        SetBusy(false);
        if ((int)w == 0) { SendMessageW(hBar, PBM_SETPOS, 1000, 0); SetWindowTextW(hStatus, L"Done."); }
        else if ((int)w == -2) SetWindowTextW(hStatus, L"Cancelled.");
        else SetWindowTextW(hStatus, L"Failed - see the log below.");
        return 0;
    case WM_DESTROY: if (gJob) TerminateJobObject(gJob, 1); else if (gProc) TerminateProcess(gProc, 1); PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, PWSTR, int show) {
    CoInitialize(nullptr); INITCOMMONCONTROLSEX ic{sizeof ic, ICC_PROGRESS_CLASS}; InitCommonControlsEx(&ic);
    WNDCLASSW wc{}; wc.lpfnWndProc = Proc; wc.hInstance = hi; wc.hCursor = LoadCursorW(nullptr, IDC_ARROW); wc.hIcon = LoadIconW(hi, MAKEINTRESOURCEW(1)); wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1); wc.lpszClassName = L"YtdlGui";
    RegisterClassW(&wc);
    HWND w = CreateWindowExW(0, L"YtdlGui", L"ytdl-gui " APP_VERSION_W, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, CW_USEDEFAULT, CW_USEDEFAULT, 606, 445, nullptr, nullptr, hi, nullptr);
    ShowWindow(w, show);
    MSG m; while (GetMessageW(&m, nullptr, 0, 0)) { if (!IsDialogMessageW(w, &m)) { TranslateMessage(&m); DispatchMessageW(&m); } }
    return 0;
}
