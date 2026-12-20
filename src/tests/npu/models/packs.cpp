// SPDX-License-Identifier: GPL-3.0-or-later
#include "tests/npu/models/packs.h"

#include <QCryptographicHash>
#include <QFile>
#include <QHostAddress>
#include <QRegularExpression>

namespace sb::npu {

namespace {

// The pins. The Intel line is the 4c calibration pin, unchanged (article 4).
const QString kPlaceholderPin = QString(64, QLatin1Char('0'));

const PackPin kPins[] = {
    {NpuVendor::Intel, QStringLiteral("intel-2"),
     QStringLiteral("49c667e586648da8e80f161e9173c4494f27452eb607221834a951a50e8bf6dd"),
     QStringLiteral(":/syntheon/npu-packs/intel-2.json")},
    // Qualcomm's pack, published as the immutable release qualcomm-1 in syntheon-packs. The pin is the SHA-256 of its manifest
    // (the embedded copy is byte-identical to the published one). A placeholder pin (all zeros) still fails closed in loadPack().
    {NpuVendor::Qualcomm, QStringLiteral("qualcomm-1"),
     QStringLiteral("13971567515454612eee678ae1444ffad8313382f6682037fb720efd2023e721"),
     QStringLiteral(":/syntheon/npu-packs/qualcomm-1.json")},
    // AMD's pack amd-1 (Phase 4e): built by tools/npu-pack/amd, its manifest embedded here. Not published yet: the pin is all zeros,
    // which loadPack() refuses, so nothing is fetched or run until the release exists and this line is set to its manifest's SHA-256
    // (ec9f55453a9e25ebb334c46231108b00085291db63dad513135aceebb231054a for the folder built on 2026-12-19) in a commit of its own.
    {NpuVendor::Amd, QStringLiteral("amd-1"), kPlaceholderPin, QStringLiteral(":/syntheon/npu-packs/amd-1.json")},
};

const auto kDefaultBase = QStringLiteral("https://github.com/dakotlyar/syntheon-packs/releases/download");

} // namespace

bool isPlaceholderPin(const PackPin &pin)
{
    return pin.manifestSha256 == kPlaceholderPin;
}

const PackPin *packFor(NpuVendor vendor)
{
    for (const PackPin &p : kPins)
        if (p.vendor == vendor)
            return &p;
    return nullptr;
}

QStringList currentPackTags()
{
    QStringList tags;
    for (const PackPin &p : kPins)
        tags << p.tag;
    return tags;
}

QByteArray embeddedManifest(const PackPin &pin)
{
    QFile f(pin.manifestResource);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return f.readAll();
}

std::optional<Pack> packFromBytes(const QString &tag, const QByteArray &manifestBytes, QString *error)
{
    const std::optional<Manifest> m = parse(manifestBytes, error);
    if (!m)
        return std::nullopt;
    return Pack{tag, *m};
}

std::optional<Pack> loadPack(const PackPin &pin, QString *error)
{
    if (isPlaceholderPin(pin)) {
        if (error)
            *error = QStringLiteral("the %1 pack isn't released yet (its pin isn't set)").arg(pin.tag);
        return std::nullopt;
    }
    const QByteArray bytes = embeddedManifest(pin);
    if (bytes.isEmpty()) {
        if (error)
            *error = QStringLiteral("the %1 pack manifest is missing from this build").arg(pin.tag);
        return std::nullopt;
    }
    const QString digest =
        QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
    if (digest != pin.manifestSha256) {
        if (error)
            *error = QStringLiteral("the %1 pack manifest doesn't match its pin").arg(pin.tag);
        return std::nullopt;
    }
    return packFromBytes(pin.tag, bytes, error);
}

QString assetName(const QString &path, QString *error)
{
    QString why;
    if (!isStrictPackPath(path, &why)) {
        if (error)
            *error = QStringLiteral("unsafe pack file path '%1': %2").arg(path, why);
        return {};
    }
    return QString(path).replace(QLatin1Char('/'), QStringLiteral("__"));
}

QString redactedUrl(const QUrl &url)
{
    return url.toDisplayString(QUrl::RemoveUserInfo | QUrl::RemoveQuery | QUrl::RemoveFragment);
}

QString redactUrls(const QString &text)
{
    static const QRegularExpression re(QStringLiteral("([A-Za-z][A-Za-z0-9+.-]*://)(?:[^/\\s@]*@)?([^\\s?#'\"]*)(?:[?#][^\\s'\"]*)?"));
    QString out = text;
    return out.replace(re, QStringLiteral("\\1\\2"));
}

QString defaultPackBase()
{
    return kDefaultBase;
}

bool validPackSource(const QString &base, QString *error)
{
    const QString trimmed = base.trimmed();
    if (trimmed.isEmpty())
        return true;
    const QUrl u(trimmed, QUrl::TolerantMode);   // a file:// path with spaces is taken as typed
    bool ok = false;
    if (u.isValid()) {
        const QString scheme = u.scheme();
        if (scheme == QLatin1String("https"))
            ok = !u.host().isEmpty();
        else if (scheme == QLatin1String("file"))
            ok = true;
#ifdef SYNTHEON_DEV_HOOKS
        // Developer builds and tests only: a local server on this PC. Released builds take https:// and file:// only.
        else if (scheme == QLatin1String("http"))
            ok = u.host() == QLatin1String("localhost") || QHostAddress(u.host()).isLoopback();
#endif
    }
    if (!ok && error)
        *error = QStringLiteral("the pack address must be an https:// or file:// URL (got '%1')").arg(redactUrls(base));
    return ok;
}

QUrl assetUrl(const QString &base, const QString &tag, const QString &path)
{
    const QString asset = assetName(path);
    if (asset.isEmpty())
        return {};
    QUrl url(base.trimmed().isEmpty() ? defaultPackBase() : base.trimmed());
    QString p = url.path(QUrl::FullyEncoded);
    if (!p.endsWith(QLatin1Char('/')))
        p += QLatin1Char('/');
    p += QString::fromLatin1(QUrl::toPercentEncoding(tag)) + QLatin1Char('/')
        + QString::fromLatin1(QUrl::toPercentEncoding(asset));
    url.setPath(p, QUrl::StrictMode);
    return url;
}

} // namespace sb::npu
