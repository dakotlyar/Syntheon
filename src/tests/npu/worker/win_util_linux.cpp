// SPDX-License-Identifier: GPL-3.0-or-later
// win_util.h on Linux (Phase 4e): the same helpers with narrow paths, shared objects and POSIX calls. AMD only.
#include "tests/npu/worker/win_util.h"

#if !defined(_WIN32)

#include <dlfcn.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <ctime>

namespace sb::npu::worker::win {

Path widen(const std::string &s) { return s; }
std::string narrow(const Path &p) { return p; }

double nowSeconds()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return double(t.tv_sec) + double(t.tv_nsec) / 1e9;
}

double processCpuSeconds()
{
    rusage u;
    if (getrusage(RUSAGE_SELF, &u) != 0)
        return 0.0;
    return double(u.ru_utime.tv_sec + u.ru_stime.tv_sec) + double(u.ru_utime.tv_usec + u.ru_stime.tv_usec) / 1e6;
}

bool isAbsolute(const Path &path) { return !path.empty() && path[0] == '/'; }

bool exists(const Path &path)
{
    struct stat st;
    return lstat(path.c_str(), &st) == 0;
}

// A link, or a path that can't be read (the same rule as Windows' reparse point).
bool isReparsePoint(const Path &path)
{
    struct stat st;
    return lstat(path.c_str(), &st) != 0 || S_ISLNK(st.st_mode);
}

Module loadLibrary(const Path &path, std::string *error)
{
    struct stat st;
    // The runtime's own names are links to the versioned file (libonnxruntime.so -> .so.1 -> .so.1.30.0): the file itself is checked
    // by the app against its pin before the worker starts, so a link is fine here as long as what it ends in is a plain file.
    if (!isAbsolute(path) || stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        if (error)
            *error = "refusing to load " + path + ": not an absolute path to a plain file";
        return nullptr;
    }
    void *h = dlopen(path.c_str(), RTLD_NOW | RTLD_GLOBAL);
    if (!h && error) {
        const char *why = dlerror();
        *error = "couldn't load " + path + (why ? std::string(" (") + why + ")" : std::string());
    }
    return h;
}

void *symbol(Module library, const char *name) { return dlsym(library, name); }

void allowDllFolder(const Path &) {}   // the app starts the worker with LD_LIBRARY_PATH at the runtime's folders

bool readFile(const Path &path, std::vector<std::uint8_t> *out, std::size_t maxBytes, std::string *error)
{
    std::FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) {
        if (error)
            *error = "couldn't open " + path;
        return false;
    }
    std::fseek(f, 0, SEEK_END);
    const long size = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (size < 0 || std::size_t(size) > maxBytes) {
        std::fclose(f);
        if (error)
            *error = path + " is too large or unreadable";
        return false;
    }
    out->assign(std::size_t(size), 0);
    const bool ok = out->empty() || std::fread(out->data(), 1, out->size(), f) == out->size();
    std::fclose(f);
    if (!ok && error)
        *error = "couldn't read " + path;
    return ok;
}

bool removeFile(const Path &path) { return unlink(path.c_str()) == 0 || errno == ENOENT; }

bool replaceFile(const Path &from, const Path &to, std::string *error)
{
    if (std::rename(from.c_str(), to.c_str()) == 0)
        return true;
    if (error)
        *error = "error " + std::to_string(errno);
    return false;
}

void setEnv(const char *name, const Path &value) { setenv(name, value.c_str(), 1); }

bool changeFolder(const Path &folder) { return chdir(folder.c_str()) == 0; }

void endProcess(int code)
{
    _exit(code);
}

void writeStdout(const std::string &text)
{
    std::size_t done = 0;
    while (done < text.size()) {
        const ssize_t n = write(STDOUT_FILENO, text.data() + done, text.size() - done);
        if (n <= 0)
            return;
        done += std::size_t(n);
    }
}

} // namespace sb::npu::worker::win

#endif
