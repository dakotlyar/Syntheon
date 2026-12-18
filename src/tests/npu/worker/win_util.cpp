// SPDX-License-Identifier: GPL-3.0-or-later
#include "tests/npu/worker/win_util.h"

#include <shlwapi.h>

#include <algorithm>

namespace sb::npu::worker::win {

std::wstring widen(const std::string &s)
{
    if (s.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(std::size_t(n > 0 ? n : 0), L'\0');
    if (n > 0)
        MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

std::string narrow(const std::wstring &w)
{
    if (w.empty())
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(std::size_t(n > 0 ? n : 0), '\0');
    if (n > 0)
        WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

double nowSeconds()
{
    static const double freq = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return double(f.QuadPart);
    }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return double(c.QuadPart) / freq;
}

double processCpuSeconds()
{
    FILETIME created, exited, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
        return 0.0;
    ULARGE_INTEGER k, u;
    k.LowPart = kernel.dwLowDateTime;
    k.HighPart = kernel.dwHighDateTime;
    u.LowPart = user.dwLowDateTime;
    u.HighPart = user.dwHighDateTime;
    return double(k.QuadPart + u.QuadPart) / 1e7;
}

static bool isMember(WELL_KNOWN_SID_TYPE type)
{
    BYTE sid[SECURITY_MAX_SID_SIZE];
    DWORD size = sizeof sid;
    if (!CreateWellKnownSid(type, nullptr, sid, &size))
        return false;
    BOOL member = FALSE;
    if (!CheckTokenMembership(nullptr, sid, &member))
        return false;
    return member != FALSE;
}

bool hasInteractiveOrAdminToken()
{
    return isMember(WinInteractiveSid) || isMember(WinBuiltinAdministratorsSid);
}

bool isAbsolute(const std::wstring &path)
{
    return !path.empty() && !PathIsRelativeW(path.c_str());
}

bool exists(const std::wstring &path)
{
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool isReparsePoint(const std::wstring &path)
{
    const DWORD a = GetFileAttributesW(path.c_str());
    return a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

HMODULE loadLibrary(const std::wstring &path, std::string *error)
{
    if (!isAbsolute(path) || isReparsePoint(path)) {
        if (error)
            *error = "refusing to load " + narrow(path) + ": not an absolute path to a plain file";
        return nullptr;
    }
    HMODULE h = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!h && error)
        *error = "couldn't load " + narrow(path) + " (Windows error " + std::to_string(GetLastError()) + ")";
    return h;
}

void allowDllFolder(const std::wstring &folder)
{
    if (isAbsolute(folder))
        AddDllDirectory(folder.c_str());
}

bool readFile(const std::wstring &path, std::vector<std::uint8_t> *out, std::size_t maxBytes, std::string *error)
{
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        if (error)
            *error = "couldn't open " + narrow(path);
        return false;
    }
    LARGE_INTEGER size;
    if (!GetFileSizeEx(f, &size) || size.QuadPart < 0 || std::uint64_t(size.QuadPart) > maxBytes) {
        CloseHandle(f);
        if (error)
            *error = narrow(path) + " is too large or unreadable";
        return false;
    }
    out->assign(std::size_t(size.QuadPart), 0);
    std::size_t done = 0;
    while (done < out->size()) {
        DWORD got = 0;
        if (!ReadFile(f, out->data() + done, DWORD(std::min<std::size_t>(out->size() - done, 1u << 24)), &got, nullptr) || got == 0) {
            CloseHandle(f);
            if (error)
                *error = "couldn't read " + narrow(path);
            return false;
        }
        done += got;
    }
    CloseHandle(f);
    return true;
}

void writeStdout(const std::string &line)
{
    static HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    std::string text = line;
    text += '\n';
    std::size_t done = 0;
    while (done < text.size()) {
        DWORD wrote = 0;
        if (!WriteFile(out, text.data() + done, DWORD(text.size() - done), &wrote, nullptr) || wrote == 0)
            return;
        done += wrote;
    }
}

} // namespace sb::npu::worker::win
