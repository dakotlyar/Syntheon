// SPDX-License-Identifier: GPL-3.0-or-later
// The runtime installer and the pinned-runtime lookup (Phase 4d §4, §14): local archives, a fake tar and a
// fake Visual C++ host. No real command, installer or download runs, and nothing is written outside the
// test's own folder. (The real archives and the real tar are checked by hand, in a container.)
#include "dir_link.h"
#include "tests/npu/detect/detect.h"
#include "tests/npu/runtime/runtime_installer.h"

#include "core/fs_util.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>

using namespace sb::npu;

namespace {

QByteArray sha256Hex(const QByteArray &b)
{
    return QCryptographicHash::hash(b, QCryptographicHash::Sha256).toHex();
}

QByteArray body(int seed, int n = 5000)
{
    QByteArray b(n, Qt::Uninitialized);
    quint32 x = quint32(seed) * 2654435761u + 7u;
    for (int i = 0; i < n; ++i) {
        x = x * 1664525u + 1013904223u;
        b[i] = char(x >> 24);
    }
    return b;
}

// --- a test archive: not tar, just a list of members the fake archiver reads back ----------------------------

struct Member {
    QString name;
    int kind = 0;        // 0 file, 1 link (data = target), 2 planted: always unpacked, even if nobody asked for it
    QByteArray data;
};

QByteArray makeArchive(const QList<Member> &members, int cutAt = -1)
{
    QByteArray out;
    QDataStream ds(&out, QIODevice::WriteOnly);
    ds << quint32(members.size());
    for (const Member &m : members)
        ds << m.name << qint32(m.kind) << m.data;
    if (cutAt >= 0 && cutAt < out.size())
        out.truncate(cutAt);   // cut short
    return out;
}

bool readArchive(const QString &path, QList<Member> *out)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    QDataStream ds(&f);
    quint32 n = 0;
    ds >> n;
    for (quint32 i = 0; i < n; ++i) {
        Member m;
        qint32 k = 0;
        ds >> m.name >> k >> m.data;
        if (ds.status() != QDataStream::Ok)
            return false;   // a truncated archive
        m.kind = k;
        out->append(m);
    }
    return true;
}

class FakeArchiver : public Archiver
{
public:
    int lists = 0, extracts = 0;
    int cancelAfterEntries = -1;   // set the cancel flag after this many entries are unpacked
    bool *cancelFlag = nullptr;
    QStringList seenInto;

    bool list(const QString &archive, const QString &, QStringList *names, QString *error, const CancelFn &) override
    {
        ++lists;
        QList<Member> ms;
        if (!readArchive(archive, &ms)) {
            *error = QStringLiteral("unexpected end of archive");
            return false;
        }
        for (const Member &m : ms)
            names->append(m.name);
        return true;
    }

    bool extract(const QString &archive, const QString &, const QString &into, const QStringList &members, QString *error,
                 const CancelFn &cancelled) override
    {
        ++extracts;
        seenInto << into;
        QList<Member> ms;
        if (!readArchive(archive, &ms)) {
            *error = QStringLiteral("unexpected end of archive");
            return false;
        }
        int done = 0;
        for (const Member &m : ms) {
            if (cancelled && cancelled())
                return false;
            if (m.kind != 2 && !members.contains(m.name))
                continue;
            const QString dst = into + QLatin1Char('/') + m.name;
            QDir().mkpath(QFileInfo(dst).absolutePath());
            if (m.kind == 1) {
                sb::testing::makeFileLink(QString::fromUtf8(m.data), dst);   // what tar does with a link member
            } else {
                QFile f(dst);
                if (!f.open(QIODevice::WriteOnly))
                    return false;
                f.write(m.data);
            }
            if (cancelFlag && cancelAfterEntries >= 0 && ++done >= cancelAfterEntries)
                *cancelFlag = true;
        }
        return true;
    }
};

// The Windows folder-permission calls, faked: a folder's owner and ACL are whatever the test says.
class FakeSecurity : public SecurityHost
{
public:
    QMap<QString, SecurityInfo> info;   // by cleaned path; a folder not listed here reads as one made right
    QStringList created;
    int reads = 0;

    static SecurityInfo good(bool isProtected)
    {
        SecurityInfo i;
        i.ownerSid = QStringLiteral("S-1-5-32-544");
        i.daclPresent = true;
        i.daclProtected = isProtected;
        i.aces = {{QStringLiteral("S-1-5-32-544"), 0x1f01ff, true}, {QStringLiteral("S-1-5-18"), 0x1f01ff, true}, {QStringLiteral("S-1-5-32-545"), 0x1200a9, true}};
        return i;
    }

    bool createSecure(const QString &path, QString *) override
    {
        created << QDir::cleanPath(path);
        if (!QFileInfo::exists(path))
            QDir().mkpath(path);
        if (!info.contains(QDir::cleanPath(path)))
            info.insert(QDir::cleanPath(path), good(true));
        return true;
    }
    bool read(const QString &path, SecurityInfo *out, QString *error) override
    {
        ++reads;
        const QString p = QDir::cleanPath(path);
        if (!QFileInfo::exists(p)) {
            *error = QStringLiteral("not there");
            return false;
        }
        *out = info.contains(p) ? info.value(p) : good(false);
        return true;
    }
};

class FakeHeld : public HeldFile
{
public:
    FakeHeld(QString path, bool *held) : m_path(std::move(path)), m_held(held) { *m_held = true; }
    ~FakeHeld() override { *m_held = false; }
    QByteArray sha256Hex(const CancelFn &) override
    {
        QFile f(m_path);
        return f.open(QIODevice::ReadOnly) ? ::sha256Hex(f.readAll()) : QByteArray();
    }

private:
    QString m_path;
    bool *m_held;
};

class FakeVc : public VcHost
{
public:
    bool isPresent = false;
    bool signatureOk = true;
    int exitCode = 0;
    bool launchFails = false;
    QString launchError;
    // what happened, in order
    QStringList log;
    QStringList args;
    bool held = false;
    bool heldAtLaunch = false, signedBeforeLaunch = false, existedAtLaunch = false;
    QString launched;

    bool present(const QString &) override
    {
        log << QStringLiteral("present");
        return isPresent;
    }
    std::unique_ptr<HeldFile> hold(const QString &path, QString *) override
    {
        log << QStringLiteral("hold");
        return std::make_unique<FakeHeld>(path, &held);
    }
    bool verifySignature(HeldFile &, const QString &, const QString &, QString *error) override
    {
        log << QStringLiteral("verify");
        if (!signatureOk)
            *error = QStringLiteral("not signed by Microsoft");
        return signatureOk;
    }
    bool launchElevated(const QString &path, const QStringList &arguments, const CancelFn &cancelled, int *code, QString *error) override
    {
        log << QStringLiteral("launch");
        if (cancelled && cancelled()) {   // cancelled while waiting for the installer
            *error = QStringLiteral("cancelled");
            return false;
        }
        launched = path;
        args = arguments;
        heldAtLaunch = held;
        signedBeforeLaunch = log.contains(QStringLiteral("verify"));
        existedAtLaunch = QFileInfo::exists(path);
        if (launchFails) {
            *error = launchError;
            return false;
        }
        *code = exitCode;
        return true;
    }
};

// A pin the tests make: two archives, files in folders, and (on request) links.
struct Fixture {
    QByteArray archive0, archive1;
    RuntimePin pin;
    QList<Member> m0, m1;
};

Fixture makeFixture(const QString &os = QStringLiteral("linux"), bool withLinks = false)
{
    Fixture f;
    f.m0 = {{QStringLiteral("top/lib/engine.bin"), 0, body(1)},
            {QStringLiteral("top/lib/helper.bin"), 0, body(2)},
            {QStringLiteral("top/docs/readme.txt"), 0, body(3)},   // in the archive, not on the list
            {QStringLiteral("top/lib/alias"), 1, QByteArray("engine.bin")}};   // a link in the archive, not on the list
    f.m1 = {{QStringLiteral("plugin.bin"), 0, body(4)}, {QStringLiteral("LICENSE"), 0, body(5, 300)}};
    f.archive0 = makeArchive(f.m0);
    f.archive1 = makeArchive(f.m1);
    RuntimePin p;
    p.vendor = NpuVendor::Intel;
    p.os = os;
    p.arch = QStringLiteral("x86_64");
    p.distro = os == QLatin1String("linux") ? QStringLiteral("ubuntu22") : QString();
    p.id = QStringLiteral("testrt");
    p.version = QStringLiteral("1.2.3");
    p.engineDir = QStringLiteral("lib");
    p.archives = {{QStringLiteral("first.tar.gz"), QStringLiteral("https://example.com/first.tar.gz"), QStringLiteral("tgz"), QString::fromLatin1(sha256Hex(f.archive0)),
                   f.archive0.size()},
                  {QStringLiteral("second.zip"), QStringLiteral("https://example.com/second.zip"), QStringLiteral("zip"), QString::fromLatin1(sha256Hex(f.archive1)),
                   f.archive1.size()}};
    p.files = {{0, QStringLiteral("top/lib/engine.bin"), QStringLiteral("lib/engine.bin"), QString::fromLatin1(sha256Hex(body(1))), 5000},
               {0, QStringLiteral("top/lib/helper.bin"), QStringLiteral("lib/helper.bin"), QString::fromLatin1(sha256Hex(body(2))), 5000},
               {1, QStringLiteral("plugin.bin"), QStringLiteral("lib/plugin.bin"), QString::fromLatin1(sha256Hex(body(4))), 5000},
               {1, QStringLiteral("LICENSE"), QStringLiteral("LICENSE-testrt"), QString::fromLatin1(sha256Hex(body(5, 300))), 300}};
    if (withLinks)
        // libx.so -> libx.so.1 -> libx.so.1.2.3: a link that points at another link (listed before its target, as tar lists them)
        p.links = {{QStringLiteral("lib/engine.so"), QStringLiteral("engine.so.1")}, {QStringLiteral("lib/engine.so.1"), QStringLiteral("engine.bin")}};
    f.pin = p;
    return f;
}

} // namespace

class TestNpuRuntime : public QObject
{
    Q_OBJECT

private:
    std::unique_ptr<QTemporaryDir> m_root;      // stands for the user's data location
    std::unique_ptr<QTemporaryDir> m_server;    // the "vendor's page"
    FakeArchiver m_tar;
    FakeVc m_vc;

    void serve(const Fixture &f)
    {
        QFile a(m_server->filePath(f.pin.archives.at(0).name));
        QVERIFY(a.open(QIODevice::WriteOnly));
        a.write(f.archive0);
        QFile b(m_server->filePath(f.pin.archives.at(1).name));
        QVERIFY(b.open(QIODevice::WriteOnly));
        b.write(f.archive1);
    }

    InstallOptions options()
    {
        InstallOptions o;
        o.root = m_root->path();
        o.archiver = &m_tar;
        o.vcHost = &m_vc;
        o.urlFor = [this](const RuntimeArchive &a) { return QUrl::fromLocalFile(m_server->filePath(a.name)); };
        o.sourceFor = [this](const RuntimeArchive &) { return QUrl::fromLocalFile(m_server->path()).toString(); };
        o.freeSpace = [](const QString &) { return qint64(1) << 40; };
        o.progressIntervalMs = 0;
        return o;
    }

