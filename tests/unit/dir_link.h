// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QString>

#ifdef Q_OS_UNIX
#include <unistd.h>
#endif
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace sb::testing {

// Makes `link` a directory link to `target`: a symbolic link on Unix, a
// junction on Windows (QFile::link would create a .lnk shortcut file there,
// and symlinks need Developer Mode; junctions need neither). Returns false if
// the platform refuses, so tests can QSKIP instead of failing.
inline bool makeDirLink(const QString &target, const QString &link)
{
#ifdef Q_OS_WIN
    // cmd.exe by its full path under the system folder, never found through PATH.
    QProcess p;
    p.start(qEnvironmentVariable("SystemRoot", QStringLiteral("C:\\Windows")) + QStringLiteral("\\System32\\cmd.exe"), {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"),
                                    QDir::toNativeSeparators(link), QDir::toNativeSeparators(target)});
    if (!p.waitForFinished(15000) || p.exitCode() != 0)
        return false;
    const QFileInfo fi(link);
    return fi.isJunction() || fi.isSymLink();
#else
    return ::symlink(QFile::encodeName(target).constData(), QFile::encodeName(link).constData()) == 0;
#endif
}

// Makes `link` a symbolic link to the file `target`: a symlink on Unix; on Windows CreateSymbolicLinkW without
// administrator rights, which only works with Developer Mode on (QFile::link would make a .lnk shortcut, which is
// not a link to anything the product looks at). Returns false if the platform refuses, so tests can QSKIP.
inline bool makeFileLink(const QString &target, const QString &link)
{
#ifdef Q_OS_WIN
    const QString t = QDir::toNativeSeparators(target), l = QDir::toNativeSeparators(link);
    // 0x2 = SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE
    if (!CreateSymbolicLinkW(reinterpret_cast<const wchar_t *>(l.utf16()), reinterpret_cast<const wchar_t *>(t.utf16()), 0x2))
        return false;
    return QFileInfo(link).isSymbolicLink();
#else
    return ::symlink(QFile::encodeName(target).constData(), QFile::encodeName(link).constData()) == 0;
#endif
}

} // namespace sb::testing
