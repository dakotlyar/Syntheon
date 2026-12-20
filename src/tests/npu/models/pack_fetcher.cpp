// SPDX-License-Identifier: GPL-3.0-or-later
#include "tests/npu/models/pack_fetcher.h"

#include "core/fs_util.h"

#include <QByteArrayView>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkProxyFactory>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QStorageInfo>
#include <QTimer>
#include <QUrl>

#include <utility>

namespace sb::npu {

namespace {

constexpr int kMaxRedirects = 5;
constexpr qint64 kLocalChunk = 256 * 1024;

QString mb(qint64 bytes)
{
    return QStringLiteral("%1 MB").arg((bytes + 999999) / 1000000);
}

// The SHA256 of a file on disk as lower-case hex; empty if unreadable or the
// caller cancelled mid-hash (a Stop must land while hashing a large model).
QByteArray sha256HexFile(const QString &path, const std::function<bool()> &cancelled)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    char buf[64 * 1024];
    while (true) {
        const qint64 n = f.read(buf, qint64(sizeof buf));
        if (n <= 0)
            break;
        hash.addData(QByteArrayView(buf, qsizetype(n)));
        if (cancelled && cancelled())
            return {};
    }
    return hash.result().toHex();
}

bool isDefaultSource(const QString &base)
{
    return base.trimmed().isEmpty();
}

// The host to name in "Can't reach …".
QString sourceHost(const QString &base)
{
    if (isDefaultSource(base))
        return QStringLiteral("github.com");
    const QString host = QUrl(base.trimmed()).host();
    return host.isEmpty() ? QStringLiteral("the download address") : host;
}

const QString kBothHostsHint =
    QStringLiteral("The network must allow github.com and release-assets.githubusercontent.com.");

} // namespace

FetchResult PackFetcher::describeFailure(FetchError kind, const QString &base, const QString &detail, int status,
                                         const QString &extra)
{
    FetchResult r;
    r.kind = kind;
    r.detail = detail;
    const bool dflt = isDefaultSource(base);
    switch (kind) {
    case FetchError::Cancelled:
        r.message = QStringLiteral("Cancelled");
        break;
    case FetchError::Offline:
        r.message = QStringLiteral("Can't reach %1. Check your connection.").arg(sourceHost(base));
        if (dflt)
            r.message += QLatin1Char('\n') + kBothHostsHint;
        break;
    case FetchError::ProxyAuth:
        r.message = QStringLiteral("Your network's proxy needs a sign-in that Syntheon can't do.");
        break;
    case FetchError::Refused:
        r.message = status > 0 ? QStringLiteral("The download server refused the file (%1).").arg(status)
                               : QStringLiteral("The download server doesn't have the file.");
        r.message += dflt && (status == 403 || status == 0)
            ? QLatin1Char('\n') + kBothHostsHint
            : QStringLiteral("\nIf this keeps happening, a newer Syntheon may use a new address.");
        break;
    case FetchError::WrongFile:
        r.message = QStringLiteral("The file that arrived isn't the right one. You may need to sign in to this network.");
        break;
    case FetchError::Certificate:
        r.message = QStringLiteral("The server's certificate isn't trusted, so nothing was downloaded.");
        r.message += dflt
            ? QStringLiteral("\nThis PC may not be allowed to update its list of certificate authorities.")
            : QStringLiteral("\nThe address is %1.").arg(sourceHost(base));
        break;
    case FetchError::DiskSpace:
    case FetchError::Local:
    case FetchError::Config:
        r.message = extra;
        break;
    case FetchError::None:
        break;
    }
    return r;
}

namespace {

// Where the received bytes go: the .part file, hashed as they arrive.
struct Sink {
    QString partPath;
    qint64 expected = 0;   // the manifest size
    qint64 received = 0;   // bytes in the .part (including a primed prefix)
    QCryptographicHash hash{QCryptographicHash::Sha256};
    QFile file;
    QString error;
    bool oversize = false;

