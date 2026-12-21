// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/safe_output.h"

#include "core/fs_util.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QUuid>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cstdio>
#endif

namespace sb::fs {

namespace {

QString randomName(const QString &prefix)
{
    return prefix + QUuid::createUuid().toString(QUuid::Id128) + QStringLiteral(".tmp");
}

// The folder and the target, as checks: "" if fine.
QString checkPlace(const QFileInfo &target)
{
    const QFileInfo folder(target.absolutePath());
    if (!folder.exists() || !folder.isDir())
        return QStringLiteral("The folder for the output file doesn't exist: %1").arg(folder.absoluteFilePath());
    if (isLinkOrReparsePoint(folder.absoluteFilePath()))
        return QStringLiteral("The output folder is a link; Syntheon won't write through it: %1").arg(folder.absoluteFilePath());
    if (isLinkOrReparsePoint(target.absoluteFilePath()))
        return QStringLiteral("The output file is a link; Syntheon won't write through it: %1").arg(target.absoluteFilePath());
    if (target.exists() && !target.isFile())
        return QStringLiteral("The output path isn't a regular file: %1").arg(target.absoluteFilePath());
    return {};
}

bool renameOver(const QString &from, const QString &to)
{
#ifdef Q_OS_WIN
    return MoveFileExW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(from).utf16()),
                       reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(to).utf16()),
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    return std::rename(QFile::encodeName(from).constData(), QFile::encodeName(to).constData()) == 0;
#endif
}

} // namespace

QString checkOutputTarget(const QString &path)
{
    if (path.isEmpty())
        return QStringLiteral("No output file was given.");
    const QFileInfo target(path);
    if (const QString problem = checkPlace(target); !problem.isEmpty())
        return problem;
    // Can the folder be written? A probe with a random name, never the target itself.
    const QString probe = QDir(target.absolutePath()).filePath(randomName(QStringLiteral(".syntheon-probe-")));
    QFile f(probe);
    if (!f.open(QIODevice::WriteOnly | QIODevice::NewOnly))
        return QStringLiteral("Can't write to the output folder: %1").arg(target.absolutePath());
    f.close();
    QFile::remove(probe);
    return {};
}

QString writeOutputFile(const QString &path, const QByteArray &data)
{
    const QFileInfo target(path);
    if (const QString problem = checkPlace(target); !problem.isEmpty())
        return problem;
    const QString temp = QDir(target.absolutePath()).filePath(randomName(QStringLiteral(".syntheon-out-")));
    QFile f(temp);
    if (!f.open(QIODevice::WriteOnly | QIODevice::NewOnly))
        return QStringLiteral("Can't create a file in the output folder: %1").arg(target.absolutePath());
    const bool written = f.write(data) == data.size() && f.flush();
    f.close();
    if (!written || !syncFile(temp)) {
        QFile::remove(temp);
        return QStringLiteral("Couldn't write the output file (is the disk full?): %1").arg(target.absoluteFilePath());
    }
    // The target could have become a link since the check; look once more, right before the rename.
    if (isLinkOrReparsePoint(target.absoluteFilePath()) || !renameOver(temp, target.absoluteFilePath())) {
        QFile::remove(temp);
        return QStringLiteral("Couldn't put the output file in place: %1").arg(target.absoluteFilePath());
    }
    return {};
}

} // namespace sb::fs
