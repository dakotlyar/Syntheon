// SPDX-License-Identifier: GPL-3.0-or-later
// The NPU vendor + runtime detection (Phase 4c design §3, §14.1, §15): the
// snapshot's `npus[]` parsed against fixture snapshots, the primary-vendor
// selection (Intel → AMD → Qualcomm), the platform gate (Qualcomm is Windows-
// on-ARM only, N4), and the runtime probes run against a synthetic `root` so
// the present/absent outcomes don't depend on the dev machine's real packages.
// Intel runs on both Windows and Linux (D1b, build-only/unvalidated on Linux).
// The per-OS runtime probes are guarded so this test runs on whatever platform
// the build targets.
#include "tests/npu/detect/detect.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QTest>
#include <QTemporaryDir>

using namespace sb;
using namespace sb::npu;

namespace {

// A snapshot carrying the given NPU entries (empty -> no npus).
SystemSnapshot snapshotWith(QList<QJsonObject> npus)
{
    SystemSnapshot s;
    QJsonArray arr;
    for (const QJsonObject &n : npus)
        arr.append(n);
    s.data.insert(QStringLiteral("npus"), arr);
    return s;
}

// A generic NPU entry from a friendly name, manufacturer string and driver
// (empty fields are omitted, mirroring what a real collector reports).
QJsonObject npuEntry(const QString &name, const QString &vendor, const QString &driver)
{
    QJsonObject o;
    if (!name.isEmpty())
        o.insert(QStringLiteral("name"), name);
    if (!vendor.isEmpty())
        o.insert(QStringLiteral("vendor"), vendor);
    if (!driver.isEmpty())
        o.insert(QStringLiteral("driver"), driver);
    return o;
}

QJsonObject intel()
{
    return npuEntry(QStringLiteral("Intel NPU"), QStringLiteral("Intel"), QStringLiteral("intel_vpu"));
}

QJsonObject amd(const QString &driver = QStringLiteral("amdxdna"))
{
    return npuEntry(QStringLiteral("AMD XDNA NPU"), QStringLiteral("AMD"), driver);
}

QJsonObject qualcomm()
{
    return npuEntry(QStringLiteral("Qualcomm Hexagon NPU"), QStringLiteral("Qualcomm"), QStringLiteral("qnn"));
}

// Create the file at `path` (making parent dirs), used to lay out a synthetic
// runtime tree under a QTemporaryDir.
void touch(const QString &path)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (f.open(QIODevice::WriteOnly))
        f.close();
}

} // namespace

class TestNpuDetect : public QObject
{
    Q_OBJECT

private slots:
    void emptyIsNoNpu()
    {
        const NpuDetect d = detect(snapshotWith({}));
        QCOMPARE(d.vendor, NpuVendor::Null);
        QCOMPARE(d.reason, NaReason::NoNpu);
    }

    // A recognised vendor whose entry has no bound driver → DriverMissing (not
    // Null): the AMD name-only entry from §3.2.
    void amdNameOnlyIsDriverMissing()
    {
        const NpuDetect d = detect(snapshotWith({npuEntry(QStringLiteral("AMD XDNA NPU"), QString(), QString())}));
        QCOMPARE(d.vendor, NpuVendor::Amd);
        QCOMPARE(d.reason, NaReason::DriverMissing);
    }