    // Everything under the temp root that is not under <root>/Syntheon/runtimes.
    QStringList outsideRuntimes() const
    {
        QStringList out;
        const QString runtimes = QDir(m_root->path()).filePath(QStringLiteral("Syntheon/runtimes"));
        QDirIterator it(m_root->path(), QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString p = it.next();
            if (!p.startsWith(runtimes + QLatin1Char('/')) && p != runtimes && p != QDir(m_root->path()).filePath(QStringLiteral("Syntheon")))
                out << p;
        }
        return out;
    }
    QStringList filesUnder(const QString &dir) const
    {
        QStringList out;
        QDirIterator it(dir, QDir::Files | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        while (it.hasNext())
            out << QDir(dir).relativeFilePath(it.next());
        out.sort();
        return out;
    }
    QString dest(const Fixture &f) const { return installFolder(f.pin, m_root->path()); }
    bool nothingLeft(const Fixture &f) const
    {
        const QString runtimes = runtimesRoot(m_root->path());
        return !QFileInfo::exists(dest(f)) && !QFileInfo::exists(runtimes + QStringLiteral("/.staging-") + f.pin.folderName());
    }

    // Skips the test where this account can't make a real symbolic link (Windows without Developer Mode).
    void requireFileLinks()
    {
        QTemporaryDir d;
        QFile target(d.filePath(QStringLiteral("t")));
        if (!target.open(QIODevice::WriteOnly) || !sb::testing::makeFileLink(target.fileName(), d.filePath(QStringLiteral("l"))))
            QSKIP("this account can't make a symbolic link (on Windows that needs Developer Mode)");
    }

private:
    struct VcFixture {
        QByteArray exe = body(77, 20000);
        VcRedistPin pin;
    };
    VcFixture serveVc()
    {
        VcFixture v;
        QFile ef(m_server->filePath(QStringLiteral("VC_redist.x64.exe")));
        if (ef.open(QIODevice::WriteOnly))
            ef.write(v.exe);
        v.pin = {QStringLiteral("x86_64"), QStringLiteral("VC_redist.x64.exe"), QStringLiteral("https://example.com/VC_redist.x64.exe"),
                 QStringLiteral("14.44.1.0"), QString::fromLatin1(sha256Hex(v.exe)), v.exe.size(), QStringLiteral("Microsoft Corporation")};
        return v;
    }

private slots:
    void init()
    {
        m_root = std::make_unique<QTemporaryDir>();
        m_server = std::make_unique<QTemporaryDir>();
        m_tar = FakeArchiver();
        m_vc = FakeVc();
    }

    // --- the happy path ---------------------------------------------------------------------------------

    void installsExactlyTheListedFilesAndNothingOutsideTheRuntimesFolder()
    {
        const Fixture f = makeFixture();
        serve(f);
        const QStringList before = outsideRuntimes();
        QStringList steps;
        RuntimeInstaller inst(f.pin, options());
        const InstallResult r = inst.install({}, [&](const InstallProgress &p) {
            if (steps.isEmpty() || steps.last() != p.step)
                steps << p.step;
        });
        QVERIFY2(r.ok, qPrintable(r.message + QLatin1Char(' ') + r.detail));
        QVERIFY(r.filesInstalled);
        QCOMPARE(steps, (QStringList{QStringLiteral("download"), QStringLiteral("verify"), QStringLiteral("unpack"), QStringLiteral("check"),
                                     QStringLiteral("swap")}));
        // The folder holds the four listed files, at their install paths. The unlisted readme and the link never came out.
        QCOMPARE(filesUnder(dest(f)), (QStringList{QStringLiteral("LICENSE-testrt"), QStringLiteral("lib/engine.bin"), QStringLiteral("lib/helper.bin"),
                                                   QStringLiteral("lib/plugin.bin")}));
        for (const RuntimeFile &file : f.pin.files) {
            QFile p(dest(f) + QLatin1Char('/') + file.installPath);
            QVERIFY(p.open(QIODevice::ReadOnly));
            QCOMPARE(sha256Hex(p.readAll()), file.sha256.toLatin1());
        }
        // No staging or download left; nothing written anywhere but the runtimes folder; no administrator step on Linux.
        const QString runtimes = runtimesRoot(m_root->path());
        QStringList top;
        for (const QFileInfo &fi : QDir(runtimes).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden))
            top << fi.fileName();
        QCOMPARE(top, QStringList{QStringLiteral("intel")});
        QCOMPARE(outsideRuntimes(), before);
        QVERIFY(m_vc.log.isEmpty());
        QCOMPARE(m_tar.lists, 2);
        QCOMPARE(m_tar.extracts, 2);
        // Each archive unpacked into a folder of its own inside the staging area (two LICENSEs can't collide).
        QCOMPARE(m_tar.seenInto.size(), 2);
        QVERIFY(m_tar.seenInto.at(0) != m_tar.seenInto.at(1));
        for (const QString &into : std::as_const(m_tar.seenInto))
            QVERIFY(into.startsWith(runtimes + QStringLiteral("/.staging-")));
        // Reinstalling replaces the folder.
        QFile stale(dest(f) + QStringLiteral("/lib/old-leftover"));
        QVERIFY(stale.open(QIODevice::WriteOnly));
        stale.close();
        QVERIFY(RuntimeInstaller(f.pin, options()).install().ok);
        QVERIFY(!QFileInfo::exists(dest(f) + QStringLiteral("/lib/old-leftover")));
        QVERIFY(!QFileInfo::exists(dest(f) + QStringLiteral(".old")));
    }

    void linksAreMadeByTheAppAfterTheFilesAreChecked()
    {
#if defined(Q_OS_WIN)
        QSKIP("the app makes these links on Linux only (the Windows pins have none)");
#endif
        const Fixture f = makeFixture(QStringLiteral("linux"), true);
        serve(f);
        const InstallResult r = RuntimeInstaller(f.pin, options()).install();
        QVERIFY2(r.ok, qPrintable(r.message + r.detail));
        const QFileInfo l(dest(f) + QStringLiteral("/lib/engine.so"));
        QVERIFY(l.isSymbolicLink());
        QCOMPARE(QFileInfo(l.symLinkTarget()).fileName(), QStringLiteral("engine.so.1"));
        QCOMPARE(QFileInfo(dest(f) + QStringLiteral("/lib/engine.so.1")).symLinkTarget(), dest(f) + QStringLiteral("/lib/engine.bin"));
        QCOMPARE(QDir(dest(f) + QStringLiteral("/lib")).entryList(QDir::Files | QDir::System).size(), 5);   // three files and two links
        QCOMPARE(checkInstalledRuntime(f.pin, m_root->path(), true).state, RuntimeState::Ready);
        // A link that points elsewhere is not the link it should be.
        QVERIFY(QFile::remove(l.filePath()));
        QVERIFY(sb::testing::makeFileLink(QStringLiteral("helper.bin"), l.filePath()));   // (engine.so should point at engine.so.1)
        QCOMPARE(checkInstalledRuntime(f.pin, m_root->path(), false).state, RuntimeState::Damaged);
    }

    // --- bad bytes ------------------------------------------------------------------------------------------

    void anArchiveThatIsNotThePinnedOneInstallsNothing()
    {
        Fixture f = makeFixture();
        serve(f);
        QFile a(m_server->filePath(f.pin.archives.at(0).name));   // one byte of the first archive changed on the vendor's page
        QVERIFY(a.open(QIODevice::ReadWrite));
        a.seek(40);
        a.write("Z");
        a.close();
        const InstallResult r = RuntimeInstaller(f.pin, options()).install();
        QVERIFY(!r.ok);
        QCOMPARE(r.kind, InstallError::ArchiveSha);
        QVERIFY(r.message.contains(QLatin1StringView("didn't match the tested version")));
        QVERIFY(r.message.contains(QLatin1StringView("Intel")));
        QCOMPARE(m_tar.lists, 0);       // never opened
        QCOMPARE(m_tar.extracts, 0);
        QVERIFY(nothingLeft(f));
        QVERIFY(m_vc.log.isEmpty());
    }

    void aFileWhoseSha256IsNotThePinnedOneInstallsNothing()
    {
        Fixture f = makeFixture();
        f.pin.files[1].sha256 = QString::fromLatin1(sha256Hex("something else"));   // the archive is the pinned one; this file is not
        serve(f);
        const InstallResult r = RuntimeInstaller(f.pin, options()).install();
        QVERIFY(!r.ok);
        QCOMPARE(r.kind, InstallError::FileCheck);
        QVERIFY(r.detail.contains(QLatin1StringView("lib/helper.bin")));
        QVERIFY(nothingLeft(f));
    }

    void aFileOfTheWrongSizeInstallsNothing()
    {
        Fixture f = makeFixture();
        f.pin.files[0].size = 4999;
        serve(f);
        const InstallResult r = RuntimeInstaller(f.pin, options()).install();
        QCOMPARE(r.kind, InstallError::FileCheck);
        QVERIFY(nothingLeft(f));
    }

    void anArchiveMemberOutsideTheListIsRefused()
    {
        Fixture f = makeFixture();
        f.m0.append({QStringLiteral("top/lib/planted.dll"), 2, body(9)});   // a tar that writes more than it was asked to
        f.archive0 = makeArchive(f.m0);
        f.pin.archives[0].sha256 = QString::fromLatin1(sha256Hex(f.archive0));
        f.pin.archives[0].size = f.archive0.size();
        serve(f);
        const InstallResult r = RuntimeInstaller(f.pin, options()).install();
        QVERIFY(!r.ok);
        QCOMPARE(r.kind, InstallError::Unsafe);
        QVERIFY(r.detail.contains(QLatin1StringView("planted.dll")));
        QVERIFY(nothingLeft(f));
    }

    void aLinkInTheArchiveIsRefused()
    {
        requireFileLinks();
        Fixture f = makeFixture();
        // The listed member is itself a link (to somewhere else): tar would unpack it as a link.
        f.m0[1] = {QStringLiteral("top/lib/helper.bin"), 1, QByteArray("/etc/hostname")};
        f.archive0 = makeArchive(f.m0);
        f.pin.archives[0].sha256 = QString::fromLatin1(sha256Hex(f.archive0));
        f.pin.archives[0].size = f.archive0.size();
        serve(f);
        const InstallResult r = RuntimeInstaller(f.pin, options()).install();
        QVERIFY(!r.ok);
        QCOMPARE(r.kind, InstallError::Unsafe);
        QVERIFY(r.message.contains(QLatin1StringView("link")));
        QVERIFY(nothingLeft(f));
        // A link in the archive that isn't listed is never unpacked, and doesn't matter.
        const Fixture g = makeFixture();
        serve(g);
        QVERIFY(RuntimeInstaller(g.pin, options()).install().ok);
    }

    void aTruncatedArchiveFailsToUnpack()
    {
        Fixture f = makeFixture();
        f.archive1 = makeArchive(f.m1, 600);   // cut short (and the pin is for the cut-short bytes, so the SHA-256 matches)
        f.pin.archives[1].sha256 = QString::fromLatin1(sha256Hex(f.archive1));
        f.pin.archives[1].size = f.archive1.size();
        serve(f);
        const InstallResult r = RuntimeInstaller(f.pin, options()).install();
        QVERIFY(!r.ok);
        QCOMPARE(r.kind, InstallError::Unpack);
        QCOMPARE(r.message, QStringLiteral("Couldn't unpack the runtime."));
        QVERIFY(r.detail.contains(QLatin1StringView("unexpected end")));
        QVERIFY(nothingLeft(f));
    }

    void aListedMemberThatIsNotInTheArchiveFailsToUnpack()
    {
        Fixture f = makeFixture();
        f.pin.files[2].archivePath = QStringLiteral("no-such-member.bin");
        serve(f);
        const InstallResult r = RuntimeInstaller(f.pin, options()).install();
        QCOMPARE(r.kind, InstallError::Unpack);
        QVERIFY(nothingLeft(f));
    }

    void aSecondInstallOverAGoodOneKeepsItWhenTheNewOneFails()
    {
        const Fixture good = makeFixture();
        serve(good);
        QVERIFY(RuntimeInstaller(good.pin, options()).install().ok);
        Fixture bad = makeFixture();
        bad.pin.files[0].sha256 = QString(64, QLatin1Char('0'));
        const InstallResult r = RuntimeInstaller(bad.pin, options()).install();
        QVERIFY(!r.ok);
        QCOMPARE(checkInstalledRuntime(good.pin, m_root->path(), true).state, RuntimeState::Ready);   // the earlier copy is untouched
    }

