// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The runtime installer (Phase 4d §4.3, §14): downloads a vendor's pinned archives, checks each
// one's SHA-256 before it is opened, unpacks only the files on the pin's list into a fresh staging
// folder with the system's own tar, checks every unpacked file again, and swaps the finished
// folder in with one rename. Everything lands under the runtimes folder: on Windows
// %ProgramData%\Syntheon\runtimes, which only Administrators and SYSTEM can write (runtime_security.h); nothing else
// is written, and no runtime folder is ever put on PATH. Syntheon itself runs elevated on Windows, so no step here
// asks for a prompt of its own.
//
// The one step that installs something system-wide is Microsoft's Visual C++ runtime on Windows, when it is missing:
// pinned by SHA-256 and signature, run from a fresh empty folder, with the file held open (write sharing denied)
// from its check to its launch. It runs silently, with the "runas" verb that an already elevated process doesn't see
// as a prompt.
//
// Everything that touches the system (tar, the VC++ check and launch) is behind two small
// interfaces, so the tests run local archives and never run a real command or installer.

#include "tests/npu/runtime/runtime_pins.h"
#include "tests/npu/runtime/runtime_security.h"

#include <QString>
#include <QStringList>
#include <QUrl>

#include <functional>
#include <memory>

namespace sb::npu {

using CancelFn = std::function<bool()>;

// tar, behind an interface. The real one runs the system's own tar by absolute path.
class Archiver
{
public:
    virtual ~Archiver() = default;
    // The names of every member (reads the whole archive: a truncated or damaged one fails here).
    virtual bool list(const QString &archive, const QString &format, QStringList *names, QString *error, const CancelFn &cancelled) = 0;
    // Unpacks exactly `members` into `into` (which exists and is empty). Never absolute paths, never -P.
    virtual bool extract(const QString &archive, const QString &format, const QString &into, const QStringList &members, QString *error,
                         const CancelFn &cancelled) = 0;
};
// The system tar: %SystemRoot%\System32\tar.exe on Windows, /usr/bin/tar elsewhere. nullptr if there is none.
std::unique_ptr<Archiver> makeSystemArchiver();

// A file held open with write sharing denied, so it can't change between its check and its launch.
class HeldFile
{
public:
    virtual ~HeldFile() = default;
    virtual QByteArray sha256Hex(const CancelFn &cancelled) = 0;
};

// The Visual C++ runtime step's system side (Windows). Faked in tests.
class VcHost
{
public:
    virtual ~VcHost() = default;
    // Are the runtime's DLLs there? (Loaded as data files from System32, nothing run.)
    virtual bool present(const QString &arch) = 0;
    virtual std::unique_ptr<HeldFile> hold(const QString &path, QString *error) = 0;
    // WinVerifyTrust on the held file, and its signer must be `signer`.
    virtual bool verifySignature(HeldFile &file, const QString &path, const QString &signer, QString *error) = 0;
    // ShellExecuteEx "runas" with exactly these arguments; waits. *exitCode is the installer's.
    virtual bool launchElevated(const QString &path, const QStringList &arguments, const CancelFn &cancelled, int *exitCode, QString *error) = 0;
};
// The real one on Windows; on other systems the runtime is "present" (nothing to install).
std::unique_ptr<VcHost> makeSystemVcHost();
// One shared instance of the real one (stateless); the check of an installed runtime uses it.
VcHost *systemVcHost();
// Tests: this host answers "is the Visual C++ runtime there?" for the checks below even when a `root` is given.
void setVcHostForTest(VcHost *host);

// The fixed arguments of the Visual C++ installer.
QStringList vcRedistArguments();

enum class InstallError {
    None,
    Cancelled,
    Download,      // the fetcher's reasons (§3.4): the message says which
    ArchiveSha,    // an archive isn't the pinned one
    Unpack,        // tar failed, or the archive is cut short or has no such member
    Unsafe,        // a link, or something that isn't on the list, in the staging folder
    FileCheck,     // a file's size or SHA-256 isn't the pinned one
    Local,         // the folder can't be made, no space
    VcRefused,     // the administrator prompt was refused
    VcFailed,      // the Visual C++ installer or its check failed
};

struct InstallProgress {
    QString step;          // "download" | "verify" | "unpack" | "check" | "swap" | "vcruntime"
    qint64 done = 0;       // bytes, for "download"
    qint64 total = 0;
    QString what;          // the archive's name, for "download"
};

struct InstallResult {
    bool ok = false;
    InstallError kind = InstallError::None;
    QString message;       // for the person: what went wrong and what to do
    QString detail;        // for the log
    QString folder;        // the install folder (set when the files are in, even if the VC++ step failed)
    bool filesInstalled = false;
    bool rebootNeeded = false;
};

struct InstallOptions {
    QString root;                        // the runtimes' parent (tests); "" = the real data location
    Archiver *archiver = nullptr;        // required
    VcHost *vcHost = nullptr;            // Windows only
    // Where an archive comes from; null = its pinned URL. Tests point it at local files.
    std::function<QUrl(const RuntimeArchive &)> urlFor;
    // The https origin named in messages for an archive; null = from its URL.
    std::function<QString(const RuntimeArchive &)> sourceFor;
    std::function<qint64(const QString &)> freeSpace;   // tests
    const VcRedistPin *vcPin = nullptr;                  // tests: instead of the pinned redistributable
    // Who may write the runtimes' folders (Windows: Administrators and SYSTEM only, checked on creation and on every
    // load). null with no `root` = the system's; with a `root` (tests) = no check unless one is given.
    SecurityHost *security = nullptr;
    int progressIntervalMs = 1000;
};

class RuntimeInstaller
{
public:
    RuntimeInstaller(const RuntimePin &pin, InstallOptions options);
    InstallResult install(const CancelFn &cancelled = {}, const std::function<void(const InstallProgress &)> &progress = {});
    // Only the Visual C++ step, for the runtime that is already installed: what "Try again" does after the
    // Visual C++ step failed or was refused (Phase 4d §4.6). Nothing is downloaded again except Microsoft's installer.
    InstallResult installVcRuntime(const CancelFn &cancelled = {}, const std::function<void(const InstallProgress &)> &progress = {});

private:
    InstallResult run(const CancelFn &cancelled, const std::function<void(const InstallProgress &)> &progress);
    InstallResult vcStep(const CancelFn &cancelled, const std::function<void(const InstallProgress &)> &progress, InstallResult done);