    // Real snapshot strings (Windows SPDRP_MFG/friendly-name + PCI vendor, the
    // WoA ACPI device, and empty-field entries per §15) must still resolve to
    // the right vendor via vendor/driver/name, not the exact short vendor
    // string or a Linux-only driver (§3.2).
    void realSnapshotVendorMatching()
    {
        // Ryzen AI on Windows (the 12-core laptop): vendor "AMD" via pciVendorName(0x1022),
        // IpuMcdmDriver service, factory friendly-name (no "AMD XDNA" text).
        const NpuDetect laptop12c = detect(snapshotWith({npuEntry(
            QStringLiteral("NPU Compute Accelerator Device"),
            QStringLiteral("AMD"),
            QStringLiteral("IpuMcdmDriver"))}));
        QCOMPARE(laptop12c.vendor, NpuVendor::Amd);

        // Intel on Windows: real Intel AI Boost snapshot.
        const NpuDetect intel = detect(snapshotWith({npuEntry(
            QStringLiteral("Intel(R) AI Boost"),
            QStringLiteral("Intel"),
            QStringLiteral("npu"))}));
        QCOMPARE(intel.vendor, NpuVendor::Intel);

        // WoA Snapdragon X: manufacturer "Qualcomm Technologies,
        // Inc." with no PCI VEN_, name/driver carry the signal.
        const NpuDetect snapdragon = detect(snapshotWith({npuEntry(
            QStringLiteral("Snapdragon(R) X Elite - X1E78100 - Qualcomm(R) Hexagon(TM) NPU"),
            QStringLiteral("Qualcomm Technologies, Inc."),
            QStringLiteral("qcnspmcdm"))}));
        QCOMPARE(snapdragon.vendor, NpuVendor::Qualcomm);

        // Design §15: a Qualcomm entry with only the vendor string (empty name
        // and driver) must still match, not fall through to Null.
        const NpuDetect woavendoronly = detect(snapshotWith({npuEntry(
            QString(), QStringLiteral("Qualcomm"), QString())}));
        QCOMPARE(woavendoronly.vendor, NpuVendor::Qualcomm);

        // AMD with no bound driver (driverless PCI\VEN_1022) → Amd, and the
        // empty driver resolves to DriverMissing, not Null.
        const NpuDetect amdNoDriver = detect(snapshotWith({npuEntry(
            QStringLiteral("NPU Compute Accelerator Device"),
            QStringLiteral("AMD"),
            QString())}));
        QCOMPARE(amdNoDriver.vendor, NpuVendor::Amd);
        QCOMPARE(amdNoDriver.reason, NaReason::DriverMissing);
    }

    void firstVendorWins()
    {
        // Both Intel and AMD present: Intel is picked (N3).
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const NpuDetect d = detect(snapshotWith({amd(), intel()}), root.path());
        QCOMPARE(d.vendor, NpuVendor::Intel);
    }

    void qualcommUnsupportedOffArm()
    {
        // The dev/CI box is x86_64 (or an ARM64 build of a non-Windows OS),
        // where Qualcomm QNN has no runtime (N4): UnsupportedVendor everywhere.
#if defined(Q_OS_WIN) && (defined(Q_PROCESSOR_ARM_64) || defined(_M_ARM64))
        QSKIP("WoA ARM64 build: Qualcomm is supported here");
#endif
        const NpuDetect d = detect(snapshotWith({qualcomm()}));
        QCOMPARE(d.vendor, NpuVendor::Qualcomm);
        QCOMPARE(d.reason, NaReason::UnsupportedVendor);
    }

    // ---- Linux (D1b): Intel (OpenVINO .so, build-only/unvalidated) + AMD XDNA ----
#if defined(Q_OS_LINUX)
    // Intel's user-space driver (Phase 4d §4.5): Level Zero's loader and the NPU's driver library.
    static void intelUserSpaceDriver(const QString &root)
    {
        touch(root + QStringLiteral("/usr/lib/x86_64-linux-gnu/libze_loader.so.1"));
        touch(root + QStringLiteral("/usr/lib/x86_64-linux-gnu/libze_intel_npu.so.1"));
    }

    void linuxIntelRuntimeMissing()
    {
        QTemporaryDir root;   // no OpenVINO libs anywhere under it
        QVERIFY(root.isValid());
        intelUserSpaceDriver(root.path());
        const NpuDetect d = detect(snapshotWith({intel()}), root.path());
        QCOMPARE(d.vendor, NpuVendor::Intel);
        QCOMPARE(d.reason, NaReason::RuntimeMissing);
    }

    void linuxIntelRuntimePresent()
    {
        // The /opt/intel tarball layout: flat unversioned libopenvino.so +
        // libopenvino_c.so + the NPU plugin beside them.
        QTemporaryDir root;
        QVERIFY(root.isValid());
        intelUserSpaceDriver(root.path());
        const QString d = root.filePath(QStringLiteral("opt/intel/openvino/runtime/lib/intel64"));
        touch(d + QStringLiteral("/libopenvino.so"));
        touch(d + QStringLiteral("/libopenvino_c.so"));
        touch(d + QStringLiteral("/libopenvino_intel_npu_plugin.so"));
        const NpuDetect r = detect(snapshotWith({intel()}), root.path());
        QCOMPARE(r.vendor, NpuVendor::Intel);
        QCOMPARE(r.reason, NaReason::None);
        QVERIFY(r.runtimePath.startsWith(root.path()));
    }

