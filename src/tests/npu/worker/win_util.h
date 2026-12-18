// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Windows helpers of the Qualcomm NPU worker (Phase 4d §5.1, §13.1). Windows only; no Qt.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace sb::npu::worker::win {

std::wstring widen(const std::string &utf8);
std::string narrow(const std::wstring &wide);

// The steady clock, in seconds.
double nowSeconds();
// This process's CPU time (kernel + user), in seconds.
double processCpuSeconds();

// Does the token belong to the interactive desktop (INTERACTIVE) or to Administrators? GenieX can open the NPU only
// then (S3: it reads the Service Control Manager, which only those groups may read).
bool hasInteractiveOrAdminToken();

bool isAbsolute(const std::wstring &path);
bool exists(const std::wstring &path);
// A link, junction or other reparse point (or a path that can't be read).
bool isReparsePoint(const std::wstring &path);

// Loads `path` (absolute, not a link) with the restricted search flags: the DLL's own folder and System32, nothing
// else (never the current folder or PATH). nullptr and *error on failure.
HMODULE loadLibrary(const std::wstring &path, std::string *error);

// Makes the runtime's folders the only extra places a DLL that a vendor library loads by name is looked for.
void allowDllFolder(const std::wstring &folder);

// Reads a whole file of at most `maxBytes`.
bool readFile(const std::wstring &path, std::vector<std::uint8_t> *out, std::size_t maxBytes, std::string *error);

// The text to the real stdout in a single write, so what this program writes is never cut by another thread's. The caller frames a
// protocol line with frameLine() (protocol.h): a newline before it as well as after.
void writeStdout(const std::string &line);

} // namespace sb::npu::worker::win
