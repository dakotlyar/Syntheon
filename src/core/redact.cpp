// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/redact.h"

#include <QDir>
#include <QRegularExpression>

namespace sb {

QString redactUrls(const QString &text)
{
    static const QRegularExpression re(QStringLiteral("([A-Za-z][A-Za-z0-9+.-]*://)(?:[^/\\s@]*@)?([^\\s?#'\"]*)(?:[?#][^\\s'\"]*)?"));
    QString out = text;
    return out.replace(re, QStringLiteral("\\1\\2"));
}

QString redactPaths(const QString &text, const QString &homeOverride)
{
    QString out = redactUrls(text);
    QString home = homeOverride.isEmpty() ? QDir::homePath() : homeOverride;
    while (home.size() > 1 && (home.endsWith(u'/') || home.endsWith(u'\\')))
        home.chop(1);
    if (home.size() < 2)  // "/" or nothing: there is no user folder to hide
        return out;
#ifdef Q_OS_WIN
    const QString token = QStringLiteral("%USERPROFILE%");
    // Both separators, any case, and the native form of the same folder.
    for (const QString &form : {home, QDir::toNativeSeparators(home), QDir::fromNativeSeparators(home)}) {
        // The folder must end there: "C:\Users\ann" is not the start of "C:\Users\annabel".
        const QRegularExpression re(QRegularExpression::escape(form) + QStringLiteral("(?=[\\\\/]|$|[^A-Za-z0-9_.-])"),
                                    QRegularExpression::CaseInsensitiveOption);
        out.replace(re, token);
    }
#else
    const QString token = QStringLiteral("~");
    const QRegularExpression re(QRegularExpression::escape(home) + QStringLiteral("(?=/|$|[^A-Za-z0-9_.-])"));
    out.replace(re, token);
#endif
    return out;
}

} // namespace sb
