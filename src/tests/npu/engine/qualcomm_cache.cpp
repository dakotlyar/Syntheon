// SPDX-License-Identifier: GPL-3.0-or-later
#include "tests/npu/engine/qualcomm_cache.h"

#include "core/fs_util.h"
#include "tests/npu/models/manifest.h"
#include "tests/npu/runtime/runtime_pins.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>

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

QString qualcommModelDigest(const LoadedModel &model)
{
    QVector<PinnedFile> files;
    for (const PinnedFile &f : model.files)
        if (!f.name.startsWith(QLatin1String("check"), Qt::CaseInsensitive))   // the pack's known-answer files aren't part of the model
            files.append(f);
    if (files.isEmpty())
        return {};
    std::sort(files.begin(), files.end(), [](const PinnedFile &a, const PinnedFile &b) { return a.name < b.name; });
    static const QRegularExpression hex(QStringLiteral("\\A[0-9a-f]{64}\\z"));
    QCryptographicHash all(QCryptographicHash::Sha256);
    for (const PinnedFile &f : std::as_const(files)) {
        if (f.size <= 0 || !hex.match(f.sha256).hasMatch())
            return {};
        addField(all, "file", f.name);
        addField(all, "size", QString::number(f.size));
        addField(all, "sha256", f.sha256);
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


// ------------------------------------------------------------------------------------------------ the model copies (S1)

namespace {

constexpr qint64 kCopyBlock = 4 << 20;

bool cancelledNow(const std::function<bool()> &cancelled) { return cancelled && cancelled(); }

// Is `path` a plain file of exactly the pinned size whose SHA-256 is the pinned one? (Re-read from the disk.)
bool fileMatchesPin(const QString &path, const PinnedFile &pin, const std::function<bool()> &cancelled, bool *stopped)
{
    const QFileInfo fi(path);
    if (!fi.exists() || fs::isLinkOrReparsePoint(path) || !fi.isFile() || fi.size() != pin.size)
        return false;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    QCryptographicHash h(QCryptographicHash::Sha256);
    while (!f.atEnd()) {
        if (cancelledNow(cancelled)) {
            *stopped = true;
            return false;
        }
        const QByteArray block = f.read(kCopyBlock);
        if (block.isEmpty())
            return false;
        h.addData(block);
    }
    return QString::fromLatin1(h.result().toHex()) == pin.sha256;
}

// Copies `src` to `dest` through `dest`.part: at most the pinned size, no link as the source, hashed as it goes, and only renamed
// into place if it is the pinned file. "" if fine, else why not.
QString copyPinned(const QString &src, const QString &dest, const PinnedFile &pin, const std::function<bool()> &cancelled, bool *stopped)
{
    if (!QFileInfo::exists(src))
        return QStringLiteral("%1 is missing").arg(pin.name);
    if (fs::isLinkOrReparsePoint(src) || !QFileInfo(src).isFile())
        return QStringLiteral("%1 is a link or not a plain file, so it isn't used").arg(pin.name);
    if (QFileInfo(src).size() != pin.size)
        return QStringLiteral("%1 isn't the size it should be").arg(pin.name);
    QFile in(src);
    if (!in.open(QIODevice::ReadOnly))
        return QStringLiteral("%1 can't be read").arg(pin.name);
    if (fs::isLinkOrReparsePoint(dest))
        fs::removeLinkItself(dest);   // never written through
    const QString part = dest + QStringLiteral(".part");
    if (fs::isLinkOrReparsePoint(part))
        fs::removeLinkItself(part);
    QFile::remove(part);
    QFile out(part);
    if (!out.open(QIODevice::WriteOnly | QIODevice::NewOnly))
        return QStringLiteral("a copy of %1 can't be made").arg(pin.name);
    QCryptographicHash h(QCryptographicHash::Sha256);
    qint64 total = 0;
    QString problem;
    while (problem.isEmpty()) {
        if (cancelledNow(cancelled)) {
            *stopped = true;
            problem = QStringLiteral("stopped");
            break;
        }
        // Never more than the pin says: a file that grew while it was read is refused, not copied.
        const QByteArray block = in.read(std::min<qint64>(kCopyBlock, pin.size - total + 1));
        if (block.isEmpty())
            break;
        total += block.size();
        if (total > pin.size) {
            problem = QStringLiteral("%1 is larger than it should be").arg(pin.name);
            break;
        }
        h.addData(block);
        if (out.write(block) != block.size()) {
            problem = QStringLiteral("there isn't room to copy %1").arg(pin.name);
            break;
        }
    }
    if (problem.isEmpty() && (total != pin.size || QString::fromLatin1(h.result().toHex()) != pin.sha256))
        problem = QStringLiteral("%1 isn't the file that was checked: it has changed").arg(pin.name);
    out.close();
    if (!problem.isEmpty()) {
        QFile::remove(part);
        return problem;
    }
    fs::syncFile(part);
    QFile::remove(dest);
    if (!QFile::rename(part, dest)) {
        QFile::remove(part);
        return QStringLiteral("a copy of %1 can't be put in place").arg(pin.name);
    }
    return {};
}

} // namespace

QString qualcommStageRoot(const QString &root)
{
    return machineNpuCacheRoot(root) + QStringLiteral("/models");
}

QString qualcommStageDir(const LoadedModel &model, const QString &root)
{
    QCryptographicHash h(QCryptographicHash::Sha256);
    QVector<PinnedFile> files = model.files;
    std::sort(files.begin(), files.end(), [](const PinnedFile &a, const PinnedFile &b) { return a.name < b.name; });
    for (const PinnedFile &f : std::as_const(files)) {
        addField(h, "file", f.name);
        addField(h, "size", QString::number(f.size));
        addField(h, "sha256", f.sha256);
    }
    return qualcommStageRoot(root) + QLatin1Char('/') + model.name + QLatin1Char('-') + QString::fromLatin1(h.result().toHex().left(16));
}

QString verifyQualcommStageFolder(SecurityHost *host, const QString &root, const LoadedModel &model)
{
    const QString dir = qualcommStageDir(model, root);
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

StagedModel stageQualcommModel(SecurityHost *host, const QString &root, const LoadedModel &model, const std::function<bool()> &cancelled)
{
    StagedModel out;
    const auto fail = [&](const QString &why) {
        out.ok = false;
        out.error = why;
        return out;
    };
    // The model's id becomes a folder name, so it has to be a plain one.
    if (isStrictPackPath(model.name) == false || model.name.contains(QLatin1Char('/')))
        return fail(QStringLiteral("the model's name isn't a plain name"));
    if (model.files.isEmpty() || model.dir.isEmpty())
        return fail(QStringLiteral("the model lists no files"));
    for (const PinnedFile &f : model.files)
        if (f.size <= 0 || f.sha256.size() != 64 || !isStrictPackPath(f.name) || f.name.contains(QLatin1Char('/')))
            return fail(QStringLiteral("the model's file list isn't valid"));
    const QString base = syntheonBase(root);
    const QString top = machineNpuCacheRoot(root);
    const QString models = qualcommStageRoot(root);
    const QString dir = qualcommStageDir(model, root);
    for (const QString &p : {base, top, models})
        if (fs::isLinkOrReparsePoint(p))
            return fail(QStringLiteral("Syntheon's NPU folder is a link, so it isn't used."));
    if (host) {
        QString why;
        if (!ensureSecureFolder(*host, base, true, &why) || !ensureSecureFolder(*host, top, true, &why))
            return fail(why);
    }
    if (!QDir().mkpath(dir))
        return fail(QStringLiteral("Couldn't make Syntheon's NPU model folder."));
    if (const QString why = verifyQualcommStageFolder(host, root, model); !why.isEmpty())
        return fail(QStringLiteral("Syntheon's NPU model folder has the wrong permissions, so it isn't used. %1").arg(why));

    QStringList wanted;
    for (const PinnedFile &f : model.files) {
        wanted << f.name;
        const QString dest = dir + QLatin1Char('/') + f.name;
        bool stopped = false;
        if (fileMatchesPin(dest, f, cancelled, &stopped))
            continue;
        if (stopped) {
            out.stopped = true;
            return fail(QStringLiteral("stopped"));
        }
        const QString why = copyPinned(model.dir + QLatin1Char('/') + f.name, dest, f, cancelled, &stopped);
        if (stopped) {
            out.stopped = true;
            return fail(QStringLiteral("stopped"));
        }
        if (!why.isEmpty())
            return fail(why);
    }
    // Anything else in the folder (an earlier pack's file, a half-made copy) goes; a folder inside it is left alone.
    for (const QFileInfo &fi : QDir(dir).entryInfoList(QDir::Files | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)) {
        if (!wanted.contains(fi.fileName())) {
            if (fs::isLinkOrReparsePoint(fi.absoluteFilePath()))
                fs::removeLinkItself(fi.absoluteFilePath());
            else
                QFile::remove(fi.absoluteFilePath());
        }
    }
    out.ok = true;
    out.model = model;
    out.model.dir = dir;
    out.model.path = dir + QLatin1Char('/') + model.files.first().name;
    return out;
}

int pruneQualcommStaging(const QString &root, const QStringList &keepDirs)
{
    const QString models = qualcommStageRoot(root);
    if (fs::isLinkOrReparsePoint(models))
        return 0;
    QStringList keep;
    for (const QString &k : keepDirs)
        keep << QFileInfo(k).fileName();
    int removed = 0;
    for (const QFileInfo &fi : QDir(models).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System)) {
        if (keep.contains(fi.fileName()))
            continue;
        const QString path = fi.absoluteFilePath();
        if (fs::isLinkOrReparsePoint(path))
            removed += fs::removeLinkItself(path);
        else if (fs::removeTreeNoFollow(path))
            ++removed;
    }
    return removed;
}

bool removeQualcommStaging(SecurityHost *host, const QString &root, QString *error)
{
    const QString models = qualcommStageRoot(root);
    // Nothing is deleted below a link: not Syntheon's folder, not the npu-cache folder, not the models folder itself (a link there goes
    // as a link, below). The same rule the start-up cleanup of the runtimes folder follows.
    for (const QString &p : {syntheonBase(root), machineNpuCacheRoot(root)}) {
        if (fs::isLinkOrReparsePoint(p)) {
            if (error)
                *error = QStringLiteral("%1 is a link, so the NPU model copies below it weren't cleared.").arg(QDir::toNativeSeparators(p));
            return false;
        }
    }
    if (!QFileInfo::exists(models) && !QFileInfo(models).isSymLink())
        return true;
    if (fs::isLinkOrReparsePoint(models)) {
        fs::removeLinkItself(models);   // the link only
        return true;
    }
    // An elevated delete is only run in a folder that is what it should be.
    if (host) {
        const QString why = verifyFolderChain(*host, syntheonBase(root), models, 2);
        if (!why.isEmpty()) {
            if (error)
                *error = QStringLiteral("Syntheon's NPU model folder has the wrong permissions, so it wasn't cleared. %1").arg(why);
            return false;
        }
    }
    return fs::removeTreeNoFollow(models);
}

} // namespace sb::npu