    void linuxIntelPackagedRuntimePresent()
    {
        // APT/DEB & RPM ship versioned SONAME files (the unversioned .so is the
        // -dev namelink) and the NPU plugin under openvino-<ver>/, not flat — the
        // probe and engine must match that layout, not only the tarball (M1).
        QTemporaryDir root;
        QVERIFY(root.isValid());
        intelUserSpaceDriver(root.path());
        const QString d = root.filePath(QStringLiteral("usr/lib/x86_64-linux-gnu"));
        touch(d + QStringLiteral("/libopenvino.so.2024.5.0"));
        touch(d + QStringLiteral("/libopenvino_c.so.2024.5.0"));
        touch(d + QStringLiteral("/openvino-2024.5.0/libopenvino_intel_npu_plugin.so"));
        const NpuDetect r = detect(snapshotWith({intel()}), root.path());
        QCOMPARE(r.vendor, NpuVendor::Intel);
        QCOMPARE(r.reason, NaReason::None);
        QVERIFY(r.runtimePath.startsWith(root.path()));
    }

    void linuxIntelWithoutItsUserSpaceDriverSaysDriverMissing()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString d = root.filePath(QStringLiteral("opt/intel/openvino/runtime/lib/intel64"));
        touch(d + QStringLiteral("/libopenvino.so"));
        touch(d + QStringLiteral("/libopenvino_c.so"));
        touch(d + QStringLiteral("/libopenvino_intel_npu_plugin.so"));
        // Neither library: the driver, not the runtime, is what is missing.
        QCOMPARE(detect(snapshotWith({intel()}), root.path()).reason, NaReason::DriverMissing);
        // Level Zero alone is not enough.
        touch(root.filePath(QStringLiteral("usr/lib/x86_64-linux-gnu/libze_loader.so.1")));
        QCOMPARE(detect(snapshotWith({intel()}), root.path()).reason, NaReason::DriverMissing);
        touch(root.filePath(QStringLiteral("usr/lib64/libze_intel_npu.so.1")));   // another library folder is fine
        QCOMPARE(detect(snapshotWith({intel()}), root.path()).reason, NaReason::None);
    }

    void linuxIntelNeedsTheDeviceToBeUsable()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        intelUserSpaceDriver(root.path());
        const QString d = root.filePath(QStringLiteral("opt/intel/openvino/runtime/lib/intel64"));
        touch(d + QStringLiteral("/libopenvino.so"));
        touch(d + QStringLiteral("/libopenvino_c.so"));
        touch(d + QStringLiteral("/libopenvino_intel_npu_plugin.so"));
        const QString dev = root.filePath(QStringLiteral("dev/accel/accel0"));
        touch(dev);
        QCOMPARE(detect(snapshotWith({intel()}), root.path()).reason, NaReason::None);
        QVERIFY(QFile::setPermissions(dev, QFileDevice::ReadOwner));   // readable, not writable: not usable
        if (QFile(dev).isWritable())
            QSKIP("this account can write anything (root)");
        const NpuDetect r = detect(snapshotWith({intel()}), root.path());
        QCOMPARE(r.reason, NaReason::NoDeviceAccess);
        QVERIFY(reasonString(NaReason::NoDeviceAccess, {QStringLiteral("Intel")}).contains(QLatin1StringView("render group")));
        QCOMPARE(reasonKey(NaReason::NoDeviceAccess), QStringLiteral("no_device_access"));
    }

    // AMD on Linux (Phase 4e): only Syntheon's own pinned runtime counts (no /opt/xilinx, no Ryzen AI folder), and the host comes first:
    // glibc, libncurses, the locked-memory limit.
    void linuxAmdRuntimeMissing()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        touch(root.filePath(QStringLiteral("usr/lib/x86_64-linux-gnu/libncurses.so.6")));
        touch(root.filePath(QStringLiteral("opt/xilinx/xrt/lib/libxrt_coreutil.so")));   // somebody else's XRT: not used
        setHostProbeForTest(qint64(2) << 30, QStringLiteral("2.39"));
        const NpuDetect d = detect(snapshotWith({amd()}), root.path());
        setHostProbeForTest(-2, QString());
        QCOMPARE(d.vendor, NpuVendor::Amd);
        QCOMPARE(d.reason, NaReason::RuntimeMissing);
    }

    void linuxAmdHostChecks()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString ncurses = root.filePath(QStringLiteral("usr/lib/x86_64-linux-gnu/libncurses.so.6"));
        const auto reasonWith = [&](qint64 memlock, const QString &glibc, QString *detail = nullptr) {
            setHostProbeForTest(memlock, glibc);
            QString d;
            const NaReason r = probeHost(NpuVendor::Amd, root.path(), &d);
            setHostProbeForTest(-2, QString());
            if (detail)
                *detail = d;
            return r;
        };
        QString detail;
        // No libncurses at all, then only the wide build, then the plain one.
        QCOMPARE(reasonWith(qint64(2) << 30, QStringLiteral("2.39"), &detail), NaReason::SystemLibraryMissing);
        QCOMPARE(detail, QStringLiteral("libncurses.so.6"));
        touch(root.filePath(QStringLiteral("usr/lib/libncursesw.so.6")));
        QCOMPARE(reasonWith(qint64(2) << 30, QStringLiteral("2.39")), NaReason::None);
        QFile::remove(root.filePath(QStringLiteral("usr/lib/libncursesw.so.6")));
        touch(ncurses);
        QCOMPARE(reasonWith(qint64(2) << 30, QStringLiteral("2.39")), NaReason::None);
        // glibc older than the runtime's
        QCOMPARE(reasonWith(qint64(2) << 30, QStringLiteral("2.35"), &detail), NaReason::SystemLibraryMissing);
        QVERIFY2(detail.contains(QStringLiteral("glibc 2.39")) && detail.contains(QStringLiteral("2.35")), qPrintable(detail));
        QCOMPARE(reasonWith(qint64(2) << 30, QStringLiteral("2.41")), NaReason::None);
        // locked memory: the default 8 MB, a value between the classifier's and the LLM's floors, exactly the floor, unlimited
        QCOMPARE(reasonWith(qint64(8) << 20, QStringLiteral("2.39"), &detail), NaReason::MemlockTooLow);
        QCOMPARE(detail, QStringLiteral("8 MB"));
        QCOMPARE(reasonWith(qint64(640) << 20, QStringLiteral("2.39")), NaReason::MemlockTooLow);
        QCOMPARE(reasonWith(kAmdMemlockNeededBytes, QStringLiteral("2.39")), NaReason::None);
        QCOMPARE(reasonWith(-1, QStringLiteral("2.39")), NaReason::None);
        // detect() carries the words for the reason's %3
        setHostProbeForTest(qint64(8) << 20, QStringLiteral("2.39"));
        const NpuDetect d = detect(snapshotWith({amd()}), root.path());
        setHostProbeForTest(-2, QString());
        QCOMPARE(d.reason, NaReason::MemlockTooLow);
        QCOMPARE(reasonString(d.reason, {QStringLiteral("AMD"), QString(), d.problemPath}),
                 QStringLiteral("This account may only lock 8 MB of memory, and the AMD NPU test needs 1 GB. Allow more, then sign out and back in."));
    }

    void theHostHelpersSayWhatTheyShould()
    {
        QVERIFY(versionAtLeast(QStringLiteral("2.39"), QStringLiteral("2.39")));
        QVERIFY(versionAtLeast(QStringLiteral("2.41"), QStringLiteral("2.39")));
        QVERIFY(versionAtLeast(QStringLiteral("3.0"), QStringLiteral("2.39")));
        QVERIFY(!versionAtLeast(QStringLiteral("2.38"), QStringLiteral("2.39")));
        QVERIFY(!versionAtLeast(QStringLiteral("2.9"), QStringLiteral("2.39")));
        QVERIFY(!versionAtLeast(QStringLiteral("two"), QStringLiteral("2.39")));
        QCOMPARE(memlockText(qint64(8) << 20), QStringLiteral("8 MB"));
        QCOMPARE(memlockText(qint64(1) << 30), QStringLiteral("1 GB"));
        QCOMPARE(memlockText(-1), QStringLiteral("unlimited"));
        QCOMPARE(memlockCommand(QStringLiteral("$USER")),
                 QStringLiteral("echo \"$USER - memlock 1048576\" | sudo tee /etc/security/limits.d/90-syntheon-npu.conf"));
    }