    bool openAppend()
    {
        file.setFileName(partPath);
        return file.open(QIODevice::WriteOnly | QIODevice::Append);
    }
    // Start the file again (a 200 in answer to a Range request, or a bad part).
    bool restart()
    {
        if (file.isOpen())
            file.close();
        hash.reset();
        received = 0;
        file.setFileName(partPath);
        return file.open(QIODevice::WriteOnly | QIODevice::Truncate);
    }
    // Returns false on over-size or a write failure (error/oversize set).
    bool write(const QByteArray &chunk)
    {
        if (chunk.isEmpty())
            return true;
        if (received + chunk.size() > expected) {
            oversize = true;
            return false;
        }
        if (file.write(chunk) != chunk.size()) {
            error = QStringLiteral("writing %1 failed: %2").arg(partPath, file.errorString());
            return false;
        }
        hash.addData(chunk);
        received += chunk.size();
        return true;
    }
};

// True if `path` or any folder between <cache>/npu-models and it is a symbolic link, a junction
// or another reparse point (Phase 4d §14, L1): nothing under npu-models/ is ever followed.
// A symbolic link or a junction: the two ways a folder name can point somewhere else. Other Windows reparse
// points (a cloud-sync placeholder from OneDrive or Nextcloud Files On-Demand) are ordinary files and folders.
bool isRealLink(const QString &path)
{
    const QFileInfo fi(path);
    return fi.isSymbolicLink() || fi.isJunction();
}

bool hasLinkUnder(const QString &cacheRoot, const QString &path)
{
    const QString top = QDir(cacheRoot).filePath(QStringLiteral("npu-models"));
    if (isRealLink(top))
        return true;
    const QString rel = QDir(top).relativeFilePath(path);
    if (rel.startsWith(QStringLiteral("..")))
        return true;   // not under it at all
    QString cur = top;
    for (const QString &part : rel.split(QLatin1Char('/'), Qt::SkipEmptyParts)) {
        cur += QLatin1Char('/') + part;
        if (isRealLink(cur))
            return true;
    }
    return false;
}

} // namespace

PackFetcher::PackFetcher(Pack pack, QString base, QString cacheRoot)
    : m_pack(std::move(pack)), m_base(std::move(base)), m_cacheRoot(std::move(cacheRoot))
{
    m_base = m_base.trimmed();
}

void PackFetcher::useSystemProxy()
{
    QNetworkProxyFactory::setUseSystemConfiguration(true);
}

QString PackFetcher::localPath(const ManifestFile &file) const
{
    if (!isStrictPackPath(file.path))
        return {};
    return QDir(m_cacheRoot).filePath(QStringLiteral("npu-models/") + m_pack.manifest.pack_version
                                      + QLatin1Char('/') + file.path);
}

QString PackFetcher::incomingDir() const
{
    return QDir(m_cacheRoot).filePath(QStringLiteral("npu-models/.incoming/") + m_pack.tag);
}

QString PackFetcher::partPath(const QString &path) const
{
    return incomingDir() + QLatin1Char('/') + assetName(path) + QStringLiteral(".part");
}

void PackFetcher::removePart(const QString &path) const
{
    QFile::remove(path);
    // Tidy up the now-empty tag folder and .incoming (rmdir only removes empty ones).
    QDir().rmdir(incomingDir());
    QDir().rmdir(QDir(m_cacheRoot).filePath(QStringLiteral("npu-models/.incoming")));
}