    // --- no tar, no room, a link on the way ----------------------------------------------------------------------

    void noTarIsSaid()
    {
        const Fixture f = makeFixture();
        serve(f);
        InstallOptions o = options();
        o.archiver = nullptr;
        const InstallResult r = RuntimeInstaller(f.pin, o).install();
        QCOMPARE(r.kind, InstallError::Unpack);
        QVERIFY(nothingLeft(f));
    }

    void notEnoughRoomIsSaidBeforeAnythingIsDownloaded()
    {
        const Fixture f = makeFixture();
        serve(f);
        InstallOptions o = options();
        o.freeSpace = [](const QString &) { return qint64(100); };
        const InstallResult r = RuntimeInstaller(f.pin, o).install();
        QCOMPARE(r.kind, InstallError::Local);
        QVERIFY(r.message.startsWith(QLatin1StringView("Not enough space")));
        QVERIFY(!QFileInfo::exists(runtimesRoot(m_root->path()) + QStringLiteral("/.dl")));
    }

    void aLinkInTheRuntimesFolderIsRefused()
    {
        const Fixture f = makeFixture();
        serve(f);
        QTemporaryDir elsewhere;
        QVERIFY(QDir().mkpath(runtimesRoot(m_root->path())));
        if (!sb::testing::makeDirLink(elsewhere.path(), runtimesRoot(m_root->path()) + QStringLiteral("/intel")))
            QSKIP("this platform won't make a link here");
        const InstallResult r = RuntimeInstaller(f.pin, options()).install();
        QCOMPARE(r.kind, InstallError::Local);
        QVERIFY(QDir(elsewhere.path()).isEmpty());
        QVERIFY(m_tar.extracts == 0);
    }

    // --- cancel --------------------------------------------------------------------------------------------------

    // Cancel on the Nth poll, for every N: during the download, the checks, the unpack, the file checks and the
    // swap. Whatever N, no half-made folder, staging folder or partial download is left.
    void cancelAtEveryStageLeavesNothing()
    {
        const Fixture f = makeFixture();
        serve(f);
        bool sawCancelled = false, sawOk = false;
        for (int n = 1; n <= 80; ++n) {
            QTemporaryDir root;
            InstallOptions o = options();
            o.root = root.path();
            m_tar = FakeArchiver();
            int polls = 0;
            const InstallResult r = RuntimeInstaller(f.pin, o).install([&] { return ++polls >= n; });
            if (r.ok) {
                sawOk = true;
                break;
            }
            QCOMPARE(r.kind, InstallError::Cancelled);
            sawCancelled = true;
            const QString runtimes = runtimesRoot(root.path());
            QVERIFY2(!QFileInfo::exists(installFolder(f.pin, root.path())), qPrintable(QStringLiteral("n=%1 left an install folder").arg(n)));
            QVERIFY2(!QFileInfo::exists(runtimes + QStringLiteral("/.staging-") + f.pin.folderName()), qPrintable(QStringLiteral("n=%1 left staging").arg(n)));
            QVERIFY2(!QFileInfo::exists(runtimes + QStringLiteral("/.dl")), qPrintable(QStringLiteral("n=%1 left a download").arg(n)));
        }
        QVERIFY(sawCancelled && sawOk);
    }

    void cancelWhileUnpackingKillsTheUnpackAndCleansUp()
    {
        const Fixture f = makeFixture();
        serve(f);
        bool cancel = false;
        m_tar.cancelFlag = &cancel;
        m_tar.cancelAfterEntries = 1;   // after the first file comes out
        const InstallResult r = RuntimeInstaller(f.pin, options()).install([&] { return cancel; });
        QCOMPARE(r.kind, InstallError::Cancelled);
        QVERIFY(m_tar.extracts >= 1);
        QVERIFY(nothingLeft(f));
        QVERIFY(!QFileInfo::exists(runtimesRoot(m_root->path()) + QStringLiteral("/.dl")));
    }

    // --- Windows: Microsoft's Visual C++ runtime, the one step that needs administrator rights -------------------------------

    void theVisualCRuntimeIsOnlyInstalledWhenItIsMissingAndOnlyAfterItIsChecked()
    {
        Fixture f = makeFixture(QStringLiteral("windows"));
        serve(f);
        const QByteArray exe = body(77, 20000);
        QFile ef(m_server->filePath(QStringLiteral("VC_redist.x64.exe")));
        QVERIFY(ef.open(QIODevice::WriteOnly));
        ef.write(exe);
        ef.close();
        VcRedistPin vc{QStringLiteral("x86_64"), QStringLiteral("VC_redist.x64.exe"), QStringLiteral("https://example.com/VC_redist.x64.exe"),
                       QStringLiteral("14.44.1.0"), QString::fromLatin1(sha256Hex(exe)), exe.size(), QStringLiteral("Microsoft Corporation")};
        InstallOptions o = options();
        o.vcPin = &vc;

        // Present: nothing is downloaded or launched.
        m_vc.isPresent = true;
        InstallResult r = RuntimeInstaller(f.pin, o).install();
        QVERIFY2(r.ok, qPrintable(r.message));
        QCOMPARE(m_vc.log, QStringList{QStringLiteral("present")});

        // Missing: held, checked, signed, then launched with exactly the fixed arguments; and it is gone afterwards.
        m_vc = FakeVc();
        r = RuntimeInstaller(f.pin, o).install();
        QVERIFY2(r.ok, qPrintable(r.message + r.detail));
        QCOMPARE(m_vc.log, (QStringList{QStringLiteral("present"), QStringLiteral("hold"), QStringLiteral("verify"), QStringLiteral("launch")}));
        QCOMPARE(m_vc.args, (QStringList{QStringLiteral("/install"), QStringLiteral("/quiet"), QStringLiteral("/norestart")}));
        QCOMPARE(m_vc.args, vcRedistArguments());
        QVERIFY(m_vc.heldAtLaunch);          // still held open when it ran
        QVERIFY(m_vc.signedBeforeLaunch);
        QVERIFY(m_vc.existedAtLaunch);
        // From a fresh folder of its own, inside the runtimes folder, and removed afterwards.
        QVERIFY(m_vc.launched.startsWith(runtimesRoot(m_root->path()) + QStringLiteral("/.vc-")));
        QVERIFY(!QFileInfo::exists(m_vc.launched));
        QVERIFY(!QFileInfo::exists(QFileInfo(m_vc.launched).absolutePath()));
        QVERIFY(!m_vc.held);
        QVERIFY(outsideRuntimes().isEmpty());
    }

    void aVisualCInstallerThatIsNotThePinnedOneIsNeverRun()
    {
        Fixture f = makeFixture(QStringLiteral("windows"));
        serve(f);
        QFile ef(m_server->filePath(QStringLiteral("VC_redist.x64.exe")));
        QVERIFY(ef.open(QIODevice::WriteOnly));
        ef.write(body(78, 20000));
        ef.close();
        // The fetcher refuses it (wrong SHA-256); nothing is launched either way.
        VcRedistPin vc{QStringLiteral("x86_64"), QStringLiteral("VC_redist.x64.exe"), QStringLiteral("https://example.com/VC_redist.x64.exe"),
                       QStringLiteral("14.44.1.0"), QString::fromLatin1(sha256Hex(body(79, 20000))), 20000, QStringLiteral("Microsoft Corporation")};
        InstallOptions o = options();
        o.vcPin = &vc;
        const InstallResult r = RuntimeInstaller(f.pin, o).install();
        QVERIFY(!r.ok);
        QCOMPARE(r.kind, InstallError::VcFailed);
        QVERIFY(r.filesInstalled);                       // the runtime itself stays
        QVERIFY(!m_vc.log.contains(QStringLiteral("launch")));
        QVERIFY(QFileInfo::exists(dest(f)));
    }

    void aVisualCInstallerWithoutMicrosoftsSignatureIsNeverRun()
    {
        Fixture f = makeFixture(QStringLiteral("windows"));
        serve(f);
        const QByteArray exe = body(77, 20000);
        QFile ef(m_server->filePath(QStringLiteral("VC_redist.x64.exe")));
        QVERIFY(ef.open(QIODevice::WriteOnly));
        ef.write(exe);
        ef.close();
        VcRedistPin vc{QStringLiteral("x86_64"), QStringLiteral("VC_redist.x64.exe"), QStringLiteral("https://example.com/VC_redist.x64.exe"),
                       QStringLiteral("14.44.1.0"), QString::fromLatin1(sha256Hex(exe)), exe.size(), QStringLiteral("Microsoft Corporation")};
        InstallOptions o = options();
        o.vcPin = &vc;
        m_vc.signatureOk = false;
        const InstallResult r = RuntimeInstaller(f.pin, o).install();
        QCOMPARE(r.kind, InstallError::VcFailed);
        QVERIFY(r.message.contains(QLatin1StringView("isn't signed by Microsoft")));
        QCOMPARE(m_vc.log, (QStringList{QStringLiteral("present"), QStringLiteral("hold"), QStringLiteral("verify")}));   // never launched
        QVERIFY(!m_vc.held);
        QVERIFY(outsideRuntimes().isEmpty());
        QVERIFY(QDir(runtimesRoot(m_root->path())).entryList(QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot).filter(QStringLiteral(".vc-")).isEmpty());
    }

    void theAdministratorPromptRefusedKeepsTheRuntimeAndSaysSo()
    {
        Fixture f = makeFixture(QStringLiteral("windows"));
        serve(f);
        const QByteArray exe = body(77, 20000);
        QFile ef(m_server->filePath(QStringLiteral("VC_redist.x64.exe")));
        QVERIFY(ef.open(QIODevice::WriteOnly));
        ef.write(exe);
        ef.close();
        VcRedistPin vc{QStringLiteral("x86_64"), QStringLiteral("VC_redist.x64.exe"), QStringLiteral("https://example.com/VC_redist.x64.exe"),
                       QStringLiteral("14.44.1.0"), QString::fromLatin1(sha256Hex(exe)), exe.size(), QStringLiteral("Microsoft Corporation")};
        InstallOptions o = options();
        o.vcPin = &vc;
        m_vc.launchFails = true;
        m_vc.launchError = QStringLiteral("the administrator prompt returned Win32 error 1223");
        InstallResult r = RuntimeInstaller(f.pin, o).install();
        QCOMPARE(r.kind, InstallError::VcRefused);
        QVERIFY(r.filesInstalled);
        QVERIFY(r.message.contains(QLatin1StringView("Visual C++")));
        QCOMPARE(checkInstalledRuntime(f.pin, m_root->path(), true).state, RuntimeState::Ready);

        // The installer's own answers: 3010 = fine, restart wanted; 1638 = a newer one is there; anything else fails.
        for (const auto &c : {std::pair<int, InstallError>{3010, InstallError::None}, {1638, InstallError::None}, {5, InstallError::VcFailed}}) {
            m_vc = FakeVc();
            m_vc.exitCode = c.first;
            r = RuntimeInstaller(f.pin, o).install();
            QCOMPARE(r.kind, c.second);
            QCOMPARE(r.rebootNeeded, c.first == 3010);
        }
    }

    // --- §4.4: finding the runtime, and checking it before every load -----------------------------------------------------

