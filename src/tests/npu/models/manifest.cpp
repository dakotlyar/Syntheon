// SPDX-License-Identifier: GPL-3.0-or-later
#include "tests/npu/models/manifest.h"

#include "tests/npu/ids.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QSet>

#include <cmath>

namespace sb::npu {

namespace {
constexpr int kSchema = 1;
constexpr int kSha256Len = 64;
constexpr double kMaxFileSize = 1.0e15;   // 1 PB: safely below 2^53 and qint64 max

bool isLowerHex(const QString &s)
{
    for (const QChar c : s) {
        const char ch = c.toLatin1();
        if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f')))
            return false;
    }
    return true;
}

// pack_version is a single, safe path component: no separators, not a dot path.
bool isSafeVersion(const QString &v)
{
    if (v.isEmpty())
        return false;
    return !v.contains(QLatin1Char('/')) && !v.contains(QLatin1Char('\\'))
           && v != QLatin1StringView("..") && v != QLatin1StringView(".");
}

} // namespace

bool isStrictPackPath(const QString &path, QString *why)
{
    const auto refuse = [&](const char *reason) {
        if (why)
            *why = QString::fromLatin1(reason);
        return false;
    };
    if (path.isEmpty())
        return refuse("empty");
    static const QRegularExpression allowed(QStringLiteral("\\A[A-Za-z0-9._/-]+\\z"));
    if (!allowed.match(path).hasMatch())
        return refuse("a character outside A-Z a-z 0-9 . _ - /");
    if (path.startsWith(QLatin1Char('/')))
        return refuse("absolute");
    if (path.contains(QStringLiteral("__")))
        return refuse("contains \"__\"");
    static const QRegularExpression device(QStringLiteral("\\A(con|prn|aux|nul|com[1-9]|lpt[1-9])\\z"),
                                           QRegularExpression::CaseInsensitiveOption);
    for (const QString &c : path.split(QLatin1Char('/'))) {
        if (c.isEmpty() || c == QLatin1String(".") || c == QLatin1String(".."))
            return refuse("empty, '.' or '..' component");
        if (c.startsWith(QLatin1Char('_')) || c.endsWith(QLatin1Char('_')))
            return refuse("'_' next to '/'");
        if (c.endsWith(QLatin1Char('.')))
            return refuse("trailing '.'");
        if (device.match(c.section(QLatin1Char('.'), 0, 0)).hasMatch())
            return refuse("a reserved device name");
    }
    return true;
}

std::optional<Manifest> parse(const QByteArray &json, QString *error)
{
    const auto fail = [&](const QString &msg) {
        if (error)
            *error = msg;
        return std::optional<Manifest>{};
    };

    QJsonParseError perr;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &perr);
    if (perr.error != QJsonParseError::NoError || !doc.isObject())
        return fail(QStringLiteral("the manifest isn't valid JSON (%1)").arg(perr.errorString()));
    const QJsonObject root = doc.object();

    const int schema = root.value(QStringLiteral("schema")).toInt();
    if (schema != kSchema)
        return fail(QStringLiteral("unsupported manifest schema %1 (expected %2)").arg(schema).arg(kSchema));

    const QString version = root.value(QStringLiteral("pack_version")).toString();
    if (!isSafeVersion(version))
        return fail(QStringLiteral("the manifest has a bad pack_version"));

    Manifest m;
    m.schema = schema;
    m.pack_version = version;

    QSet<QString> seenLower;
    const QJsonArray models = root.value(QStringLiteral("models")).toArray();
    for (const QJsonValue &mv : models) {
        const QJsonObject mo = mv.toObject();
        ManifestModel model;
        model.id = mo.value(QStringLiteral("id")).toString();
        model.vendor = mo.value(QStringLiteral("vendor")).toString();
        model.workload = mo.value(QStringLiteral("workload")).toString();
        model.precision = mo.value(QStringLiteral("precision")).toString();
        if (model.id.isEmpty())
            return fail(QStringLiteral("a model entry is missing its id"));
        if (!vendorFromId(QStringView{model.vendor}))
            return fail(QStringLiteral("model %1 has an unknown vendor '%2'").arg(model.id, model.vendor));
        if (!workloadFromId(QStringView{model.workload}))
            return fail(QStringLiteral("model %1 has an unknown workload '%2'").arg(model.id, model.workload));
        if (model.precision.isEmpty())
            return fail(QStringLiteral("model %1 is missing a precision").arg(model.id));

        const QJsonArray files = mo.value(QStringLiteral("files")).toArray();
        if (files.isEmpty())
            return fail(QStringLiteral("model %1 lists no files").arg(model.id));
        for (const QJsonValue &fv : files) {
            const QJsonObject fo = fv.toObject();
            ManifestFile file;
            file.path = fo.value(QStringLiteral("path")).toString();
            if (!isStrictPackPath(file.path))
                return fail(QStringLiteral("file of model %1 has an unsafe path '%2'").arg(model.id, file.path));
            // Two paths that differ only in case are one file on Windows and macOS.
            if (seenLower.contains(file.path.toLower()))
                return fail(QStringLiteral("file %1 collides with another path ignoring case").arg(file.path));
            seenLower.insert(file.path.toLower());

            const QJsonValue size = fo.value(QStringLiteral("size"));
            const double bytes = size.isDouble() ? size.toDouble() : -1.0;
            // Fail closed on 0, negative, non-integer, or absurdly large sizes.
            if (bytes <= 0.0 || bytes > kMaxFileSize || std::floor(bytes) != bytes)
                return fail(QStringLiteral("file %1 has a bad size").arg(file.path));
            file.size = qint64(bytes);

            file.sha256 = fo.value(QStringLiteral("sha256")).toString().toLower();
            if (file.sha256.size() != kSha256Len || !isLowerHex(file.sha256))
                return fail(QStringLiteral("file %1 has a sha256 that isn't 64 lower-case hex chars").arg(file.path));

            model.files.append(file);
        }
        // Optional: the model's zero-byte files, by name. Each is a plain relative path (the strict rule, one folder level) and none is
        // also a listed file.
        for (const QJsonValue &ev : mo.value(QStringLiteral("empty_files")).toArray()) {
            const QString name = ev.toString();
            if (!isStrictPackPath(name) || name.count(QLatin1Char('/')) > 1)
                return fail(QStringLiteral("model %1 has an unsafe empty file name '%2'").arg(model.id, name));
            if (model.emptyFiles.contains(name))
                return fail(QStringLiteral("model %1 lists the empty file %2 twice").arg(model.id, name));
            model.emptyFiles.append(name);
        }
        m.models.append(model);
    }

    if (m.models.isEmpty())
        return fail(QStringLiteral("the manifest lists no models"));
    return m;
}

QVector<ManifestModel> forVendor(const Manifest &manifest, const QString &vendor)
{
    QVector<ManifestModel> out;
    for (const ManifestModel &model : manifest.models)
        if (model.vendor.compare(vendor, Qt::CaseInsensitive) == 0)
            out.append(model);
    return out;
}

} // namespace sb::npu
