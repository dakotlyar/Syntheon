// SPDX-License-Identifier: GPL-3.0-or-later
#include "tests/npu/runtime/deb_archive.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>

namespace sb::npu {

namespace {

constexpr qint64 kBlock = 1 << 20;

QString cleanName(QString n)
{
    n = n.trimmed();
    while (n.startsWith(QLatin1String("./")))
        n.remove(0, 2);
    return n;
}

class DebArchiver : public Archiver
{
public:
    DebArchiver(std::unique_ptr<Archiver> other, DebTools tools) : m_other(std::move(other)), m_t(std::move(tools)) {}

    bool list(const QString &archive, const QString &format, QStringList *names, QString *error, const CancelFn &cancelled) override
    {
        if (format != QLatin1String("deb") && format != QLatin1String("debzip"))
            return m_other && m_other->list(archive, format, names, error, cancelled);
        names->clear();
        return withDebs(archive, format, error, cancelled, [&](const QString &deb) {
            QByteArray out;
            if (!tarOverDeb(deb, {QStringLiteral("-t")}, &out, error, cancelled))
                return false;
            for (const QByteArray &line : out.split('\n')) {
                const QString n = cleanName(QString::fromUtf8(line));
                if (!n.isEmpty())
                    names->append(n);
            }
            return true;
        });
    }

    bool extract(const QString &archive, const QString &format, const QString &into, const QStringList &members, QString *error,
                 const CancelFn &cancelled) override
    {
        if (format != QLatin1String("deb") && format != QLatin1String("debzip"))
            return m_other && m_other->extract(archive, format, into, members, error, cancelled);
        // Each deb is given all the members; tar says "not found" for the ones that are in another deb, so the wanted names are
        // first filtered to the ones this deb has (a listing is cheap next to the unpack).
        return withDebs(archive, format, error, cancelled, [&](const QString &deb) {
            QStringList have;
            if (format == QLatin1String("debzip")) {   // which of the members are in this .deb (a single .deb has them all: listed already)
                QByteArray out;
                if (!tarOverDeb(deb, {QStringLiteral("-t")}, &out, error, cancelled))
                    return false;
                for (const QByteArray &line : out.split('\n'))
                    have << cleanName(QString::fromUtf8(line));
            } else {
                have = members;
            }
            QStringList mine;
            for (const QString &m : members)
                if (have.contains(m))
                    mine << QStringLiteral("./") + m;
            if (mine.isEmpty())
                return true;
            QStringList args = {QStringLiteral("-x"), QStringLiteral("-C"), into, QStringLiteral("--no-same-owner"), QStringLiteral("--no-same-permissions")};
            return tarOverDeb(deb, args, nullptr, error, cancelled, mine);
        });
    }

private:
    // Calls `each(deb path)` for the .deb itself, or for every .deb of the zip (unpacked into a folder that is removed after).
    template <typename F>
    bool withDebs(const QString &archive, const QString &format, QString *error, const CancelFn &cancelled, F &&each)
    {
        if (format == QLatin1String("deb"))
            return each(archive);
        if (m_t.unzip.isEmpty()) {
            if (error)
                *error = QStringLiteral("this PC has no unzip");
            return false;
        }
        QTemporaryDir dir;
        if (!dir.isValid()) {
            if (error)
                *error = QStringLiteral("couldn't make a folder to unpack the download in");
            return false;
        }
        if (!run(m_t.unzip, {QStringLiteral("-q"), QStringLiteral("-o"), QStringLiteral("-j"), archive, QStringLiteral("*.deb"), QStringLiteral("-d"), dir.path()}, nullptr, error, cancelled))
            return false;
        const QStringList debs = QDir(dir.path()).entryList({QStringLiteral("*.deb")}, QDir::Files, QDir::Name);
        if (debs.isEmpty()) {
            if (error)
                *error = QStringLiteral("the download holds no .deb");
            return false;
        }
        for (const QString &d : debs)
            if (!each(dir.filePath(d)))
                return false;
        return true;
    }

    // tar over the deb's data member, which is fed to tar's standard input: `-f -`, the compressor named by absolute path.
    bool tarOverDeb(const QString &deb, QStringList args, QByteArray *out, QString *error, const CancelFn &cancelled, const QStringList &members = {})
    {
        QString name, why;
        qint64 offset = 0, size = 0;
        if (!debDataMember(deb, &name, &offset, &size, &why)) {
            if (error)
                *error = why;
            return false;
        }
        if (m_t.tar.isEmpty()) {
            if (error)
                *error = QStringLiteral("this PC has no tar");
            return false;
        }
        QString compressor;
        if (name.endsWith(QLatin1String(".zst")))
            compressor = m_t.zstd;
        else if (name.endsWith(QLatin1String(".xz")))
            compressor = m_t.xz;
        else if (name.endsWith(QLatin1String(".gz")))
            compressor = m_t.gzip;
        else if (!name.endsWith(QLatin1String(".tar"))) {
            if (error)
                *error = QStringLiteral("the .deb's data is in a form Syntheon doesn't read (%1)").arg(name);
            return false;
        }
        if (compressor.isEmpty() && !name.endsWith(QLatin1String(".tar"))) {
            if (error)
                *error = QStringLiteral("this PC has no %1").arg(name.endsWith(QLatin1String(".zst")) ? QStringLiteral("zstd")
                                                                : name.endsWith(QLatin1String(".xz")) ? QStringLiteral("xz") : QStringLiteral("gzip"));
            return false;
        }
        QStringList full = args;
        if (!compressor.isEmpty())
            full << QStringLiteral("-I") << compressor;
        full << QStringLiteral("-f") << QStringLiteral("-");
        if (!members.isEmpty())
            full << QStringLiteral("--") << members;
        return run(m_t.tar, full, out, error, cancelled, deb, offset, size);
    }

