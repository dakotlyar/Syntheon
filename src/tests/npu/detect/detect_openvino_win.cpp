// SPDX-License-Identifier: GPL-3.0-or-later
// Where the elevated app may load OpenVINO from on Windows (Phase 4d §4.4, §14.1). Compiled on every OS so the policy
// is tested everywhere; only detect_win.cpp calls it for real.
//
// Syntheon.exe runs elevated, so it must not load DLLs from a folder that programs running without elevation can
// write. That rules out a pip install under the user's profile, INTEL_OPENVINO_DIR and anything else the user can
// point at. What is left is %ProgramFiles%, whose folders only an administrator can write: but only if each folder
// on the way down to the runtime really is (an installer, or a person, can have loosened one).
#include "tests/npu/detect/detect.h"
#include "tests/npu/runtime/runtime_security.h"

#include <QDir>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QSet>

namespace sb::npu {

Q_LOGGING_CATEGORY(lcDetectOpenVino, "syntheon.npu.detect")

namespace {

bool fileExists(const QString &path)
{
    return !path.isEmpty() && QFileInfo::exists(path);
}

// "Program Files": %ProgramFiles% on real Windows, "<root>/Program Files" under the test seam.
QString programFiles(const QString &root)
{
    return root.isEmpty() ? QDir::fromNativeSeparators(qEnvironmentVariable("ProgramFiles")) : root + QStringLiteral("/Program Files");
}

// Subdirectories of `parent` starting with `prefix`, most specific (newest) first.
QStringList dirsWithPrefix(const QString &parent, const QString &prefix)
{
    QStringList out;
    const QDir d(parent);
    if (!d.exists())
        return out;
    for (const QString &e : d.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::Reversed))
        if (prefix.isEmpty() || e.startsWith(prefix, Qt::CaseInsensitive))
            out.append(d.filePath(e));
    return out;
}

bool hasDlls(const QString &d)
{
    return fileExists(d + QStringLiteral("/openvino.dll")) && fileExists(d + QStringLiteral("/openvino_c.dll"))
           && fileExists(d + QStringLiteral("/openvino_intel_npu_plugin.dll"));
}

// "" if every folder below `pf` down to `dir` is one only administrators can change, else which one and why.
QString chainProblem(SecurityHost &security, const QString &pf, const QString &dir)
{
    SecurityPolicy policy;
    policy.trustTrustedInstaller = true;            // the OS owns Program Files; for this check only
    policy.ignoreInheritOnlyCreatorOwner = true;    // every Program Files subfolder carries one
    const QString top = QDir::cleanPath(pf);
    QStringList chain;
    for (QString cur = QDir::cleanPath(dir); cur.size() > top.size() && cur.startsWith(top); cur = QFileInfo(cur).absolutePath())
        chain.prepend(cur);
    for (const QString &folder : std::as_const(chain)) {
        SecurityInfo info;
        QString err;
        if (!security.read(folder, &info, &err))
            return QStringLiteral("%1: %2").arg(folder, err.isEmpty() ? QStringLiteral("its permissions couldn't be read") : err);
        const QString why = checkSecurity(info, policy);
        if (!why.isEmpty())
            return QStringLiteral("%1 %2").arg(folder, why);
    }
    return {};
}

} // namespace

bool findOpenVinoWindows(const QString &root, SecurityHost *security, QString *dir, QStringList *refused)
{
    const QString pf = programFiles(root);
    QSet<QString> tried;   // the exact "Intel" folder is also found by the prefix search: look at each place once
    const auto accept = [&](const QString &candidate) {
        if (!hasDlls(candidate) || tried.contains(candidate))
            return false;
        tried.insert(candidate);
        if (security) {
            const QString why = chainProblem(*security, pf, candidate);
            if (!why.isEmpty()) {
                const QString line = QStringLiteral("OpenVINO at %1 is not used: %2").arg(candidate, why);
                qCWarning(lcDetectOpenVino).noquote() << line;
                if (refused)
                    refused->append(line);
                return false;
            }
        }
        *dir = candidate;
        return true;
    };
    const auto openvinoUnder = [&](const QString &base) {
        for (const QString &runtime : dirsWithPrefix(base, QStringLiteral("openvino")))
            if (accept(runtime + QStringLiteral("/runtime/bin/intel64/Release")))
                return true;
        return false;
    };
    if (pf.isEmpty())
        return false;
    // The exact "Intel" folder first, so it always beats a longer "Intel*" sibling ("Intel Corporation", from drivers).
    if (openvinoUnder(pf + QStringLiteral("/Intel")))
        return true;
    for (const QString &base : dirsWithPrefix(pf, QStringLiteral("Intel")))
        if (openvinoUnder(base))
            return true;
    return false;
}

} // namespace sb::npu