    void aGoodInstallIsReadyAndEveryKindOfDamageIsFound()
    {
        const Fixture f = makeFixture(QStringLiteral("linux"), false);
        serve(f);
        QCOMPARE(checkInstalledRuntime(f.pin, m_root->path(), true).state, RuntimeState::NotInstalled);
        QVERIFY(RuntimeInstaller(f.pin, options()).install().ok);
        const RuntimeCheck ok = checkInstalledRuntime(f.pin, m_root->path(), true);
        QCOMPARE(ok.state, RuntimeState::Ready);
        QCOMPARE(ok.engineDir, dest(f) + QStringLiteral("/lib"));

        const QString engine = dest(f) + QStringLiteral("/lib/engine.bin");
        // A changed file of the same size: the quick look (detection) doesn't see it, the check before a load does.
        QFile c(engine);
        QVERIFY(c.open(QIODevice::ReadWrite));
        c.write("Z");
        c.close();
        QCOMPARE(checkInstalledRuntime(f.pin, m_root->path(), false).state, RuntimeState::Ready);
        const RuntimeCheck bad = checkInstalledRuntime(f.pin, m_root->path(), true);
        QCOMPARE(bad.state, RuntimeState::Damaged);
        QVERIFY(bad.problem.contains(QLatin1StringView("lib/engine.bin")));
        // Fixed again, then a different size.
        QVERIFY(RuntimeInstaller(f.pin, options()).install().ok);
        QFile s(engine);
        QVERIFY(s.open(QIODevice::Append));
        s.write("x");
        s.close();
        QCOMPARE(checkInstalledRuntime(f.pin, m_root->path(), false).state, RuntimeState::Damaged);
        // A missing file.
        QVERIFY(RuntimeInstaller(f.pin, options()).install().ok);
        QVERIFY(QFile::remove(dest(f) + QStringLiteral("/lib/plugin.bin")));
        const RuntimeCheck gone = checkInstalledRuntime(f.pin, m_root->path(), false);
        QCOMPARE(gone.state, RuntimeState::Damaged);
        QVERIFY(gone.problem.contains(QLatin1StringView("plugin.bin is missing")));
        QVERIFY(removeInstalledRuntime(f.pin, m_root->path()));
        QCOMPARE(checkInstalledRuntime(f.pin, m_root->path(), false).state, RuntimeState::NotInstalled);
    }

    // Remove takes the earlier copy a Reinstall left aside with it, and the unsafe-folder verdict names the real reason in plain words.
    void removeTakesTheOldCopyToo()
    {
        const Fixture f = makeFixture();
        serve(f);
        QVERIFY(RuntimeInstaller(f.pin, options()).install().ok);
        QVERIFY(QDir().mkpath(dest(f) + QStringLiteral(".old/lib")));
        QVERIFY(removeInstalledRuntime(f.pin, m_root->path()));
        QVERIFY(!QFileInfo::exists(dest(f)));
        QVERIFY(!QFileInfo::exists(dest(f) + QStringLiteral(".old")));
    }

    void theUnsafeVerdictNamesWhoCanWrite()
    {
        // Not protected AND Users can write: the reason is the write access (that is the danger), with the group named.
        SecurityInfo both = FakeSecurity::good(false);
        both.aces.append({QStringLiteral("S-1-5-32-545"), 0x2, true});
        const QString why = checkSecurity(both, true);
        QVERIFY2(why.startsWith(QLatin1String("Users (S-1-5-32-545) can write to it")), qPrintable(why));
        // Only the inheritance is wrong: it says that, in plain words.
        const QString inherit = checkSecurity(FakeSecurity::good(false), true);
        QVERIFY2(inherit.contains(QLatin1String("takes its permissions from its parent folder")), qPrintable(inherit));
        QVERIFY(!inherit.contains(QLatin1String("inherits")));
    }

    // A file swapped for a link (to a copy of the right bytes) is damage, and the link is never followed.
    void aFileSwappedForALinkIsDamaged()
    {
        requireFileLinks();
        const Fixture f = makeFixture(QStringLiteral("linux"), false);
        serve(f);
        QVERIFY(RuntimeInstaller(f.pin, options()).install().ok);
        const QString engine = dest(f) + QStringLiteral("/lib/engine.bin");
        QTemporaryDir other;
        QVERIFY(QFile::copy(engine, other.filePath(QStringLiteral("copy"))));
        QVERIFY(QFile::remove(engine));
        QVERIFY(sb::testing::makeFileLink(other.filePath(QStringLiteral("copy")), engine));
        QCOMPARE(checkInstalledRuntime(f.pin, m_root->path(), false).state, RuntimeState::Damaged);
        QVERIFY(removeInstalledRuntime(f.pin, m_root->path()));
        QVERIFY(QFileInfo::exists(other.filePath(QStringLiteral("copy"))));   // never followed
    }

    // Detection prefers Syntheon's own copy, falls back to any other install, and names a damaged copy.
    void detectionPrefersThePinnedCopyAndFallsBack()
    {
#if defined(Q_OS_LINUX) || defined(Q_OS_WIN)
        Fixture f = makeFixture(
#  if defined(Q_OS_WIN)
            QStringLiteral("windows")
#  else
            QStringLiteral("linux")
#  endif
        );
        f.pin.arch = QSysInfo::currentCpuArchitecture() == QLatin1String("arm64") ? QStringLiteral("arm64") : QStringLiteral("x86_64");
        const QVector<RuntimePin> pins = {f.pin};
        setRuntimePinsForTest(&pins);
        const auto restore = qScopeGuard([] { setRuntimePinsForTest(nullptr); });
        serve(f);

        QJsonObject npu{{QStringLiteral("name"), QStringLiteral("Intel(R) AI Boost")}, {QStringLiteral("vendor"), QStringLiteral("Intel")},
                        {QStringLiteral("driver"), QStringLiteral("intel_vpu")}};
        sb::SystemSnapshot snap;
        snap.data.insert(QStringLiteral("npus"), QJsonArray{npu});

#  if !defined(Q_OS_WIN)
        for (const char *lib : {"/usr/lib/libze_loader.so.1", "/usr/lib/libze_intel_npu.so.1"}) {   // Intel's user-space driver
            QVERIFY(QDir().mkpath(m_root->path() + QStringLiteral("/usr/lib")));
            QFile file(m_root->path() + QLatin1String(lib));
            QVERIFY(file.open(QIODevice::WriteOnly));
        }
#  endif
        // Nothing installed anywhere: the runtime is missing.
        QCOMPARE(detect(snap, m_root->path()).reason, NaReason::RuntimeMissing);

        // Installed the old way only: found there, and it isn't Syntheon's own copy.
        QTemporaryDir old;
#  if !defined(Q_OS_WIN)
        for (const char *lib : {"/usr/lib/libze_loader.so.1", "/usr/lib/libze_intel_npu.so.1"}) {
            QVERIFY(QDir().mkpath(old.path() + QStringLiteral("/usr/lib")));
            QFile file(old.path() + QLatin1String(lib));
            QVERIFY(file.open(QIODevice::WriteOnly));
        }
#  endif
#  if defined(Q_OS_WIN)
        const QString oldDir = old.path() + QStringLiteral("/Program Files/Intel/openvino_2025.3/runtime/bin/intel64/Release");
        const QStringList names = {QStringLiteral("openvino.dll"), QStringLiteral("openvino_c.dll"), QStringLiteral("openvino_intel_npu_plugin.dll")};
#  else
        const QString oldDir = old.path() + QStringLiteral("/opt/intel/openvino/runtime/lib/intel64");
        const QStringList names = {QStringLiteral("libopenvino.so"), QStringLiteral("libopenvino_c.so"), QStringLiteral("libopenvino_intel_npu_plugin.so")};
#  endif
        QVERIFY(QDir().mkpath(oldDir));
        for (const QString &n : names) {
            QFile file(oldDir + QLatin1Char('/') + n);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("x");
        }
        const NpuDetect oldWay = detect(snap, old.path());
        QCOMPARE(oldWay.reason, NaReason::None);
        QVERIFY(!oldWay.pinnedRuntime);
        QCOMPARE(oldWay.runtimePath, oldDir);

        // Both: Syntheon's own copy is the one used.
        QVERIFY(QDir().mkpath(old.path()));
        InstallOptions o = options();
        o.root = old.path();
        // The Windows fixture's pin names Visual C++ as a need; the fake says it is there, so the install is only the files
        // (otherwise the VC++ step looks for Microsoft's installer on the fake server and the install fails).
        m_vc.isPresent = true;
        const InstallResult installed = RuntimeInstaller(f.pin, o).install();
        QVERIFY2(installed.ok, qPrintable(installed.message + installed.detail));
        const NpuDetect both = detect(snap, old.path());
        QCOMPARE(both.reason, NaReason::None);
        QVERIFY(both.pinnedRuntime);
        QCOMPARE(both.runtimePath, installFolder(f.pin, old.path()) + QStringLiteral("/lib"));

        // Damaged: named, not silently replaced by the other install.
        QVERIFY(QFile::remove(installFolder(f.pin, old.path()) + QStringLiteral("/lib/helper.bin")));
        const NpuDetect damaged = detect(snap, old.path());
        QCOMPARE(damaged.reason, NaReason::RuntimeDamaged);
        QCOMPARE(reasonKey(NaReason::RuntimeDamaged), QStringLiteral("runtime_damaged"));
        QVERIFY(reasonString(NaReason::RuntimeDamaged, {QStringLiteral("Intel")}).contains(QLatin1StringView("Reinstall it")));
#else
        QSKIP("no pinned Intel runtime on this system");
#endif
    }

    // --- Windows: only Administrators and SYSTEM may write where the elevated app loads code from (§4.2, §14) -----------

    void theRuntimesFoldersAreMadeSecureAndCheckedAgain()
    {
        const Fixture f = makeFixture();
        serve(f);
        FakeSecurity sec;
        InstallOptions o = options();
        o.security = &sec;
        const InstallResult r = RuntimeInstaller(f.pin, o).install();
        QVERIFY2(r.ok, qPrintable(r.message + r.detail));
        // Syntheon's folder, then runtimes: made with the protected ACL, in that order, and nothing else is.
        QCOMPARE(sec.created, (QStringList{syntheonBase(m_root->path()), runtimesRoot(m_root->path())}));
        QVERIFY(sec.reads > 0);
        // Every load checks the owner and the ACL again: three folders (Syntheon, runtimes, vendor) and the install folder.
        sec.reads = 0;
        QCOMPARE(checkInstalledRuntime(f.pin, m_root->path(), true, {}, &sec).state, RuntimeState::Ready);
        const int perCheck = sec.reads;
        QVERIFY(perCheck >= 4);
        QCOMPARE(checkInstalledRuntime(f.pin, m_root->path(), false, {}, &sec).state, RuntimeState::Ready);
        QCOMPARE(sec.reads, 2 * perCheck);
        // After the install, somebody gives Users write access to the install folder: refuse to load from it.
        SecurityInfo bad = FakeSecurity::good(false);
        bad.aces.append({QStringLiteral("S-1-5-32-545"), 0x2, true});
        sec.info.insert(dest(f), bad);
        const RuntimeCheck c = checkInstalledRuntime(f.pin, m_root->path(), false, {}, &sec);
        QCOMPARE(c.state, RuntimeState::UnsafeFolder);   // not "Damaged": reinstalling into it would be refused again
        QCOMPARE(c.problemFolder, dest(f));
        QVERIFY2(c.problem.contains(QLatin1StringView("permissions")) && c.problem.contains(QLatin1StringView("S-1-5-32-545")), qPrintable(c.problem));
        // Same with the owner changed on the runtimes folder itself.
        sec.info.remove(dest(f));
        SecurityInfo owned = FakeSecurity::good(true);
        owned.ownerSid = QStringLiteral("S-1-5-21-1-2-3-1001");
        sec.info.insert(runtimesRoot(m_root->path()), owned);
        const RuntimeCheck ownedCheck = checkInstalledRuntime(f.pin, m_root->path(), false, {}, &sec);
        QCOMPARE(ownedCheck.state, RuntimeState::UnsafeFolder);
        QCOMPARE(ownedCheck.problemFolder, runtimesRoot(m_root->path()));
        // Missing or changed files are still plain damage, with the folder's permissions fine.
        sec.info.insert(runtimesRoot(m_root->path()), FakeSecurity::good(true));
        QVERIFY(QFile::remove(dest(f) + QStringLiteral("/lib/plugin.bin")));
        QCOMPARE(checkInstalledRuntime(f.pin, m_root->path(), false, {}, &sec).state, RuntimeState::Damaged);
    }

