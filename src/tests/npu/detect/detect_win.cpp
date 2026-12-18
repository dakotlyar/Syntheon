// SPDX-License-Identifier: GPL-3.0-or-later
// The Windows runtime probe (Phase 4c design §3.2): Intel via OpenVINO
// (openvino.dll + openvino_c.dll + openvino_intel_npu_plugin.dll), AMD via Ryzen
// AI Software (RYZEN_AI_INSTALLATION_PATH / C:\Program Files\RyzenAI\…
// deployment DLLs). Intel and Qualcomm use Syntheon's own pinned runtime first (detect.cpp); the
// Program Files OpenVINO search is detect_openvino_win.cpp; Qualcomm has nothing else. This file is Windows-only (P-WIN): it is compiled on
// Windows and A-W syntax-checked on Linux; it never runs here.
#include "tests/npu/detect/detect.h"
#include "tests/npu/runtime/runtime_security.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonObject>

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>

namespace sb::npu {

namespace {

// The `root` test seam (tst_npu_detect) is empty on real Windows. When it is
// set, the probe is hermetic: it only looks under `root` at the *default*
// install layout and never reads RYZEN_AI_INSTALLATION_PATH, so a
// QTemporaryDir fixture fully determines the outcome. (The elevated app never reads INTEL_OPENVINO_DIR,
// LOCALAPPDATA, QNN_SDK_ROOT or QAIRT_SDK_ROOT at all: see detect_openvino_win.cpp.)

bool fileExists(const QString &path)
{
    return !path.isEmpty() && QFileInfo::exists(path);
}

// A host env var, read only on real Windows ("" when the seam is active).
QString env(const char *name, const QString &root)
{
    return root.isEmpty() ? qEnvironmentVariable(name) : QString();
}

// "Program Files": %ProgramFiles% on real Windows, "<root>/Program Files"
// under the seam. Every later path derives from this (already root-carrying)
// base via QDir/QString, so nothing is ever re-prefixed.
QString programFiles(const QString &root)
{
    return root.isEmpty() ? qEnvironmentVariable("ProgramFiles")
                          : root + QStringLiteral("/Program Files");
}

// All subdirectories of `parent` matching the glob-ish prefix (an empty
// prefix matches any), most-specific first (QDir::Name reversed so a leftover
// older SDK dir never shadows a newer one). Callers must loop over these and
// verify the runtime is actually on disk before accepting one: a single
// reversed name is not enough, since a non-SDK sibling ("Intel Corporation",
// "uninstall", "logs") can sort above the real SDK dir, while a numeric
// version dir ("2.45.0") sorts below it.
QStringList dirsWithPrefix(const QString &parent, const QString &prefix)
{
    QStringList out;
    const QDir d(parent);
    if (!d.exists())
        return out;
    const QStringList entries = d.entryList(QDir::Dirs | QDir::NoDotAndDotDot,
                                            QDir::Name | QDir::Reversed);
    for (const QString &e : entries)
        if (prefix.isEmpty() || e.startsWith(prefix, Qt::CaseInsensitive))
            out.append(d.filePath(e));
    return out;
}

// AMD Ryzen AI: RYZEN_AI_INSTALLATION_PATH (real Windows) or the default
// install's deployment folder has onnxruntime.dll + the Vitis AI EP DLL (N2).
bool findRyzenAi(const QString &root, QString *dir)
{
    const auto hasDlls = [&](const QString &d) {
        return fileExists(d + QStringLiteral("/onnxruntime.dll"))
               && fileExists(d + QStringLiteral("/vitisai_ep.dll"));
    };

    if (const QString e = env("RYZEN_AI_INSTALLATION_PATH", root); !e.isEmpty()) {
        const QString dep = e + QStringLiteral("/deployment");
        if (hasDlls(dep)) {
            *dir = dep;
            return true;
        }
    }

    const QStringList ryzens = dirsWithPrefix(programFiles(root) + QStringLiteral("/RyzenAI"),
                                              QStringLiteral("ryzen-ai-"));
    for (const QString &ryzen : ryzens) {
        const QString dep = ryzen + QStringLiteral("/deployment");
        if (hasDlls(dep)) {
            *dir = dep;
            return true;
        }
    }
    return false;
}

} // namespace

NaReason probeHost(NpuVendor, const QString &)
{
    return NaReason::None;   // the NPU driver is Windows Update's or the PC maker's: detection already says so
}

NpuDetect probeRuntime(const SystemSnapshot &, NpuVendor vendor, const QJsonObject &npu, const QString &root)
{
    NpuDetect out;
    out.vendor = vendor;
    out.deviceName = npu.value(QStringLiteral("name")).toString();
    out.driver = npu.value(QStringLiteral("driver")).toString();

    QString dir;
    switch (vendor) {
    case NpuVendor::Intel:
        // Only what the elevated app may load from: Syntheon's own copy (found before this is reached) or an
        // OpenVINO under Program Files whose folders only administrators can write. A pip install, an
        // INTEL_OPENVINO_DIR or anything else the user's own programs can change is not used.
        if (findOpenVinoWindows(root, root.isEmpty() ? systemSecurityHost() : securityHostForTest(), &dir, nullptr)) {
            out.runtimePath = dir;
            out.reason = NaReason::None;
        } else {
            out.reason = NaReason::RuntimeMissing;
        }
        return out;
    case NpuVendor::Amd:
        if (findRyzenAi(root, &dir)) {
            out.runtimePath = dir;
            out.reason = NaReason::None;
        } else {
            out.reason = NaReason::RuntimeMissing;
        }
        return out;
    case NpuVendor::Qualcomm:
        // Only Syntheon's own pinned runtime (found before this is reached): no QAIRT SDK, no environment variable.
        out.reason = NaReason::RuntimeMissing;
        return out;
    case NpuVendor::Null:
        out.reason = NaReason::NoNpu;
        return out;
    }
    out.reason = NaReason::NoNpu;
    return out;
}

} // namespace sb::npu