#endif

    // ---- Windows §3.2 runtime fixtures ----
#if defined(Q_OS_WIN)
    void winIntelRuntimeMissing()
    {
        QTemporaryDir root;   // empty: no OpenVINO anywhere under it
        QVERIFY(root.isValid());
        const NpuDetect d = detect(snapshotWith({intel()}), root.path());
        QCOMPARE(d.vendor, NpuVendor::Intel);
        QCOMPARE(d.reason, NaReason::RuntimeMissing);
    }

    void winIntelRuntimePresent()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        // A sibling "Intel Corporation" (created by standard Intel/Killer/IPF
        // drivers) sorts above "Intel" under reversed name order; the probe
        // must still resolve the exact Intel runtime dir's DLLs.
        touch(root.filePath(QStringLiteral("Program Files/Intel Corporation/placeholder")));
        const QString d = root.filePath(QStringLiteral("Program Files/Intel/openvino/runtime/bin/intel64/Release"));
        touch(d + QStringLiteral("/openvino.dll"));
        touch(d + QStringLiteral("/openvino_c.dll"));
        touch(d + QStringLiteral("/openvino_intel_npu_plugin.dll"));
        const NpuDetect r = detect(snapshotWith({intel()}), root.path());
        QCOMPARE(r.vendor, NpuVendor::Intel);
        QCOMPARE(r.reason, NaReason::None);
        QVERIFY(r.runtimePath.startsWith(root.path()));
    }

    void winAmdRuntimeMissing()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const NpuDetect d = detect(snapshotWith({amd()}), root.path());
        QCOMPARE(d.vendor, NpuVendor::Amd);
        QCOMPARE(d.reason, NaReason::RuntimeMissing);
    }

