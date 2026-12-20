// SPDX-License-Identifier: GPL-3.0-or-later
#include "tests/npu/engine/model_staging.h"

#include "core/fs_util.h"
#include "tests/npu/models/manifest.h"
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

QString stagingRoot(const QString &vendor, const QString &root)
{
    return machineNpuCacheRoot(root) + QStringLiteral("/models/") + vendor;
}

QString stagingDir(const QString &vendor, const LoadedModel &model, const QString &root)
{
    QCryptographicHash h(QCryptographicHash::Sha256);
    QVector<PinnedFile> files = model.files;
    std::sort(files.begin(), files.end(), [](const PinnedFile &a, const PinnedFile &b) { return a.name < b.name; });
    for (const PinnedFile &f : std::as_const(files)) {
        addField(h, "file", f.name);
        addField(h, "size", QString::number(f.size));
        addField(h, "sha256", f.sha256);
    }
    // The zero-byte files are part of what the copy is (a pack that adds one is a different copy).
    QStringList empties = model.emptyFiles;
    std::sort(empties.begin(), empties.end());
    for (const QString &name : std::as_const(empties))
        addField(h, "empty", name);
    return stagingRoot(vendor, root) + QLatin1Char('/') + model.name + QLatin1Char('-') + QString::fromLatin1(h.result().toHex().left(16));
}

QString verifyStagingFolder(SecurityHost *host, const QString &root, const QString &vendor, const LoadedModel &model)
{
    const QString dir = stagingDir(vendor, model, root);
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

StagedModel stageModel(SecurityHost *host, const QString &root, const QString &vendor, const LoadedModel &model, const std::function<bool()> &cancelled)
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
        // A bare name, or one folder down ("cache/txn_bins.zip"): each part passes the strict path rule.
        if (f.size <= 0 || f.sha256.size() != 64 || !isStrictPackPath(f.name) || f.name.count(QLatin1Char('/')) > 1)
            return fail(QStringLiteral("the model's file list isn't valid"));
    for (const QString &name : model.emptyFiles)
        if (!isStrictPackPath(name) || name.count(QLatin1Char('/')) > 1 || model.files.end() != std::find_if(model.files.begin(), model.files.end(), [&](const PinnedFile &f) { return f.name == name; }))
            return fail(QStringLiteral("the model's list of empty files isn't valid"));
    const QString base = syntheonBase(root);
    const QString top = machineNpuCacheRoot(root);
    const QString models = machineNpuCacheRoot(root) + QStringLiteral("/models");
    const QString dir = stagingDir(vendor, model, root);
    for (const QString &p : {base, top, models, stagingRoot(vendor, root)})
        if (fs::isLinkOrReparsePoint(p))
            return fail(QStringLiteral("Syntheon's NPU folder is a link, so it isn't used."));
    if (host) {
        QString why;
        if (!ensureSecureFolder(*host, base, true, &why) || !ensureSecureFolder(*host, top, true, &why))
            return fail(why);
    }
    if (!QDir().mkpath(dir))
        return fail(QStringLiteral("Couldn't make Syntheon's NPU model folder."));
    if (const QString why = verifyStagingFolder(host, root, vendor, model); !why.isEmpty())
        return fail(QStringLiteral("Syntheon's NPU model folder has the wrong permissions, so it isn't used. %1").arg(why));

    QStringList wanted;
    for (const PinnedFile &f : model.files) {
        wanted << f.name;
        const QString dest = dir + QLatin1Char('/') + f.name;
        bool stopped = false;
        if (f.name.contains(QLatin1Char('/'))) {
            const QString sub = QFileInfo(dest).absolutePath();
            if (fs::isLinkOrReparsePoint(sub))
                fs::removeLinkItself(sub);   // never written through
            if (!QDir().mkpath(sub))
                return fail(QStringLiteral("Couldn't make Syntheon's NPU model folder."));
        }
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
    // The zero-byte files the model needs, made empty here: an existing one that isn't empty (or is a link) is replaced.
    for (const QString &name : model.emptyFiles) {
        wanted << name;
        const QString dest = dir + QLatin1Char('/') + name;
        if (name.contains(QLatin1Char('/'))) {
            const QString sub = QFileInfo(dest).absolutePath();
            if (fs::isLinkOrReparsePoint(sub))
                fs::removeLinkItself(sub);
            if (!QDir().mkpath(sub))
                return fail(QStringLiteral("Couldn't make Syntheon's NPU model folder."));
        }
        const QFileInfo fi(dest);
        if (fi.exists() && !fs::isLinkOrReparsePoint(dest) && fi.isFile() && fi.size() == 0)
            continue;
        if (fs::isLinkOrReparsePoint(dest))
            fs::removeLinkItself(dest);
        else
            QFile::remove(dest);
        QFile f(dest);
        if (!f.open(QIODevice::WriteOnly | QIODevice::NewOnly))
            return fail(QStringLiteral("a copy of %1 can't be made").arg(name));
    }
    // Anything else in the folder (an earlier pack's file, a half-made copy, a folder nobody listed) goes, links as links. The model is
    // opened as a folder by some engines, so a stray file in it is something they could read. A folder the model does list is walked once.
    const std::function<void(const QString &, const QString &)> clean = [&](const QString &folder, const QString &rel) {
        for (const QFileInfo &fi : QDir(folder).entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)) {
            const QString name = rel + fi.fileName();
            const QString path = fi.absoluteFilePath();
            if (fs::isLinkOrReparsePoint(path)) {
                fs::removeLinkItself(path);
            } else if (fi.isDir()) {
                bool listed = false;
                for (const QString &w : std::as_const(wanted))
                    listed = listed || w.startsWith(name + QLatin1Char('/'));
                if (listed && rel.isEmpty())
                    clean(path, name + QLatin1Char('/'));
                else
                    fs::removeTreeNoFollow(path);
            } else if (!wanted.contains(name)) {
                QFile::remove(path);
            }
        }
    };
    clean(dir, QString());
    out.ok = true;
    out.model = model;
    out.model.dir = dir;
    out.model.path = dir + QLatin1Char('/') + model.files.first().name;
    return out;
}

int pruneStaging(const QString &root, const QString &vendor, const QStringList &keepDirs)
{
    const QString models = stagingRoot(vendor, root);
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

bool removeStaging(SecurityHost *host, const QString &root, const QString &vendor, QString *error)
{
    const QString models = stagingRoot(vendor, root);
    // Nothing is deleted below a link: not Syntheon's folder, not the npu-cache folder, not the models folder (a link at the vendor's
    // folder goes as a link, below). The same rule the start-up cleanup of the runtimes folder follows.
    for (const QString &p : {syntheonBase(root), machineNpuCacheRoot(root), machineNpuCacheRoot(root) + QStringLiteral("/models")}) {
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
