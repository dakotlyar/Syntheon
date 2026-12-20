// SPDX-License-Identifier: GPL-3.0-or-later
// The Linux runtime probe (Phase 4c design §3.2, D1b): AMD XDNA via the amdxdna
// kernel driver + XRT at /opt/xilinx/xrt (N2), and Intel via OpenVINO — the same
// engine compiled for `.so`, so the probe checks the exact lib names the engine
// dlopens (engine_openvino.cpp coreName/cApiName/pluginName). Intel-on-Linux is
// BUILD-ONLY and unvalidated: the only Intel validation machine is
// Windows (N4), so this branch compiles and is fixture-tested but has never run
// a real NPU. Qualcomm has no desktop-QNN runtime on Linux (N4, gated in
// detect.cpp before this is reached).
#include "tests/npu/detect/detect.h"

#include <QDir>
#include <gnu/libc-version.h>
#include <sys/resource.h>
#include <QFileInfo>
#include <QJsonObject>

namespace sb::npu {

namespace {

// `root` prefixes absolute paths when set (tst_npu_detect's synthetic tree).
QString at(const QString &root, const QString &absPath)
{
    return root.isEmpty() ? absPath : root + absPath;
}

bool exists(const QString &root, const QString &absPath)
{
    return QFileInfo::exists(at(root, absPath));
}

// Subdirectories of the absolute `parent` whose name starts with `prefix`,
// most-specific (newest) first. Returns absolute, un-prefixed paths (callers
// pass them back through at()/exists()); it enumerates `root`+`parent` on disk,
// so the seam stays hermetic. An empty prefix matches every entry; callers loop
// and verify the runtime is actually on disk rather than trusting the first
// reversed name (a "logs"/"uninstall" sibling sorts above a numeric version dir).
QStringList dirsWithPrefix(const QString &root, const QString &parent, const QString &prefix)
{
    QStringList out;
    const QDir d(at(root, parent));
    if (!d.exists())
        return out;
    const QStringList entries = d.entryList(QDir::Dirs | QDir::NoDotAndDotDot,
                                            QDir::Name | QDir::Reversed);
    for (const QString &e : entries)
        if (prefix.isEmpty() || e.startsWith(prefix, Qt::CaseInsensitive))
            out.append(parent + QStringLiteral("/") + e);
    return out;
}

// The `.so` files the OpenVINO engine dlopens on Linux
// (engine_openvino.cpp coreName/cApiName/pluginName): the C++ core, the C API
// (ov_* symbols) and the Intel NPU plugin. The core + C API are linked libs that
// real installs ship either unversioned (libopenvino.so — the /opt/intel tarball
// or a -dev namelink) or as a SONAME (libopenvino.so.<ver> — APT/DEB, RPM and
// pip wheels drop the unversioned .so). The NPU plugin is a dlopen'd shared
// module named libopenvino_intel_npu_plugin.so, placed flat (tarball/pip) or
// under ${LIBDIR}/openvino-<ver>/ (packages, OV_CPACK_PLUGINSDIR). Fail-closed:
// any one of the three missing → RuntimeMissing.

// `dir` holds `name` either unversioned or as a `name.*` SONAME.
bool hasLibOrSoname(const QString &root, const QString &dir, const QString &name)
{
    if (exists(root, dir + QStringLiteral("/") + name))
        return true;
    const QDir d(at(root, dir));
    if (!d.exists())
        return false;
    return !d.entryList({name + QStringLiteral(".*")}, QDir::Files).isEmpty();
}

// The NPU plugin, flat in `dir` or under an openvino-<ver>/ subdir.
bool hasNpuPlugin(const QString &root, const QString &dir)
{
    const QString plugin = QStringLiteral("libopenvino_intel_npu_plugin.so");
    if (exists(root, dir + QStringLiteral("/") + plugin))
        return true;
    for (const QString &sub : dirsWithPrefix(root, dir, QStringLiteral("openvino-")))
        if (exists(root, sub + QStringLiteral("/") + plugin))
            return true;
    return false;
}

bool dirHasOpenVinoLibs(const QString &root, const QString &dir)
{
    return hasLibOrSoname(root, dir, QStringLiteral("libopenvino.so"))
        && hasLibOrSoname(root, dir, QStringLiteral("libopenvino_c.so"))
        && hasNpuPlugin(root, dir);
}

// OpenVINO (Intel) on Linux: find a directory holding the engine's core + C
// API (unversioned or SONAME) and the NPU plugin (flat or openvino-*/), checking
// the common install layouts in turn. Fail-closed — a directory is only accepted
// when every lib is actually on disk (§3.2).
bool findOpenVino(const QString &root, QString *dir)
{
    const auto accept = [&](const QString &d) {
        if (dirHasOpenVinoLibs(root, d)) {
            *dir = at(root, d);
            return true;
        }
        return false;
    };

    // 1. The system-wide and fixed archive install locations.
    for (const QString &d : {
             QStringLiteral("/opt/intel/openvino/runtime/lib/intel64"),
             QStringLiteral("/opt/intel/openvino/runtime/lib"),
             QStringLiteral("/usr/lib/x86_64-linux-gnu"),
             QStringLiteral("/usr/lib/aarch64-linux-gnu"),
             QStringLiteral("/usr/lib64"),
             QStringLiteral("/usr/lib"),
         }) {
        if (accept(d))
            return true;
    }

    // 2. A versioned /opt/intel/openvino_<ver> install (tarball/runtime package).
    for (const QString &base : dirsWithPrefix(root, QStringLiteral("/opt/intel"), QStringLiteral("openvino")))
        for (const QString &sub : {QStringLiteral("/runtime/lib/intel64"), QStringLiteral("/runtime/lib")})
            if (accept(base + sub))
                return true;

    // 3. A pip-installed OpenVINO: <python>/...site-packages/openvino/libs.
    for (const QString &libbase : {
             QStringLiteral("/usr/local/lib"),
             QStringLiteral("/usr/lib"),
             QStringLiteral("/usr/lib64"),
         }) {
        for (const QString &py : dirsWithPrefix(root, libbase, QStringLiteral("python"))) {
            if (accept(py + QStringLiteral("/dist-packages/openvino/libs")))
                return true;
            if (accept(py + QStringLiteral("/site-packages/openvino/libs")))
                return true;
        }
    }

    // 4. A pip --user install (non-root): the wheel keeps the versioned .so +
    // plugin under ~/.local/lib/python3.*/site-packages/openvino/libs. Only
    // probed on the real filesystem (`root` set means a synthetic test tree).
    if (root.isEmpty()) {
        const QString localLib = QDir::homePath() + QStringLiteral("/.local/lib");
        for (const QString &py : dirsWithPrefix(root, localLib, QStringLiteral("python"))) {
            if (accept(py + QStringLiteral("/site-packages/openvino/libs")))
                return true;
        }
    }
    return false;
}

} // namespace

qint64 realMemlockLimitBytes()
{
    rlimit lim{};
    if (getrlimit(RLIMIT_MEMLOCK, &lim) != 0)
        return -1;
    return lim.rlim_cur == RLIM_INFINITY ? -1 : qint64(lim.rlim_cur);
}

QString realGlibcVersionText() { return QString::fromLatin1(gnu_get_libc_version()); }

namespace {

// libncurses.so.6, the one system library AMD's provider needs that a plain Ubuntu install may not have (Phase 4e Linux spike). Arch and
// its relatives ship only the wide build, libncursesw.so.6, which the engine links under the plain name in a folder of Syntheon's own (so
// either one is enough here).
bool haveSystemLib(const QString &root, const QString &name)
{
    for (const QString &dir : {QStringLiteral("/usr/lib/x86_64-linux-gnu"), QStringLiteral("/usr/lib64"), QStringLiteral("/usr/lib"), QStringLiteral("/lib/x86_64-linux-gnu"),
                               QStringLiteral("/lib64"), QStringLiteral("/lib")})
        if (QFileInfo::exists(at(root, dir + QLatin1Char('/') + name)))
            return true;
    return false;
}

// AMD on Linux (Phase 4e): the device file this account may open, the glibc the runtime was built against, ncurses, and the locked-memory limit.
NaReason probeAmdHost(const QString &root, QString *detail)
{
    const QFileInfo dev(at(root, QStringLiteral("/dev/accel/accel0")));
    if (dev.exists() && !(dev.isReadable() && dev.isWritable()))
        return NaReason::NoDeviceAccess;
    const QString glibc = glibcVersionText();
    if (!glibc.isEmpty() && !versionAtLeast(glibc, QStringLiteral("2.39"))) {
        if (detail)
            *detail = QStringLiteral("glibc 2.39 or newer (this PC has %1)").arg(glibc);
        return NaReason::SystemLibraryMissing;
    }
    if (!haveSystemLib(root, QStringLiteral("libncurses.so.6")) && !haveSystemLib(root, QStringLiteral("libncursesw.so.6"))) {
        if (detail)
            *detail = QStringLiteral("libncurses.so.6");
        return NaReason::SystemLibraryMissing;
    }
    const qint64 lim = memlockLimitBytes();
    if (lim >= 0 && lim < kAmdMemlockNeededBytes) {
        if (detail)
            *detail = memlockText(lim);
        return NaReason::MemlockTooLow;
    }
    return NaReason::None;
}

} // namespace

NaReason probeHost(NpuVendor vendor, const QString &root, QString *detail)
{
    if (vendor == NpuVendor::Amd)
        return probeAmdHost(root, detail);
    if (vendor != NpuVendor::Intel)
        return NaReason::None;
    // Intel's user-space driver: Level Zero's loader and the NPU's own driver library (the kernel module
    // intel_vpu is in the mainline kernel and has already bound, or detection would have stopped before this).
    const auto haveLib = [&](const QString &prefix) {
        for (const QString &dir : {QStringLiteral("/usr/lib/x86_64-linux-gnu"), QStringLiteral("/usr/lib64"), QStringLiteral("/usr/lib"),
                                   QStringLiteral("/usr/local/lib"), QStringLiteral("/usr/local/lib64")}) {
            const QDir d(at(root, dir));
            if (d.exists() && !d.entryList({prefix + QLatin1Char('*')}, QDir::Files | QDir::System).isEmpty())
                return true;
        }
        return false;
    };
    if (!haveLib(QStringLiteral("libze_intel_npu.so")) || !haveLib(QStringLiteral("libze_loader.so.1")))
        return NaReason::DriverMissing;
    // The device file: opened by the render group. If it is there and this account can't use it, say so.
    const QFileInfo dev(at(root, QStringLiteral("/dev/accel/accel0")));
    if (dev.exists() && !(dev.isReadable() && dev.isWritable()))
        return NaReason::NoDeviceAccess;
    return NaReason::None;
}

NpuDetect probeRuntime(const SystemSnapshot &, NpuVendor vendor, const QJsonObject &npu, const QString &root)
{
    NpuDetect out;
    out.vendor = vendor;
    out.deviceName = npu.value(QStringLiteral("name")).toString();
    out.driver = npu.value(QStringLiteral("driver")).toString();

    switch (vendor) {
    case NpuVendor::Intel: {
        // Intel-on-Linux is build-only/unvalidated (D1b): the probe mirrors the
        // Windows OpenVINO check for the .so lib names the engine dlopens.
        QString dir;
        if (findOpenVino(root, &dir)) {
            out.runtimePath = dir;
            out.reason = NaReason::None;
        } else {
            out.reason = NaReason::RuntimeMissing;
        }
        return out;
    }
    case NpuVendor::Amd:
        // Only Syntheon's own pinned copy (found before this is reached): not /opt/xilinx, not a Ryzen AI install somewhere else.
        out.reason = NaReason::RuntimeMissing;
        return out;
    case NpuVendor::Qualcomm:
        out.reason = NaReason::UnsupportedVendor;   // N4: no desktop QNN runtime on Linux
        return out;
    case NpuVendor::Null:
        out.reason = NaReason::NoNpu;
        return out;
    }
    out.reason = NaReason::NoNpu;
    return out;
}

} // namespace sb::npu
