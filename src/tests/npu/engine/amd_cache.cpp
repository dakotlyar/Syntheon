// SPDX-License-Identifier: GPL-3.0-or-later
#include "tests/npu/engine/amd_cache.h"

#include "core/fs_util.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <algorithm>

namespace sb::npu {

namespace {

void addField(QCryptographicHash &h, const char *name, const QString &value)
{
    const QByteArray v = value.toUtf8();
    h.addData(QByteArray(name));
    h.addData(QByteArrayView("\0", 1));
    h.addData(QByteArray::number(v.size()));
    h.addData(QByteArrayView(":", 1));
    h.addData(v);
    h.addData(QByteArrayView("\n", 1));
}

} // namespace

QString amdCacheKey(const AmdCacheKeyInputs &in)
{
    QCryptographicHash h(QCryptographicHash::Sha256);
    addField(h, "format", QStringLiteral("syntheon-vitisai-cache-1"));
    addField(h, "pci", in.pciId);
    addField(h, "device", in.deviceName);
    addField(h, "driver", in.driverVersion);
    addField(h, "ort", in.ortVersion);
    addField(h, "runtimeid", in.runtimeId);
    addField(h, "runtime", in.runtimeDigest);
    addField(h, "model", in.modelDigest);
    return QString::fromLatin1(h.result().toHex());
}

QString amdRuntimeDigest(const RuntimePin *pin)
{
    if (!pin)
        return {};
    QVector<RuntimeFile> files;
    for (const RuntimeFile &f : pin->files)
        // Windows: the DLLs and the provider's config. Linux: the shared objects, versioned or not (libx.so, libx.so.1, libx.so.1.30.0).
        if (f.installPath.endsWith(QLatin1String(".dll")) || f.installPath.endsWith(QLatin1String(".json")) || f.installPath.contains(QLatin1String(".so.")) ||
            f.installPath.endsWith(QLatin1String(".so")))
            files.append(f);
    if (files.isEmpty())
        return {};
    std::sort(files.begin(), files.end(), [](const RuntimeFile &a, const RuntimeFile &b) { return a.installPath < b.installPath; });
    QCryptographicHash h(QCryptographicHash::Sha256);
    for (const RuntimeFile &f : std::as_const(files)) {
        addField(h, "file", f.installPath);
        addField(h, "sha256", f.sha256);
    }
    return QString::fromLatin1(h.result().toHex());
}

QString amdCacheDir(const QString &root)
{
    return machineNpuCacheRoot(root) + QStringLiteral("/amd");
}

bool prepareAmdCacheFolder(SecurityHost *host, const QString &root, QString *error)
{
    const QString base = syntheonBase(root);
    const QString top = machineNpuCacheRoot(root);
    const QString dir = amdCacheDir(root);
    if (fs::isLinkOrReparsePoint(base) || fs::isLinkOrReparsePoint(top) || fs::isLinkOrReparsePoint(dir)) {
        if (error)
            *error = QStringLiteral("Syntheon's NPU cache folder is a link, so it isn't used.");
        return false;
    }
    if (host) {
        QString why;
        if (!ensureSecureFolder(*host, base, true, &why) || !ensureSecureFolder(*host, top, true, &why)) {
            if (error)
                *error = why;
            return false;
        }
    }
    if (!QDir().mkpath(dir)) {
        if (error)
            *error = QStringLiteral("Couldn't make Syntheon's NPU cache folder.");
        return false;
    }
    const QString why = verifyAmdCacheFolder(host, root);
    if (!why.isEmpty()) {
        if (error)
            *error = QStringLiteral("Syntheon's NPU cache folder has the wrong permissions, so it isn't used. %1").arg(why);
        return false;
    }
    return true;
}

QString verifyAmdCacheFolder(SecurityHost *host, const QString &root)
{
    const QString dir = amdCacheDir(root);
    for (QString cur = dir;; cur = QFileInfo(cur).absolutePath()) {
        if (fs::isLinkOrReparsePoint(cur))
            return QStringLiteral("%1 is a link").arg(cur);
        if (cur == syntheonBase(root) || QFileInfo(cur).absolutePath() == cur)
            break;
    }
    if (!host)
        return {};
    return verifyFolderChain(*host, syntheonBase(root), dir, 2);
}

int pruneAmdCache(const QString &root, const QStringList &keepKeys)
{
    const QString dir = amdCacheDir(root);
    if (fs::isLinkOrReparsePoint(dir))
        return 0;
    int removed = 0;
    for (const QFileInfo &fi : QDir(dir).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System)) {
        if (keepKeys.contains(fi.fileName()))
            continue;
        const QString path = fi.absoluteFilePath();
        if (fs::isLinkOrReparsePoint(path)) {
            if (fs::removeLinkItself(path))   // the link itself, never what it points at
                ++removed;
        } else if (fi.isDir()) {
            // An entry folder the provider made for an older key: its contents are the provider's compiled output, nothing else.
            if (QDir(path).removeRecursively())
                ++removed;
        } else if (QFile::remove(path)) {
            ++removed;
        }
    }
    return removed;
}

} // namespace sb::npu
