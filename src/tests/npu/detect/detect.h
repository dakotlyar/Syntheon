// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The NPU test's vendor + runtime detection (Phase 4c design §3, §3.3 D7).
// The hardware is already in the snapshot's `npus[]` (sysinfo, N1); here the
// test re-checks the *runtime* — whether the vendor's runtime is installed and
// loadable — and maps the outcome onto the stable N/A-reasons taxonomy below.
// QtCore-only and pure over strings/paths where possible (the registry / env /
// file-existence probes are the only OS calls), so it is unit-testable with
// fixture snapshots and a synthetic `root` (the sysinfo `root` pattern).

#include "core/result.h"
#include "tests/npu/ids.h"

#include <QString>
#include <QStringList>

namespace sb::npu {

// The N/A-reasons taxonomy (§3.3, D7): a canonical reason → key → user string.
// `None` is the internal "available / no problem" sentinel — it is never
// stored or shown and has an empty key.
enum class NaReason {
    None,
    NoNpu,             // "no supported NPU found on this machine"
    DriverMissing,     // "… NPU is present but its driver isn't installed"
    RuntimeMissing,    // "the … runtime isn't installed"
    ModelMissing,      // "the … model pack isn't downloaded (offline or blocked)"
    UnsupportedVendor, // "… isn't supported on …"
    RuntimeLoadFailed, // "the … runtime failed to load: …"
    RuntimeDamaged,    // "some of the … runtime's files are missing or changed" (Syntheon's own copy; Phase 4d §4.4)
    RuntimeUnsafeFolder, // Windows: a runtime folder's owner or permissions let others change it, so it isn't loaded from (Phase 4d §4.2)
    RuntimeVcMissing,  // Windows: Syntheon's runtime files are fine but Microsoft's Visual C++ runtime isn't installed (a refused or failed step)
    NoDeviceAccess,    // Linux: the NPU's device file can't be opened by this account (the render group; §4.5)
    UnsupportedChip,   // AMD: an NPU generation Syntheon has no tested path for (Phoenix, Hawk Point); Phase 4e
    DriverTooOld,      // AMD: the NPU driver is older than the one the runtime was tested with (Phase 4e §2)
    MemlockTooLow,     // Linux AMD: the account may lock less memory than the NPU needs (the one root command raises it; Phase 4e Linux)
    SystemLibraryMissing, // Linux AMD: a system library or glibc version the runtime needs isn't there (named in the detail)
};
QString reasonKey(NaReason);
// The user string, with %1/%2/%3 substituted from `args` (vendor name, platform,
// error detail). NoNpu needs no args; DriverMissing/ModelMissing/RuntimeMissing
// take %1 (vendor); UnsupportedVendor takes %1 (vendor) + %2 (platform);
// RuntimeLoadFailed takes %1 (vendor) + %3 (error).
QString reasonString(NaReason, const QStringList &args = {});

// AMD's engine is Windows-only (Phase 4e): on Linux the test stays N/A for it before any model download (the Linux
// path is a later part of 4e). Intel's and Qualcomm's engines are built. Not a taxonomy reason: a plain user string.
bool engineNotYetSupported(NpuVendor vendor);
QString engineNotYetSupportedText(NpuVendor vendor);

// AMD's NPU generation and driver (Phase 4e §2). `pciId` is the snapshot's "vendor:device" in lower-case hex ("1022:17f0").
// 17F0 (XDNA 2: Strix, Krackan, Strix Halo) is supported; any other AMD device id (1502: Phoenix and Hawk Point) isn't yet; an id
// that isn't known (empty or all zeros) isn't judged. The driver is compared in Windows' own four-part form only, as four
// integers against the tested minimum 32.0.20102.4480; AMD writes the same driver as 32.0.201.448, and that mapping isn't safe to
// compute, so AMD's form is never parsed. A version that doesn't parse as four parts isn't judged (the known-answer check is
// the backstop). NaReason::None when both are fine.
NaReason amdChipReason(const QString &pciId, const QString &driverVersion);
// "32.0.20102.4480" -> {32, 0, 20102, 4480}; false for anything that isn't exactly four integers.
bool parseFourPartVersion(const QString &text, int out[4]);
// The two spellings of the minimum, for the message: AMD's page form and Windows' form.
QString amdMinimumDriverAmdForm();
QString amdMinimumDriverWindowsForm();

struct NpuDetect {
    NpuVendor vendor = NpuVendor::Null;   // the primary vendor (§3.2, Intel → AMD → Qualcomm)
    QString deviceName;                   // from the snapshot ("AMD XDNA NPU")
    QString driver;                       // "amdxdna" / "intel_vpu" / …
    QString runtimePath;                  // where the runtime was found ("" if missing)
    QString runtimeVersion = QString();   // resolved from the runtime, "" if unknown
    NaReason reason = NaReason::None;     // None = present and runnable
    QString problemPath;                  // RuntimeUnsafeFolder: the folder, as Windows shows it
    bool pinnedRuntime = false;           // runtimePath is Syntheon's own pinned copy (Phase 4d §4.4), not another install
};

// Detect the primary NPU and probe its runtime against the real filesystem.
NpuDetect detect(const SystemSnapshot &snapshot);

// The test seam: as detect(), but the runtime probe resolves under `root`
// ("" = the real filesystem; tst_npu_detect points it at a QTemporaryDir).
NpuDetect detect(const SystemSnapshot &snapshot, const QString &root);

// Internal (one compiled per OS, detect_win.cpp / detect_linux.cpp): fills
// runtimePath/runtimeVersion and sets `reason` (None when the runtime is ready).
// Windows only (compiled everywhere, so it is tested everywhere): the OpenVINO install under %ProgramFiles% that the
// elevated app may load from. Not the user's own folders (pip, INTEL_OPENVINO_DIR): unelevated programs can write
// those. A candidate is accepted only if every folder from %ProgramFiles% (not itself) down to it passes the
// permission check with `security` (TrustedInstaller trusted for this check only); null `security` (tests with no
// fake) skips the check. `refused` gets one line for each candidate that was found but refused.
class SecurityHost;
bool findOpenVinoWindows(const QString &root, SecurityHost *security, QString *dir, QStringList *refused);

// What the OS needs before a runtime can matter (Phase 4d §4.5, Linux only; None elsewhere): Intel's user-space
// driver (Level Zero and the NPU's driver library) and access to /dev/accel. `root` is the test seam.
// `detail` (if given) gets the words a reason needs for its %3: what is missing, or how much memory the account may lock.
NaReason probeHost(NpuVendor vendor, const QString &root, QString *detail = nullptr);

// Linux AMD (Phase 4e): the NPU maps 64 MB buffers into locked memory and the LLM needs 768 MB (it hangs without a message below that),
// so the account's RLIMIT_MEMLOCK must be at least this; the guided step asks for 1 GiB. `kAmdMemlockWantedKb` is that value as
// limits.d writes it.
inline constexpr qint64 kAmdMemlockNeededBytes = qint64(768) << 20;
inline constexpr qint64 kAmdMemlockWantedKb = 1048576;
// The soft limit of this process in bytes (-1 = unlimited); non-Linux: -1.
qint64 memlockLimitBytes();
// "8 MB", "1 GB"
QString memlockText(qint64 bytes);
// The root command that lets this account lock 1 GiB, for the guided step: a file in /etc/security/limits.d for the account's name.
QString memlockCommand(const QString &userName);
// glibc's version ("2.39") and a comparison; Linux AMD's libraries need 2.39 or newer. Non-Linux: "".
QString glibcVersionText();
bool versionAtLeast(const QString &have, const QString &need);
// The real readings, one per OS file (Windows: -1 and ""): detect.cpp's memlockLimitBytes() and glibcVersionText() call them unless a test
// replaced them.
qint64 realMemlockLimitBytes();
QString realGlibcVersionText();
// Tests: replace what the Linux host probe reads (memlock bytes, -2 = the real one; glibc text, null = the real one).
void setHostProbeForTest(qint64 memlockBytes, const QString &glibc);

NpuDetect probeRuntime(const SystemSnapshot &snapshot, NpuVendor vendor, const QJsonObject &npu, const QString &root);

// The first NPU of `vendor` in the snapshot: its `driver_version` ("" if none or unknown). The Qualcomm compile cache's key
// includes it, so a driver update gets a fresh cache (§5.2).
QString npuDriverVersion(const SystemSnapshot &snapshot, NpuVendor vendor);
// The same NPU's "vendor:device" PCI id as the snapshot has it ("" if none).
QString npuPciId(const SystemSnapshot &snapshot, NpuVendor vendor);

} // namespace sb::npu
