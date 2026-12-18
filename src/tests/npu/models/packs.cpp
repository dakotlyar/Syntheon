// SPDX-License-Identifier: GPL-3.0-or-later
#include "tests/npu/models/packs.h"

#include <QCryptographicHash>
#include <QFile>
#include <QHostAddress>
#include <QRegularExpression>

namespace sb::npu {

namespace {

// The pins. The Intel line is the 4c calibration pin, unchanged (article 4).
const PackPin kPins[] = {
    {NpuVendor::Intel, QStringLiteral("intel-2"),
     QStringLiteral("49c667e586648da8e80f161e9173c4494f27452eb607221834a951a50e8bf6dd"),
     QStringLiteral(":/syntheon/npu-packs/intel-2.json")},
};

const auto kDefaultBase = QStringLiteral("https://github.com/dakotlyar/syntheon-packs/releases/download");

} // namespace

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
    const auto refuse = [&](const QString &why) {
        if (error)
            *error = QStringLiteral("unsafe pack file path '%1': %2").arg(path, why);
        return QString();
    };
    if (path.isEmpty())
        return refuse(QStringLiteral("empty"));
    static const QRegularExpression allowed(QStringLiteral("\\A[A-Za-z0-9._/-]+\\z"));
    if (!allowed.match(path).hasMatch())
        return refuse(QStringLiteral("a character outside A-Z a-z 0-9 . _ - /"));
    if (path.contains(QStringLiteral("__")))
        return refuse(QStringLiteral("contains \"__\""));
    if (path.startsWith(QLatin1Char('/')))
        return refuse(QStringLiteral("absolute"));
    const QStringList parts = path.split(QLatin1Char('/'));
    for (const QString &p : parts)
        if (p.isEmpty() || p == QLatin1String(".") || p == QLatin1String(".."))
            return refuse(QStringLiteral("empty, '.' or '..' component"));
    return parts.join(QStringLiteral("__"));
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
    const QUrl u(trimmed, QUrl::StrictMode);
    bool ok = false;
    if (u.isValid()) {
        const QString scheme = u.scheme();
        if (scheme == QLatin1String("https"))
            ok = !u.host().isEmpty();
        else if (scheme == QLatin1String("file"))
            ok = true;
        else if (scheme == QLatin1String("http"))
            ok = u.host() == QLatin1String("localhost") || QHostAddress(u.host()).isLoopback();
    }
    if (!ok && error)
        *error = QStringLiteral("the pack address must be an https:// or file:// URL (got '%1')").arg(base);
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