    // Detection says which: an unsafe folder is named, with what to do; damaged files are told to reinstall.
    void detectionNamesAnUnsafeFolderAndKeepsDamagedForFiles()
    {
#if defined(Q_OS_LINUX) || defined(Q_OS_WIN)
        Fixture f = makeFixture(
#  if defined(Q_OS_WIN)
            QStringLiteral("windows")
#  else
            QStringLiteral("linux")
#  endif
        );
        f.pin.arch = QSysInfo::currentCpuArchitecture() == QLatin1String("arm64") ? QStringLiteral("arm64") : QStringLiteral("x86_64");
        const QVector<RuntimePin> pins = {f.pin};
        setRuntimePinsForTest(&pins);
        FakeSecurity sec;
        const auto restore = qScopeGuard([] {
            setRuntimePinsForTest(nullptr);
            setSecurityHostForTest(nullptr);
        });
        serve(f);
        m_vc.isPresent = true;   // see detectionPrefersThePinnedCopyAndFallsBack: only the files are installed here
        const InstallResult installed = RuntimeInstaller(f.pin, options()).install();
        QVERIFY2(installed.ok, qPrintable(installed.message + installed.detail));
#  if !defined(Q_OS_WIN)
        for (const char *lib : {"/usr/lib/libze_loader.so.1", "/usr/lib/libze_intel_npu.so.1"}) {
            QVERIFY(QDir().mkpath(m_root->path() + QStringLiteral("/usr/lib")));
            QFile file(m_root->path() + QLatin1String(lib));
            QVERIFY(file.open(QIODevice::WriteOnly));
        }
#  endif
        QJsonObject npu{{QStringLiteral("name"), QStringLiteral("Intel(R) AI Boost")}, {QStringLiteral("vendor"), QStringLiteral("Intel")},
                        {QStringLiteral("driver"), QStringLiteral("intel_vpu")}};
        sb::SystemSnapshot snap;
        snap.data.insert(QStringLiteral("npus"), QJsonArray{npu});

        setSecurityHostForTest(&sec);
        sec.info.insert(syntheonBase(m_root->path()), FakeSecurity::good(true));   // made as they should be
        sec.info.insert(runtimesRoot(m_root->path()), FakeSecurity::good(true));
        QCOMPARE(detect(snap, m_root->path()).reason, NaReason::None);
        SecurityInfo open = FakeSecurity::good(true);
        open.ownerSid = QStringLiteral("S-1-5-21-1-2-3-1001");
        sec.info.insert(runtimesRoot(m_root->path()), open);
        const NpuDetect d = detect(snap, m_root->path());
        QCOMPARE(d.reason, NaReason::RuntimeUnsafeFolder);
        QCOMPARE(d.problemPath, QDir::toNativeSeparators(runtimesRoot(m_root->path())));
        QCOMPARE(reasonKey(NaReason::RuntimeUnsafeFolder), QStringLiteral("runtime_unsafe_folder"));
        const QString text = reasonString(NaReason::RuntimeUnsafeFolder, {QStringLiteral("Intel"), QStringLiteral("Windows"), d.problemPath});
        QVERIFY(text.contains(d.problemPath));
        QVERIFY(text.contains(QLatin1StringView("Delete that folder as an administrator")));
        QVERIFY(text.contains(QLatin1StringView("Download and install")));
        QVERIFY(!text.contains(QLatin1StringView("Reinstall")));
        // With the folder right again, a missing file is damage, and says to reinstall.
        sec.info.insert(runtimesRoot(m_root->path()), FakeSecurity::good(true));
        QVERIFY(QFile::remove(installFolder(f.pin, m_root->path()) + QStringLiteral("/lib/helper.bin")));
        QCOMPARE(detect(snap, m_root->path()).reason, NaReason::RuntimeDamaged);
#else
        QSKIP("no pinned Intel runtime on this system");
#endif
    }

    void aFolderSomeoneElseMadeFirstIsRefusedAndNothingIsDownloaded_data()
    {
        QTest::addColumn<QString>("which");
        QTest::addColumn<QString>("why");
        QTest::newRow("Syntheon folder owned by a user") << "base-owner" << "owned by";
        QTest::newRow("runtimes folder: Users can write") << "runtimes-users" << "can write";
        QTest::newRow("runtimes folder: Authenticated Users can write") << "runtimes-auth" << "S-1-5-11";
        QTest::newRow("runtimes folder: CREATOR OWNER can write") << "runtimes-creator" << "S-1-3-0";
        QTest::newRow("runtimes folder: not protected") << "runtimes-unprotected" << "permissions from its parent folder";
        QTest::newRow("runtimes folder: no access list") << "runtimes-nodacl" << "no access list";
    }

    void aFolderSomeoneElseMadeFirstIsRefusedAndNothingIsDownloaded()
    {
        QFETCH(QString, which);
        QFETCH(QString, why);
        const Fixture f = makeFixture();
        serve(f);
        FakeSecurity sec;
        const QString base = syntheonBase(m_root->path()), runtimes = runtimesRoot(m_root->path());
        QVERIFY(QDir().mkpath(runtimes));   // the folders are there already, as a user could have made them
        SecurityInfo b = FakeSecurity::good(true), r = FakeSecurity::good(true);
        if (which == QLatin1String("base-owner"))
            b.ownerSid = QStringLiteral("S-1-5-21-1-2-3-1001");
        else if (which == QLatin1String("runtimes-users"))
            r.aces.append({QStringLiteral("S-1-5-32-545"), 0x2, true});
        else if (which == QLatin1String("runtimes-auth"))
            r.aces.append({QStringLiteral("S-1-5-11"), 0x1301bf, true});
        else if (which == QLatin1String("runtimes-creator"))
            r.aces.append({QStringLiteral("S-1-3-0"), 0x10000000, true});
        else if (which == QLatin1String("runtimes-unprotected"))
            r.daclProtected = false;
        else
            r.daclPresent = false;
        sec.info.insert(base, b);
        sec.info.insert(runtimes, r);
        InstallOptions o = options();
        o.security = &sec;
        const InstallResult res = RuntimeInstaller(f.pin, o).install();
        QVERIFY(!res.ok);
        QCOMPARE(res.kind, InstallError::Local);
        QVERIFY2(res.message.contains(why), qPrintable(res.message));
        QVERIFY(res.message.contains(QLatin1StringView("can't be used")));
        QCOMPARE(m_tar.lists, 0);
        QVERIFY(!QFileInfo::exists(runtimes + QStringLiteral("/.dl")));
        QVERIFY(!QFileInfo::exists(runtimes + QStringLiteral("/intel")));   // nothing at all was put in it
        QVERIFY(nothingLeft(f));
    }

    // A good install whose finished folder comes out writable by others is removed, not left to be loaded.
    void anInstallFolderWithTheWrongPermissionsIsNotKept()
    {
        const Fixture f = makeFixture();
        serve(f);
        FakeSecurity sec;
        SecurityInfo open = FakeSecurity::good(false);
        open.aces.append({QStringLiteral("S-1-1-0"), 0x2, true});   // Everyone
        sec.info.insert(dest(f), open);
        InstallOptions o = options();
        o.security = &sec;
        const InstallResult r = RuntimeInstaller(f.pin, o).install();
        QVERIFY(!r.ok);
        QVERIFY(r.message.contains(QLatin1StringView("wrong permissions")));
        QVERIFY(!QFileInfo::exists(dest(f)));
    }

    void thePolicyOnlyLetsAdministratorsAndSystemWrite()
    {
        const auto base = [] { return FakeSecurity::good(true); };
        QCOMPARE(checkSecurity(base(), true), QString());
        QCOMPARE(checkSecurity(FakeSecurity::good(false), false), QString());
        // Read and execute for Users is the intent; every kind of write is not.
        for (const quint32 mask : {0x2u, 0x4u, 0x10u, 0x40u, 0x100u, 0x10000u, 0x40000u, 0x80000u, 0x40000000u, 0x10000000u, 0x1f01ffu, 0x1301bfu}) {
            for (const char *sid : {"S-1-5-32-545", "S-1-5-11", "S-1-1-0", "S-1-3-0", "S-1-5-21-1-2-3-1001"}) {
                SecurityInfo i = base();
                i.aces.append({QLatin1String(sid), mask, true});
                QVERIFY2(!checkSecurity(i, true).isEmpty(), qPrintable(QString::fromLatin1(sid) + QLatin1Char(' ') + QString::number(mask, 16)));
            }
        }
        // A deny entry never counts as a grant; a read-only grant to anyone is fine.
        SecurityInfo ok = base();
        ok.aces.append({QStringLiteral("S-1-5-11"), 0x2, false});
        ok.aces.append({QStringLiteral("S-1-5-11"), 0x1200a9, true});
        QCOMPARE(checkSecurity(ok, true), QString());
        // The owner must be Administrators or SYSTEM.
        SecurityInfo o = base();
        o.ownerSid = QStringLiteral("S-1-5-21-1-2-3-500");   // an administrator account, but not the group
        QVERIFY(!checkSecurity(o, true).isEmpty());
        o.ownerSid = QStringLiteral("S-1-5-18");
        QCOMPARE(checkSecurity(o, true), QString());
        // No ACL at all grants everyone everything.
        SecurityInfo none = base();
        none.daclPresent = false;
        QVERIFY(!checkSecurity(none, false).isEmpty());
        QVERIFY(!checkSecurity(SecurityInfo{}, false).isEmpty());
        // The folders below the protected ones inherit and are not required to be protected.
        SecurityInfo child = FakeSecurity::good(false);
        QVERIFY(!checkSecurity(child, true).isEmpty());
        QCOMPARE(checkSecurity(child, false), QString());
    }

    void whereTheRuntimesLiveByOs()
    {
        QCOMPARE(syntheonBase(QStringLiteral("/x")), QStringLiteral("/x/Syntheon"));
        QCOMPARE(runtimesRoot(QStringLiteral("/x")), QStringLiteral("/x/Syntheon/runtimes"));
        QCOMPARE(machineNpuCacheRoot(QStringLiteral("/x")), QStringLiteral("/x/Syntheon/npu-cache"));
#if defined(Q_OS_WIN)
        // The per-machine folder: not the signed-in account's own, which unelevated programs can write.
        const QString pd = QDir::fromNativeSeparators(qEnvironmentVariable("ProgramData"));
        QVERIFY(!pd.isEmpty());
        QCOMPARE(syntheonBase().toLower(), (pd + QStringLiteral("/Syntheon")).toLower());
        QVERIFY(!runtimesRoot().toLower().contains(QStringLiteral("appdata")));
        QVERIFY(systemSecurityHost());
#else
        QVERIFY(runtimesRoot().contains(QStringLiteral("/Syntheon/runtimes")));
        QVERIFY(!systemSecurityHost());   // the app doesn't run as root here; the folder is the person's own
#endif
    }

    // --- the Visual C++ step on its own, and when it is cut short -------------------------------------------------------

