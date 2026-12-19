// SPDX-License-Identifier: GPL-3.0-or-later
#include "tests/npu/runtime/runtime_installer.h"

#include "core/fs_util.h"
#include "tests/npu/models/pack_fetcher.h"

#include <QCryptographicHash>
#include <QDir>
#include <QLoggingCategory>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QSet>
#include <QStorageInfo>
#include <QUuid>

#include <utility>

namespace sb::npu {

Q_LOGGING_CATEGORY(lcCleanStale, "syntheon.npu.runtime")

namespace {

QString vendorLabel(NpuVendor v)
{
    return vendorName(v);
}

QByteArray sha256HexOf(const QString &path, const CancelFn &cancelled)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    QCryptographicHash h(QCryptographicHash::Sha256);
    char buf[256 * 1024];
    while (true) {
        const qint64 n = f.read(buf, qint64(sizeof buf));
        if (n < 0)
            return {};
        if (n == 0)
            break;
        h.addData(QByteArrayView(buf, qsizetype(n)));
        if (cancelled && cancelled())
            return {};
    }
    return h.result().toHex();
}

bool isLink(const QString &path)
{
    return sb::fs::isLinkOrReparsePoint(path);
}

// Removes `path` whatever it is, never following a link.
void removeAnything(const QString &path)
{
    if (!QFileInfo(path).exists() && !QFileInfo(path).isSymLink())
        return;
    if (isLink(path))
        sb::fs::removeLinkItself(path);
    else
        sb::fs::removeTreeNoFollow(path);
}

QString originOf(const QUrl &url)
{
    if (url.isLocalFile())
        return QUrl::fromLocalFile(QFileInfo(url.toLocalFile()).absolutePath()).toString();
    return QStringLiteral("%1://%2").arg(url.scheme(), url.host());
}

InstallResult failure(InstallError kind, const QString &message, const QString &detail = {})
{
    InstallResult r;
    r.kind = kind;
    r.message = message;
    r.detail = detail;
    return r;
}

// Every file and folder under `top`, without following links: a link is listed (and so refused by the caller).
QStringList walk(const QString &top)
{
    QStringList out;
    QDirIterator it(top, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString p = it.next();
        out << p;
        if (isLink(p) && QFileInfo(p).isDir()) {
            // QDirIterator doesn't follow directory links without a flag; make sure it can't have.
            continue;
        }
    }
    return out;
}

} // namespace

RuntimeInstaller::RuntimeInstaller(const RuntimePin &pin, InstallOptions options) : m_pin(pin), m_o(std::move(options))
{
    if (!m_o.security && m_o.root.isEmpty())
        m_o.security = systemSecurityHost();   // Windows: the real folders are checked; elsewhere nullptr
}

InstallResult RuntimeInstaller::install(const CancelFn &cancelled, const std::function<void(const InstallProgress &)> &progress)
{
    InstallResult r = run(cancelled, progress);
    if (!r.ok && r.kind != InstallError::VcRefused && r.kind != InstallError::VcFailed) {
        // A failed install leaves no half-made folder (downloads are kept for Try again, unless cancelled).
        const QString runtimes = runtimesRoot(m_o.root);
        removeAnything(runtimes + QStringLiteral("/.staging-") + m_pin.folderName());
        if (r.kind == InstallError::Cancelled)
            removeAnything(runtimes + QStringLiteral("/.dl"));
    }
    return r;
}

InstallResult RuntimeInstaller::installVcRuntime(const CancelFn &cancelled, const std::function<void(const InstallProgress &)> &progress)
{
    InstallResult done;
    done.folder = installFolder(m_pin, m_o.root);
    if (!QFileInfo(done.folder).isDir())
        return failure(InstallError::Local, QStringLiteral("The NPU runtime isn't installed yet."), done.folder);
    done.ok = true;
    done.filesInstalled = true;
    return vcStep(cancelled, progress, done);
}