    RuntimePin m_pin;
    InstallOptions m_o;
};

// --- Finding and checking an installed runtime (§4.4) -----------------------------------------------

enum class RuntimeState {
    NotInstalled,   // no folder: look for a runtime installed the old way
    Ready,
    Damaged,        // a file is missing, the wrong size (or SHA-256), or not a plain file
    UnsafeFolder,   // Windows: a folder's owner or permissions let accounts that aren't administrators change it
    VcMissing,      // Windows: the files are fine but Microsoft's Visual C++ runtime isn't there (a refused or failed VC++ step)
};

struct RuntimeCheck {
    RuntimeState state = RuntimeState::NotInstalled;
    QString folder;        // the install folder
    QString engineDir;     // where the engine loads its libraries from (folder + the pin's engineDir)
    QString problem;       // the first thing wrong (for the log)
    QString problemFolder; // UnsafeFolder: the folder whose owner or permissions are wrong
};

// Windows: the folders' owner and ACL are read and checked on every call (a wrong one is "Damaged"): with no
// `root` the system's check is used; a `root` (tests) checks only if `security` is given. A wrong one is
// UnsafeFolder (not Damaged: reinstalling into the same folder would be refused again).
// With `hashFiles` false only the files' presence and sizes are looked at (cheap: for detection and the
// Test page). True also re-hashes every file (before a load: the engine must never load a file that
// isn't the pinned one) and, for the links, that each still points where it should.
RuntimeCheck checkInstalledRuntime(const RuntimePin &pin, const QString &root, bool hashFiles, const CancelFn &cancelled = {},
                                   SecurityHost *security = nullptr, VcHost *vc = nullptr);

// Windows: with the files right, a missing Visual C++ runtime is VcMissing (checked with `vc`, else the system's when
// there is no `root`): the fix is that one step, not another download of the runtime.

// Removes what an install or the VC++ step leaves when it is cut short (.staging-*, .vc-*, *.old, in the runtimes
// folder). Run at app start; a download kept for "Try again" (.dl) stays.
void cleanStaleRuntimeFolders(const QString &root = {});

// Removes the install folder (never following a link).
bool removeInstalledRuntime(const RuntimePin &pin, const QString &root = {});

} // namespace sb::npu
