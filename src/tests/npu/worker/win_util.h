// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// System helpers of the NPU worker (Phase 4d §5.1, §13.1; Phase 4e for Linux). No Qt. Windows is the original: paths are wide strings and
// libraries are DLLs. On Linux (AMD only) the same names are there with narrow UTF-8 paths and shared objects, in win_util_linux.cpp, so
// the engines are written once. `Path` is the platform's own path string, SBP("...") a literal of that type and SBSEP its separator.

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#define SBSEP "\\"
#define SBP_(s) L##s
#else
#define SBSEP "/"
#define SBP_(s) s
#endif
#define SBP(s) SBP_(s)

#include <cstdint>
#include <string>
#include <vector>

namespace sb::npu::worker::win {

#if defined(_WIN32)
using Path = std::wstring;
using Module = HMODULE;
#else
using Path = std::string;
using Module = void *;
#endif

Path widen(const std::string &utf8);
std::string narrow(const Path &path);

// The steady clock, in seconds.
double nowSeconds();
// This process's CPU time (kernel + user), in seconds.
double processCpuSeconds();

// Does the token belong to the interactive desktop (INTERACTIVE) or to Administrators? GenieX can open the NPU only
// then (S3: it reads the Service Control Manager, which only those groups may read).
#if defined(_WIN32)
bool hasInteractiveOrAdminToken();
#endif

bool isAbsolute(const Path &path);
bool exists(const Path &path);
// A link, junction or other reparse point (or a path that can't be read).
bool isReparsePoint(const Path &path);

// Loads `path` (absolute, not a link) with the restricted search flags: the DLL's own folder and System32, nothing
// else (never the current folder or PATH). nullptr and *error on failure.
Module loadLibrary(const Path &path, std::string *error);
// A function or variable the library exports, or nullptr.
void *symbol(Module library, const char *name);

// Makes the runtime's folders the only extra places a DLL that a vendor library loads by name is looked for.
void allowDllFolder(const Path &folder);

// Reads a whole file of at most `maxBytes`.
bool readFile(const Path &path, std::vector<std::uint8_t> *out, std::size_t maxBytes, std::string *error);

// Deletes a file (a link as the link); true if it is gone. Moves `from` over `to` (replacing it) as one step; true if it worked.
bool removeFile(const Path &path);
bool replaceFile(const Path &from, const Path &to, std::string *error);
// Sets an environment variable of this process.
void setEnv(const char *name, const Path &value);
// This process's working folder becomes `folder` (Linux needs it: the Ryzen AI provider is looked for from there).
bool changeFolder(const Path &folder);
// Ends the process at once with `code`, running none of the loaded libraries' exit or detach code (their teardown crashes or hangs after
// an LLM run: Windows 0xC0000409, Linux a hang). Flush what must be written first.
[[noreturn]] void endProcess(int code);

// The text to the real stdout in a single write, so what this program writes is never cut by another thread's. The caller frames a
// protocol line with frameLine() (protocol.h): a newline before it as well as after.
void writeStdout(const std::string &line);

} // namespace sb::npu::worker::win