PackStatus PackFetcher::check(const QString &vendor, const std::function<bool()> &cancelled) const
{
    PackStatus st;
    for (const ManifestModel &model : forVendor(m_pack.manifest, vendor)) {
        for (const ManifestFile &file : model.files) {
            st.totalBytes += file.size;
            const QString target = localPath(file);
            bool good = false;
            // A link anywhere under npu-models/ is never followed: the file counts as not there.
            const bool linked = target.isEmpty() || hasLinkUnder(m_cacheRoot, target);
            if (!linked && QFileInfo(target).size() == file.size && QFile::exists(target)) {
                const QByteArray digest = sha256HexFile(target, cancelled);
                if (cancelled && cancelled())
                    return st;   // incomplete
                good = digest == file.sha256;
                if (!good)
                    st.damagedPaths.append(target);
            }
            if (!good) {
                ++st.missingFiles;
                st.missingBytes += file.size;
            }
        }
    }
    st.complete = st.totalBytes > 0 && st.missingFiles == 0;
    return st;
}

PackStatus PackFetcher::quickCheck(const QString &vendor) const
{
    PackStatus st;
    for (const ManifestModel &model : forVendor(m_pack.manifest, vendor)) {
        for (const ManifestFile &file : model.files) {
            st.totalBytes += file.size;
            const QString target = localPath(file);
            const QFileInfo fi(target);
            if (target.isEmpty() || hasLinkUnder(m_cacheRoot, target) || !fi.exists() || fi.size() != file.size) {
                ++st.missingFiles;
                st.missingBytes += file.size;
            }
        }
    }
    st.complete = st.totalBytes > 0 && st.missingFiles == 0;
    return st;
}

void PackFetcher::cleanStale(const QString &cacheRoot, const QStringList &currentTags, int maxAgeDays,
                             const QDateTime &now)
{
    const QString incomingPath = QDir(cacheRoot).filePath(QStringLiteral("npu-models/.incoming"));
    // A link at .incoming or at a tag's folder is removed as a link; nothing below it is read or deleted.
    if (isRealLink(QDir(cacheRoot).filePath(QStringLiteral("npu-models")))) {
        return;
    }
    if (isRealLink(incomingPath)) {
        sb::fs::removeLinkItself(incomingPath);
        return;
    }
    const QDir incoming(incomingPath);
    if (!incoming.exists())
        return;
    for (const QFileInfo &tagDir : incoming.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System)) {
        if (isRealLink(tagDir.absoluteFilePath())) {
            sb::fs::removeLinkItself(tagDir.absoluteFilePath());
            continue;
        }
        const bool current = currentTags.contains(tagDir.fileName());
        QDirIterator it(tagDir.absoluteFilePath(), QDir::Files | QDir::System);
        while (it.hasNext()) {
            const QFileInfo fi(it.next());
            if (!current || fi.lastModified().daysTo(now) >= maxAgeDays)
                QFile::remove(fi.absoluteFilePath());   // a link here is removed as a link
        }
        QDir().rmdir(tagDir.absoluteFilePath());
    }
    QDir().rmdir(incoming.absolutePath());
}

FetchResult PackFetcher::fetch(const QString &vendor, const std::function<bool()> &cancelled,
                               const std::function<void(const FetchProgress &)> &progress)
{
    const FetchResult r = fetchImpl(vendor, cancelled, progress);
    // Cancel leaves no partial file at all (§3.3): verified files stay, every .part goes.
    if (r.kind == FetchError::Cancelled)
        for (const QFileInfo &fi : QDir(incomingDir()).entryInfoList(QDir::Files))
            QFile::remove(fi.absoluteFilePath());
    // An empty tag folder and .incoming are never left behind (rmdir only removes empty ones).
    QDir().rmdir(incomingDir());
    QDir().rmdir(QDir(m_cacheRoot).filePath(QStringLiteral("npu-models/.incoming")));
    return r;
}

