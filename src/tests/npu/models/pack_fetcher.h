// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The NPU pack downloader (Phase 4d design §3.3, §3.4). It replaces the 4c
// NpuDownloader: the manifest is embedded and pinned (packs.h), so there is no
// manifest request; every file comes from <base>/<tag>/<asset>.
//
//  - Bytes land in <cache>/npu-models/.incoming/<tag>/<asset>.part, never at
//    the final path. A dropped connection leaves the .part; the next fetch
//    re-hashes it and sends "Range: bytes=N-" to the original URL (a fresh
//    redirect, so an expired signed link doesn't matter). A 200 in answer to a
//    Range request starts the file again.
//  - A file is renamed into <cache>/npu-models/<pack_version>/<path> only when
//    its size and SHA256 match the manifest. Anything else fails closed.
//  - Cancel deletes the .part (also while still connecting). Files already
//    verified stay.
//
// Synchronous, with a cancel predicate and a progress callback, run on a
// worker thread (it spins a local event loop). No settings or storage
// dependency: the caller passes the source and the cache root.

#include "tests/npu/engine/engine.h"
#include "tests/npu/models/packs.h"

#include <QDateTime>
#include <QString>
#include <QStringList>
#include <QVector>

#include <QUrl>

#include <functional>

namespace sb::npu {

enum class FetchError {
    None,
    Cancelled,
    Offline,       // DNS, connect, stall, dropped connection
    ProxyAuth,     // 407
    Refused,       // HTTP 4xx/5xx, or the file isn't there
    WrongFile,     // size cap or SHA256 mismatch (captive portal, tampering)
    Certificate,   // TLS handshake failed
    DiskSpace,
    Local,         // cache folder or write failure
    Config,        // bad source address, unsafe path, unknown vendor
};

struct FetchProgress {
    qint64 doneBytes = 0;    // verified or received so far, across the whole pack
    qint64 totalBytes = 0;
    int fileIndex = 0;       // 1-based, the file being fetched
    int fileCount = 0;
    QString file;            // its manifest path
};

struct FetchResult {
    bool ok = false;
    FetchError kind = FetchError::None;
    QString message;                  // what the user reads: first line, then at most one more
    QString detail;                   // URL and Qt's error text, for the run log only
    QVector<ManifestModel> models;    // the vendor's models (set when ok)
};

// What is on disk, without the network (a size check, then a re-hash).
struct PackStatus {
    bool complete = false;           // every file is present and verified
    int missingFiles = 0;
    qint64 totalBytes = 0;
    qint64 missingBytes = 0;
    QStringList damagedPaths;        // check(): files that are there but fail their hash (full paths)
};

// The engine's view of one pack model: its id, precision, the first file's path and folder, and every file as the manifest pins it
// (bare name, size, SHA-256). Nothing is read from the disk.
LoadedModel loadedModelFor(const class PackFetcher &fetcher, const ManifestModel &model);

class PackFetcher
{
public:
    // base: the Settings override or a mirror ("" = the GitHub default).
    // cacheRoot: the app data location (Storage::dataDir()).
    PackFetcher(Pack pack, QString base, QString cacheRoot);

    const Pack &pack() const { return m_pack; }

    // Where each file comes from, when it isn't <base>/<tag>/<asset> (the vendor runtimes' archives, which sit
    // on the vendors' own pages). `base` still names the source in messages and must itself be valid.
    void setUrlResolver(std::function<QUrl(const ManifestFile &)> resolver) { m_resolver = std::move(resolver); }

    // Test seams.
    void setStallTimeoutMs(int ms) { m_stallMs = ms; }
    void setProgressIntervalMs(int ms) { m_progressMs = ms; }
    void setFreeSpaceProbe(std::function<qint64(const QString &)> probe) { m_freeSpace = std::move(probe); }

    // The final path of a manifest file: <cache>/npu-models/<pack_version>/<path>.
    QString localPath(const ManifestFile &file) const;

    // Which of `vendor`'s files are missing or damaged. No network. `cancelled`
    // is polled while hashing; a cancel returns complete=false.
    PackStatus check(const QString &vendor, const std::function<bool()> &cancelled = {}) const;

    // The same, by size alone (no hashing): fast enough for pressing Start. A file
    // changed without changing its size is only caught by check() and by fetch().
    PackStatus quickCheck(const QString &vendor) const;

    // Download and verify whatever is missing (cached files are re-hashed and
    // reused). Fail-closed.
    FetchResult fetch(const QString &vendor, const std::function<bool()> &cancelled = {},
                      const std::function<void(const FetchProgress &)> &progress = {});

    // Deletes .incoming content for tags not in `currentTags`, and .part files
    // older than `maxAgeDays`. Run once at app start.
    static void cleanStale(const QString &cacheRoot, const QStringList &currentTags, int maxAgeDays = 7,
                           const QDateTime &now = QDateTime::currentDateTime());

    // Makes Qt use the system proxy settings. Call once at app start.
    static void useSystemProxy();

    // The user-facing message for a failure (§3.4). `base` is the source override
    // ("" = GitHub, whose hosts the messages then name). `extra` is the full text for
    // the kinds that carry their own (DiskSpace, Local, Config).
    static FetchResult describeFailure(FetchError kind, const QString &base, const QString &detail, int status = 0,
                                       const QString &extra = {});

private:
    FetchResult fetchImpl(const QString &vendor, const std::function<bool()> &cancelled,
                          const std::function<void(const FetchProgress &)> &progress);
    QString partPath(const QString &path) const;
    QString incomingDir() const;
    void removePart(const QString &path) const;

    Pack m_pack;
    QString m_base;
    QString m_cacheRoot;
    int m_stallMs = 30000;
    int m_progressMs = 1000;
    std::function<qint64(const QString &)> m_freeSpace;
    std::function<QUrl(const ManifestFile &)> m_resolver;
};

} // namespace sb::npu
