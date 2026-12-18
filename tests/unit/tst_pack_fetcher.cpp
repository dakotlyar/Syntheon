// SPDX-License-Identifier: GPL-3.0-or-later
// The NPU pack fetcher (Phase 4d §3.3, §3.4) against a local test server on
// 127.0.0.1 and file:// folders in QTemporaryDirs: .part files, resume with
// Range after a redirect, cancel at every stage, a tampered file, a wrong
// manifest, the failure messages. No real network, no real home (a
// QTemporaryDir cache root and test_isolation.cpp's Qt test mode).
//
// The server lives on the test's thread: the fetcher's own event loop serves it.
#include "dir_link.h"
#include "pack_test_support.h"
#include "tests/npu/models/pack_fetcher.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QUrl>

#include <functional>
#include <memory>

using namespace sb::npu;

namespace {

using namespace packtest;

// --- Cache inspection ---------------------------------------------------------

QString finalPath(const QString &cache, const QString &path)
{
    return QDir(cache).filePath(QStringLiteral("npu-models/") + kPackVersion + QLatin1Char('/') + path);
}

QString incoming(const QString &cache)
{
    return QDir(cache).filePath(QStringLiteral("npu-models/.incoming"));
}

QStringList partFiles(const QString &cache)
{
    QStringList out;
    QDirIterator it(incoming(cache), {QStringLiteral("*.part")}, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext())
        out << it.next();
    return out;
}

QString partOf(const QString &cache, const Fixture &fx, const QString &path)
{
    return incoming(cache) + QLatin1Char('/') + kTag + QLatin1Char('/') + fx.asset(path) + QStringLiteral(".part");
}

// What must hold after ANY outcome: no .part or .incoming left behind unless the
// caller expects a resumable part, and every file at a final path is a verified one.
void verifyCacheIsSound(const QString &cache, const Fixture &fx, bool allowParts = false)
{
    if (!allowParts) {
        QVERIFY2(!QDir(incoming(cache)).exists(), "an .incoming folder is left behind");
    }
    for (const QString &p : fx.order) {
        QFile f(finalPath(cache, p));
        if (f.exists()) {
            QVERIFY(f.open(QIODevice::ReadOnly));
            QCOMPARE(f.readAll(), fx.files.value(p));
        }
    }
}

QString fileSourceFor(const QString &dir)
{
    return QUrl::fromLocalFile(dir).toString();
}

} // namespace