    // "Try again" after a refused prompt, and a runtime found without its Visual C++ runtime: only that step runs.
    void theVisualCStepRunsOnItsOwnWithoutDownloadingTheRuntimeAgain()
    {
        const Fixture f = makeFixture(QStringLiteral("windows"));
        serve(f);
        VcFixture vc = serveVc();
        InstallOptions o = options();
        o.vcPin = &vc.pin;
        m_vc.isPresent = true;
        QVERIFY(RuntimeInstaller(f.pin, o).install().ok);   // the files are in; Visual C++ was there
        QVERIFY(QFile::remove(m_server->filePath(f.pin.archives.at(0).name)));   // a second download would fail
        QVERIFY(QFile::remove(m_server->filePath(f.pin.archives.at(1).name)));
        m_vc = FakeVc();   // now it isn't there
        const int lists = m_tar.lists;
        const InstallResult r = RuntimeInstaller(f.pin, o).installVcRuntime();
        QVERIFY2(r.ok, qPrintable(r.message + r.detail));
        QCOMPARE(m_vc.args, vcRedistArguments());
        QCOMPARE(m_tar.lists, lists);   // no archive was opened
        QVERIFY(!QFileInfo::exists(runtimesRoot(m_root->path()) + QStringLiteral("/.dl")));
        QCOMPARE(checkInstalledRuntime(f.pin, m_root->path(), true).state, RuntimeState::Ready);   // the files are as they were
        // Not installed at all: it says so and runs nothing.
        QVERIFY(removeInstalledRuntime(f.pin, m_root->path()));
        m_vc = FakeVc();
        const InstallResult none = RuntimeInstaller(f.pin, o).installVcRuntime();
        QCOMPARE(none.kind, InstallError::Local);
        QVERIFY(!m_vc.log.contains(QStringLiteral("launch")));
    }

    // The Visual C++-only path checks the folders it downloads into and runs from.
    void theVisualCOnlyPathChecksTheFolderPermissionsFirst()
    {
        const Fixture f = makeFixture(QStringLiteral("windows"));
        serve(f);
        VcFixture vc = serveVc();
        FakeSecurity sec;
        InstallOptions o = options();
        o.vcPin = &vc.pin;
        o.security = &sec;
        m_vc.isPresent = true;
        QVERIFY(RuntimeInstaller(f.pin, o).install().ok);
        m_vc = FakeVc();
        SecurityInfo open = FakeSecurity::good(true);
        open.aces.append({QStringLiteral("S-1-5-32-545"), 0x2, true});   // Users can write the runtimes folder
        sec.info.insert(runtimesRoot(m_root->path()), open);
        const InstallResult r = RuntimeInstaller(f.pin, o).installVcRuntime();
        QVERIFY(!r.ok);
        QCOMPARE(r.kind, InstallError::Local);
        QVERIFY(r.message.contains(QLatin1StringView("wrong permissions")));
        QCOMPARE(m_vc.log, QStringList{QStringLiteral("present")});   // nothing downloaded, held or run
        QVERIFY(QDir(runtimesRoot(m_root->path())).entryList(QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot).filter(QStringLiteral(".vc-")).isEmpty());
    }

    // Cancelled while the installer waits: the files stay, nothing of the step's is left behind, and it says cancelled.
    void cancellingTheVisualCStepKeepsTheRuntimeAndCleansUp()
    {
        const Fixture f = makeFixture(QStringLiteral("windows"));
        serve(f);
        VcFixture vc = serveVc();
        InstallOptions o = options();
        o.vcPin = &vc.pin;
        bool cancel = false;
        m_vc.isPresent = true;
        QVERIFY(RuntimeInstaller(f.pin, o).install().ok);
        m_vc = FakeVc();
        const InstallResult r = RuntimeInstaller(f.pin, o).installVcRuntime([&] { return cancel; }, [&](const InstallProgress &p) {
            if (p.step == QLatin1String("vcruntime"))
                cancel = true;   // pressed Cancel as the step starts
        });
        QCOMPARE(r.kind, InstallError::Cancelled);
        QVERIFY(r.filesInstalled);
        QCOMPARE(checkInstalledRuntime(f.pin, m_root->path(), true).state, RuntimeState::Ready);
        QVERIFY(!m_vc.held);
        QVERIFY(QDir(runtimesRoot(m_root->path())).entryList(QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot).filter(QStringLiteral(".vc-")).isEmpty());
    }

    // The files are right but the Visual C++ runtime is gone: detection and the load check say so (not "damaged").
    void aMissingVisualCRuntimeIsItsOwnState()
    {
        Fixture f = makeFixture(QStringLiteral("windows"));
        serve(f);
        VcFixture vc = serveVc();
        InstallOptions o = options();
        o.vcPin = &vc.pin;
        m_vc.isPresent = true;
        QVERIFY(RuntimeInstaller(f.pin, o).install().ok);
        QCOMPARE(checkInstalledRuntime(f.pin, m_root->path(), true, {}, nullptr, &m_vc).state, RuntimeState::Ready);
        m_vc.isPresent = false;
        const RuntimeCheck c = checkInstalledRuntime(f.pin, m_root->path(), true, {}, nullptr, &m_vc);
        QCOMPARE(c.state, RuntimeState::VcMissing);
        QVERIFY(c.problem.contains(QLatin1StringView("Visual C++")));
        QCOMPARE(reasonKey(NaReason::RuntimeVcMissing), QStringLiteral("runtime_vc_missing"));
        const QString text = reasonString(NaReason::RuntimeVcMissing, {QStringLiteral("Intel")});
        QVERIFY(text.contains(QLatin1StringView("Visual C++")) && text.contains(QLatin1StringView("Download and install")));
        // Missing files still come first: that is damage, not "one more part".
        QVERIFY(QFile::remove(dest(f) + QStringLiteral("/lib/helper.bin")));
        QCOMPARE(checkInstalledRuntime(f.pin, m_root->path(), false, {}, nullptr, &m_vc).state, RuntimeState::Damaged);
        // A Linux pin never asks for it.
        const Fixture l = makeFixture(QStringLiteral("linux"));
        serve(l);
        QVERIFY(RuntimeInstaller(l.pin, options()).install().ok);
        QCOMPARE(checkInstalledRuntime(l.pin, m_root->path(), true, {}, nullptr, &m_vc).state, RuntimeState::Ready);
    }

    // --- the swap: the earlier copy is kept until the new one's permissions pass ----------------------------------------------

    void aSwapThatFailsThePermissionCheckPutsTheEarlierRuntimeBack()
    {
        const Fixture good = makeFixture();
        serve(good);
        FakeSecurity sec;
        InstallOptions o = options();
        o.security = &sec;
        QVERIFY(RuntimeInstaller(good.pin, o).install().ok);
        // The reinstall comes out in a folder others can write.
        SecurityInfo open = FakeSecurity::good(false);
        open.aces.append({QStringLiteral("S-1-1-0"), 0x2, true});
        sec.info.insert(dest(good), open);
        // (the earlier copy has one extra file, to tell it from the new one)
        QFile marker(dest(good) + QStringLiteral("/lib/earlier-copy-marker"));
        QVERIFY(marker.open(QIODevice::WriteOnly));
        marker.close();
        const InstallResult r = RuntimeInstaller(good.pin, o).install();
        QVERIFY(!r.ok);
        QVERIFY(r.message.contains(QLatin1StringView("wrong permissions")));
        QVERIFY2(QFileInfo::exists(dest(good) + QStringLiteral("/lib/earlier-copy-marker")), "the earlier runtime didn't come back");
        QVERIFY(!QFileInfo::exists(dest(good) + QStringLiteral(".old")));
        QVERIFY(!QFileInfo::exists(runtimesRoot(m_root->path()) + QStringLiteral("/.staging-") + good.pin.folderName()));
        sec.info.remove(dest(good));
        QCOMPARE(checkInstalledRuntime(good.pin, m_root->path(), true, {}, &sec).state, RuntimeState::Ready);
    }

    // Left over from a crash or a quit: leftovers go, and an earlier copy comes back if the new one never got in.
    void staleFoldersAreCleanedAtStart()
    {
        const QString runtimes = runtimesRoot(m_root->path());
        const QString vendor = runtimes + QStringLiteral("/intel");
        QVERIFY(QDir().mkpath(runtimes + QStringLiteral("/.vc-abc")));
        QVERIFY(QDir().mkpath(runtimes + QStringLiteral("/.staging-testrt-1.2.3/x0")));
        QVERIFY(QDir().mkpath(runtimes + QStringLiteral("/.dl")));   // a download kept for Try again stays
        QVERIFY(QDir().mkpath(vendor + QStringLiteral("/a-1.old")));   // the new folder never got in: the old one comes back
        QVERIFY(QDir().mkpath(vendor + QStringLiteral("/b-2.old")));   // a good copy is there: this one is junk
        QVERIFY(QDir().mkpath(vendor + QStringLiteral("/b-2")));
        cleanStaleRuntimeFolders(m_root->path());
        QVERIFY(!QFileInfo::exists(runtimes + QStringLiteral("/.vc-abc")));
        QVERIFY(!QFileInfo::exists(runtimes + QStringLiteral("/.staging-testrt-1.2.3")));
        QVERIFY(QFileInfo::exists(runtimes + QStringLiteral("/.dl")));
        QVERIFY(QFileInfo::exists(vendor + QStringLiteral("/a-1")));
        QVERIFY(!QFileInfo::exists(vendor + QStringLiteral("/a-1.old")));
        QVERIFY(QFileInfo::exists(vendor + QStringLiteral("/b-2")));
        QVERIFY(!QFileInfo::exists(vendor + QStringLiteral("/b-2.old")));
    }

    // --- an access-control entry this doesn't understand is refused ------------------------------------------------------

    void onlyPlainAllowAndTheDenyTypesAreUnderstood()
    {
        for (unsigned t = 0; t <= 0x20; ++t) {
            const AceKind k = classifyAceType(t);
            if (t == 0x00)
                QCOMPARE(k, AceKind::Allow);
            else if (t == 0x01 || t == 0x06 || t == 0x0A || t == 0x0C)
                QCOMPARE(k, AceKind::Deny);
            else
                QVERIFY2(k == AceKind::Unknown, qPrintable(QStringLiteral("type 0x%1").arg(t, 0, 16)));   // incl. 0x0B, callback-object allow
        }
        // What the Windows reader records for an unknown entry is a grant to nobody Syntheon knows: refused.
        SecurityInfo i = FakeSecurity::good(true);
        i.aces.append({QStringLiteral("(unreadable entry, type 11)"), 0xFFFFFFFFu, true, false});
        QVERIFY(!checkSecurity(i, true).isEmpty());
    }

    // --- Windows: only an OpenVINO under Program Files whose folders only administrators can change ---------------

    void thePolicyForProgramFilesTrustsTheOsButNotCreatorOwnerOrUsers()
    {
        SecurityInfo i;
        i.ownerSid = trustedInstallerSid();
        i.daclPresent = true;
        i.aces = {{trustedInstallerSid(), 0x1f01ff, true, false}, {QStringLiteral("S-1-5-18"), 0x1f01ff, true, false},
                  {QStringLiteral("S-1-5-32-544"), 0x1301bf, true, false}, {QStringLiteral("S-1-5-32-545"), 0x1200a9, true, false},
                  {QStringLiteral("S-1-3-0"), 0x10000000, true, true}};
        SecurityPolicy pf;
        pf.trustTrustedInstaller = true;
        pf.ignoreInheritOnlyCreatorOwner = true;
        QCOMPARE(checkSecurity(i, pf), QString());
        QVERIFY(!checkSecurity(i, false).isEmpty());   // our own folders never trust TrustedInstaller
        SecurityPolicy noCreator = pf;
        noCreator.ignoreInheritOnlyCreatorOwner = false;
        QVERIFY(!checkSecurity(i, noCreator).isEmpty());
        i.aces.last().inheritOnly = false;              // CREATOR OWNER with real effect here is not fine
        QVERIFY(!checkSecurity(i, pf).isEmpty());
        i.aces.removeLast();
        i.aces.append({QStringLiteral("S-1-5-11"), 0x2, true, false});   // Authenticated Users can write
        QVERIFY(!checkSecurity(i, pf).isEmpty());
    }

