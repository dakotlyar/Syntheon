// SPDX-License-Identifier: GPL-3.0-or-later
// The Windows runtime probe (Phase 4c design §3.2): Intel via OpenVINO
// (openvino.dll + openvino_c.dll + openvino_intel_npu_plugin.dll), AMD via Ryzen
// AI Software (C:\Program Files\RyzenAI\… deployment DLLs, see detect_openvino_win.cpp). Intel and Qualcomm use Syntheon's own pinned runtime first (detect.cpp); the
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

// The `root` test seam (tst_npu_detect) is empty on real Windows. When it is
// set, the probe is hermetic: it only looks under `root` at the *default*
// install layout and never reads an environment variable, so a
// QTemporaryDir fixture fully determines the outcome. (The elevated app never reads INTEL_OPENVINO_DIR,
// LOCALAPPDATA, QNN_SDK_ROOT or QAIRT_SDK_ROOT at all: see detect_openvino_win.cpp.)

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
        if (findRyzenAiWindows(root, root.isEmpty() ? systemSecurityHost() : securityHostForTest(), &dir, nullptr)) {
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
