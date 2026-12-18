// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The pinned vendor runtimes (Phase 4d §4.1): for each vendor, OS and CPU, the archives to
// download from the vendor's own release page and the exact files to keep from them, each
// with its SHA-256. The table is generated from the real archives (tools/npu-runtime) and
// never rehosted. Nothing here touches the disk or the network.

#include "tests/npu/ids.h"

#include <QString>
#include <QVector>

namespace sb::npu {

struct RuntimeArchive {
    QString name;     // the file name it is saved under
    QString url;      // https, on the vendor's own site
    QString format;   // "zip" | "tgz"
    QString sha256;
    qint64 size = 0;
};

struct RuntimeFile {
    int archive = 0;          // index into RuntimePin::archives
    QString archivePath;      // the member's name inside that archive
    QString installPath;      // where it goes under the install folder ("runtime/bin/intel64/Release/openvino.dll")
    QString sha256;
    qint64 size = 0;
};

// A symbolic link the app makes itself, after the files are checked (a .so name that points at
// the versioned file beside it). An archive's own links are never unpacked.
struct RuntimeLink {
    QString installPath;      // "runtime/lib/intel64/libopenvino.so"
    QString target;           // a plain file name in the same folder
};

struct RuntimePin {
    NpuVendor vendor = NpuVendor::Null;
    QString os;               // "windows" | "linux"
    QString arch;             // "x86_64" | "arm64"
    QString distro;           // Linux: "ubuntu22" ... ; "" on Windows
    QString id;               // "openvino-genai"
    QString version;          // "2026.4.1"
    QString engineDir;        // where the engine's libraries are, under the install folder
    QVector<RuntimeArchive> archives;
    QVector<RuntimeFile> files;
    QVector<RuntimeLink> links;

    qint64 downloadBytes() const;
    qint64 installedBytes() const;
    // "<id>-<version>": the install folder's name and the download folder's.
    QString folderName() const { return id + QLatin1Char('-') + version; }
};

// The pin for a vendor on this OS and CPU, or nullptr (an OS, CPU or vendor with no pinned runtime).
// `distro` matters on Linux only: an unknown one falls back to the oldest build (Ubuntu 22.04).
const RuntimePin *runtimePinFor(NpuVendor vendor, const QString &os, const QString &arch, const QString &distro = {});
// All of them (the shape test and the tools).
const QVector<RuntimePin> &allRuntimePins();
// Tests: replace the table (nullptr = the real one again).
void setRuntimePinsForTest(const QVector<RuntimePin> *pins);
// The pin for the PC this runs on.
const RuntimePin *currentRuntimePin(NpuVendor vendor);

// "ubuntu22", "ubuntu24", "rhel9" ... from the text of /etc/os-release ("" if it says nothing useful).
QString distroFromOsRelease(const QString &osReleaseText);

// Where runtimes are kept. Windows: %ProgramData%\Syntheon\runtimes, which only Administrators and SYSTEM can write
// (the app runs elevated, so what it loads must not be writable by programs that don't; see runtime_security.h).
// Elsewhere: <GenericDataLocation>/Syntheon/runtimes. Never the movable data folder: it is program code, and
// doesn't belong on a network or synced folder. `root` (tests) replaces the base on every OS.
QString runtimesRoot(const QString &root = {});
// The Qualcomm compile cache, per machine and admin-only (NOT the data folder's model cache, which NpuPackController
// and the run context call npuCacheRoot()): next to the runtimes (Windows: %ProgramData%\Syntheon\npu-cache), for the same reason.
QString machineNpuCacheRoot(const QString &root = {});
// <base>/Syntheon: the folder that is made first (with the protected ACL on Windows).
QString syntheonBase(const QString &root = {});
// <runtimesRoot>/<vendor id>/<id>-<version>
QString installFolder(const RuntimePin &pin, const QString &root = {});

// Is `path` a path the table may name? The same strict rule as the packs', per component.
bool isStrictRuntimePath(const QString &path);

// Microsoft's Visual C++ runtime (Windows): imported by the vendors' DLLs (§4.5). Pinned by version, SHA-256 and
// signature; run once with administrator rights, only if it is missing.
struct VcRedistPin {
    QString arch;        // "x86_64" | "arm64"
    QString name;        // "VC_redist.arm64.exe"
    QString url;
    QString version;     // "14.44.35211.0"
    QString sha256;
    qint64 size = 0;
    QString signer;      // the certificate's subject, as Windows shows it
};
const VcRedistPin *vcRedistPinFor(const QString &arch);

} // namespace sb::npu
