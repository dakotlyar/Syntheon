// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QString>

namespace sb {

// Drops the credentials, query and fragment of every URL in `text` (Phase 4d M1).
QString redactUrls(const QString &text);

// What may leave this PC in a result file (Phase 5 §16 rule 5): URLs through
// redactUrls(), and the user's home folder written as "~" ("%USERPROFILE%" on
// Windows). `home` is only for tests; by default it is QDir::homePath().
QString redactPaths(const QString &text, const QString &home = QString());

} // namespace sb
