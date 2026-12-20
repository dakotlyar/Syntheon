// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The NPU model-pack manifest schema (Phase 4c design §6.1, D6): a versioned
// JSON document (embedded in the app per vendor, packs.h) listing, per vendor ×
// workload, the model files with their size + SHA256. Pure (QtCore only):
// parse + validate here, the downloader verifies against it.

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>

#include <optional>

namespace sb::npu {

struct ManifestFile {
    QString path;      // "intel/classify/resnet50-int8/1/resnet50.xml" (relative to the pack root)
    qint64 size = 0;   // bytes
    QString sha256;    // 64 lower-case hex characters
};

struct ManifestModel {
    QString id;         // "resnet50-int8" (stable; the model.<workload> source)
    QString vendor;     // "intel" | "amd" | "qualcomm"
    QString workload;   // "classify" | "detect" | "llm"
    QString precision;  // "INT8" | "INT4" (text)
    QVector<ManifestFile> files;
    // Files the model needs that are zero bytes long: a manifest can't list an empty file and a release can't carry one, so only their
    // names are here ("sub/name" relative to the model's folder, one folder level at most). The engine's copy of the model creates
    // them empty (Phase 4e: AMD's LLM folder has six, and its runtime crashes without them).
    QStringList emptyFiles;
};

struct Manifest {
    int schema = 0;          // must be 1 (§6.1)
    QString pack_version;    // "1"; anchors + scores tie to this (N5)
    QVector<ManifestModel> models;
};

// Parses + validates the §6.1 manifest JSON. Returns nullopt and sets *error
// on anything malformed: not an object, an unsupported schema, a missing/empty
// pack_version, a model missing/unknown id/vendor/workload/precision, a file
// with an unsafe path (absolute, drive letter, or ".." traversal), a
// non-positive/non-integer size, or a sha256 that isn't 64 lower-case hex
// characters. sha256 strings are lower-cased on the way in (so upper-case hex
// is accepted and normalised).
std::optional<Manifest> parse(const QByteArray &json, QString *error);

// The one strict rule for a pack file path, used by parse(), assetName(), check() and
// localPath() (Phase 4d §14, L2). Allowed: [A-Za-z0-9._-] in components joined by "/".
// Refused: empty, absolute, an empty/"."/".." component, ':' or backslash (and any other
// character), "__" or '_' at the start or end of a component, a trailing '.' or ' ', and a
// Windows device name (CON, PRN, AUX, NUL, COM1-9, LPT1-9) with or without an extension.
// A manifest whose paths collide ignoring case is refused by parse().
bool isStrictPackPath(const QString &path, QString *why = nullptr);

// The models for one vendor (case-insensitive), in manifest order (N3: the
// downloader only fetches the detected vendor's files).
QVector<ManifestModel> forVendor(const Manifest &manifest, const QString &vendor);

} // namespace sb::npu