#if defined(Q_PROCESSOR_ARM_64) || defined(_M_ARM64)
    void winQualcommRuntimeMissing()
    {
        QTemporaryDir root;   // no QnnHtp.dll anywhere under it
        QVERIFY(root.isValid());
        const NpuDetect d = detect(snapshotWith({qualcomm()}), root.path());
        QCOMPARE(d.vendor, NpuVendor::Qualcomm);
        QCOMPARE(d.reason, NaReason::RuntimeMissing);
    }

    void winQualcommRuntimePresent()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        // "logs"/"uninstall" siblings sort above the numeric "2.45.0" in
        // reversed name order; the empty-prefix scan must loop past them to the
        // version dir that actually holds the DLL.
        touch(root.filePath(QStringLiteral("Qualcomm/AIStack/QAIRT/logs/placeholder")));
        touch(root.filePath(QStringLiteral("Qualcomm/AIStack/QAIRT/uninstall/placeholder")));
        const QString d = root.filePath(QStringLiteral("Qualcomm/AIStack/QAIRT/2.45.0"));
        touch(d + QStringLiteral("/lib/aarch64-windows-msvc/QnnHtp.dll"));
        touch(d + QStringLiteral("/lib/aarch64-windows-msvc/QnnSystem.dll"));
        const NpuDetect r = detect(snapshotWith({qualcomm()}), root.path());
        QCOMPARE(r.vendor, NpuVendor::Qualcomm);
        QCOMPARE(r.reason, NaReason::None);
        QVERIFY(r.runtimePath.startsWith(root.path()));
        // The engine loads both DLLs by exact path from runtimePath, so detect
        // must hand back the DLL dir, not the SDK root (H1).
        QVERIFY(r.runtimePath.endsWith(QLatin1StringView("/lib/aarch64-windows-msvc")));
    }
#endif  // ARM64
#endif  // Q_OS_WIN
};

QTEST_GUILESS_MAIN(TestNpuDetect)
#include "tst_npu_detect.moc"