FetchResult PackFetcher::fetchImpl(const QString &vendor, const std::function<bool()> &cancelled,
                                   const std::function<void(const FetchProgress &)> &progress)
{
    const auto isCancelled = [&] { return cancelled && cancelled(); };
    if (isCancelled())
        return describeFailure(FetchError::Cancelled, m_base, QStringLiteral("cancelled"));

    if (m_cacheRoot.trimmed().isEmpty())
        return describeFailure(FetchError::Config, m_base, QStringLiteral("no cache directory is configured"), 0,
                       QStringLiteral("There's nowhere to save the NPU models."));
    QString srcError;
    if (!validPackSource(m_base, &srcError))
        return describeFailure(FetchError::Config, m_base, srcError, 0,
                       QStringLiteral("The download address must start with https:// (or be a file:// folder)."));

    const QVector<ManifestModel> models = forVendor(m_pack.manifest, vendor);
    if (models.isEmpty())
        return describeFailure(FetchError::Config, m_base,
                       QStringLiteral("the %1 pack lists no models for '%2'").arg(m_pack.tag, vendor), 0,
                       QStringLiteral("This pack has no models for this NPU."));

    // Refuse unsafe names before any I/O.
    qint64 total = 0;
    int fileCount = 0;
    for (const ManifestModel &model : models)
        for (const ManifestFile &file : model.files) {
            QString nameError;
            if (assetName(file.path, &nameError).isEmpty())
                return describeFailure(FetchError::Config, m_base, nameError, 0,
                               QStringLiteral("The pack lists a file name that isn't allowed."));
            total += file.size;
            ++fileCount;
        }

    // Nothing under npu-models/ may be a link (a symlink or junction would point a download, or a delete, elsewhere).
    for (const ManifestModel &model : models)
        for (const ManifestFile &file : model.files)
            if (hasLinkUnder(m_cacheRoot, localPath(file)) || hasLinkUnder(m_cacheRoot, partPath(file.path)))
                return describeFailure(FetchError::Local, m_base, QStringLiteral("a link under the model folder: %1").arg(file.path), 0,
                                       QStringLiteral("The NPU model folder contains a link, so Syntheon won't use it. Remove the folder from Settings."));

    // Free space: what is still needed (minus any .part already on disk) + 10%.
    if (!QDir().mkpath(QDir(m_cacheRoot).filePath(QStringLiteral("npu-models"))))
        return describeFailure(FetchError::Local, m_base, QStringLiteral("cannot create the model cache folder"), 0,
                       QStringLiteral("Couldn't create the folder for the NPU models."));
    qint64 needed = 0;
    for (const ManifestModel &model : models)
        for (const ManifestFile &file : model.files) {
            if (QFileInfo(localPath(file)).size() == file.size && QFile::exists(localPath(file)))
                continue;
            const qint64 part = QFile::exists(partPath(file.path)) ? QFileInfo(partPath(file.path)).size() : 0;
            needed += qMax<qint64>(0, file.size - qMin(part, file.size));
        }
    if (needed > 0) {
        const QString root = QDir(m_cacheRoot).filePath(QStringLiteral("npu-models"));
        const qint64 avail = m_freeSpace ? m_freeSpace(root) : QStorageInfo(root).bytesAvailable();
        const qint64 want = needed + needed / 10;
        if (avail >= 0 && avail < want)
            return describeFailure(FetchError::DiskSpace, m_base,
                           QStringLiteral("needs %1 bytes, %2 free").arg(want).arg(avail), 0,
                           QStringLiteral("Not enough space: needs %1, %2 free").arg(mb(want), mb(avail)));
    }

    QNetworkAccessManager nam;
    nam.setTransferTimeout(m_stallMs);

    qint64 doneBefore = 0;
    int index = 0;
    QElapsedTimer sinceReport;
    sinceReport.start();
    bool reportedOnce = false;
    const auto report = [&](qint64 doneInFile, const ManifestFile &file, bool force) {
        if (!progress)
            return;
        if (!force && reportedOnce && sinceReport.elapsed() < m_progressMs)
            return;
        sinceReport.restart();
        reportedOnce = true;
        FetchProgress p;
        p.doneBytes = doneBefore + doneInFile;
        p.totalBytes = total;
        p.fileIndex = index;
        p.fileCount = fileCount;
        p.file = file.path;
        progress(p);
    };

    for (const ManifestModel &model : models) {
        for (const ManifestFile &file : model.files) {
            ++index;
            if (isCancelled())
                return describeFailure(FetchError::Cancelled, m_base, QStringLiteral("cancelled"));
            const QString target = localPath(file);
            const QString part = partPath(file.path);
            report(0, file, true);

            // 1. A verified cached file is reused (re-hashed: a file changed on disk is a wrong model).
            if (QFile::exists(target)) {
                if (QFileInfo(target).size() == file.size) {
                    const QByteArray digest = sha256HexFile(target, cancelled);
                    if (isCancelled())
                        return describeFailure(FetchError::Cancelled, m_base, QStringLiteral("cancelled"));
                    if (digest == file.sha256) {
                        doneBefore += file.size;
                        continue;
                    }
                }
                QFile::remove(target);
            }

            if (!QDir().mkpath(incomingDir()) || !QDir().mkpath(QFileInfo(target).absolutePath()))
                return describeFailure(FetchError::Local, m_base, QStringLiteral("cannot create the model cache folders"), 0,
                               QStringLiteral("Couldn't create the folder for the NPU models."));

            Sink sink;
            sink.partPath = part;
            sink.expected = file.size;

            // 2. Prime the hash from a .part left by a dropped connection.
            if (QFile::exists(part)) {
                const qint64 ps = QFileInfo(part).size();
                if (ps > file.size || ps == 0) {
                    QFile::remove(part);
                } else {
                    QFile f(part);
                    bool readable = f.open(QIODevice::ReadOnly);
                    char buf[64 * 1024];
                    while (readable) {
                        const qint64 n = f.read(buf, qint64(sizeof buf));
                        if (n <= 0)
                            break;
                        sink.hash.addData(QByteArrayView(buf, qsizetype(n)));
                        sink.received += n;
                        if (isCancelled()) {
                            f.close();
                            removePart(part);
                            return describeFailure(FetchError::Cancelled, m_base, QStringLiteral("cancelled"));
                        }
                    }
                    f.close();
                    if (!readable || sink.received != ps) {
                        sink.hash.reset();
                        sink.received = 0;
                        QFile::remove(part);
                    }
                }
            }

            // 3. The network, unless the .part already holds every byte.
            const QUrl url = m_resolver ? m_resolver(file) : assetUrl(m_base, m_pack.tag, file.path);
            const bool isLocal = url.isLocalFile();
            FetchResult err;
            bool failed = false;

            if (sink.received < file.size) {
                // A Range from a local file isn't a thing: a file:// source always starts again.
                if (isLocal && sink.received > 0) {
                    sink.hash.reset();
                    sink.received = 0;
                    QFile::remove(part);
                }
                bool restartedOnce = false;
                while (true) {
                    const bool resume = sink.received > 0;
                    const bool opened = resume ? sink.openAppend() : sink.restart();
                    if (!opened)
                        return describeFailure(FetchError::Local, m_base,
                                       QStringLiteral("cannot write %1").arg(part), 0,
                                       QStringLiteral("Couldn't save the download."));

                    bool needRestart = false;   // 416, or a 200 to our Range
                    int status = 0;

                    if (isLocal) {
                        QFile src(url.toLocalFile());
                        if (!src.open(QIODevice::ReadOnly)) {
                            sink.file.close();
                            removePart(part);
                            return describeFailure(FetchError::Refused, m_base,
                                           QStringLiteral("cannot read %1: %2").arg(redactedUrl(url), src.errorString()));
                        }
                        while (!src.atEnd()) {
                            if (isCancelled())
                                break;
                            if (!sink.write(src.read(kLocalChunk)))
                                break;
                            report(sink.received, file, false);
                        }
                    } else {
                        QNetworkRequest req(url);
                        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                                         QNetworkRequest::NoLessSafeRedirectPolicy);
                        req.setMaximumRedirectsAllowed(kMaxRedirects);
                        // Bytes are hashed as they are, never decoded on the way (a transparent proxy's gzip would break the size cap's meaning).
                        req.setRawHeader("Accept-Encoding", "identity");
                        if (resume)
                            req.setRawHeader("Range", QByteArray("bytes=") + QByteArray::number(sink.received) + "-");
                        QNetworkReply *reply = nam.get(req);
                        QEventLoop loop;
                        bool headersChecked = false;
                        bool stop = false;
                        QString badRange;

                        // Cancel lands during DNS/connect/TLS/headers too, when nothing is readable.
                        QTimer watchdog;
                        watchdog.setInterval(100);
                        watchdog.setTimerType(Qt::CoarseTimer);
                        QObject::connect(&watchdog, &QTimer::timeout, reply, [&] {
                            if (isCancelled() && !stop) {
                                stop = true;
                                reply->abort();
                            }
                        });
                        watchdog.start();

                        const auto drain = [&] {
                            // A reply that errored or was aborted is closed: reading it only makes Qt warn.
                            if (stop || !reply->isOpen())
                                return;
                            if (!headersChecked) {
                                const QVariant sv = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
                                if (!sv.isValid() && !reply->isFinished() && reply->bytesAvailable() == 0)
                                    return;   // headers not in yet
                                if (sv.isValid()) {
                                    status = sv.toInt();
                                    headersChecked = true;
                                    if (status >= 400) {
                                        stop = true;   // never write an error page into the .part
                                        reply->abort();
                                        return;
                                    }
                                    if (resume && status == 200) {
                                        // The server ignored Range: take the whole file again.
                                        if (!sink.restart()) {
                                            sink.error = QStringLiteral("cannot write %1").arg(part);
                                            stop = true;
                                            reply->abort();
                                            return;
                                        }
                                    } else if (resume && status == 206) {
                                        const QByteArray cr = reply->rawHeader("Content-Range");
                                        static const QRegularExpression re(QStringLiteral("^bytes (\\d+)-"));
                                        const auto m = re.match(QString::fromLatin1(cr));
                                        if (!m.hasMatch() || m.captured(1).toLongLong() != sink.received) {
                                            badRange = QString::fromLatin1(cr);
                                            stop = true;
                                            reply->abort();
                                            return;
                                        }
                                    }
                                }
                            }
                            const QByteArray chunk = reply->readAll();
                            if (!sink.write(chunk)) {
                                stop = true;
                                reply->abort();
                                return;
                            }
                            report(sink.received, file, false);
                        };
                        QObject::connect(reply, &QNetworkReply::readyRead, reply, drain);
                        QObject::connect(reply, &QNetworkReply::finished, reply, [&] {
                            drain();
                            loop.quit();
                        });
                        if (!reply->isFinished())
                            loop.exec();
                        watchdog.stop();
                        if (!stop && !isCancelled())
                            drain();

                        const QNetworkReply::NetworkError qerr = reply->error();
                        const QString qtext = reply->errorString();
                        const QVariant sv = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
                        if (sv.isValid())
                            status = sv.toInt();
                        reply->deleteLater();

                        if (!isCancelled() && sink.error.isEmpty() && !sink.oversize && badRange.isEmpty()) {
                            if (status == 416 && resume && !restartedOnce) {
                                needRestart = true;
                            } else if (status >= 400) {
                                err = describeFailure(status == 407 ? FetchError::ProxyAuth : FetchError::Refused, m_base,
                                              QStringLiteral("%1: HTTP %2").arg(redactedUrl(url)).arg(status), status);
                                failed = true;
                            } else if (qerr != QNetworkReply::NoError) {
                                FetchError kind = FetchError::Offline;
                                if (qerr == QNetworkReply::ProxyAuthenticationRequiredError)
                                    kind = FetchError::ProxyAuth;
                                else if (qerr == QNetworkReply::SslHandshakeFailedError)
                                    kind = FetchError::Certificate;
                                else if (qerr == QNetworkReply::ContentNotFoundError
                                         || qerr == QNetworkReply::ContentAccessDenied
                                         || qerr == QNetworkReply::AuthenticationRequiredError)
                                    kind = FetchError::Refused;
                                err = describeFailure(kind, m_base, QStringLiteral("%1: %2").arg(redactedUrl(url), redactUrls(qtext)));
                                failed = true;
                            }
                        }
                        if (!badRange.isEmpty()) {
                            err = describeFailure(FetchError::WrongFile, m_base,
                                          QStringLiteral("%1: unexpected Content-Range '%2'").arg(redactedUrl(url), badRange));
                            failed = true;
                        }
                    }

                    sink.file.close();
                    if (needRestart) {
                        restartedOnce = true;
                        sink.hash.reset();
                        sink.received = 0;
                        QFile::remove(part);
                        continue;
                    }
                    break;
                }
            }

            // 4. Outcomes. The .part stays only for a dropped connection (resume).
            if (isCancelled()) {
                removePart(part);
                return describeFailure(FetchError::Cancelled, m_base, QStringLiteral("cancelled"));
            }
            if (sink.oversize) {
                removePart(part);
                return describeFailure(FetchError::WrongFile, m_base,
                               QStringLiteral("%1 is larger than its declared size").arg(file.path));
            }
            if (!sink.error.isEmpty()) {
                removePart(part);
                return describeFailure(FetchError::Local, m_base, sink.error, 0, QStringLiteral("Couldn't save the download."));
            }
            if (failed) {
                if (err.kind == FetchError::WrongFile || err.kind == FetchError::Refused || sink.received == 0)
                    removePart(part);   // nothing worth resuming from
                return err;
            }
            if (sink.received != file.size) {
                // Ended early with no network error: a captive portal or a server that lied.
                removePart(part);
                return describeFailure(FetchError::WrongFile, m_base,
                               QStringLiteral("%1 ended after %2 of %3 bytes").arg(file.path).arg(sink.received).arg(file.size));
            }
            if (QString::fromLatin1(sink.hash.result().toHex()) != file.sha256) {
                removePart(part);   // fail closed: nothing unverified stays
                return describeFailure(FetchError::WrongFile, m_base,
                               QStringLiteral("%1 failed its SHA256 check").arg(file.path));
            }
            QFile::remove(target);
            if (!QFile::rename(part, target)) {
                removePart(part);
                return describeFailure(FetchError::Local, m_base, QStringLiteral("cannot move %1 into place").arg(file.path), 0,
                               QStringLiteral("Couldn't save the download."));
            }
            doneBefore += file.size;
            report(0, file, true);
        }
    }

    FetchResult ok;
    ok.ok = true;
    ok.models = models;
    return ok;
}

LoadedModel loadedModelFor(const PackFetcher &fetcher, const ManifestModel &model)
{
    LoadedModel lm;
    lm.name = model.id;
    lm.precision = model.precision;
    if (model.files.isEmpty())
        return lm;
    lm.path = fetcher.localPath(model.files.first());
    lm.dir = QFileInfo(lm.path).absolutePath();
    // A file's name is its place in the model's folder: the bare name, or "sub/name" for a file one folder down (AMD's LLM has a cache/
    // folder). The folder is the first file's; a file not under it keeps its bare name.
    const QString prefix = model.files.first().path.section(QLatin1Char('/'), 0, -2) + QLatin1Char('/');
    for (const ManifestFile &f : model.files) {
        const QString rel = f.path.startsWith(prefix) ? f.path.mid(prefix.size()) : f.path.section(QLatin1Char('/'), -1);
        lm.files.append({rel, f.size, f.sha256});
    }
    lm.emptyFiles = model.emptyFiles;
    return lm;
}

} // namespace sb::npu