InstallResult RuntimeInstaller::run(const CancelFn &cancelled, const std::function<void(const InstallProgress &)> &progress)
{
    const auto isCancelled = [&] { return cancelled && cancelled(); };
    const auto report = [&](const InstallProgress &p) {
        if (progress)
            progress(p);
    };
    const QString vendorText = vendorLabel(m_pin.vendor);
    if (!m_o.archiver)
        return failure(InstallError::Unpack, QStringLiteral("Couldn't unpack the runtime: this PC has no tar."), QStringLiteral("no archiver"));
    if (isCancelled())
        return failure(InstallError::Cancelled, QStringLiteral("Cancelled"));

    // --- the folder: no link anywhere on the way, and room for the files ---------------------------------
    const QString runtimes = runtimesRoot(m_o.root);
    // Windows: the folders that hold code the elevated app will load are made with an ACL only Administrators and
    // SYSTEM can write, or found already so; a folder someone else made first, or changed, is refused, not used.
    if (m_o.security) {
        QString why;
        if (!ensureSecureFolder(*m_o.security, syntheonBase(m_o.root), true, &why) || !ensureSecureFolder(*m_o.security, runtimes, true, &why))
            return failure(InstallError::Local, why, why);
    }
    if (!QDir().mkpath(runtimes + QLatin1Char('/') + vendorId(m_pin.vendor)))
        return failure(InstallError::Local, QStringLiteral("Couldn't make Syntheon's runtime folder."), runtimes);
    if (m_o.security) {
        const QString why = verifyFolderChain(*m_o.security, syntheonBase(m_o.root), runtimes + QLatin1Char('/') + vendorId(m_pin.vendor), 2);
        if (!why.isEmpty())
            return failure(InstallError::Local, QStringLiteral("Syntheon's runtime folder has the wrong permissions, so nothing was installed."), why);
    }
    {
        // Nothing from the runtimes folder down may be a link (the data folder above it is the person's own).
        QString cur = runtimes + QLatin1Char('/') + vendorId(m_pin.vendor);
        for (;;) {
            if (isLink(cur))
                return failure(InstallError::Local, QStringLiteral("Syntheon's runtime folder contains a link, so it won't install there."), cur);
            if (cur == runtimes)
                break;
            const QString up = QFileInfo(cur).absolutePath();
            if (up == cur)
                break;
            cur = up;
        }
    }
    {
        const qint64 need = m_pin.installedBytes() + m_pin.installedBytes() / 10;
        const qint64 avail = m_o.freeSpace ? m_o.freeSpace(runtimes) : QStorageInfo(runtimes).bytesAvailable();
        if (avail >= 0 && avail < need)
            return failure(InstallError::Local,
                           QStringLiteral("Not enough space: needs %1 MB, %2 MB free").arg((need + 999999) / 1000000).arg(avail / 1000000),
                           QStringLiteral("free %1, need %2").arg(avail).arg(need));
    }

    // --- 1. download every archive (resume, cancel, size cap and SHA-256 are the fetcher's) -----------------
    const QString dlRoot = runtimes + QStringLiteral("/.dl");
    qint64 totalBytes = 0;
    for (const RuntimeArchive &a : m_pin.archives)
        totalBytes += a.size;
    qint64 doneBytes = 0;
    QStringList archiveFiles;
    for (const RuntimeArchive &a : m_pin.archives) {
        if (isCancelled())
            return failure(InstallError::Cancelled, QStringLiteral("Cancelled"));
        const QUrl url = m_o.urlFor ? m_o.urlFor(a) : QUrl(a.url);
        const QString origin = m_o.sourceFor ? m_o.sourceFor(a) : originOf(url);
        QString why;
        if (!validPackSource(origin, &why) || origin.isEmpty())
            return failure(InstallError::Download, QStringLiteral("The runtime's download address isn't allowed."), why);

        Manifest m;
        m.schema = 1;
        m.pack_version = m_pin.folderName();
        ManifestModel model;
        model.id = a.name;
        model.vendor = vendorId(m_pin.vendor);
        model.workload = QStringLiteral("runtime");
        model.precision = QStringLiteral("-");
        model.files.append({a.name, a.size, a.sha256});
        m.models.append(model);
        const Pack pack{m_pin.folderName(), m};
        PackFetcher fetcher(pack, origin, dlRoot);
        fetcher.setProgressIntervalMs(m_o.progressIntervalMs);
        if (m_o.freeSpace)
            fetcher.setFreeSpaceProbe(m_o.freeSpace);
        fetcher.setUrlResolver([url](const ManifestFile &) { return url; });
        const FetchResult fr = fetcher.fetch(vendorId(m_pin.vendor), cancelled, [&](const FetchProgress &p) {
            report({QStringLiteral("download"), doneBytes + p.doneBytes, totalBytes, a.name});
        });
        if (!fr.ok) {
            if (fr.kind == FetchError::Cancelled)
                return failure(InstallError::Cancelled, QStringLiteral("Cancelled"));
            if (fr.kind == FetchError::WrongFile)
                return failure(InstallError::ArchiveSha,
                               QStringLiteral("The download from %1 didn't match the tested version, so nothing was installed.").arg(vendorText), fr.detail);
            if (fr.kind == FetchError::Refused)
                return failure(InstallError::Download,
                               QStringLiteral("%1 no longer offers this file at its old address. Get %2 %3 from %1's site, or update Syntheon.")
                                   .arg(vendorText, m_pin.id, m_pin.version),
                               fr.detail);
            return failure(InstallError::Download, fr.message, fr.detail);
        }
        doneBytes += a.size;
        archiveFiles << fetcher.localPath(model.files.first());
    }

    // --- 2. check each archive's SHA-256 again, right before it is opened ---------------------------------------
    report({QStringLiteral("verify"), 0, 0, {}});
    for (int i = 0; i < m_pin.archives.size(); ++i) {
        const QByteArray digest = sha256HexOf(archiveFiles.at(i), cancelled);
        if (isCancelled())
            return failure(InstallError::Cancelled, QStringLiteral("Cancelled"));
        if (digest != m_pin.archives.at(i).sha256.toLatin1() || QFileInfo(archiveFiles.at(i)).size() != m_pin.archives.at(i).size || isLink(archiveFiles.at(i))) {
            QFile::remove(archiveFiles.at(i));
            return failure(InstallError::ArchiveSha,
                           QStringLiteral("The download from %1 didn't match the tested version, so nothing was installed.").arg(vendorText),
                           QStringLiteral("%1: got %2, wanted %3").arg(m_pin.archives.at(i).name, QString::fromLatin1(digest), m_pin.archives.at(i).sha256));
        }
    }

    // --- 3. unpack only the listed members, into a staging folder of our own --------------------------------------
    const QString staging = runtimes + QStringLiteral("/.staging-") + m_pin.folderName();
    removeAnything(staging);
    if (!QDir().mkpath(staging))
        return failure(InstallError::Local, QStringLiteral("Couldn't make Syntheon's runtime folder."), staging);
    for (int i = 0; i < m_pin.archives.size(); ++i) {
        report({QStringLiteral("unpack"), i, int(m_pin.archives.size()), m_pin.archives.at(i).name});
        QStringList members;
        for (const RuntimeFile &f : m_pin.files)
            if (f.archive == i)
                members << f.archivePath;
        const QString into = staging + QStringLiteral("/x%1").arg(i);
        if (!QDir().mkpath(into))
            return failure(InstallError::Local, QStringLiteral("Couldn't make Syntheon's runtime folder."), into);
        QString err;
        QStringList names;
        if (!m_o.archiver->list(archiveFiles.at(i), m_pin.archives.at(i).format, &names, &err, cancelled)) {
            if (isCancelled())
                return failure(InstallError::Cancelled, QStringLiteral("Cancelled"));
            return failure(InstallError::Unpack, QStringLiteral("Couldn't unpack the runtime."), err);
        }
        const QSet<QString> have(names.begin(), names.end());
        for (const QString &mname : members)
            if (!have.contains(mname))
                return failure(InstallError::Unpack, QStringLiteral("Couldn't unpack the runtime."),
                               QStringLiteral("%1 has no member %2").arg(m_pin.archives.at(i).name, mname));
        if (!m_o.archiver->extract(archiveFiles.at(i), m_pin.archives.at(i).format, into, members, &err, cancelled)) {
            if (isCancelled())
                return failure(InstallError::Cancelled, QStringLiteral("Cancelled"));
            return failure(InstallError::Unpack, QStringLiteral("Couldn't unpack the runtime."), err);
        }
        if (isCancelled())
            return failure(InstallError::Cancelled, QStringLiteral("Cancelled"));
    }

    // --- 4. nothing but the listed files, no link; then every file's size and SHA-256 -----------------------------
    report({QStringLiteral("check"), 0, int(m_pin.files.size()), {}});
    for (int i = 0; i < m_pin.archives.size(); ++i) {
        QSet<QString> allowedFiles, allowedDirs;
        const QString top = staging + QStringLiteral("/x%1").arg(i);
        for (const RuntimeFile &f : m_pin.files) {
            if (f.archive != i)
                continue;
            allowedFiles.insert(top + QLatin1Char('/') + f.archivePath);
            for (QString d = QFileInfo(top + QLatin1Char('/') + f.archivePath).absolutePath(); d.size() > top.size(); d = QFileInfo(d).absolutePath())
                allowedDirs.insert(d);
        }
        for (const QString &p : walk(top)) {
            if (isLink(p))
                return failure(InstallError::Unsafe, QStringLiteral("The runtime's download contained a link, so nothing was installed."), p);
            const QFileInfo fi(p);
            if (fi.isDir() ? !allowedDirs.contains(p) : !allowedFiles.contains(p))
                return failure(InstallError::Unsafe, QStringLiteral("The runtime's download contained a file that isn't on the tested list, so nothing was installed."), p);
        }
    }
    const QString finalDir = staging + QStringLiteral("/final");
    if (!QDir().mkpath(finalDir))
        return failure(InstallError::Local, QStringLiteral("Couldn't make Syntheon's runtime folder."), finalDir);
    int checked = 0;
    for (const RuntimeFile &f : m_pin.files) {
        if (isCancelled())
            return failure(InstallError::Cancelled, QStringLiteral("Cancelled"));
        if (!isStrictRuntimePath(f.installPath))
            return failure(InstallError::Unsafe, QStringLiteral("The runtime's file list has a name that isn't allowed."), f.installPath);
        const QString src = staging + QStringLiteral("/x%1/").arg(f.archive) + f.archivePath;
        const QFileInfo fi(src);
        if (!fi.isFile() || isLink(src) || fi.size() != f.size)
            return failure(InstallError::FileCheck,
                           QStringLiteral("The download from %1 didn't match the tested version, so nothing was installed.").arg(vendorText),
                           QStringLiteral("%1: size %2, wanted %3").arg(f.installPath).arg(fi.size()).arg(f.size));
        const QByteArray digest = sha256HexOf(src, cancelled);
        if (isCancelled())
            return failure(InstallError::Cancelled, QStringLiteral("Cancelled"));
        if (digest != f.sha256.toLatin1())
            return failure(InstallError::FileCheck,
                           QStringLiteral("The download from %1 didn't match the tested version, so nothing was installed.").arg(vendorText),
                           QStringLiteral("%1: got %2, wanted %3").arg(f.installPath, QString::fromLatin1(digest), f.sha256));
        const QString dst = finalDir + QLatin1Char('/') + f.installPath;
        if (!QDir().mkpath(QFileInfo(dst).absolutePath()) || !QFile::rename(src, dst))
            return failure(InstallError::Local, QStringLiteral("Couldn't make Syntheon's runtime folder."), dst);
        report({QStringLiteral("check"), ++checked, int(m_pin.files.size()), {}});
    }
    // Links the app makes itself (Linux): each points at a plain file name beside it. A link may point at another
    // link (libx.so -> libx.so.2641 -> libx.so.2026.4.1), so each pass makes those whose target is already there.
    {
        QVector<RuntimeLink> pending = m_pin.links;
        while (!pending.isEmpty()) {
            QVector<RuntimeLink> later;
            for (const RuntimeLink &l : std::as_const(pending)) {
                const QString dst = finalDir + QLatin1Char('/') + l.installPath;
                if (!isStrictRuntimePath(l.installPath) || l.target.contains(QLatin1Char('/')))
                    return failure(InstallError::Local, QStringLiteral("Couldn't make Syntheon's runtime folder."), l.installPath);
                const QString targetPath = QFileInfo(dst).absolutePath() + QLatin1Char('/') + l.target;
                if (!QFileInfo(targetPath).exists() && !QFileInfo(targetPath).isSymLink()) {
                    later.append(l);   // its target is a link not made yet
                    continue;
                }
                if (!QFile::link(l.target, dst))
                    return failure(InstallError::Local, QStringLiteral("Couldn't make Syntheon's runtime folder."), l.installPath);
            }
            if (later.size() == pending.size())   // nothing moved: a target that never appears (or a loop)
                return failure(InstallError::Local, QStringLiteral("Couldn't make Syntheon's runtime folder."), later.first().installPath);
            pending = later;
        }
    }
    // What is in the finished folder is exactly the list: no more, no less, and links only ours.
    {
        QSet<QString> files, dirs;
        for (const RuntimeFile &f : m_pin.files)
            files.insert(finalDir + QLatin1Char('/') + f.installPath);
        for (const RuntimeLink &l : m_pin.links)
            files.insert(finalDir + QLatin1Char('/') + l.installPath);
        for (const QString &p : std::as_const(files))
            for (QString d = QFileInfo(p).absolutePath(); d.size() > finalDir.size(); d = QFileInfo(d).absolutePath())
                dirs.insert(d);
        QSet<QString> ourLinks;
        for (const RuntimeLink &l : m_pin.links)
            ourLinks.insert(finalDir + QLatin1Char('/') + l.installPath);
        for (const QString &p : walk(finalDir)) {
            const bool ok = isLink(p) ? ourLinks.contains(p) : (QFileInfo(p).isDir() ? dirs.contains(p) : files.contains(p));
            if (!ok)
                return failure(InstallError::Unsafe, QStringLiteral("The runtime's download contained a file that isn't on the tested list, so nothing was installed."), p);
        }
    }

    // --- 5. swap the finished folder in with one rename ------------------------------------------------------------
    if (isCancelled())
        return failure(InstallError::Cancelled, QStringLiteral("Cancelled"));
    report({QStringLiteral("swap"), 0, 0, {}});
    const QString dest = installFolder(m_pin, m_o.root);
    const QString old = dest + QStringLiteral(".old");
    removeAnything(old);
    if (QFileInfo(dest).exists() || QFileInfo(dest).isSymLink()) {
        if (isLink(dest))
            sb::fs::removeLinkItself(dest);
        else if (!QDir().rename(dest, old))
            return failure(InstallError::Local, QStringLiteral("Couldn't replace the earlier runtime."), dest);
    }
    if (!QDir().rename(finalDir, dest)) {
        if (QFileInfo(old).exists())
            QDir().rename(old, dest);
        return failure(InstallError::Local, QStringLiteral("Couldn't make Syntheon's runtime folder."), dest);
    }
    // The earlier copy stays as `.old` until the new folder's permissions pass: if they don't, it comes back.
    if (m_o.security) {
        const QString why = verifyFolderChain(*m_o.security, syntheonBase(m_o.root), dest, 2);
        if (!why.isEmpty()) {
            removeAnything(dest);   // never leave code in a folder others can write
            if (QFileInfo(old).exists())
                QDir().rename(old, dest);   // the runtime that worked before is still there
            removeAnything(staging);
            return failure(InstallError::Local, QStringLiteral("Syntheon's runtime folder has the wrong permissions, so nothing was installed."), why);
        }
    }
    removeAnything(old);
    removeAnything(staging);
    removeAnything(dlRoot);   // the archives have done their job

    InstallResult done;
    done.ok = true;
    done.folder = dest;
    done.filesInstalled = true;
    return vcStep(cancelled, progress, done);
}

