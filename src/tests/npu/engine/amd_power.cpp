// SPDX-License-Identifier: GPL-3.0-or-later
#include "tests/npu/engine/amd_power.h"

#include "core/fs_util.h"
#include "tests/npu/engine/qualcomm_engine.h"
#include "tests/npu/runtime/runtime_pins.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>

#if defined(Q_OS_WIN)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace sb::npu {

namespace {

constexpr int kToolTimeoutMs = 10000;

QString stripAnsi(QString text)
{
    static const QRegularExpression ansi(QStringLiteral("\x1b\\[[0-9;]*[A-Za-z]"));
    return text.remove(ansi);
}

QString oneLine(const QString &text)
{
    return stripAnsi(text).simplified().left(300);
}

// Reads the mode, or "" and *why.
QString readMode(const CommandRunner &run, const QString &xrt, QString *why)
{
    const CommandResult r = run(xrt, {QStringLiteral("examine"), QStringLiteral("--report"), QStringLiteral("platform")}, kToolTimeoutMs);
    if (!r.started) {
        *why = QStringLiteral("xrt-smi couldn't be started");
        return {};
    }
    if (r.timedOut) {
        *why = QStringLiteral("xrt-smi didn't answer in time");
        return {};
    }
    const QString mode = parsePowerMode(r.output);
    if (mode.isEmpty())
        *why = QStringLiteral("xrt-smi didn't say what the power mode is: %1").arg(oneLine(r.output));
    return mode;
}

// Sets `mode` (a known one) and reads it back. "" if it is now `mode`, else why not.
QString setMode(const CommandRunner &run, const QString &xrt, const QString &mode)
{
    const CommandResult r = run(xrt, {QStringLiteral("configure"), QStringLiteral("--pmode"), mode.toLower()}, kToolTimeoutMs);
    if (!r.started)
        return QStringLiteral("xrt-smi couldn't be started");
    if (r.timedOut)
        return QStringLiteral("xrt-smi didn't answer in time");
    if (!stripAnsi(r.output).contains(QStringLiteral("set to %1").arg(mode), Qt::CaseInsensitive))
        return QStringLiteral("xrt-smi refused: %1").arg(oneLine(r.output));
    QString why;
    const QString now = readMode(run, xrt, &why);
    if (now.isEmpty())
        return why;
    if (now.compare(mode, Qt::CaseInsensitive) != 0)
        return QStringLiteral("the power mode is %1, not %2").arg(now, mode);
    return {};
}

bool writeMarker(const QString &path, const QString &original, SecurityHost *host, QString *why)
{
    const QString folder = QFileInfo(path).absolutePath();
    if (fs::isLinkOrReparsePoint(folder) || fs::isLinkOrReparsePoint(path)) {
        *why = QStringLiteral("Syntheon's NPU state folder is a link");
        return false;
    }
    if (host) {
        if (!ensureSecureFolder(*host, QFileInfo(folder).absolutePath(), true, why) || !ensureSecureFolder(*host, folder, true, why))
            return false;
    } else if (!QDir().mkpath(folder)) {
        *why = QStringLiteral("couldn't make Syntheon's NPU state folder");
        return false;
    }
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        *why = QStringLiteral("couldn't write Syntheon's NPU state file");
        return false;
    }
    const QJsonObject o{{QStringLiteral("original"), original}, {QStringLiteral("time"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate)}};
    const QByteArray bytes = QJsonDocument(o).toJson(QJsonDocument::Compact);
    const bool ok = f.write(bytes) == bytes.size() && f.flush();
    f.close();
    if (!ok)
        *why = QStringLiteral("couldn't write Syntheon's NPU state file");
    return ok;
}

} // namespace

void configureToolProcess(QProcess &process, const QString &program, const QStringList &arguments)
{
    process.setProgram(program);
    process.setArguments(arguments);
    process.setProcessEnvironment(qualcommWorkerEnvironment());
    process.setWorkingDirectory(QFileInfo(program).absolutePath());
    process.setProcessChannelMode(QProcess::MergedChannels);
}

CommandRunner realCommandRunner()
{
    return [](const QString &program, const QStringList &arguments, int timeoutMs) {
        CommandResult out;
        QProcess p;
        configureToolProcess(p, program, arguments);
        p.start(QIODevice::ReadOnly);
        if (!p.waitForStarted(timeoutMs))
            return out;
        out.started = true;
        if (!p.waitForFinished(timeoutMs)) {
            out.timedOut = true;
            p.kill();
            p.waitForFinished(2000);
        }
        out.exitCode = p.exitCode();
        out.output = QString::fromUtf8(p.readAll());
        return out;
    };
}

