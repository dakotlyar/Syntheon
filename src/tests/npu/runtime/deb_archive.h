// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Reading AMD's Linux runtime downloads without root or apt (Phase 4e, Linux): a .deb is an `ar` archive whose data member is a tar
// (zstd, xz or gzip inside), and AMD's XRT download is a zip of three .debs. Two archive formats for the installer:
//
//   "deb"     the pinned file is a .deb; its members are the data tar's names without the leading "./"
//   "debzip"  the pinned file is a zip of .debs; its members are the names of every .deb's data tar, together (the .debs don't overlap)
//
// Only the listed members are unpacked, into the folder the installer gives, with the system's own tar by absolute path (never -P, no
// owner), the compressor named by absolute path too, and a clean environment. The .deb's data member is streamed into tar from the
// file, so a 2.4 GB data tar is never written out a second time. A zip's .debs are unpacked with unzip into a folder of their own that
// is removed again. A PC without tar, the compressor or unzip gets a sentence that says which one.
#include "tests/npu/runtime/runtime_installer.h"

#include <QString>

#include <memory>

namespace sb::npu {

// A .deb's data member: its name ("data.tar.zst"), where its bytes start in the file and how many. False and *error for a file that
// isn't a .deb or has no data member.
bool debDataMember(const QString &deb, QString *name, qint64 *offset, qint64 *size, QString *error);

struct DebTools {
    QString tar, zstd, xz, gzip, unzip;   // absolute paths; empty = not on this PC
};
// The tools on this PC, looked for by absolute path in /usr/bin and /bin.
DebTools findDebTools();

// Wraps `other` (the plain tar/zip archiver): "deb" and "debzip" are handled here, every other format goes to `other`.
std::unique_ptr<Archiver> makeDebArchiver(std::unique_ptr<Archiver> other, const DebTools &tools);

} // namespace sb::npu
