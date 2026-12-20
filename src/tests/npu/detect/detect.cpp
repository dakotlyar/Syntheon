// SPDX-License-Identifier: GPL-3.0-or-later
// The vendor selection + N/A-reasons taxonomy (Phase 4c design §3): reads the
// snapshot's `npus[]`, picks the primary vendor in Intel → AMD → Qualcomm
// order (N3), applies the platform gate (Qualcomm is Windows-on-ARM only, N4),
// then hands off to the per-OS runtime probe (detect_win.cpp / detect_linux.cpp).
#include "tests/npu/detect/detect.h"
#include "tests/npu/engine/engine.h"
#include "tests/npu/runtime/runtime_installer.h"

#include <QDir>

#include <algorithm>
#include <QJsonArray>
#include <QJsonObject>

namespace sb::npu {

namespace {

QString keyNoNpu() { return QStringLiteral("no_npu"); }
QString keyDriverMissing() { return QStringLiteral("driver_missing"); }
QString keyRuntimeMissing() { return QStringLiteral("runtime_missing"); }
QString keyModelMissing() { return QStringLiteral("model_missing"); }
QString keyUnsupported() { return QStringLiteral("unsupported_vendor"); }
QString keyLoadFailed() { return QStringLiteral("runtime_load_failed"); }
QString keyNoAccess() { return QStringLiteral("no_device_access"); }
QString keyUnsupportedChip() { return QStringLiteral("unsupported_chip"); }
QString keyDriverTooOld() { return QStringLiteral("driver_too_old"); }
QString keyMemlock() { return QStringLiteral("memlock_too_low"); }
QString keySystemLibrary() { return QStringLiteral("system_library_missing"); }
QString keyUnsafeFolder() { return QStringLiteral("runtime_unsafe_folder"); }
QString keyVcMissing() { return QStringLiteral("runtime_vc_missing"); }
QString keyDamaged() { return QStringLiteral("runtime_damaged"); }

// The user strings (§3.3), exactly. %1 = vendor, %2 = platform, %3 = error.
QString templateFor(NaReason r)
{
    switch (r) {
    case NaReason::NoNpu:
        return QStringLiteral("No supported NPU found on this machine");
    case NaReason::DriverMissing:
        return QStringLiteral("an %1 NPU is present but its driver isn't installed");
    case NaReason::RuntimeMissing:
        return QStringLiteral("the %1 runtime isn't installed");
    case NaReason::ModelMissing:
        return QStringLiteral("the %1 model pack isn't downloaded (offline or blocked)");
    case NaReason::UnsupportedVendor:
        return QStringLiteral("%1 isn't supported on %2");
    case NaReason::RuntimeLoadFailed:
        return QStringLiteral("the %1 runtime failed to load: %3");
    case NaReason::RuntimeDamaged:
        return QStringLiteral("some of the %1 runtime's files are missing or changed. Reinstall it.");
    case NaReason::RuntimeVcMissing:
        return QStringLiteral("the %1 runtime needs Microsoft's Visual C++ runtime, which isn't installed. Use Download and install.");
    case NaReason::RuntimeUnsafeFolder:
        // %3 is the folder. The app doesn't remove it for you: it isn't the folder Syntheon made, so what is in it is not Syntheon's to delete.
        return QStringLiteral("the folder %3 can be changed by accounts that aren't administrators, so Syntheon won't load the %1 runtime from it. "
                              "Delete that folder as an administrator (in File Explorer), then use Download and install.");
    case NaReason::NoDeviceAccess:
        return QStringLiteral("Your account can't use the %1 NPU yet. Add it to the render group, then sign out and back in.");
    case NaReason::MemlockTooLow:
        // %3 is what this account may lock now.
        return QStringLiteral("This account may only lock %3 of memory, and the %1 NPU test needs 1 GB. Allow more, then sign out and back in.");
    case NaReason::SystemLibraryMissing:
        // %3 names what isn't there.
        return QStringLiteral("The %1 NPU test needs %3 on this PC, which isn't there.");
    case NaReason::UnsupportedChip:
        return QStringLiteral("This %1 NPU isn't supported yet");
    case NaReason::DriverTooOld:
        // %2 is the minimum as the vendor writes it, %3 as Windows shows it.
        return QStringLiteral("Update the %1 NPU driver to %2 (Windows shows it as %3) or newer, from %1 or your PC maker");
    case NaReason::None:
        break;
    }
    return {};
}

bool qualcommSupported()
{
#if defined(Q_OS_WIN) && (defined(Q_PROCESSOR_ARM_64) || defined(_M_ARM64))
    return true;   // QNN/QAIRT runs on Windows on Snapdragon (ARM64) only (N4)
#else
    return false;
#endif
}

// Intel runs on both Windows and Linux (D1b): the same OpenVINO engine compiles
// for .dll (Windows) and .so (Linux). Intel-on-Linux is BUILD-ONLY and
// unvalidated — the only Intel validation machine is Windows (N4),
// so the Linux branch compiles and is fixture-tested but has never run a real
// NPU. Qualcomm stays Windows-on-ARM only; AMD runs on both (D1).
bool intelSupported()
{
#if defined(Q_OS_WIN) || defined(Q_OS_LINUX)
    return true;
#else
    return false;
#endif
}

// The vendor a snapshot NPU entry is, per §3.2. Each branch matches by
// vendor string, driver string and/or name, because the real collectors leave
// different fields set per OS and silicon: a Windows ComputeAccelerator entry
// carries a pciVendorName() vendor ("AMD", "Intel"), an SPDRP_MFG manufacturer
// ("Advanced Micro Devices, Inc.", "Qualcomm Technologies, Inc."), an inf
// service name ("IpuMcdmDriver", "intel_vpu", "qcnspmcdm") and a friendly name,
// while Linux sysfs only sets the driver ("amdxdna"). A vendor-only match with
// an empty name/driver is still a real Windows entry (e.g. driverless
// PCI\VEN_1022), not Null. Anything else → Null.
NpuVendor vendorOf(const QJsonObject &npu)
{
    const QString vendor = npu.value(QStringLiteral("vendor")).toString();
    const QString driver = npu.value(QStringLiteral("driver")).toString();
    const QString name = npu.value(QStringLiteral("name")).toString();
    if (vendor.startsWith(QLatin1StringView("Intel"), Qt::CaseInsensitive)
        || driver == QLatin1StringView("intel_vpu")
        || name.contains(QLatin1StringView("Intel"), Qt::CaseInsensitive))
        return NpuVendor::Intel;
    if (vendor == QLatin1StringView("AMD")
        || vendor.contains(QLatin1StringView("Advanced Micro Devices"), Qt::CaseInsensitive)
        || driver == QLatin1StringView("amdxdna")
        || driver.compare(QLatin1StringView("IpuMcdmDriver"), Qt::CaseInsensitive) == 0
        || name.contains(QLatin1StringView("AMD XDNA"), Qt::CaseInsensitive))
        return NpuVendor::Amd;
    if (name.contains(QLatin1StringView("Qualcomm"), Qt::CaseInsensitive)
        || driver == QLatin1StringView("qcnspmcdm")
        || vendor.contains(QLatin1StringView("Qualcomm"), Qt::CaseInsensitive))
        return NpuVendor::Qualcomm;
    return NpuVendor::Null;
}

// The first NPU of the given vendor, or {} (Intel → AMD → Qualcomm order, N3).
QJsonObject firstOf(const QJsonArray &npus, NpuVendor vendor)
{
    for (const QJsonValue &v : npus) {
        const QJsonObject o = v.toObject();
        if (vendorOf(o) == vendor)
            return o;
    }
    return {};
}

} // namespace

QString reasonKey(NaReason r)
{
    switch (r) {
    case NaReason::NoNpu:
        return keyNoNpu();
    case NaReason::DriverMissing:
        return keyDriverMissing();
    case NaReason::RuntimeMissing:
        return keyRuntimeMissing();
    case NaReason::ModelMissing:
        return keyModelMissing();
    case NaReason::UnsupportedVendor:
        return keyUnsupported();
    case NaReason::RuntimeLoadFailed:
        return keyLoadFailed();
    case NaReason::RuntimeDamaged:
        return keyDamaged();
    case NaReason::RuntimeUnsafeFolder:
        return keyUnsafeFolder();
    case NaReason::RuntimeVcMissing:
        return keyVcMissing();
    case NaReason::NoDeviceAccess:
        return keyNoAccess();
    case NaReason::MemlockTooLow:
        return keyMemlock();
    case NaReason::SystemLibraryMissing:
        return keySystemLibrary();
    case NaReason::UnsupportedChip:
        return keyUnsupportedChip();
    case NaReason::DriverTooOld:
        return keyDriverTooOld();
    case NaReason::None:
        break;
    }
    return {};
}

QString reasonString(NaReason r, const QStringList &args)
{
    QString s = templateFor(r);
    if (s.isEmpty())
        return {};
    // RuntimeLoadFailed's error lands in the %3 slot, but the common call is
    // {vendor, error} (2-arg) rather than {vendor, platform, error} (3-arg).
    const auto value = [&](int slot) {
        if (r == NaReason::RuntimeLoadFailed && slot == 3)
            return args.size() >= 3 ? args.value(2) : args.value(1);
        return args.value(slot - 1);
    };
    // Substitute through one-use sentinels so an argument's own "%1"/"%2"/"%3"
    // text is never rewritten by a later .replace() (and a 2-arg LoadFailed
    // still yields the error, not an empty tail).
    const QStringList sent{QStringLiteral("\x01"), QStringLiteral("\x02"), QStringLiteral("\x03")};
    for (int i = 1; i <= 3; ++i)
        s.replace(QStringLiteral("%") + QString::number(i), sent.at(i - 1));
    for (int i = 1; i <= 3; ++i)
        s.replace(sent.at(i - 1), value(i));
    return s;
}

bool engineNotYetSupported(NpuVendor vendor)
{
#if defined(SYNTHEON_NPU_AMD_AVAILABLE)
    Q_UNUSED(vendor);
    return false;   // Intel's engine is 4c's, Qualcomm's is 4d's, AMD's (Windows and Linux x64) is 4e's
#else
    return vendor == NpuVendor::Amd;   // no AMD NPU engine for this OS and CPU
#endif
}

namespace {
// What the AMD runtime was tested with (spike S-A4): the driver Windows reports as 32.0.20102.4480.
constexpr int kAmdMinDriver[4] = {32, 0, 20102, 4480};
} // namespace

bool parseFourPartVersion(const QString &text, int out[4])
{
    const QStringList parts = text.trimmed().split(QLatin1Char('.'));
    if (parts.size() != 4)
        return false;
    for (int i = 0; i < 4; ++i) {
        bool ok = false;
        const int v = parts.at(i).toInt(&ok);
        if (!ok || v < 0 || parts.at(i).size() > 9)
            return false;
        out[i] = v;
    }
    return true;
}

QString amdMinimumDriverAmdForm() { return QStringLiteral("32.0.201.448"); }
QString amdMinimumDriverWindowsForm() { return QStringLiteral("32.0.20102.4480"); }

NaReason amdChipReason(const QString &pciId, const QString &driverVersion)
{
    const QStringList ids = pciId.toLower().split(QLatin1Char(':'));
    if (ids.size() == 2 && ids.at(0) == QLatin1String("1022")) {
        const QString device = ids.at(1);
        if (!device.isEmpty() && device != QLatin1String("0000") && device != QLatin1String("17f0"))
            return NaReason::UnsupportedChip;
    }
    int v[4];
    if (parseFourPartVersion(driverVersion, v)) {
        for (int i = 0; i < 4; ++i) {
            if (v[i] != kAmdMinDriver[i])
                return v[i] < kAmdMinDriver[i] ? NaReason::DriverTooOld : NaReason::None;
        }
    }
    return NaReason::None;
}

namespace {
qint64 g_testMemlock = -2;
QString g_testGlibc;
bool g_testGlibcSet = false;
} // namespace

void setHostProbeForTest(qint64 memlockBytes, const QString &glibc)
{
    g_testMemlock = memlockBytes;
    g_testGlibcSet = !glibc.isNull();
    g_testGlibc = glibc;
}

qint64 memlockLimitBytes() { return g_testMemlock != -2 ? g_testMemlock : realMemlockLimitBytes(); }
QString glibcVersionText() { return g_testGlibcSet ? g_testGlibc : realGlibcVersionText(); }

bool versionAtLeast(const QString &have, const QString &need)
{
    const QStringList a = have.split(QLatin1Char('.')), b = need.split(QLatin1Char('.'));
    for (int i = 0; i < std::max(a.size(), b.size()); ++i) {
        bool okA = true, okB = true;
        const int x = i < a.size() ? a.at(i).toInt(&okA) : 0, y = i < b.size() ? b.at(i).toInt(&okB) : 0;
        if (!okA || !okB)
            return false;
        if (x != y)
            return x > y;
    }
    return true;
}

QString memlockText(qint64 bytes)
{
    if (bytes < 0)
        return QStringLiteral("unlimited");
    if (bytes >= (qint64(1) << 30) && bytes % (qint64(1) << 30) == 0)
        return QStringLiteral("%1 GB").arg(bytes >> 30);
    return QStringLiteral("%1 MB").arg(std::max<qint64>(1, bytes >> 20));
}

QString memlockCommand(const QString &userName)
{
    // limits.d entries are "<domain> <type> <item> <value>"; a hard and a soft limit, in KB, for this account. Takes effect at the next sign-in.
    return QStringLiteral("echo \"%1 - memlock %2\" | sudo tee /etc/security/limits.d/90-syntheon-npu.conf").arg(userName).arg(kAmdMemlockWantedKb);
}

QString npuPciId(const SystemSnapshot &snapshot, NpuVendor vendor)
{
    return firstOf(snapshot.data.value(QStringLiteral("npus")).toArray(), vendor).value(QStringLiteral("pci_id")).toString();
}

QString npuDriverVersion(const SystemSnapshot &snapshot, NpuVendor vendor)
{
    return firstOf(snapshot.data.value(QStringLiteral("npus")).toArray(), vendor).value(QStringLiteral("driver_version")).toString();
}

QString engineNotYetSupportedText(NpuVendor vendor)
{
    return QStringLiteral("%1 NPUs aren't supported yet: the inference engine for this NPU vendor isn't built")
        .arg(vendorName(vendor));
}

NpuDetect detect(const SystemSnapshot &snapshot)
{
    return detect(snapshot, QString());
}

NpuDetect detect(const SystemSnapshot &snapshot, const QString &root)
{
    const QJsonArray npus = snapshot.data.value(QStringLiteral("npus")).toArray();

    // The primary vendor, in Intel → AMD → Qualcomm order (N3: first hit wins).
    NpuVendor vendor = NpuVendor::Null;
    QJsonObject npu;
    for (NpuVendor v : {NpuVendor::Intel, NpuVendor::Amd, NpuVendor::Qualcomm}) {
        npu = firstOf(npus, v);
        if (!npu.isEmpty()) {
            vendor = v;
            break;
        }
    }
    if (vendor == NpuVendor::Null)
        return {NpuVendor::Null, {}, {}, {}, {}, NaReason::NoNpu};

    NpuDetect out;
    out.vendor = vendor;
    out.deviceName = npu.value(QStringLiteral("name")).toString();
    out.driver = npu.value(QStringLiteral("driver")).toString();

    // Qualcomm only runs on Windows-on-ARM (N4): unsupported everywhere else.
    if (vendor == NpuVendor::Qualcomm && !qualcommSupported()) {
        out.reason = NaReason::UnsupportedVendor;
        return out;
    }

    // Intel runs on Windows and Linux (D1b: AMD XDNA is no longer the sole Linux
    // path, but Intel-on-Linux is build-only/unvalidated). Gate before the driver
    // check so an unsupported OS never reports DriverMissing.
    if (vendor == NpuVendor::Intel && !intelSupported()) {
        out.reason = NaReason::UnsupportedVendor;
        return out;
    }

    // A recognised vendor with no bound driver (a Windows ComputeAccelerator
    // entry with a problem, §3.2).
    if (out.driver.isEmpty()) {
        out.reason = NaReason::DriverMissing;
        return out;
    }

    // AMD: the chip generation and the driver's version come before anything is looked for (Phase 4e §2).
    if (vendor == NpuVendor::Amd) {
        // The driver's version is compared in Windows' own four-part form; Linux's amdxdna has its own numbering, which isn't judged.
#if defined(Q_OS_WIN)
        const QString driverVersion = npu.value(QStringLiteral("driver_version")).toString();
#else
        const QString driverVersion;
#endif
        const NaReason chip = amdChipReason(npu.value(QStringLiteral("pci_id")).toString(), driverVersion);
        if (chip != NaReason::None) {
            out.reason = chip;
            return out;
        }
    }

    // What the OS itself needs (Linux: Intel's user-space driver and the device's permissions) comes before any runtime.
    QString hostDetail;
    if (const NaReason host = probeHost(vendor, root, &hostDetail); host != NaReason::None) {
        out.reason = host;
        out.problemPath = hostDetail;   // the words for the reason's %3
        return out;
    }

    // Syntheon's own pinned copy of the runtime comes first (Phase 4d §4.4). Here only its files' presence and
    // sizes are looked at (this runs for every probe); the SHA-256 of each file is checked right before a load.
    // Anything installed the old way (Program Files, pip, /opt/intel) is what is looked for when there is none.
    if (const RuntimePin *pin = currentRuntimePin(vendor)) {
        const RuntimeCheck c = checkInstalledRuntime(*pin, root, false);
        if (c.state == RuntimeState::Ready) {
            out.runtimePath = c.engineDir;
            out.pinnedRuntime = true;
            out.reason = NaReason::None;
            return out;
        }
        if (c.state == RuntimeState::VcMissing) {
            out.reason = NaReason::RuntimeVcMissing;
            return out;
        }
        if (c.state == RuntimeState::UnsafeFolder) {
            out.reason = NaReason::RuntimeUnsafeFolder;
            out.problemPath = QDir::toNativeSeparators(c.problemFolder);
            return out;
        }
        if (c.state == RuntimeState::Damaged) {
            out.reason = NaReason::RuntimeDamaged;
            return out;
        }
    }
    return probeRuntime(snapshot, vendor, npu, root);
}

} // namespace sb::npu
