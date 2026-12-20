// SPDX-License-Identifier: GPL-3.0-or-later
#include "tests/npu/runtime/runtime_pins.h"

#include "tests/npu/models/manifest.h"

#include <QDir>
#include <QFile>
#include <QStandardPaths>
#include <QSysInfo>

#if defined(Q_OS_WIN)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <knownfolders.h>
#include <objbase.h>
#include <shlobj.h>
#endif

namespace sb::npu {

namespace {

struct ArchiveRow { const char *name, *url, *format, *sha256; qint64 size; };
struct FileRow { int archive; const char *archivePath, *installPath, *sha256; qint64 size; };
struct LinkRow { const char *installPath, *target; };
struct PinRow {
    const char *vendor, *os, *arch, *distro, *id, *version, *engineDir, *ident;
    const ArchiveRow *archives; int archiveCount;
    const FileRow *files; int fileCount;
    const LinkRow *links; int linkCount;
};

#include "tests/npu/runtime/runtime_pins_data.inc"

QVector<RuntimePin> build()
{
    QVector<RuntimePin> out;
    for (const PinRow &r : kPinRows) {
        RuntimePin p;
        p.vendor = r.vendor == QLatin1String("intel") ? NpuVendor::Intel : r.vendor == QLatin1String("amd") ? NpuVendor::Amd : NpuVendor::Qualcomm;
        p.os = QLatin1String(r.os);
        p.arch = QLatin1String(r.arch);
        p.distro = QLatin1String(r.distro);
        p.id = QLatin1String(r.id);
        p.version = QLatin1String(r.version);
        p.engineDir = QLatin1String(r.engineDir);
        for (int i = 0; i < r.archiveCount; ++i)
            p.archives.append({QLatin1String(r.archives[i].name), QLatin1String(r.archives[i].url), QLatin1String(r.archives[i].format),
                               QLatin1String(r.archives[i].sha256), r.archives[i].size});
        for (int i = 0; i < r.fileCount; ++i)
            p.files.append({r.files[i].archive, QLatin1String(r.files[i].archivePath), QLatin1String(r.files[i].installPath),
                            QLatin1String(r.files[i].sha256), r.files[i].size});
        for (int i = 0; i < r.linkCount; ++i)
            if (r.links[i].installPath)
                p.links.append({QLatin1String(r.links[i].installPath), QLatin1String(r.links[i].target)});
        out.append(std::move(p));
    }
    return out;
}

} // namespace

qint64 RuntimePin::downloadBytes() const
{
    qint64 n = 0;
    for (const RuntimeArchive &a : archives)
        n += a.size;
    return n;
}

qint64 RuntimePin::installedBytes() const
{
    qint64 n = 0;
    for (const RuntimeFile &f : files)
        n += f.size;
    return n;
}

static const QVector<RuntimePin> *g_testPins = nullptr;

void setRuntimePinsForTest(const QVector<RuntimePin> *pins)
{
    g_testPins = pins;
}

const QVector<RuntimePin> &allRuntimePins()
{
    static const QVector<RuntimePin> pins = build();
    return g_testPins ? *g_testPins : pins;
}

const RuntimePin *runtimePinFor(NpuVendor vendor, const QString &os, const QString &arch, const QString &distro)
{
    const RuntimePin *fallback = nullptr;
    for (const RuntimePin &p : allRuntimePins()) {
        if (p.vendor != vendor || p.os != os || p.arch != arch)
            continue;
        if (p.distro == distro)
            return &p;
        if (p.distro == QLatin1String("ubuntu22") || (p.distro.isEmpty() && !fallback))
            fallback = &p;   // the oldest glibc: what a distribution without its own build uses (or the one build for every distribution)
    }
    return os == QLatin1String("linux") ? fallback : nullptr;
}

const RuntimePin *currentRuntimePin(NpuVendor vendor)
{
#if defined(Q_OS_WIN)
    const QString os = QStringLiteral("windows");
    const QString distro;
#elif defined(Q_OS_LINUX)
    const QString os = QStringLiteral("linux");
    QFile f(QStringLiteral("/etc/os-release"));
    const QString distro = f.open(QIODevice::ReadOnly) ? distroFromOsRelease(QString::fromUtf8(f.read(16384))) : QString();
#else
    Q_UNUSED(vendor);
    return nullptr;
#endif
    const QString cpu = QSysInfo::currentCpuArchitecture();
    const QString arch = cpu == QLatin1String("x86_64") ? QStringLiteral("x86_64")
                         : cpu == QLatin1String("arm64") ? QStringLiteral("arm64") : cpu;
    return runtimePinFor(vendor, os, arch, distro);
}

QString distroFromOsRelease(const QString &text)
{
    QString id, version;
    for (const QString &line : text.split(QLatin1Char('\n'))) {
        const auto value = [&](const char *key) {
            const QString k = QLatin1String(key) + QLatin1Char('=');
            if (!line.startsWith(k))
                return QString();
            QString v = line.mid(k.size()).trimmed();
            if (v.size() >= 2 && v.startsWith(QLatin1Char('"')) && v.endsWith(QLatin1Char('"')))
                v = v.mid(1, v.size() - 2);
            return v;
        };
        if (line.startsWith(QLatin1String("ID=")))
            id = value("ID").toLower();
        else if (line.startsWith(QLatin1String("VERSION_ID=")))
            version = value("VERSION_ID");
    }
    const QString major = version.section(QLatin1Char('.'), 0, 0);
    if (id.isEmpty() || major.isEmpty())
        return {};
    if (id == QLatin1String("ubuntu"))
        return QStringLiteral("ubuntu") + major;
    if (id == QLatin1String("rhel") || id == QLatin1String("rocky") || id == QLatin1String("almalinux") || id == QLatin1String("centos"))
        return QStringLiteral("rhel") + major;
    return {};
}

const VcRedistPin *vcRedistPinFor(const QString &arch)
{
    // The versioned download links (the CDN path holds the file's own SHA-256); checked on 2026-12-18.
    static const QVector<VcRedistPin> pins = {
        {QStringLiteral("arm64"), QStringLiteral("VC_redist.arm64.exe"),
         QStringLiteral("https://download.visualstudio.microsoft.com/download/pr/d7450eb5-03e1-436d-9e7e-deb5fe4759b3/"
                        "5139E1440C3A20B92153A4DB561C069A0175AAF76C276C3E5B6F56099EDCF4B0/VC_redist.arm64.exe"),
         QStringLiteral("14.44.35211.0"), QStringLiteral("5139e1440c3a20b92153a4db561c069a0175aaf76c276c3e5b6f56099edcf4b0"), 11722336,
         QStringLiteral("Microsoft Corporation")},
        {QStringLiteral("x86_64"), QStringLiteral("VC_redist.x64.exe"),
         QStringLiteral("https://download.visualstudio.microsoft.com/download/pr/ced55bd0-7b56-4221-832d-ba87f2f40e8c/"
                        "CC0FF0EB1DC3F5188AE6300FAEF32BF5BEEBA4BDD6E8E445A9184072096B713B/VC_redist.x64.exe"),
         QStringLiteral("14.44.35211.0"), QStringLiteral("cc0ff0eb1dc3f5188ae6300faef32bf5beeba4bdd6e8e445a9184072096b713b"), 25635768,
         QStringLiteral("Microsoft Corporation")},
    };
    for (const VcRedistPin &p : pins)
        if (p.arch == arch)
            return &p;
    return nullptr;
}

QString syntheonBase(const QString &root)
{
    if (!root.isEmpty())
        return root + QStringLiteral("/Syntheon");
#if defined(Q_OS_WIN)
    // The per-machine folder, not the signed-in user's: the app is elevated.
    PWSTR path = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramData, KF_FLAG_DEFAULT, nullptr, &path)) && path) {
        const QString programData = QString::fromWCharArray(path);
        CoTaskMemFree(path);
        return QDir::fromNativeSeparators(programData) + QStringLiteral("/Syntheon");
    }
    return QDir::fromNativeSeparators(qEnvironmentVariable("ProgramData", QStringLiteral("C:/ProgramData"))) + QStringLiteral("/Syntheon");
#else
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + QStringLiteral("/Syntheon");
#endif
}

QString runtimesRoot(const QString &root)
{
    return syntheonBase(root) + QStringLiteral("/runtimes");
}

QString machineNpuCacheRoot(const QString &root)
{
    return syntheonBase(root) + QStringLiteral("/npu-cache");
}

QString installFolder(const RuntimePin &pin, const QString &root)
{
    return runtimesRoot(root) + QLatin1Char('/') + vendorId(pin.vendor) + QLatin1Char('/') + pin.folderName();
}

bool isStrictRuntimePath(const QString &path)
{
    // The pack rule, with '+' allowed after a letter: libstdc++.so.6 and libxrt++.so.2 are what the loader asks for by name.
    QString plain = path;
    for (int i = 1; i < plain.size(); ++i)
        if (plain.at(i) == QLatin1Char('+') && plain.at(i - 1).isLetter())
            plain[i] = QLatin1Char('x');
        else if (plain.at(i) == QLatin1Char('+') && plain.at(i - 1) == QLatin1Char('+'))
            plain[i] = QLatin1Char('x');
    return isStrictPackPath(plain);
}

} // namespace sb::npu
