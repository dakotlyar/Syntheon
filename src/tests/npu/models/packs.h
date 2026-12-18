// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The NPU model packs (Phase 4d design §2, §3.2): one pinned manifest per
// vendor, shipped inside the app, and the one URL rule every download source
// (GitHub, a mirror, a Settings override) follows:
//
//   <base>/<tag>/<asset>      asset = the manifest path with "/" turned into "__"
//
// This is the only place a pack is named. The Intel manifest's bytes and pin
// are frozen (Constitution article 4): tst_npu_packs fails if either moves.

#include "tests/npu/ids.h"
#include "tests/npu/models/manifest.h"

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QUrl>

#include <optional>

namespace sb::npu {

struct PackPin {
    NpuVendor vendor;
    QString tag;               // the release tag: "intel-2"
    QString manifestSha256;    // the frozen pin, 64 lower-case hex
    QString manifestResource;  // ":/syntheon/npu-packs/intel-2.json", the exact manifest bytes
};

// A pack whose pin isn't frozen yet: 64 zeros. loadPack() fails closed on it, so the pack can't be fetched or used.
bool isPlaceholderPin(const PackPin &pin);

// The pin for a vendor, or nullptr when that vendor has no pack yet.
const PackPin *packFor(NpuVendor vendor);

// The release tags of every pack this build knows ("intel-2"): what half-done downloads are kept for.
QStringList currentPackTags();

// The embedded manifest bytes for a pin (empty if the resource is missing).
QByteArray embeddedManifest(const PackPin &pin);

// A pack ready to download: the tag plus a manifest that has been checked
// against its pin and parsed. Tests build one directly from fixture bytes.
struct Pack {
    QString tag;
    Manifest manifest;
};

// Hashes the embedded manifest, requires it to equal the pin, and parses it.
// nullopt (and *error) on any mismatch: the pack then fails closed.
std::optional<Pack> loadPack(const PackPin &pin, QString *error);

// Parses manifest bytes that a caller already trusts (a test fixture).
std::optional<Pack> packFromBytes(const QString &tag, const QByteArray &manifestBytes, QString *error);

// The same URL with user info, query and fragment taken out: the only form that may reach a
// message, a Details box or a log (a signed link or a token in the address is a secret).
QString redactedUrl(const QUrl &url);
// Text that may contain URLs (Qt's error text, a typed address): each one redacted the same way.
QString redactUrls(const QString &text);

// "intel/classify/resnet50-int8/1/resnet50.xml" -> "intel__classify__resnet50-int8__1__resnet50.xml".
// Refuses (empty string, *error set) a path that already contains "__", has a
// character outside [A-Za-z0-9._-/], is empty, absolute, or has an empty,
// "." or ".." component.
QString assetName(const QString &path, QString *error = nullptr);

// The default pack host: GitHub release downloads of the public packs repo.
QString defaultPackBase();

// <base>/<tag>/<asset>. `base` empty = the default. Appends to the base's
// encoded path so a literal '%' in a file:// path survives. Empty QUrl if the
// asset name is refused.
QUrl assetUrl(const QString &base, const QString &tag, const QString &path);

// The Settings override / mirror must be https://host/... or file:///...
// (plain http only for a loopback host, so a local test server works).
// An empty value is fine: it means the default. Returns false and sets *error otherwise.
bool validPackSource(const QString &base, QString *error = nullptr);

} // namespace sb::npu