QStringList vcRedistArguments()
{
    return {QStringLiteral("/install"), QStringLiteral("/quiet"), QStringLiteral("/norestart")};
}

InstallResult RuntimeInstaller::vcStep(const CancelFn &cancelled, const std::function<void(const InstallProgress &)> &progress, InstallResult done)
{
    if (m_pin.os != QLatin1String("windows") || !m_o.vcHost)
        return done;
    if (m_o.vcHost->present(m_pin.arch))
        return done;
    // Everything the step downloads and runs lives in the runtimes folder, so that folder, the vendor's and the
    // install folder are checked first: this step can be the only thing run (the files were installed earlier).
    if (m_o.security) {
        const QString why = verifyFolderChain(*m_o.security, syntheonBase(m_o.root), installFolder(m_pin, m_o.root), 2);
        if (!why.isEmpty()) {
            InstallResult r = done;
            r.ok = false;
            r.kind = InstallError::Local;
            r.message = QStringLiteral("Syntheon's runtime folder has the wrong permissions, so Microsoft's Visual C++ runtime wasn't installed.");
            r.detail = why;
            return r;
        }
    }
    const VcRedistPin *vc = m_o.vcPin ? m_o.vcPin : vcRedistPinFor(m_pin.arch);
    const auto fail = [&](InstallError kind, const QString &msg, const QString &detail) {
        InstallResult r = done;
        r.ok = false;
        r.kind = kind;
        r.message = msg;
        r.detail = detail;
        return r;
    };
    if (!vc)
        return fail(InstallError::VcFailed, QStringLiteral("The NPU runtime needs Microsoft's Visual C++ runtime, and there isn't one for this PC."), m_pin.arch);
    if (progress)
        progress({QStringLiteral("vcruntime"), 0, 0, vc->name});

    // A fresh, empty folder that only this step uses.
    const QString runtimes = runtimesRoot(m_o.root);
    const QString dir = runtimes + QStringLiteral("/.vc-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (!QDir().mkpath(dir) || !QDir(dir).isEmpty())
        return fail(InstallError::VcFailed, QStringLiteral("The NPU runtime needs Microsoft's Visual C++ runtime. Syntheon couldn't install it."), dir);
    const auto cleanup = qScopeGuard([&] { removeAnything(dir); });

    const QUrl url = m_o.urlFor ? m_o.urlFor(RuntimeArchive{vc->name, vc->url, QStringLiteral("exe"), vc->sha256, vc->size}) : QUrl(vc->url);
    const QString origin = m_o.sourceFor ? m_o.sourceFor(RuntimeArchive{vc->name, vc->url, QStringLiteral("exe"), vc->sha256, vc->size}) : originOf(url);
    Manifest m;
    m.schema = 1;
    m.pack_version = QStringLiteral("vc");
    ManifestModel model;
    model.id = vc->name;
    model.vendor = QStringLiteral("intel");
    model.workload = QStringLiteral("runtime");
    model.precision = QStringLiteral("-");
    model.files.append({vc->name, vc->size, vc->sha256});
    m.models.append(model);
    PackFetcher fetcher(Pack{QStringLiteral("vc"), m}, origin, dir);
    if (m_o.freeSpace)
        fetcher.setFreeSpaceProbe(m_o.freeSpace);
    fetcher.setUrlResolver([url](const ManifestFile &) { return url; });
    const FetchResult fr = fetcher.fetch(QStringLiteral("intel"), cancelled);
    if (!fr.ok) {
        if (fr.kind == FetchError::Cancelled)
            return fail(InstallError::Cancelled, QStringLiteral("Cancelled"), {});
        return fail(InstallError::VcFailed, QStringLiteral("The NPU runtime needs Microsoft's Visual C++ runtime. Syntheon couldn't download it."), fr.detail);
    }
    const QString exe = fetcher.localPath(model.files.first());

    // Held open (write sharing denied) from the check to the launch: what was checked is what runs.
    QString err;
    std::unique_ptr<HeldFile> held = m_o.vcHost->hold(exe, &err);
    if (!held)
        return fail(InstallError::VcFailed, QStringLiteral("The NPU runtime needs Microsoft's Visual C++ runtime. Syntheon couldn't install it."), err);
    const QByteArray digest = held->sha256Hex(cancelled);
    if (cancelled && cancelled())
        return fail(InstallError::Cancelled, QStringLiteral("Cancelled"), {});
    if (digest != vc->sha256.toLatin1())
        return fail(InstallError::VcFailed, QStringLiteral("The download of Microsoft's Visual C++ runtime didn't match the tested version, so it wasn't run."),
                    QStringLiteral("got %1").arg(QString::fromLatin1(digest)));
    if (!m_o.vcHost->verifySignature(*held, exe, vc->signer, &err))
        return fail(InstallError::VcFailed, QStringLiteral("Microsoft's Visual C++ runtime isn't signed by Microsoft, so it wasn't run."), err);

    int exitCode = -1;
    if (!m_o.vcHost->launchElevated(exe, vcRedistArguments(), cancelled, &exitCode, &err)) {
        if (cancelled && cancelled())
            return fail(InstallError::Cancelled, QStringLiteral("Cancelled"), {});
        // ERROR_CANCELLED (1223): the person said no to the administrator prompt.
        const QString msg = QStringLiteral("The NPU runtime needs Microsoft's Visual C++ runtime. Syntheon couldn't install it.");
        return fail(err.contains(QLatin1String("1223")) || exitCode == 1223 ? InstallError::VcRefused : InstallError::VcFailed, msg, err);
    }
    held.reset();
    // 0 done; 3010 done, restart wanted; 1638 a newer one is already there.
    if (exitCode == 0 || exitCode == 3010 || exitCode == 1638) {
        done.rebootNeeded = exitCode == 3010;
        return done;
    }
    return fail(InstallError::VcFailed, QStringLiteral("The NPU runtime needs Microsoft's Visual C++ runtime. Syntheon couldn't install it."),
                QStringLiteral("the installer returned %1").arg(exitCode));
}

// --------------------------------------------------------------------------- finding and checking

static VcHost *g_testVcHost = nullptr;
void setVcHostForTest(VcHost *host) { g_testVcHost = host; }
VcHost *systemVcHost()
{
    static const std::unique_ptr<VcHost> host = makeSystemVcHost();
    return host.get();
}

RuntimeCheck checkInstalledRuntime(const RuntimePin &pin, const QString &root, bool hashFiles, const CancelFn &cancelled, SecurityHost *security,
                                   VcHost *vc)
{
    RuntimeCheck c;
    c.folder = installFolder(pin, root);
    c.engineDir = c.folder + QLatin1Char('/') + pin.engineDir;
    if (!QFileInfo(c.folder).exists() && !QFileInfo(c.folder).isSymLink())
        return c;
    const auto damaged = [&](const QString &why) {
        c.state = RuntimeState::Damaged;
        c.problem = why;
        return c;
    };
    // Windows: only Administrators and SYSTEM may own or write these folders, every time, not only when they were made.
    if (!security)
        security = securityHostForTest() ? securityHostForTest() : (root.isEmpty() ? systemSecurityHost() : nullptr);
    if (security) {
        QString bad;
        const QString why = verifyFolderChain(*security, syntheonBase(root), c.folder, 2, &bad);
        if (!why.isEmpty()) {
            c.state = RuntimeState::UnsafeFolder;
            c.problem = QStringLiteral("the folder's permissions are wrong: %1").arg(why);
            c.problemFolder = bad;
            return c;
        }
    }
    // No link on the way to the files, or at them.
    for (QString cur = c.folder; ; ) {
        if (isLink(cur))
            return damaged(QStringLiteral("a link at %1").arg(cur));
        const QString up = QFileInfo(cur).absolutePath();
        if (cur == runtimesRoot(root) || up == cur)
            break;
        cur = up;
    }
    for (const RuntimeFile &f : pin.files) {
        const QString p = c.folder + QLatin1Char('/') + f.installPath;
        const QFileInfo fi(p);
        if (!fi.exists())
            return damaged(QStringLiteral("%1 is missing").arg(f.installPath));
        if (isLink(p) || !fi.isFile())
            return damaged(QStringLiteral("%1 isn't a plain file").arg(f.installPath));
        if (fi.size() != f.size)
            return damaged(QStringLiteral("%1 has the wrong size").arg(f.installPath));
        if (hashFiles) {
            const QByteArray digest = sha256HexOf(p, cancelled);
            if (cancelled && cancelled())
                return damaged(QStringLiteral("cancelled"));
            if (digest != f.sha256.toLatin1())
                return damaged(QStringLiteral("%1 has changed").arg(f.installPath));
        }
    }
    for (const RuntimeLink &l : pin.links) {
        const QString p = c.folder + QLatin1Char('/') + l.installPath;
        const QFileInfo fi(p);
        if (!fi.isSymbolicLink() || QFileInfo(fi.symLinkTarget()).fileName() != l.target || !QFileInfo(fi.symLinkTarget()).exists())
            return damaged(QStringLiteral("%1 isn't the link it should be").arg(l.installPath));
    }
    // Windows: the files are right, but the vendors' DLLs import Microsoft's Visual C++ runtime. If it isn't there (the
    // person refused the prompt, or the step failed), loading would fail with no message: say it needs that one step.
    if (pin.os == QLatin1String("windows") && vcRedistPinFor(pin.arch)) {
        if (!vc)
            vc = g_testVcHost ? g_testVcHost : (root.isEmpty() ? systemVcHost() : nullptr);
        if (vc && !vc->present(pin.arch)) {
            c.state = RuntimeState::VcMissing;
            c.problem = QStringLiteral("Microsoft's Visual C++ runtime isn't installed");
            return c;
        }
    }
    c.state = RuntimeState::Ready;
    return c;
}

void cleanStaleRuntimeFolders(const QString &root)
{
    const QString runtimes = runtimesRoot(root);
    // Only in folders that are what they should be: not a link, and (Windows) with the administrator-only permissions.
    // Otherwise someone else's folder could be what gets emptied or renamed.
    if (isLink(syntheonBase(root)) || isLink(runtimes))
        return;
    SecurityHost *security = securityHostForTest() ? securityHostForTest() : (root.isEmpty() ? systemSecurityHost() : nullptr);
    if (security && QFileInfo::exists(runtimes)) {
        const QString why = verifyFolderChain(*security, syntheonBase(root), runtimes, 2);
        if (!why.isEmpty()) {
            qCWarning(lcCleanStale).noquote() << "Not cleaning up the runtimes folder:" << why;
            return;
        }
    }
    for (const QFileInfo &fi : QDir(runtimes).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System)) {
        const QString n = fi.fileName();
        if (n.startsWith(QStringLiteral(".staging-")) || n.startsWith(QStringLiteral(".vc-")))
            removeAnything(fi.absoluteFilePath());
    }
    // A vendor folder's `<id>-<version>.old` is the earlier copy a swap was cut short with: it comes back if the
    // new folder never got in (the swap renames the old one aside first), else it is just removed.
    for (const QFileInfo &v : QDir(runtimes).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (isLink(v.absoluteFilePath()))
            continue;
        for (const QFileInfo &fi : QDir(v.absoluteFilePath()).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            if (!fi.fileName().endsWith(QStringLiteral(".old")) || isLink(fi.absoluteFilePath()))
                continue;
            const QString original = fi.absoluteFilePath().chopped(4);
            if (!QFileInfo::exists(original))
                QDir().rename(fi.absoluteFilePath(), original);
            else
                removeAnything(fi.absoluteFilePath());
        }
    }
}

bool removeInstalledRuntime(const RuntimePin &pin, const QString &root)
{
    const QString folder = installFolder(pin, root);
    removeAnything(folder);
    removeAnything(folder + QStringLiteral(".old"));   // an earlier copy a Reinstall left aside goes with it
    return !QFileInfo(folder).exists();
}

} // namespace sb::npu