    // Starts `program`; when `feed` is a file, its bytes [offset, offset + size) go to the program's standard input.
    bool run(const QString &program, const QStringList &args, QByteArray *out, QString *error, const CancelFn &cancelled, const QString &feed = {},
             qint64 offset = 0, qint64 size = 0)
    {
        QProcess p;
        p.setProcessEnvironment(QProcessEnvironment());   // nothing from the person's session (TAR_OPTIONS, a TAPE variable)
        p.setProgram(program);
        p.setArguments(args);
        p.setProcessChannelMode(QProcess::SeparateChannels);
        p.start();
        if (!p.waitForStarted(10000)) {
            if (error)
                *error = QStringLiteral("couldn't start %1: %2").arg(program, p.errorString());
            return false;
        }
        QByteArray collected;
        QElapsedTimer t;
        t.start();
        const auto stop = [&](const QString &why) {
            p.kill();
            p.waitForFinished(5000);
            if (error)
                *error = why;
            return false;
        };
        if (!feed.isEmpty()) {
            QFile f(feed);
            if (!f.open(QIODevice::ReadOnly) || !f.seek(offset))
                return stop(QStringLiteral("couldn't read the .deb"));
            qint64 left = size;
            while (left > 0) {
                if (cancelled && cancelled())
                    return stop(QStringLiteral("cancelled"));
                const QByteArray block = f.read(std::min(kBlock, left));
                if (block.isEmpty())
                    return stop(QStringLiteral("the .deb is cut short"));
                left -= block.size();
                if (p.write(block) != block.size())
                    break;   // tar ended early: its own message says why
                while (p.bytesToWrite() > 0) {
                    if (!p.waitForBytesWritten(200)) {
                        if (p.state() != QProcess::Running)
                            break;
                        if (cancelled && cancelled())
                            return stop(QStringLiteral("cancelled"));
                    }
                    if (out)
                        collected += p.readAllStandardOutput();
                    else
                        p.readAllStandardOutput();   // keeps tar's pipe from filling
                    p.readAllStandardError();
                }
                if (p.state() != QProcess::Running)
                    break;
            }
            p.closeWriteChannel();
        }
        while (!p.waitForFinished(100)) {
            if (out)
                collected += p.readAllStandardOutput();
            else
                p.readAllStandardOutput();
            if (cancelled && cancelled())
                return stop(QStringLiteral("cancelled"));
            if (t.elapsed() > 30 * 60 * 1000)
                return stop(QStringLiteral("unpacking took too long"));
        }
        if (out) {
            collected += p.readAllStandardOutput();
            *out = collected;
        }
        if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
            if (error)
                *error = QStringLiteral("%1 failed (%2): %3").arg(QFileInfo(program).fileName()).arg(p.exitCode()).arg(QString::fromUtf8(p.readAllStandardError().left(2000)).trimmed());
            return false;
        }
        return true;
    }

    std::unique_ptr<Archiver> m_other;
    DebTools m_t;
};

QString toolPath(const char *name)
{
    for (const char *dir : {"/usr/bin/", "/bin/"})
        if (QFileInfo::exists(QLatin1String(dir) + QLatin1String(name)))
            return QLatin1String(dir) + QLatin1String(name);
    return {};
}

} // namespace

bool debDataMember(const QString &deb, QString *name, qint64 *offset, qint64 *size, QString *error)
{
    const auto fail = [&](const QString &why) {
        if (error)
            *error = why;
        return false;
    };
    QFile f(deb);
    if (!f.open(QIODevice::ReadOnly))
        return fail(QStringLiteral("couldn't read the .deb"));
    if (f.read(8) != QByteArrayView("!<arch>\n").toByteArray())
        return fail(QStringLiteral("the file isn't a .deb"));
    qint64 pos = 8;
    while (pos + 60 <= f.size()) {
        f.seek(pos);
        const QByteArray header = f.read(60);
        if (header.size() != 60 || header.mid(58, 2) != "`\n")
            return fail(QStringLiteral("the .deb is damaged"));
        QString n = QString::fromLatin1(header.left(16)).trimmed();
        if (n.endsWith(QLatin1Char('/')))
            n.chop(1);
        bool ok = false;
        const qint64 len = header.mid(48, 10).trimmed().toLongLong(&ok);
        if (!ok || len < 0)
            return fail(QStringLiteral("the .deb is damaged"));
        if (n.startsWith(QLatin1String("data.tar"))) {
            if (pos + 60 + len > f.size())
                return fail(QStringLiteral("the .deb is cut short"));
            *name = n;
            *offset = pos + 60;
            *size = len;
            return true;
        }
        pos += 60 + len + (len & 1);
    }
    return fail(QStringLiteral("the .deb has no data member"));
}

DebTools findDebTools()
{
    return {toolPath("tar"), toolPath("zstd"), toolPath("xz"), toolPath("gzip"), toolPath("unzip")};
}

std::unique_ptr<Archiver> makeDebArchiver(std::unique_ptr<Archiver> other, const DebTools &tools)
{
    return std::make_unique<DebArchiver>(std::move(other), tools);
}

} // namespace sb::npu