    void onlyAProgramFilesOpenVinoWithAPassingChainIsUsedOnWindows()
    {
        QTemporaryDir root;
        const QString pf = root.path() + QStringLiteral("/Program Files");
        const QString release = pf + QStringLiteral("/Intel/openvino_2025.3.0/runtime/bin/intel64/Release");
        QVERIFY(QDir().mkpath(release));
        for (const char *n : {"openvino.dll", "openvino_c.dll", "openvino_intel_npu_plugin.dll"}) {
            QFile file(release + QLatin1Char('/') + QLatin1String(n));
            QVERIFY(file.open(QIODevice::WriteOnly));
        }
        const QString v = pf + QStringLiteral("/Intel/openvino_2025.3.0");
        const QStringList chain = {pf + QStringLiteral("/Intel"), v, v + QStringLiteral("/runtime"), v + QStringLiteral("/runtime/bin"),
                                   v + QStringLiteral("/runtime/bin/intel64"), release};
        const auto makeGood = [] {
            SecurityInfo i;
            i.ownerSid = QStringLiteral("S-1-5-32-544");
            i.daclPresent = true;
            i.aces = {{QStringLiteral("S-1-5-32-544"), 0x1f01ff, true, false}, {QStringLiteral("S-1-5-18"), 0x1f01ff, true, false},
                      {QStringLiteral("S-1-5-32-545"), 0x1200a9, true, false}, {QStringLiteral("S-1-3-0"), 0x10000000, true, true}};
            return i;
        };
        QString dir;
        QStringList refused;
        // No permission check given (the plain test seam): found, as before.
        QVERIFY(findOpenVinoWindows(root.path(), nullptr, &dir, &refused));
        QCOMPARE(dir, release);
        // A passing chain: accepted. %ProgramFiles% itself isn't part of the chain (the OS owns it).
        FakeSecurity sec;
        for (const QString &c : chain)
            sec.info.insert(c, makeGood());
        SecurityInfo badPf = makeGood();
        badPf.ownerSid = QStringLiteral("S-1-5-21-1-2-3-1001");
        sec.info.insert(pf, badPf);
        dir.clear();
        QVERIFY(findOpenVinoWindows(root.path(), &sec, &dir, &refused));
        QCOMPARE(dir, release);
        QVERIFY(refused.isEmpty());
        // TrustedInstaller may own a folder on the way.
        SecurityInfo ti = makeGood();
        ti.ownerSid = trustedInstallerSid();
        sec.info.insert(chain.at(1), ti);
        QVERIFY(findOpenVinoWindows(root.path(), &sec, &dir, &refused));
        // Each way a folder on the way can be wrong refuses the install, without the unsafe-folder reason (it isn't ours).
        const auto expectRefused = [&](const QString &folder, const SecurityInfo &info, const char *why) {
            FakeSecurity s2;
            for (const QString &c : chain)
                s2.info.insert(c, makeGood());
            s2.info.insert(folder, info);
            QString d2;
            QStringList r2;
            QVERIFY2(!findOpenVinoWindows(root.path(), &s2, &d2, &r2), why);
            QVERIFY2(r2.size() == 1 && r2.first().contains(folder) && r2.first().contains(QLatin1StringView("is not used")), why);
        };
        SecurityInfo owned = makeGood();
        owned.ownerSid = QStringLiteral("S-1-5-21-1-2-3-1001");
        expectRefused(chain.at(0), owned, "a user owns Program Files\\Intel");
        SecurityInfo usersWrite = makeGood();
        usersWrite.aces.append({QStringLiteral("S-1-5-32-545"), 0x2, true, false});
        expectRefused(release, usersWrite, "Users can write the Release folder");
        SecurityInfo authWrite = makeGood();
        authWrite.aces.append({QStringLiteral("S-1-5-11"), 0x1301bf, true, false});
        expectRefused(chain.at(3), authWrite, "Authenticated Users can modify bin");
        SecurityInfo noDacl = makeGood();
        noDacl.daclPresent = false;
        expectRefused(chain.at(2), noDacl, "no access list");
        SecurityInfo unknown = makeGood();
        unknown.aces.append({QStringLiteral("(unreadable entry, type 11)"), 0xFFFFFFFFu, true, false});
        expectRefused(chain.at(4), unknown, "an entry that can't be read");
    }

    // The user's own places are never looked at on Windows, whatever is in them (pip, INTEL_OPENVINO_DIR, an SDK root).
    void theUsersOwnOpenVinoFoldersAreIgnoredOnWindows()
    {
        QTemporaryDir user, emptyPf;
        const auto dlls = [](const QString &dir) {
            QVERIFY(QDir().mkpath(dir));
            for (const char *n : {"openvino.dll", "openvino_c.dll", "openvino_intel_npu_plugin.dll"}) {
                QFile file(dir + QLatin1Char('/') + QLatin1String(n));
                QVERIFY(file.open(QIODevice::WriteOnly));
            }
        };
        dlls(user.path() + QStringLiteral("/AppData/Local/Programs/Python/Python312/Lib/site-packages/openvino/libs"));   // pip
        dlls(user.path() + QStringLiteral("/sdk/runtime/bin/intel64/Release"));                                              // INTEL_OPENVINO_DIR
        const QByteArray oldPf = qgetenv("ProgramFiles");
        qputenv("INTEL_OPENVINO_DIR", (user.path() + QStringLiteral("/sdk")).toUtf8());
        qputenv("LOCALAPPDATA", (user.path() + QStringLiteral("/AppData/Local")).toUtf8());
        qputenv("ProgramFiles", emptyPf.path().toUtf8());
        const auto restore = qScopeGuard([&] {
            qunsetenv("INTEL_OPENVINO_DIR");
            qunsetenv("LOCALAPPDATA");
            if (oldPf.isEmpty())
                qunsetenv("ProgramFiles");
            else
                qputenv("ProgramFiles", oldPf);
        });
        QString dir;
        FakeSecurity sec;
        QVERIFY(!findOpenVinoWindows(QString(), &sec, &dir, nullptr));   // real-Windows mode (no root): nothing under Program Files
        QVERIFY(dir.isEmpty());
    }

    // On Linux the app isn't root, and the old search stays: /opt/intel and pip are still found.
    void linuxStillFindsAPipInstallAndTheOptIntelOne()
    {
#if defined(Q_OS_LINUX)
        const auto driver = [](const QString &root) {
            QVERIFY(QDir().mkpath(root + QStringLiteral("/usr/lib")));
            for (const char *n : {"libze_loader.so.1", "libze_intel_npu.so.1"}) {
                QFile file(root + QStringLiteral("/usr/lib/") + QLatin1String(n));
                QVERIFY(file.open(QIODevice::WriteOnly));
            }
        };
        QJsonObject npu{{QStringLiteral("name"), QStringLiteral("Intel(R) AI Boost")}, {QStringLiteral("vendor"), QStringLiteral("Intel")},
                        {QStringLiteral("driver"), QStringLiteral("intel_vpu")}};
        sb::SystemSnapshot snap;
        snap.data.insert(QStringLiteral("npus"), QJsonArray{npu});
        QTemporaryDir pip, opt;
        driver(pip.path());
        driver(opt.path());
        const QString libs = pip.path() + QStringLiteral("/usr/local/lib/python3.12/site-packages/openvino/libs");
        QVERIFY(QDir().mkpath(libs));
        for (const char *n : {"libopenvino.so", "libopenvino_c.so", "libopenvino_intel_npu_plugin.so"}) {
            QFile file(libs + QLatin1Char('/') + QLatin1String(n));
            QVERIFY(file.open(QIODevice::WriteOnly));
        }
        QCOMPARE(detect(snap, pip.path()).reason, NaReason::None);
        QCOMPARE(detect(snap, pip.path()).runtimePath, libs);
        const QString intel = opt.path() + QStringLiteral("/opt/intel/openvino/runtime/lib/intel64");
        QVERIFY(QDir().mkpath(intel));
        for (const char *n : {"libopenvino.so", "libopenvino_c.so", "libopenvino_intel_npu_plugin.so"}) {
            QFile file(intel + QLatin1Char('/') + QLatin1String(n));
            QVERIFY(file.open(QIODevice::WriteOnly));
        }
        QCOMPARE(detect(snap, opt.path()).runtimePath, intel);
#else
        QSKIP("the old search is kept on Linux only");
#endif
    }

    // A folder whose permissions are wrong: nothing in the runtimes folder is touched (cleanup only runs in folders that are right).
    void staleCleanupSkipsAFolderWithTheWrongPermissions()
    {
        const QString runtimes = runtimesRoot(m_root->path());
        QVERIFY(QDir().mkpath(runtimes + QStringLiteral("/.vc-abc")));
        QVERIFY(QDir().mkpath(runtimes + QStringLiteral("/intel/a-1.old")));
        FakeSecurity sec;
        SecurityInfo open = FakeSecurity::good(true);
        open.aces.append({QStringLiteral("S-1-5-32-545"), 0x2, true, false});
        sec.info.insert(runtimes, open);
        setSecurityHostForTest(&sec);
        const auto restore = qScopeGuard([] { setSecurityHostForTest(nullptr); });
        cleanStaleRuntimeFolders(m_root->path());
        QVERIFY(QFileInfo::exists(runtimes + QStringLiteral("/.vc-abc")));
        QVERIFY(QFileInfo::exists(runtimes + QStringLiteral("/intel/a-1.old")));
        QVERIFY(!QFileInfo::exists(runtimes + QStringLiteral("/intel/a-1")));
        sec.info.insert(runtimes, FakeSecurity::good(true));   // right again: it cleans
        sec.info.insert(QDir::cleanPath(syntheonBase(m_root->path())), FakeSecurity::good(true));
        cleanStaleRuntimeFolders(m_root->path());
        QVERIFY(!QFileInfo::exists(runtimes + QStringLiteral("/.vc-abc")));
    }

    // A link in place of Syntheon's own folder: nothing is cleaned.
    void staleCleanupSkipsALinkedBaseFolder()
    {
        QTemporaryDir elsewhere;
        QVERIFY(QDir().mkpath(elsewhere.path() + QStringLiteral("/runtimes/.vc-abc")));
        const QString base = syntheonBase(m_root->path());
        QVERIFY(QDir().mkpath(QFileInfo(base).absolutePath()));
        if (!sb::testing::makeDirLink(elsewhere.path(), base))
            QSKIP("can't make a link here");
        cleanStaleRuntimeFolders(m_root->path());
        QVERIFY(QFileInfo::exists(elsewhere.path() + QStringLiteral("/runtimes/.vc-abc")));
    }