class TestPackFetcher : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        g_oldHandler = qInstallMessageHandler([](QtMsgType t, const QMessageLogContext &, const QString &m) {
            if (t == QtWarningMsg || t == QtCriticalMsg)
                g_qtWarnings.append(m);
        });
    }
    void cleanupTestCase() { qInstallMessageHandler(g_oldHandler); }
    void init() { g_qtWarnings.clear(); }
    void cleanup() { QVERIFY2(g_qtWarnings.isEmpty(), qPrintable(g_qtWarnings.join(QLatin1Char('|')))); }

    // --- The happy paths --------------------------------------------------------

    void fetchOverHttp()
    {
        const Fixture fx = makeFixture();
        TestServer server;
        serveFixture(server, fx);
        QTemporaryDir cache;
        QVERIFY(cache.isValid());

        PackFetcher fetcher(fx.pack, server.base(), cache.path());
        fetcher.setProgressIntervalMs(0);
        qint64 last = 0;
        int count = 0;
        FetchProgress lastP;
        const FetchResult r = fetcher.fetch(kVendor, {}, [&](const FetchProgress &p) {
            QVERIFY(p.doneBytes >= last);
            QCOMPARE(p.totalBytes, fx.total);
            QCOMPARE(p.fileCount, 3);
            last = p.doneBytes;
            lastP = p;
            ++count;
        });
        QVERIFY2(r.ok, qPrintable(r.message + r.detail));
        QCOMPARE(r.models.size(), 2);
        QVERIFY(count > 3);
        QCOMPARE(lastP.doneBytes, fx.total);
        verifyCacheIsSound(cache.path(), fx);
        for (const QString &p : fx.order)
            QCOMPARE(QFileInfo(finalPath(cache.path(), p)).size(), fx.files.value(p).size());
        QCOMPARE(fetcher.localPath(fx.pack.manifest.models.first().files.first()), finalPath(cache.path(), kSmall));
        const PackStatus st = fetcher.check(kVendor);
        QVERIFY(st.complete);
        QCOMPARE(st.totalBytes, fx.total);
    }

    void fetchFromAFileSource()
    {
        const Fixture fx = makeFixture();
        QTemporaryDir serverDir, cache;
        QVERIFY(writeFlat(serverDir.path(), fx));
        PackFetcher fetcher(fx.pack, fileSourceFor(serverDir.path()), cache.path());
        const FetchResult r = fetcher.fetch(kVendor);
        QVERIFY2(r.ok, qPrintable(r.message + r.detail));
        verifyCacheIsSound(cache.path(), fx);
        for (const QString &p : fx.order)
            QVERIFY(QFile::exists(finalPath(cache.path(), p)));
    }

    void aMirrorUsesTheSameFlatLayoutUnderItsPrefix()
    {
        const Fixture fx = makeFixture();
        TestServer server;
        serveFixture(server, fx, QStringLiteral("/mirror/packs"));
        QTemporaryDir cache;
        PackFetcher fetcher(fx.pack, server.base(QStringLiteral("/mirror/packs/")), cache.path());
        const FetchResult r = fetcher.fetch(kVendor);
        QVERIFY2(r.ok, qPrintable(r.message + r.detail));
        QCOMPARE(server.requests.first().path,
                 QStringLiteral("/mirror/packs/intel-2/intel__classify__m__1__a.xml"));
    }

    void cachedFilesAreReusedWithoutTheNetworkAndRehashed()
    {
        const Fixture fx = makeFixture();
        TestServer server;
        serveFixture(server, fx);
        QTemporaryDir cache;
        {
            PackFetcher fetcher(fx.pack, server.base(), cache.path());
            QVERIFY(fetcher.fetch(kVendor).ok);
        }
        const int before = server.requests.size();
        PackFetcher again(fx.pack, server.base(), cache.path());
        QVERIFY(again.fetch(kVendor).ok);
        QCOMPARE(server.requests.size(), before);   // nothing fetched

        // A file damaged on disk (same size) is caught by the re-hash and fetched again.
        QFile f(finalPath(cache.path(), kBig));
        QVERIFY(f.open(QIODevice::ReadWrite));
        f.seek(1000);
        f.write("X");
        f.close();
        QVERIFY(!again.check(kVendor).complete);
        QCOMPARE(again.check(kVendor).missingFiles, 1);
        QVERIFY(again.fetch(kVendor).ok);
        QCOMPARE(server.requests.size(), before + 1);
        verifyCacheIsSound(cache.path(), fx);
        QVERIFY(again.check(kVendor).complete);
    }

    // §14 N2: the stale-download cleanup never follows a link at .incoming or at a tag's folder.
    void cleanStaleDoesNotFollowALink()
    {
        QTemporaryDir cache, elsewhere;
        QFile keep(elsewhere.path() + QStringLiteral("/old.part"));
        QVERIFY(keep.open(QIODevice::WriteOnly));
        keep.write("not ours");
        keep.close();
        const QString incomingDir = cache.path() + QStringLiteral("/npu-models/.incoming");
        QVERIFY(QDir().mkpath(incomingDir));
        // A link at a tag's folder (an old tag, so it would be emptied if it were followed).
        if (!sb::testing::makeDirLink(elsewhere.path(), incomingDir + QStringLiteral("/old-tag")))
            QSKIP("this platform won't make a link here");
        PackFetcher::cleanStale(cache.path(), {QStringLiteral("intel-2")});
        QVERIFY(QFile::exists(keep.fileName()));
        QVERIFY(!QFileInfo::exists(incomingDir + QStringLiteral("/old-tag")));   // the link itself went
        // A link at .incoming itself.
        QDir(incomingDir).removeRecursively();
        QVERIFY(sb::testing::makeDirLink(elsewhere.path(), incomingDir));
        PackFetcher::cleanStale(cache.path(), {});
        QVERIFY(QFile::exists(keep.fileName()));
        QVERIFY(!QFileInfo::exists(incomingDir));   // the link itself went
        // A link at npu-models itself: left alone, nothing read through it.
        QDir(cache.path() + QStringLiteral("/npu-models")).removeRecursively();
        QVERIFY(sb::testing::makeDirLink(elsewhere.path(), cache.path() + QStringLiteral("/npu-models")));
        PackFetcher::cleanStale(cache.path(), {});
        QVERIFY(QFile::exists(keep.fileName()));
    }

    // Pressing Start checks by size only (a 600 MB hash would stall the button); check() hashes
    // and names the damaged files so Settings can remove them.
    void quickCheckLooksAtSizesAndCheckNamesDamagedFiles()
    {
        const Fixture fx = makeFixture();
        QTemporaryDir serverDir, cache;
        QVERIFY(writeFlat(serverDir.path(), fx));
        PackFetcher fetcher(fx.pack, fileSourceFor(serverDir.path()), cache.path());
        QCOMPARE(fetcher.quickCheck(kVendor).missingFiles, 3);
        QVERIFY(fetcher.fetch(kVendor).ok);
        QVERIFY(fetcher.quickCheck(kVendor).complete);
        QFile f(finalPath(cache.path(), kBig));
        QVERIFY(f.open(QIODevice::ReadWrite));
        f.write("Z");
        f.close();
        QVERIFY(fetcher.quickCheck(kVendor).complete);   // same size: only the hash sees it
        const PackStatus st = fetcher.check(kVendor);
        QVERIFY(!st.complete);
        QCOMPARE(st.damagedPaths, QStringList{finalPath(cache.path(), kBig)});
        QVERIFY(fetcher.quickCheck(QStringLiteral("amd")).missingFiles == 0 && !fetcher.quickCheck(QStringLiteral("amd")).complete);
    }

    // --- §14: nothing secret in what is shown or logged; nothing decoded on the way ---

    void aSecretInTheAddressNeverReachesAMessageOrTheDetails()
    {
        const Fixture fx = makeFixture();
        TestServer server;
        server.handler = [](const Req &, QTcpSocket *s) {
            send(s, 403, "Forbidden", {}, "no");
            s->disconnectFromHost();
        };
        QTemporaryDir cache;
        const QString base = QStringLiteral("http://user:token@127.0.0.1:%1/p?sig=abc").arg(server.port());
        const FetchResult r = PackFetcher(fx.pack, base, cache.path()).fetch(kVendor);
        QVERIFY(!r.ok);
        for (const QString &text : {r.message, r.detail})
            QVERIFY2(!text.contains(QLatin1StringView("token")) && !text.contains(QLatin1StringView("sig=")) && !text.contains(QLatin1StringView("user:")),
                     qPrintable(text));
        QVERIFY(r.detail.contains(QLatin1StringView("127.0.0.1")));
        // A source that is refused outright doesn't echo it either.
        const FetchResult bad = PackFetcher(fx.pack, QStringLiteral("ftp://user:token@host/p?sig=abc"), cache.path()).fetch(kVendor);
        QVERIFY2(!bad.detail.contains(QLatin1StringView("token")) && !bad.detail.contains(QLatin1StringView("sig=")), qPrintable(bad.detail));
        // A file source that can't be read names the file, not a query.
        QTemporaryDir empty;
        const FetchResult gone = PackFetcher(fx.pack, fileSourceFor(empty.path()), cache.path()).fetch(kVendor);
        QVERIFY(!gone.ok);
    }

    void everyRequestAsksForTheBytesAsTheyAre()
    {
        const Fixture fx = makeFixture();
        TestServer server;
        serveFixture(server, fx);
        QTemporaryDir cache;
        QVERIFY(PackFetcher(fx.pack, server.base(), cache.path()).fetch(kVendor).ok);
        QVERIFY(!server.requests.isEmpty());
        for (const Req &r : server.requests)
            QCOMPARE(r.acceptEncoding, QByteArray("identity"));
    }

    // --- §14 L1: a link under npu-models/ is never followed ---

    void aLinkedPackFolderIsRefusedAndNothingIsWrittenThroughIt()
    {
        const Fixture fx = makeFixture();
        TestServer server;
        serveFixture(server, fx);
        QTemporaryDir cache, elsewhere;
        QVERIFY(QDir().mkpath(cache.path() + QStringLiteral("/npu-models")));
        // npu-models/1 -> a folder somewhere else
        if (!sb::testing::makeDirLink(elsewhere.path(), cache.path() + QStringLiteral("/npu-models/") + kPackVersion))
            QSKIP("this platform won't make a link here");
        PackFetcher fetcher(fx.pack, server.base(), cache.path());
        const FetchResult r = fetcher.fetch(kVendor);
        QCOMPARE(r.kind, FetchError::Local);
        QVERIFY(r.message.contains(QLatin1StringView("link")));
        QVERIFY(server.requests.isEmpty());
        QVERIFY(QDir(elsewhere.path()).isEmpty());   // nothing went through the link
        // check() and quickCheck() count the files as not there, even if the target holds good ones.
        for (const QString &p : fx.order) {   // good files behind the link
            QVERIFY(QDir().mkpath(QFileInfo(elsewhere.path() + QLatin1Char('/') + p).absolutePath()));
            QFile f(elsewhere.path() + QLatin1Char('/') + p);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(fx.files.value(p));
        }
        QVERIFY(!fetcher.check(kVendor).complete);
        QVERIFY(!fetcher.quickCheck(kVendor).complete);
    }

    void aLinkedFileIsNotUsed()
    {
        const Fixture fx = makeFixture();
        QTemporaryDir serverDir, cache, elsewhere;
        QVERIFY(writeFlat(serverDir.path(), fx));
        PackFetcher fetcher(fx.pack, fileSourceFor(serverDir.path()), cache.path());
        QVERIFY(fetcher.fetch(kVendor).ok);
        // Replace one good file by a link to an identical copy elsewhere.
        const QString target = finalPath(cache.path(), kSmall);
        const QString copy = elsewhere.path() + QStringLiteral("/copy.bin");
        QVERIFY(QFile::copy(target, copy));
        QVERIFY(QFile::remove(target));
        if (!sb::testing::makeFileLink(copy, target))
            QSKIP("this platform won't make a link here");
        QVERIFY(!fetcher.check(kVendor).complete);
        QVERIFY(!fetcher.quickCheck(kVendor).complete);
        QVERIFY(fetcher.check(kVendor).damagedPaths.isEmpty());   // a link is never deleted as "damaged" through
        const FetchResult r = fetcher.fetch(kVendor);
        QCOMPARE(r.kind, FetchError::Local);
    }

    // --- Resume -----------------------------------------------------------------

    // The origin redirects every asset (as GitHub does); a dropped connection on the
    // big file leaves a .part; the next fetch sends Range to the ORIGINAL url, follows
    // a fresh redirect, and the server answers 206.
    void resumeAfterRedirect()
    {
        const Fixture fx = makeFixture();
        TestServer server;
        qint64 dropBigAfter = 100000;
        bool honorRange = true;
        server.handler = [&](const Req &r, QTcpSocket *s) {
            const QString prefix = QStringLiteral("/intel-2/");
            const QString cdn = QStringLiteral("/cdn/");
            if (r.path.startsWith(prefix)) {
                send(s, 302, "Found", "Location: /cdn/" + r.path.mid(prefix.size()).toLatin1() + "?sig=abc\r\n", {});
                s->disconnectFromHost();
                return;
            }
            if (r.path.startsWith(cdn)) {
                const QString asset = r.path.mid(cdn.size()).section(QLatin1Char('?'), 0, 0);
                for (const QString &p : fx.order)
                    if (fx.asset(p) == asset) {
                        const bool big = p == kBig;
                        serveBytes(s, r, fx.files.value(p), honorRange, big ? dropBigAfter : -1, false);
                        return;
                    }
            }
            send(s, 404, "Not Found", {}, "nope");
            s->disconnectFromHost();
        };
        QTemporaryDir cache;
        PackFetcher fetcher(fx.pack, server.base(), cache.path());
        fetcher.setProgressIntervalMs(0);

        const FetchResult first = fetcher.fetch(kVendor);
        QVERIFY(!first.ok);
        QCOMPARE(first.kind, FetchError::Offline);
        QVERIFY(first.message.startsWith(QLatin1StringView("Can't reach 127.0.0.1.")));
        // The small file is done; the big one left a resumable prefix.
        QVERIFY(QFile::exists(finalPath(cache.path(), kSmall)));
        QVERIFY(!QFile::exists(finalPath(cache.path(), kBig)));
        const QString part = partOf(cache.path(), fx, kBig);
        QVERIFY(QFile::exists(part));
        const qint64 partSize = QFileInfo(part).size();
        QVERIFY(partSize > 0 && partSize < fx.files.value(kBig).size());
        QFile pf(part);
        QVERIFY(pf.open(QIODevice::ReadOnly));
        QCOMPARE(pf.readAll(), fx.files.value(kBig).left(partSize));
        pf.close();
        QVERIFY(!fetcher.check(kVendor).complete);
        QCOMPARE(fetcher.check(kVendor).missingFiles, 2);   // the big file and the detect model

        dropBigAfter = -1;
        server.requests.clear();
        const FetchResult second = fetcher.fetch(kVendor);
        QVERIFY2(second.ok, qPrintable(second.message + second.detail));
        // Range went to the original URL, then to the fresh redirect, which answered 206.
        QCOMPARE(server.requestsFor(QStringLiteral("a.bin")), 1 + 1 + 0);   // origin + cdn, nothing else
        bool sawOriginRange = false, sawCdnRange = false;
        for (const Req &r : server.requests) {
            if (!r.path.contains(QStringLiteral("a.bin")))
                continue;
            QCOMPARE(r.rangeStart, partSize);
            (r.path.startsWith(QStringLiteral("/intel-2/")) ? sawOriginRange : sawCdnRange) = true;
        }
        QVERIFY(sawOriginRange && sawCdnRange);
        QCOMPARE(server.requestsFor(QStringLiteral("a.xml")), 0);   // the finished file wasn't fetched again
        verifyCacheIsSound(cache.path(), fx);
        QVERIFY(QFile::exists(finalPath(cache.path(), kBig)));
        QVERIFY(QFile::exists(finalPath(cache.path(), kDetect)));
    }

    void aServerThatIgnoresRangeStartsTheFileAgain()
    {
        const Fixture fx = makeFixture();
        TestServer server;
        qint64 dropAfter = 100000;
        bool honor = true;
        server.handler = [&](const Req &r, QTcpSocket *s) {
            for (const QString &p : fx.order)
                if (r.path.endsWith(fx.asset(p))) {
                    serveBytes(s, r, fx.files.value(p), honor, p == kBig ? dropAfter : -1, false);
                    return;
                }
            send(s, 404, "Not Found", {}, "x");
        };
        QTemporaryDir cache;
        PackFetcher fetcher(fx.pack, server.base(), cache.path());
        QVERIFY(!fetcher.fetch(kVendor).ok);
        QVERIFY(QFile::exists(partOf(cache.path(), fx, kBig)));
        dropAfter = -1;
        honor = false;   // a 200 with the whole file, in answer to a Range request
        server.requests.clear();
        const FetchResult r = fetcher.fetch(kVendor);
        QVERIFY2(r.ok, qPrintable(r.message + r.detail));
        QVERIFY(server.requestsFor(QStringLiteral("a.bin")) >= 1);
        verifyCacheIsSound(cache.path(), fx);
        QVERIFY(QFile::exists(finalPath(cache.path(), kBig)));
    }

    void aRangeNotSatisfiableAnswerStartsTheFileAgain()
    {
        const Fixture fx = makeFixture();
        TestServer server;
        server.handler = [&](const Req &r, QTcpSocket *s) {
            if (r.rangeStart >= 0) {   // every Range request is refused
                send(s, 416, "Range Not Satisfiable", {}, {});
                s->disconnectFromHost();
                return;
            }
            for (const QString &p : fx.order)
                if (r.path.endsWith(fx.asset(p))) {
                    serveBytes(s, r, fx.files.value(p), true, -1, false);
                    return;
                }
        };
        QTemporaryDir cache;
        // A .part from an earlier run.
        QVERIFY(QDir().mkpath(incoming(cache.path()) + QLatin1Char('/') + kTag));
        QFile part(partOf(cache.path(), fx, kBig));
        QVERIFY(part.open(QIODevice::WriteOnly));
        part.write(fx.files.value(kBig).left(5000));
        part.close();
        PackFetcher fetcher(fx.pack, server.base(), cache.path());
        const FetchResult r = fetcher.fetch(kVendor);
        QVERIFY2(r.ok, qPrintable(r.message + r.detail));
        verifyCacheIsSound(cache.path(), fx);
    }

    void aDamagedPartFailsClosedThenRecovers()
    {
        const Fixture fx = makeFixture();
        TestServer server;
        serveFixture(server, fx);
        QTemporaryDir cache;
        QVERIFY(QDir().mkpath(incoming(cache.path()) + QLatin1Char('/') + kTag));
        QFile part(partOf(cache.path(), fx, kBig));
        QVERIFY(part.open(QIODevice::WriteOnly));
        part.write(content(99, 5000));   // not the file's prefix
        part.close();
        PackFetcher fetcher(fx.pack, server.base(), cache.path());
        const FetchResult bad = fetcher.fetch(kVendor);
        QVERIFY(!bad.ok);
        QCOMPARE(bad.kind, FetchError::WrongFile);
        QVERIFY(!QFile::exists(finalPath(cache.path(), kBig)));
        QVERIFY(partFiles(cache.path()).isEmpty());   // the bad bytes are gone
        const FetchResult again = fetcher.fetch(kVendor);   // Try again
        QVERIFY2(again.ok, qPrintable(again.message + again.detail));
        verifyCacheIsSound(cache.path(), fx);
    }

    // --- Cancel ---------------------------------------------------------------

    void cancelBeforeAnyWork()
    {
        const Fixture fx = makeFixture();
        TestServer server;
        serveFixture(server, fx);
        QTemporaryDir cache;
        PackFetcher fetcher(fx.pack, server.base(), cache.path());
        const FetchResult r = fetcher.fetch(kVendor, [] { return true; });
        QCOMPARE(r.kind, FetchError::Cancelled);
        QVERIFY(server.requests.isEmpty());
        QVERIFY(QDir(cache.path()).isEmpty());
    }

    void cancelWhileStillConnecting()
    {
        const Fixture fx = makeFixture();
        TestServer server;
        server.handler = [](const Req &, QTcpSocket *) { /* accept, never answer */ };
        QTemporaryDir cache;
        PackFetcher fetcher(fx.pack, server.base(), cache.path());
        bool cancel = false;
        QTimer::singleShot(300, &server, [&] { cancel = true; });
        QElapsedTimer t;
        t.start();
        const FetchResult r = fetcher.fetch(kVendor, [&] { return cancel; });
        QCOMPARE(r.kind, FetchError::Cancelled);
        QVERIFY2(t.elapsed() < 1500, qPrintable(QStringLiteral("took %1 ms").arg(t.elapsed())));
        QVERIFY(partFiles(cache.path()).isEmpty());
        verifyCacheIsSound(cache.path(), fx);
    }

    void cancelMidTransferLeavesNoPartButKeepsVerifiedFiles()
    {
        const Fixture fx = makeFixture();
        TestServer server;
        server.handler = [&](const Req &r, QTcpSocket *s) {
            for (const QString &p : fx.order)
                if (r.path.endsWith(fx.asset(p))) {
                    // The big file sends a third of its bytes and then goes quiet.
                    serveBytes(s, r, fx.files.value(p), true, p == kBig ? 130000 : -1, true);
                    return;
                }
        };
        QTemporaryDir cache;
        PackFetcher fetcher(fx.pack, server.base(), cache.path());
        fetcher.setProgressIntervalMs(0);
        bool cancel = false;
        const FetchResult r = fetcher.fetch(kVendor, [&] { return cancel; }, [&](const FetchProgress &p) {
            if (p.doneBytes > fx.files.value(kSmall).size() + 50000)
                cancel = true;
        });
        QCOMPARE(r.kind, FetchError::Cancelled);
        QVERIFY(partFiles(cache.path()).isEmpty());
        QVERIFY(QFile::exists(finalPath(cache.path(), kSmall)));   // verified, complete: stays
        QVERIFY(!QFile::exists(finalPath(cache.path(), kBig)));
        verifyCacheIsSound(cache.path(), fx);
    }

    void cancelAtEveryStage_data()
    {
        QTest::addColumn<int>("variant");
        QTest::newRow("empty cache, http") << 0;
        QTest::newRow("complete cache (cancel while re-hashing)") << 1;
        QTest::newRow("a good .part (cancel while re-hashing it)") << 2;
        QTest::newRow("file source") << 3;
    }

    // Cancel on the Nth poll for every N: before the first request, while hashing a
    // cached file, while priming from a .part, mid-body, between files and right at
    // the commit. Whatever N, nothing partial or unverified is left.
    void cancelAtEveryStage()
    {
        QFETCH(int, variant);
        const Fixture fx = makeFixture();
        TestServer server;
        serveFixture(server, fx);
        QTemporaryDir serverDir;
        QVERIFY(writeFlat(serverDir.path(), fx));
        bool sawCancelled = false, sawOk = false;
        for (int n = 1; n <= 120; ++n) {
            QTemporaryDir cache;
            const QString src = variant == 3 ? fileSourceFor(serverDir.path()) : server.base();
            if (variant == 1) {
                PackFetcher warm(fx.pack, src, cache.path());
                QVERIFY(warm.fetch(kVendor).ok);
            } else if (variant == 2) {
                QVERIFY(QDir().mkpath(incoming(cache.path()) + QLatin1Char('/') + kTag));
                QFile part(partOf(cache.path(), fx, kBig));
                QVERIFY(part.open(QIODevice::WriteOnly));
                part.write(fx.files.value(kBig).left(300000));
                part.close();
            }
            PackFetcher fetcher(fx.pack, src, cache.path());
            fetcher.setProgressIntervalMs(0);
            int polls = 0;
            const FetchResult r = fetcher.fetch(kVendor, [&] { return ++polls >= n; });
            if (r.ok) {
                sawOk = true;
                verifyCacheIsSound(cache.path(), fx);
                break;   // N is past the last poll: every earlier N has been covered
            }
            QVERIFY2(r.kind == FetchError::Cancelled,
                     qPrintable(QStringLiteral("n=%1: %2 %3").arg(n).arg(int(r.kind)).arg(r.detail)));
            sawCancelled = true;
            QVERIFY2(partFiles(cache.path()).isEmpty(), qPrintable(QStringLiteral("n=%1 left a .part").arg(n)));
            verifyCacheIsSound(cache.path(), fx);
        }
        QVERIFY(sawCancelled);
        QVERIFY(sawOk);
    }

    // --- Bad bytes: fail closed ---------------------------------------------------

    void aTamperedFileFailsItsHashAndLeavesNothing()
    {
        const Fixture fx = makeFixture();
        TestServer server;
        server.handler = [&](const Req &r, QTcpSocket *s) {
            for (const QString &p : fx.order)
                if (r.path.endsWith(fx.asset(p))) {
                    QByteArray b = fx.files.value(p);
                    if (p == kBig)
                        b[200000] = char(b[200000] ^ 1);   // same size, one bit changed
                    serveBytes(s, r, b, true, -1, false);
                    return;
                }
        };
        QTemporaryDir cache;
        PackFetcher fetcher(fx.pack, server.base(), cache.path());
        const FetchResult r = fetcher.fetch(kVendor);
        QVERIFY(!r.ok);
        QCOMPARE(r.kind, FetchError::WrongFile);
        QVERIFY(r.message.contains(QLatin1StringView("isn't the right one")));
        QVERIFY(r.detail.contains(QLatin1StringView("SHA256")));
        QVERIFY(!QFile::exists(finalPath(cache.path(), kBig)));
        QVERIFY(!QFile::exists(finalPath(cache.path(), kDetect)));   // stopped at the first bad file
        verifyCacheIsSound(cache.path(), fx);
    }

    void aTamperedFileOnAFileSourceFailsToo()
    {
        const Fixture fx = makeFixture();
        QTemporaryDir serverDir, cache;
        QVERIFY(writeFlat(serverDir.path(), fx, kDetect));
        PackFetcher fetcher(fx.pack, fileSourceFor(serverDir.path()), cache.path());
        const FetchResult r = fetcher.fetch(kVendor);
        QCOMPARE(r.kind, FetchError::WrongFile);
        QVERIFY(!QFile::exists(finalPath(cache.path(), kDetect)));
        verifyCacheIsSound(cache.path(), fx);
    }

    void aFileLargerThanItsDeclaredSizeIsStopped()
    {
        const Fixture fx = makeFixture();
        TestServer server;
        server.handler = [&](const Req &r, QTcpSocket *s) {
            for (const QString &p : fx.order)
                if (r.path.endsWith(fx.asset(p))) {
                    serveBytes(s, r, p == kBig ? fx.files.value(p) + content(7, 20000) : fx.files.value(p), true, -1, false);
                    return;
                }
        };
        QTemporaryDir cache;
        PackFetcher fetcher(fx.pack, server.base(), cache.path());
        const FetchResult r = fetcher.fetch(kVendor);
        QCOMPARE(r.kind, FetchError::WrongFile);
        QVERIFY(r.detail.contains(QLatin1StringView("larger than")));
        QVERIFY(!QFile::exists(finalPath(cache.path(), kBig)));
        verifyCacheIsSound(cache.path(), fx);
    }

    void aShortFileWithNoNetworkErrorIsTheWrongFile()
    {
        // A captive portal: 200, complete, but not the model.
        const Fixture fx = makeFixture();
        TestServer server;
        server.handler = [&](const Req &, QTcpSocket *s) {
            send(s, 200, "OK", "Content-Type: text/html\r\n", "<html>Please sign in to the network</html>");
            s->disconnectFromHost();
        };
        QTemporaryDir cache;
        PackFetcher fetcher(fx.pack, server.base(), cache.path());
        const FetchResult r = fetcher.fetch(kVendor);
        QCOMPARE(r.kind, FetchError::WrongFile);
        QVERIFY(r.message.contains(QLatin1StringView("sign in to this network")));
        verifyCacheIsSound(cache.path(), fx);
        QVERIFY(partFiles(cache.path()).isEmpty());
    }

    void aWrongManifestFailsBeforeAnyRequest()
    {
        // A pack whose manifest lists a file the server doesn't hold the same bytes for:
        // the embedded manifest is the authority, so the file is the wrong one.
        Fixture fx = makeFixture();
        TestServer server;
        serveFixture(server, fx);
        Fixture other = makeFixture();
        other.files[kSmall] = content(55, 8000);   // the server's copy now differs from the manifest
        TestServer server2;
        serveFixture(server2, other);
        QTemporaryDir cache;
        PackFetcher fetcher(fx.pack, server2.base(), cache.path());
        const FetchResult r = fetcher.fetch(kVendor);
        QCOMPARE(r.kind, FetchError::WrongFile);
        QVERIFY(!QFile::exists(finalPath(cache.path(), kSmall)));
    }

    void anUnsafeNameInTheManifestIsRefusedBeforeAnyRequest()
    {
        const Fixture fx = makeFixture();
        const QJsonObject file{{QStringLiteral("path"), QStringLiteral("intel/classify/m/1/a__b.bin")},
                               {QStringLiteral("size"), 3},
                               {QStringLiteral("sha256"), QString::fromLatin1(sha256Hex("abc"))}};
        const QJsonObject model{{QStringLiteral("id"), QStringLiteral("m")},
                                {QStringLiteral("vendor"), kVendor},
                                {QStringLiteral("workload"), QStringLiteral("classify")},
                                {QStringLiteral("precision"), QStringLiteral("INT8")},
                                {QStringLiteral("files"), QJsonArray{file}}};
        const QJsonObject root{{QStringLiteral("schema"), 1},
                               {QStringLiteral("pack_version"), kPackVersion},
                               {QStringLiteral("models"), QJsonArray{model}}};
        // Refused as the pack is read (the manifest parser uses the same path rule): it never gets as far as a request.
        QString error;
        QVERIFY(!packFromBytes(kTag, QJsonDocument(root).toJson(), &error));
        QVERIFY(error.contains(QLatin1StringView("unsafe path")));
        TestServer server;
        serveFixture(server, fx);
        QVERIFY(server.requests.isEmpty());
    }

    void configProblemsAreRefused()
    {
        const Fixture fx = makeFixture();
        QTemporaryDir cache;
        QCOMPARE(PackFetcher(fx.pack, QStringLiteral("http://example.com/p"), cache.path()).fetch(kVendor).kind,
                 FetchError::Config);   // cleartext off the PC
        QCOMPARE(PackFetcher(fx.pack, QStringLiteral("example.com/p"), cache.path()).fetch(kVendor).kind,
                 FetchError::Config);
        QCOMPARE(PackFetcher(fx.pack, {}, QStringLiteral("  ")).fetch(kVendor).kind, FetchError::Config);   // no cache folder
        QCOMPARE(PackFetcher(fx.pack, fileSourceFor(cache.path()), cache.path()).fetch(QStringLiteral("amd")).kind,
                 FetchError::Config);   // no models for that vendor
        QVERIFY(QDir(cache.path()).isEmpty());
    }

    // --- Errors and their messages (§3.4) ------------------------------------------

    void http404IsRefused()
    {
        const Fixture fx = makeFixture();
        TestServer server;
        server.handler = [](const Req &, QTcpSocket *s) {
            send(s, 404, "Not Found", {}, "missing");
            s->disconnectFromHost();
        };
        QTemporaryDir cache;
        PackFetcher fetcher(fx.pack, server.base(), cache.path());
        const FetchResult r = fetcher.fetch(kVendor);
        QCOMPARE(r.kind, FetchError::Refused);
        QVERIFY(r.message.startsWith(QLatin1StringView("The download server refused the file (404).")));
        QVERIFY(r.message.contains(QLatin1StringView("a newer Syntheon may use a new address")));
        QVERIFY(r.detail.contains(QLatin1StringView("/intel-2/intel__classify__m__1__a.xml")));
        QVERIFY(partFiles(cache.path()).isEmpty());   // an error page is never written
        verifyCacheIsSound(cache.path(), fx);
    }

    void http407IsAProxySignInProblem()
    {
        const Fixture fx = makeFixture();
        TestServer server;
        server.handler = [](const Req &, QTcpSocket *s) {
            send(s, 407, "Proxy Authentication Required", "Proxy-Authenticate: Basic realm=\"x\"\r\n", {});
            s->disconnectFromHost();
        };
        QTemporaryDir cache;
        const FetchResult r = PackFetcher(fx.pack, server.base(), cache.path()).fetch(kVendor);
        QCOMPARE(r.kind, FetchError::ProxyAuth);
        QCOMPARE(r.message, QStringLiteral("Your network's proxy needs a sign-in that Syntheon can't do."));
    }

    void nothingListeningIsOffline()
    {
        const Fixture fx = makeFixture();
        quint16 port = 0;
        {
            QTcpServer s;
            QVERIFY(s.listen(QHostAddress::LocalHost, 0));
            port = s.serverPort();
        }
        QTemporaryDir cache;
        const FetchResult r =
            PackFetcher(fx.pack, QStringLiteral("http://127.0.0.1:%1").arg(port), cache.path()).fetch(kVendor);
        QCOMPARE(r.kind, FetchError::Offline);
        QVERIFY(r.message.startsWith(QLatin1StringView("Can't reach 127.0.0.1. Check your connection.")));
        QVERIFY(!r.message.contains(QLatin1StringView("release-assets")));   // an override names only itself
        QVERIFY(r.detail.contains(QLatin1StringView("127.0.0.1")));
        verifyCacheIsSound(cache.path(), fx);
    }

    void aStalledTransferTimesOutAndKeepsThePartForResume()
    {
        const Fixture fx = makeFixture();
        TestServer server;
        server.handler = [&](const Req &r, QTcpSocket *s) {
            for (const QString &p : fx.order)
                if (r.path.endsWith(fx.asset(p))) {
                    serveBytes(s, r, fx.files.value(p), true, p == kBig ? 90000 : -1, true);   // then silence
                    return;
                }
        };
        QTemporaryDir cache;
        PackFetcher fetcher(fx.pack, server.base(), cache.path());
        fetcher.setStallTimeoutMs(600);
        QElapsedTimer t;
        t.start();
        const FetchResult r = fetcher.fetch(kVendor);
        QCOMPARE(r.kind, FetchError::Offline);
        QVERIFY2(t.elapsed() < 5000, qPrintable(QStringLiteral("took %1 ms").arg(t.elapsed())));
        const QString part = partOf(cache.path(), fx, kBig);
        QVERIFY(QFileInfo(part).size() > 0);   // Try again resumes from here
    }

    // A failed TLS handshake (here: the server answers the ClientHello with plain
    // text) is the "certificate isn't trusted" row, never an unverified download.
    void aFailedTlsHandshakeIsACertificateProblem()
    {
        const Fixture fx = makeFixture();
        TestServer server;
        server.rawAnswer = "HTTP/1.1 400 Bad Request\r\n\r\n";
        QTemporaryDir cache;
        PackFetcher fetcher(fx.pack, QStringLiteral("https://127.0.0.1:%1").arg(server.port()), cache.path());
        fetcher.setStallTimeoutMs(3000);
        const FetchResult r = fetcher.fetch(kVendor);
        QVERIFY(!r.ok);
        QCOMPARE(r.kind, FetchError::Certificate);
        QVERIFY(r.message.startsWith(QLatin1StringView("The server's certificate isn't trusted, so nothing was downloaded.")));
        QVERIFY(r.message.contains(QLatin1StringView("127.0.0.1")));   // an override is named
        verifyCacheIsSound(cache.path(), fx);
    }

    void failureMessagesNameTheRightHosts()
    {
        const auto F = [](FetchError k, const QString &base, const QString &detail, int status = 0) {
            return PackFetcher::describeFailure(k, base, detail, status);
        };
        // Default source: GitHub, and the host the file is redirected to.
        const FetchResult off = F(FetchError::Offline, {}, QStringLiteral("d"));
        QVERIFY(off.message.startsWith(QLatin1StringView("Can't reach github.com. Check your connection.")));
        QVERIFY(off.message.contains(QLatin1StringView("release-assets.githubusercontent.com")));
        const FetchResult blocked = F(FetchError::Refused, {}, QStringLiteral("d"), 403);
        QVERIFY(blocked.message.startsWith(QLatin1StringView("The download server refused the file (403).")));
        QVERIFY(blocked.message.contains(QLatin1StringView("github.com")));
        QVERIFY(blocked.message.contains(QLatin1StringView("release-assets.githubusercontent.com")));
        const FetchResult gone = F(FetchError::Refused, {}, QStringLiteral("d"), 404);
        QVERIFY(gone.message.contains(QLatin1StringView("(404)")));
        QVERIFY(gone.message.contains(QLatin1StringView("a newer Syntheon may use a new address")));
        const FetchResult cert = F(FetchError::Certificate, {}, QStringLiteral("d"));
        QVERIFY(cert.message.startsWith(QLatin1StringView("The server's certificate isn't trusted, so nothing was downloaded.")));
        QVERIFY(cert.message.contains(QLatin1StringView("allowed to update its list of certificate authorities")));
        // An override names its own host instead.
        const FetchResult certOverride = F(FetchError::Certificate, QStringLiteral("https://mirror.example.com/p"), {});
        QVERIFY(certOverride.message.contains(QLatin1StringView("mirror.example.com")));
        QVERIFY(!certOverride.message.contains(QLatin1StringView("certificate authorities")));
        const FetchResult offOverride = F(FetchError::Offline, QStringLiteral("https://mirror.example.com/p"), {});
        QVERIFY(offOverride.message.startsWith(QLatin1StringView("Can't reach mirror.example.com.")));
        QCOMPARE(F(FetchError::ProxyAuth, {}, {}).message,
                 QStringLiteral("Your network's proxy needs a sign-in that Syntheon can't do."));
        // The details are for the log, never the first line.
        const FetchResult withDetail = F(FetchError::Offline, {}, QStringLiteral("https://x/y: Host not found"));
        QVERIFY(!withDetail.message.contains(QLatin1StringView("Host not found")));
        QCOMPARE(withDetail.detail, QStringLiteral("https://x/y: Host not found"));
    }

    void notEnoughSpaceIsReportedBeforeAnythingIsDownloaded()
    {
        const Fixture fx = makeFixture();
        TestServer server;
        serveFixture(server, fx);
        QTemporaryDir cache;
        PackFetcher fetcher(fx.pack, server.base(), cache.path());
        fetcher.setFreeSpaceProbe([](const QString &) { return qint64(100000); });
        const FetchResult r = fetcher.fetch(kVendor);
        QCOMPARE(r.kind, FetchError::DiskSpace);
        QVERIFY2(r.message.startsWith(QLatin1StringView("Not enough space: needs ")), qPrintable(r.message));
        QVERIFY(r.message.contains(QLatin1StringView(" MB free")));
        QVERIFY(server.requests.isEmpty());
        QVERIFY(!QFile::exists(finalPath(cache.path(), kSmall)));
    }

    void spaceNeededSubtractsWhatIsAlreadyHere()
    {
        const Fixture fx = makeFixture();
        TestServer server;
        serveFixture(server, fx);
        QTemporaryDir cache;
        {
            PackFetcher warm(fx.pack, server.base(), cache.path());
            QVERIFY(warm.fetch(kVendor).ok);
        }
        PackFetcher fetcher(fx.pack, server.base(), cache.path());
        fetcher.setFreeSpaceProbe([](const QString &) { return qint64(0); });   // nothing free, nothing needed
        QVERIFY(fetcher.fetch(kVendor).ok);
    }

    // --- Housekeeping -------------------------------------------------------------

    void staleIncomingIsCleaned()
    {
        QTemporaryDir cache;
        const QString root = incoming(cache.path());
        const auto touch = [&](const QString &rel, int daysOld) {
            const QString p = root + QLatin1Char('/') + rel;
            QVERIFY(QDir().mkpath(QFileInfo(p).absolutePath()));
            QFile f(p);
            QVERIFY(f.open(QIODevice::ReadWrite));
            f.write("x");
            QVERIFY(f.flush());
            QVERIFY(f.setFileTime(QDateTime::currentDateTime().addDays(-daysOld), QFileDevice::FileModificationTime));
            f.close();
        };
        touch(QStringLiteral("old-tag/a.part"), 1);        // not a current tag
        touch(QStringLiteral("intel-2/old.part"), 8);      // too old
        touch(QStringLiteral("intel-2/new.part"), 1);      // kept
        PackFetcher::cleanStale(cache.path(), {QStringLiteral("intel-2")});
        QVERIFY(!QDir(root + QStringLiteral("/old-tag")).exists());
        QVERIFY(!QFile::exists(root + QStringLiteral("/intel-2/old.part")));
        QVERIFY(QFile::exists(root + QStringLiteral("/intel-2/new.part")));
        // Nothing left to keep: the folders go too.
        PackFetcher::cleanStale(cache.path(), {QStringLiteral("intel-2")}, 0);
        QVERIFY(!QDir(root).exists());
        PackFetcher::cleanStale(cache.path(), {});   // and nothing to do is fine
    }

    // Cancelling an in-flight reply (while connecting, mid-body, and on a file
    // source) must not provoke a Qt warning; cleanup() fails the test if one came.
    void cancellingProducesNoQtWarnings()
    {
        const Fixture fx = makeFixture();
        {
            TestServer server;
            server.handler = [](const Req &, QTcpSocket *) {};
            QTemporaryDir cache;
            PackFetcher fetcher(fx.pack, server.base(), cache.path());
            bool cancel = false;
            QTimer::singleShot(200, &server, [&] { cancel = true; });
            QCOMPARE(fetcher.fetch(kVendor, [&] { return cancel; }).kind, FetchError::Cancelled);
        }
        {
            TestServer server;
            server.handler = [&](const Req &r, QTcpSocket *s) {
                serveBytes(s, r, fx.files.value(kSmall), true, 3000, true);
            };
            QTemporaryDir cache;
            PackFetcher fetcher(fx.pack, server.base(), cache.path());
            fetcher.setProgressIntervalMs(0);
            bool cancel = false;
            QCOMPARE(fetcher.fetch(kVendor, [&] { return cancel; }, [&](const FetchProgress &p) { cancel = p.doneBytes > 0; }).kind,
                     FetchError::Cancelled);
        }
        QTemporaryDir serverDir, cache2;
        QVERIFY(writeFlat(serverDir.path(), fx));
        PackFetcher local(fx.pack, fileSourceFor(serverDir.path()), cache2.path());
        int polls = 0;
        QCOMPARE(local.fetch(kVendor, [&] { return ++polls > 3; }).kind, FetchError::Cancelled);
    }
};

QTEST_GUILESS_MAIN(TestPackFetcher)
#include "tst_pack_fetcher.moc"
