// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QByteArray>
#include <QString>

namespace sb::fs {

// The `-o` file of a command-line run. The app may be running as an
// administrator, so the output is never written through a link:
//  - the folder and the target must not be a symbolic link, a junction or a
//    reparse point, and the target must be a plain file (or not exist yet);
//  - the check before the run creates and deletes a random-named probe in the
//    folder; it never creates, opens or truncates the target;
//  - the final write goes to an exclusive-create temp file in the same folder,
//    then a rename over the target. (QSaveFile follows a link; this doesn't.)
// Both return an empty string on success, else why not (no folder names the
// caller's user in a way that matters: the message carries the path it was given).
QString checkOutputTarget(const QString &path);
QString writeOutputFile(const QString &path, const QByteArray &data);

} // namespace sb::fs
