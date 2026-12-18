// SPDX-License-Identifier: GPL-3.0-or-later
#include "tests/npu/engine/qualcomm_cache.h"

#include "core/fs_util.h"
#include "tests/npu/runtime/runtime_pins.h"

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

QString qualcommCacheKey(const QualcommCacheKeyInputs &in)
{
    QCryptographicHash h(QCryptographicHash::Sha256);
    addField(h, "format", QStringLiteral("syntheon-qnn-cache-1"));
    addField(h, "arch", QString::number(in.arch));
    addField(h, "soc", in.socName);
    addField(h, "driver", in.driverVersion);
    addField(h, "ort", in.ortVersion);
    addField(h, "provider", in.providerVersion);
    addField(h, "qairt", in.qairtVersion);
    addField(h, "runtime", in.runtimeDigest);
    addField(h, "model", in.modelDigest);
    return QString::fromLatin1(h.result().toHex());
}

QString qualcommModelDigest(const QString &modelDir, QString *error)
{
    const QDir dir(modelDir);
    QStringList names;
    for (const QFileInfo &fi : dir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot, QDir::Name)) {
        if (fi.fileName().startsWith(QLatin1String("check"), Qt::CaseInsensitive))
            continue;   // the pack's known-answer files aren't part of the model
        if (fs::isLinkOrReparsePoint(fi.absoluteFilePath()))
            continue;   // a link isn't a model file (and the engine never opens one)
        names << fi.fileName();
    }
    if (names.isEmpty()) {
        if (error)
            *error = QStringLiteral("no model file in %1").arg(modelDir);
        return {};
    }
    QCryptographicHash all(QCryptographicHash::Sha256);
    for (const QString &name : std::as_const(names)) {
        QFile f(dir.filePath(name));
        if (!f.open(QIODevice::ReadOnly)) {
            if (error)
                *error = QStringLiteral("couldn't read %1").arg(f.fileName());
            return {};
        }
        QCryptographicHash one(QCryptographicHash::Sha256);
        if (!one.addData(&f)) {
            if (error)
                *error = QStringLiteral("couldn't read %1").arg(f.fileName());
            return {};
        }
        addField(all, "file", name);
        addField(all, "size", QString::number(f.size()));
        addField(all, "sha256", QString::fromLatin1(one.result().toHex()));
    }
    return QString::fromLatin1(all.result().toHex());
}

QString qualcommRuntimeDigest(const RuntimePin *pin)
{
    if (!pin)
        return {};
    // The files that decide what a compiled model is: ONNX Runtime, the QNN provider, and the QAIRT libraries the provider
    // compiles with and runs on.
    static const QStringList wanted = {
        QStringLiteral("qnn/onnxruntime.dll"),
        QStringLiteral("qnn/onnxruntime_providers_qnn.dll"),
        QStringLiteral("qnn/QnnHtp.dll"),
        QStringLiteral("qnn/QnnHtpPrepare.dll"),
        QStringLiteral("qnn/QnnSystem.dll"),
    };
    QCryptographicHash h(QCryptographicHash::Sha256);
    int found = 0;
    for (const QString &name : wanted) {
        for (const RuntimeFile &f : pin->files) {
            if (f.installPath == name) {
                addField(h, "file", name);
                addField(h, "sha256", f.sha256);
                ++found;
            }
        }
    }
    if (found != wanted.size())
        return {};
    return QString::fromLatin1(h.result().toHex());
}

QString qualcommCacheDir(const QString &root)
{
    return machineNpuCacheRoot(root) + QStringLiteral("/qualcomm");
}

QString qualcommCacheFile(const QString &key, const QString &root)
{
    return qualcommCacheDir(root) + QLatin1Char('/') + key + QStringLiteral(".onnx");
}

bool prepareQualcommCacheFolder(SecurityHost *host, const QString &root, QString *error)
{
    const QString base = syntheonBase(root);
    const QString top = machineNpuCacheRoot(root);
    const QString dir = qualcommCacheDir(root);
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
    const QString why = verifyQualcommCacheFolder(host, root);
    if (!why.isEmpty()) {
        if (error)
            *error = QStringLiteral("Syntheon's NPU cache folder has the wrong permissions, so it isn't used. %1").arg(why);
        return false;
    }
    return true;
}

QString verifyQualcommCacheFolder(SecurityHost *host, const QString &root)
{
    const QString dir = qualcommCacheDir(root);
    // No link on the way down, whatever the permission model is.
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

int pruneQualcommCache(const QString &root, const QStringList &keepKeys)
{
    const QString dir = qualcommCacheDir(root);
    if (fs::isLinkOrReparsePoint(dir))
        return 0;
    QStringList keep;
    for (const QString &k : keepKeys)
        keep << k + QStringLiteral(".onnx");
    int removed = 0;
    for (const QFileInfo &fi : QDir(dir).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System)) {
        if (keep.contains(fi.fileName()))
            continue;
        const QString path = fi.absoluteFilePath();
        if (fs::isLinkOrReparsePoint(path)) {
            if (fs::removeLinkItself(path))   // the link itself, never what it points at
                ++removed;
        } else if (fi.isFile() && QFile::remove(path)) {
            ++removed;
        }
        // A folder is left alone: Syntheon never makes one here, so it isn't Syntheon's to delete.
    }
    return removed;
}

} // namespace sb::npu