    // A Ryzen AI under Program Files: used only with a passing chain; RYZEN_AI_INSTALLATION_PATH is never read.
    void onlyAProgramFilesRyzenAiWithAPassingChainIsUsedOnWindows()
    {
        QTemporaryDir root, user;
        const QString pf = root.path() + QStringLiteral("/Program Files");
        const QString dep = pf + QStringLiteral("/RyzenAI/ryzen-ai-1.6.0/deployment");
        for (const QString &d : {dep, user.path() + QStringLiteral("/ryzen/deployment")}) {
            QVERIFY(QDir().mkpath(d));
            for (const char *n : {"onnxruntime.dll", "vitisai_ep.dll"}) {
                QFile file(d + QLatin1Char('/') + QLatin1String(n));
                QVERIFY(file.open(QIODevice::WriteOnly));
            }
        }
        qputenv("RYZEN_AI_INSTALLATION_PATH", (user.path() + QStringLiteral("/ryzen")).toUtf8());
        const auto restore = qScopeGuard([] { qunsetenv("RYZEN_AI_INSTALLATION_PATH"); });
        const QStringList chain = {pf + QStringLiteral("/RyzenAI"), pf + QStringLiteral("/RyzenAI/ryzen-ai-1.6.0"), dep};
        const auto makeGood = [] {
            SecurityInfo i = FakeSecurity::good(false);
            i.aces.append({QStringLiteral("S-1-3-0"), 0x10000000, true, true});
            return i;
        };
        FakeSecurity sec;
        for (const QString &c : chain)
            sec.info.insert(c, makeGood());
        QString dir;
        QStringList refused;
        QVERIFY(findRyzenAiWindows(root.path(), &sec, &dir, &refused));
        QCOMPARE(dir, dep);
        SecurityInfo ti = makeGood();
        ti.ownerSid = trustedInstallerSid();
        sec.info.insert(chain.at(1), ti);
        QVERIFY(findRyzenAiWindows(root.path(), &sec, &dir, &refused));
        // Users can write: refused, logged in `refused`, not found (the environment variable's folder is not a way in).
        SecurityInfo bad = makeGood();
        bad.aces.append({QStringLiteral("S-1-5-32-545"), 0x2, true, false});
        sec.info.insert(chain.at(2), bad);
        dir.clear();
        refused.clear();
        QVERIFY(!findRyzenAiWindows(root.path(), &sec, &dir, &refused));
        QVERIFY(dir.isEmpty());
        QCOMPARE(refused.size(), 1);
        QVERIFY(refused.first().contains(QLatin1StringView("is not used")));
        // Real-Windows mode with an empty Program Files: nothing, whatever the variable points at.
        QTemporaryDir emptyPf;
        QVERIFY(findRyzenAiWindows(emptyPf.path(), &sec, &dir, nullptr) == false);
    }

    // A link anywhere from Program Files down to the runtime refuses it, however good the permissions read.
    void aLinkOnTheWayDownFromProgramFilesIsRefused()
    {
        QTemporaryDir root, real;
        const QString pf = root.path() + QStringLiteral("/Program Files");
        const QString rel = QStringLiteral("/runtime/bin/intel64/Release");
        const QString target = real.path() + QStringLiteral("/openvino_2025.3.0");
        QVERIFY(QDir().mkpath(target + rel));
        for (const char *n : {"openvino.dll", "openvino_c.dll", "openvino_intel_npu_plugin.dll"}) {
            QFile file(target + rel + QLatin1Char('/') + QLatin1String(n));
            QVERIFY(file.open(QIODevice::WriteOnly));
        }
        QVERIFY(QDir().mkpath(pf + QStringLiteral("/Intel")));
        if (!sb::testing::makeDirLink(target, pf + QStringLiteral("/Intel/openvino_2025.3.0")))
            QSKIP("can't make a link here");
        FakeSecurity sec;   // every folder reads as made right
        QString dir;
        QStringList refused;
        QVERIFY(!findOpenVinoWindows(root.path(), &sec, &dir, &refused));
        QCOMPARE(refused.size(), 1);
        QVERIFY(refused.first().contains(QLatin1StringView("is a link")));
    }

    // --- the table -------------------------------------------------------------------------------------------------

    void everyPinnedRuntimeIsWellFormed()
    {
        const auto fresh = [](QSet<QString> &set, const QString &key) {
            const qsizetype n = set.size();
            set.insert(key);
            return set.size() > n;
        };
        QSet<QString> folders;
        for (const RuntimePin &p : allRuntimePins()) {
            QVERIFY(!p.archives.isEmpty());
            QVERIFY(!p.files.isEmpty());
            const QString key = vendorId(p.vendor) + p.os + p.arch + p.distro;
            QVERIFY2(!folders.contains(key), qPrintable(key + QStringLiteral(" twice")));
            folders.insert(key);
            for (const RuntimeArchive &a : p.archives) {
                QCOMPARE(a.sha256.size(), 64);
                QCOMPARE(a.sha256, a.sha256.toLower());
                QVERIFY(a.size > 1000000);
                QVERIFY2(a.url.startsWith(QLatin1StringView("https://storage.openvinotoolkit.org/")) || a.url.startsWith(QLatin1StringView("https://github.com/")),
                         qPrintable(a.url));   // the vendors' own pages, nothing rehosted
                QVERIFY(a.url.endsWith(a.name));
                QVERIFY(a.format == QLatin1String("zip") || a.format == QLatin1String("tgz"));
                QVERIFY(isStrictRuntimePath(a.name));
            }
            QSet<QString> installed, lower;
            QSet<QString> perArchive[8];
            for (const RuntimeFile &f : p.files) {
                QVERIFY(f.archive >= 0 && f.archive < p.archives.size());
                QCOMPARE(f.sha256.size(), 64);
                QCOMPARE(f.sha256, f.sha256.toLower());
                QVERIFY(f.size > 0);
                QVERIFY2(isStrictRuntimePath(f.installPath), qPrintable(f.installPath));
                QVERIFY2(!f.archivePath.startsWith(QLatin1Char('/')) && !f.archivePath.contains(QStringLiteral("..")), qPrintable(f.archivePath));
                QVERIFY2(fresh(installed, f.installPath), qPrintable(f.installPath + QStringLiteral(" twice")));
                QVERIFY2(fresh(lower, f.installPath.toLower()), qPrintable(f.installPath + QStringLiteral(" collides ignoring case")));
                QVERIFY2(fresh(perArchive[f.archive], f.archivePath), qPrintable(f.archivePath));
            }
            for (const RuntimeLink &l : p.links) {
                QVERIFY(isStrictRuntimePath(l.installPath));
                QVERIFY(!l.target.contains(QLatin1Char('/')));
                QVERIFY2(!installed.contains(l.installPath), qPrintable(l.installPath));
                // points at a file (or another link) in the same folder
                const QString dir = l.installPath.contains(QLatin1Char('/')) ? l.installPath.section(QLatin1Char('/'), 0, -2) + QLatin1Char('/') : QString();
                bool found = installed.contains(dir + l.target);
                for (const RuntimeLink &o : p.links)
                    found = found || o.installPath == dir + l.target;
                QVERIFY2(found, qPrintable(l.installPath + QStringLiteral(" -> ") + l.target));
                QVERIFY2(fresh(installed, l.installPath), qPrintable(l.installPath));
            }
            // Links are the Linux builds' business only.
            QCOMPARE(p.links.isEmpty(), p.os == QLatin1String("windows"));
            QVERIFY(installed.contains(p.engineDir + QStringLiteral("/") + (p.vendor == NpuVendor::Intel ? (p.os == QLatin1String("windows") ? QStringLiteral("openvino_c.dll")
                                                                                                                                                    : QStringLiteral("libopenvino_c.so.2026.4.1"))
                                                                                                         : QStringLiteral("onnxruntime.dll")))
                    || p.vendor == NpuVendor::Qualcomm);
        }
    }

    void thePinsAreTheOnesChecked()
    {
        // The three Windows ARM64 archives and the Intel x64 one: exact sizes and digests (from the vendors' pages).
        const RuntimePin *q = runtimePinFor(NpuVendor::Qualcomm, QStringLiteral("windows"), QStringLiteral("arm64"));
        QVERIFY(q);
        QCOMPARE(q->archives.size(), 3);
        QCOMPARE(q->archives.at(0).sha256, QStringLiteral("e53db8a50b23ae35be901cc93428baf997dc8d420333b097b2eae53d3ea9f2d3"));
        QCOMPARE(q->archives.at(0).size, qint64(83954906));
        QCOMPARE(q->archives.at(1).sha256, QStringLiteral("c70408d4334c453a2660134a1be492ba827581ad7a3edba7a14cadbe82c0c728"));
        QCOMPARE(q->archives.at(1).size, qint64(65471021));
        QCOMPARE(q->archives.at(2).sha256, QStringLiteral("18ea485669095ece831584f210ed46417c6b2f26e97ea719ce21a2f574becd98"));
        QCOMPARE(q->archives.at(2).size, qint64(99317237));
        QCOMPARE(q->files.size(), 33);   // 16 (ONNX Runtime + the QNN provider) and 17 (GenieX)
        QCOMPARE(q->engineDir, QStringLiteral("qnn"));
        const RuntimePin *i = runtimePinFor(NpuVendor::Intel, QStringLiteral("windows"), QStringLiteral("x86_64"));
        QVERIFY(i);
        QCOMPARE(i->archives.at(0).sha256, QStringLiteral("437dc85e0fa60d2231b28f323c9b06ee27bc5eb4d3285fb266f9dd5fb012d0b8"));
        QCOMPARE(i->archives.at(0).size, qint64(254143615));
        QCOMPARE(i->version, QStringLiteral("2026.4.1"));
        QVERIFY(!runtimePinFor(NpuVendor::Amd, QStringLiteral("windows"), QStringLiteral("x86_64")));
        QVERIFY(!runtimePinFor(NpuVendor::Intel, QStringLiteral("windows"), QStringLiteral("arm64")));
        // Linux: each distribution has its own build; any other uses the oldest.
        for (const char *d : {"ubuntu22", "ubuntu24", "ubuntu26", "rhel8", "rhel9"}) {
            const RuntimePin *l = runtimePinFor(NpuVendor::Intel, QStringLiteral("linux"), QStringLiteral("x86_64"), QLatin1String(d));
            QVERIFY(l);
            QCOMPARE(l->distro, QLatin1String(d));
        }
        QCOMPARE(runtimePinFor(NpuVendor::Intel, QStringLiteral("linux"), QStringLiteral("x86_64"), QStringLiteral("arch"))->distro, QStringLiteral("ubuntu22"));
        QCOMPARE(runtimePinFor(NpuVendor::Intel, QStringLiteral("linux"), QStringLiteral("x86_64"))->distro, QStringLiteral("ubuntu22"));
    }

    void theDistributionComesFromOsRelease()
    {
        QCOMPARE(distroFromOsRelease(QStringLiteral("NAME=\"Ubuntu\"\nID=ubuntu\nVERSION_ID=\"24.04\"\n")), QStringLiteral("ubuntu24"));
        QCOMPARE(distroFromOsRelease(QStringLiteral("ID=\"rhel\"\nVERSION_ID=\"9.4\"\n")), QStringLiteral("rhel9"));
        QCOMPARE(distroFromOsRelease(QStringLiteral("ID=rocky\nVERSION_ID=8.10\n")), QStringLiteral("rhel8"));
        QCOMPARE(distroFromOsRelease(QStringLiteral("ID=arch\n")), QString());
        QCOMPARE(distroFromOsRelease(QString()), QString());
    }

    void theVisualCPinsAreForTheTwoArchitectures()
    {
        for (const char *a : {"arm64", "x86_64"}) {
            const VcRedistPin *v = vcRedistPinFor(QLatin1String(a));
            QVERIFY(v);
            QCOMPARE(v->sha256.size(), 64);
            QVERIFY(v->url.startsWith(QLatin1StringView("https://download.visualstudio.microsoft.com/")));
            QVERIFY(v->url.contains(v->sha256, Qt::CaseInsensitive));   // the CDN's path carries the file's own digest
            QCOMPARE(v->signer, QStringLiteral("Microsoft Corporation"));
        }
        QVERIFY(!vcRedistPinFor(QStringLiteral("riscv")));
    }

    // Runtimes live beside the data folder's parent, not in the movable data folder.
    void runtimesAreNotInTheMovableDataFolder()
    {
        QCOMPARE(runtimesRoot(QStringLiteral("/x")), QStringLiteral("/x/Syntheon/runtimes"));
        QVERIFY(runtimesRoot().endsWith(QStringLiteral("/Syntheon/runtimes")));
    }
};

QTEST_GUILESS_MAIN(TestNpuRuntime)
#include "tst_npu_runtime.moc"