QString amdXrtSmiPath(const QString &root)
{
    if (!root.isEmpty())
        return root + QStringLiteral("/Windows/System32/AMD/xrt-smi.exe");
#if defined(Q_OS_WIN)
    wchar_t dir[MAX_PATH] = {};
    const UINT n = GetSystemDirectoryW(dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH)
        return {};
    return QDir::fromNativeSeparators(QString::fromWCharArray(dir)) + QStringLiteral("/AMD/xrt-smi.exe");
#else
    return {};
#endif
}

QString amdPowerMarkerPath(const QString &root)
{
    return syntheonBase(root) + QStringLiteral("/npu-state/amd-pmode.json");
}

QString parsePowerMode(const QString &text)
{
    static const QRegularExpression re(QStringLiteral("^\\s*Power Mode\\s*:\\s*(\\S+)"), QRegularExpression::MultilineOption | QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = re.match(stripAnsi(text));
    return m.hasMatch() ? m.captured(1) : QString();
}

bool isKnownPowerMode(const QString &mode)
{
    static const QStringList known = {QStringLiteral("default"), QStringLiteral("powersaver"), QStringLiteral("balanced"),
                                      QStringLiteral("performance"), QStringLiteral("turbo")};
    return known.contains(mode.toLower());
}

AmdPowerMode::AmdPowerMode(CommandRunner run, QString xrtSmi, QString markerPath, SecurityHost *host)
    : m_run(std::move(run)), m_xrt(std::move(xrtSmi)), m_marker(std::move(markerPath)), m_host(host)
{
}

AmdPowerMode::~AmdPowerMode()
{
    restore();
}

bool AmdPowerMode::requestTurbo(QString *error, QString *detail)
{
    const auto fail = [&](const QString &message) {
        if (error)
            *error = QStringLiteral("Couldn't set the AMD NPU to its top speed");
        if (detail)
            *detail = message;
        restore();
        return false;
    };
    if (m_xrt.isEmpty() || !QFileInfo(m_xrt).isFile() || fs::isLinkOrReparsePoint(m_xrt))
        return fail(QStringLiteral("xrt-smi isn't at %1").arg(m_xrt));
    QString why;
    const QString original = readMode(m_run, m_xrt, &why);
    if (original.isEmpty())
        return fail(why);
    // Only a mode this knows can be put back later: anything else is never put on a command line.
    if (!isKnownPowerMode(original))
        return fail(QStringLiteral("the power mode %1 isn't one Syntheon knows how to put back").arg(oneLine(original)));
    m_original = original.toLower();
    if (m_original == QLatin1String("turbo"))
        return true;   // already there (a person set it): nothing to change, nothing to restore
    if (!writeMarker(m_marker, m_original, m_host, &why))
        return fail(why);
    m_changed = true;   // from here a restore is owed, even if the set fails half way
    why = setMode(m_run, m_xrt, QStringLiteral("turbo"));
    if (!why.isEmpty()) {
        // A set that was refused leaves the mode where it was: nothing is owed, and the marker isn't left behind to be acted on.
        QString ignored;
        const QString now = readMode(m_run, m_xrt, &ignored);
        if (!now.isEmpty() && now.compare(m_original, Qt::CaseInsensitive) == 0) {
            m_changed = false;
            QFile::remove(m_marker);
        }
        return fail(why);
    }
    return true;
}

bool AmdPowerMode::restore()
{
    if (!m_changed)
        return true;
    const QString why = setMode(m_run, m_xrt, m_original);
    if (!why.isEmpty())
        return false;   // the marker stays: the next launch tries again
    m_changed = false;
    QFile::remove(m_marker);
    return true;
}

QString restoreLeftoverAmdPowerMode(const CommandRunner &run, const QString &xrtSmi, const QString &markerPath)
{
    if (!QFileInfo::exists(markerPath))
        return {};
    if (fs::isLinkOrReparsePoint(markerPath) || fs::isLinkOrReparsePoint(QFileInfo(markerPath).absolutePath()))
        return QStringLiteral("The AMD NPU's power mode file is a link, so it isn't used");
    QFile f(markerPath);
    QJsonObject o;
    if (f.open(QIODevice::ReadOnly) && f.size() < 4096)
        o = QJsonDocument::fromJson(f.readAll()).object();
    f.close();
    const QString mode = o.value(QStringLiteral("original")).toString().toLower();
    if (!isKnownPowerMode(mode)) {
        QFile::remove(markerPath);   // damaged or not ours: nothing it says can be used, and it would only be found again
        return QStringLiteral("The AMD NPU's power mode file wasn't valid, so it was removed");
    }
    if (xrtSmi.isEmpty() || !QFileInfo(xrtSmi).isFile())
        return QStringLiteral("The AMD NPU may still be in its top-speed power mode (xrt-smi wasn't found to put it back)");
    const QString why = setMode(run, xrtSmi, mode);
    if (!why.isEmpty())
        return QStringLiteral("The AMD NPU's power mode couldn't be put back to %1: %2").arg(mode, why);
    QFile::remove(markerPath);
    return {};
}

} // namespace sb::npu
