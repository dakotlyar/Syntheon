// SPDX-License-Identifier: GPL-3.0-or-later
#include "sysinfo/hardware_text.h"

#include <QJsonArray>
#include <QRegularExpression>
#include <QStringList>

#include <cmath>

namespace sb {

namespace {

constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;

QString elide(QString s, int maxLength)
{
    if (maxLength < 2 || s.size() <= maxLength)
        return s;
    int n = maxLength - 1;
    if (s.at(n - 1).isHighSurrogate())
        --n;  // never cut a pair in half
    return s.left(n).trimmed() + QChar(0x2026);
}

// "32", "31.5": a whole number without ".0".
QString number(double v)
{
    const double rounded = std::round(v * 10.0) / 10.0;
    return rounded == std::floor(rounded) ? QString::number(qint64(rounded)) : QString::number(rounded, 'f', 1);
}

bool hasLowercase(const QString &s)
{
    for (const QChar c : s)
        if (c.isLower())
            return true;
    return false;
}

// "RYZEN AI MAX+ 392" -> "Ryzen AI Max+ 392": only for names with no lowercase letter at all.
QString fixShouting(const QString &s)
{
    if (hasLowercase(s))
        return s;
    QStringList out;
    for (const QString &w : s.split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
        bool digit = false;
        for (const QChar c : w)
            digit = digit || c.isDigit();
        if (digit || w.size() <= 2) {
            out << w;
            continue;
        }
        out << w.at(0) + w.mid(1).toLower();
    }
    return out.join(QLatin1Char(' '));
}

QString text(const QJsonObject &o, const char *key)
{
    return o.value(QLatin1String(key)).toString().trimmed();
}

double num(const QJsonObject &o, const char *key)
{
    const QJsonValue v = o.value(QLatin1String(key));
    return v.isDouble() ? v.toDouble() : 0.0;
}

QString cpuName(const QString &raw)
{
    QString s = tidyHardwareName(raw, 1000);
    // "CPU @ 3.00GHz", "12th Gen " prefixes stay out of a heading.
    static const QRegularExpression speed(QStringLiteral(R"(\s*(?:CPU\s*)?@\s*[\d.]+\s*[GM]Hz\s*$)"),
                                          QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression cores(QStringLiteral(R"(\s+\d+-Core\b(?:\s+Processor)?)"),
                                          QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression withGpu(QStringLiteral(R"(\s+w/\s.*$)"));
    static const QRegularExpression tail(QStringLiteral(R"(\s+(?:Processor|CPU)\s*$)"),
                                         QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression gen(QStringLiteral(R"(^\d+(?:st|nd|rd|th)\s+Gen\s+)"),
                                        QRegularExpression::CaseInsensitiveOption);
    s.remove(speed);
    s.remove(withGpu);
    s.remove(cores);
    s.remove(tail);
    s.remove(gen);
    s = fixShouting(s.trimmed());
    for (const QString &vendor : {QStringLiteral("Intel "), QStringLiteral("AMD ")}) {
        if (s.startsWith(vendor, Qt::CaseInsensitive) && s.size() > vendor.size())
            s = s.mid(vendor.size());
    }
    return s.trimmed();
}

const QJsonObject *firstWithName(const QJsonArray &arr, QJsonObject &holder)
{
    for (const QJsonValue &v : arr) {
        if (v.isObject() && !text(v.toObject(), "name").isEmpty()) {
            holder = v.toObject();
            return &holder;
        }
    }
    return nullptr;
}

QString ramText(const QJsonObject &mem, bool withType = true)
{
    double sum = 0;
    QString type;
    bool typeMixed = false;
    if (mem.value(QLatin1String("modules_known")).toBool()) {
        for (const QJsonValue &v : mem.value(QLatin1String("modules")).toArray()) {
            const QJsonObject m = v.toObject();
            const double size = num(m, "size_bytes");
            if (size <= 0)
                continue;
            sum += size;
            const QString t = text(m, "type");
            if (t.isEmpty())
                continue;
            if (type.isEmpty())
                type = t;
            else if (type != t)
                typeMixed = true;
        }
    }
    if (sum > 0) {
        QString out = number(sum / kGiB) + QStringLiteral(" GB");
        if (withType && !type.isEmpty() && !typeMixed)
            out += QLatin1Char(' ') + type;
        return out;
    }
    const double total = num(mem, "total_bytes");
    return total > 0 ? number(total / kGiB) + QStringLiteral(" GB") : QString();
}

QString storageText(const QJsonArray &volumes, const QString &pick)
{
    QJsonObject v;
    bool found = false;
    if (!pick.isEmpty()) {
        for (const QJsonValue &x : volumes) {
            if (x.isObject() && text(x.toObject(), "mount") == pick) {
                v = x.toObject();
                found = true;
                break;
            }
        }
    }
    if (!found) {
        for (const QJsonValue &x : volumes) {
            if (x.isObject() && !text(x.toObject(), "model").isEmpty()) {
                v = x.toObject();
                found = true;
                break;
            }
        }
    }
    if (!found)
        return {};
    const QString size = sizeText(num(v, "total_bytes"));
    const QString bus = text(v, "bus"), kind = text(v, "kind");
    QString what;
    if (bus.compare(QLatin1String("NVMe"), Qt::CaseInsensitive) == 0)
        what = QStringLiteral("NVMe");
    else if (!kind.isEmpty())
        what = kind;
    else if (!bus.isEmpty())
        what = bus;
    return QStringList({size, what}).join(QLatin1Char(' ')).trimmed();
}

QString gpuText(const QJsonArray &gpus, const QString &pick)
{
    if (!pick.isEmpty()) {
        for (const QJsonValue &v : gpus) {
            if (v.isObject() && text(v.toObject(), "name") == pick)
                return tidyHardwareName(pick);
        }
        // A pick this snapshot doesn't list (another PC's run, an older part): show what was picked.
        return tidyHardwareName(pick);
    }
    QJsonObject holder;
    if (firstWithName(gpus, holder))
        return tidyHardwareName(text(holder, "name"));
    return {};
}

} // namespace

QString tidyHardwareName(const QString &raw, int maxLength)
{
    QString s = raw;
    s.remove(QRegularExpression(QStringLiteral(R"(\((?:R|TM)\))"), QRegularExpression::CaseInsensitiveOption));
    s.replace(QRegularExpression(QStringLiteral(R"(\s+)")), QStringLiteral(" "));
    return elide(s.trimmed(), maxLength);
}

QString sizeText(double bytes)
{
    if (!(bytes > 0))
        return {};
    if (bytes >= 1e12)
        return number(bytes / 1e12) + QStringLiteral(" TB");
    return QString::number(qint64(std::llround(bytes / 1e9))) + QStringLiteral(" GB");
}

QString tidyFormFactor(const QString &smbios)
{
    const QString f = smbios.simplified();
    if (f.isEmpty())
        return {};
    if (f.compare(QLatin1String("Row Of Chips"), Qt::CaseInsensitive) == 0)
        return QStringLiteral("soldered");
    static const QStringList acronyms{QStringLiteral("DIMM"),  QStringLiteral("SODIMM"), QStringLiteral("SIMM"),  QStringLiteral("SIP"),
                                      QStringLiteral("DIP"),   QStringLiteral("ZIP"),    QStringLiteral("SOJ"),   QStringLiteral("TSOP"),
                                      QStringLiteral("RIMM"),  QStringLiteral("SORIMM"), QStringLiteral("FB-DIMM")};
    for (const QString &a : acronyms)
        if (f.compare(a, Qt::CaseInsensitive) == 0)
            return a;
    return f.toLower();
}

QString smallSizeText(qint64 bytes)
{
    if (bytes <= 0)
        return {};
    constexpr double kMiB = 1024.0 * 1024.0;
    if (double(bytes) < kGiB)
        return QStringLiteral("%1 MB").arg(qint64(std::llround(double(bytes) / kMiB)));
    return number(double(bytes) / kGiB) + QStringLiteral(" GB");
}

QString memorySizeText(const QJsonObject &d)
{
    return ramText(d.value(QLatin1String("memory")).toObject(), false);
}

QString machineTitle(const QJsonObject &d)
{
    return elide(cpuName(text(d.value(QLatin1String("cpu")).toObject(), "name")), 40);
}

QString machineSubtitle(const QJsonObject &d)
{
    QStringList parts;
    const QString gpu = gpuText(d.value(QLatin1String("gpus")).toArray(), {});
    if (!gpu.isEmpty())
        parts << gpu;
    // The same source and rule as the RAM card: the modules' sum, else the total.
    const QString ram = ramText(d.value(QLatin1String("memory")).toObject(), false);
    if (!ram.isEmpty())
        parts << ram;
    const QJsonObject os = d.value(QLatin1String("os")).toObject();
    const QString osName = text(os, "name");
    if (!osName.isEmpty())
        parts << osName;
    return parts.join(QStringLiteral(" · "));
}

QString hardwareText(const QString &testId, const QJsonObject &d, const QString &pick)
{
    if (testId == QLatin1String("cpu")) {
        const QJsonObject cpu = d.value(QLatin1String("cpu")).toObject();
        const int cores = int(num(cpu, "cores")), threads = int(num(cpu, "threads"));
        if (cores <= 0)
            return {};
        QString out = QStringLiteral("%1 %2").arg(cores).arg(cores == 1 ? QStringLiteral("core") : QStringLiteral("cores"));
        if (threads > 0)
            out += QStringLiteral(", %1 %2").arg(threads).arg(threads == 1 ? QStringLiteral("thread") : QStringLiteral("threads"));
        return out;
    }
    if (testId == QLatin1String("ram"))
        return ramText(d.value(QLatin1String("memory")).toObject());
    if (testId == QLatin1String("storage"))
        return storageText(d.value(QLatin1String("storage")).toArray(), pick);
    if (testId == QLatin1String("gpu"))
        return gpuText(d.value(QLatin1String("gpus")).toArray(), pick);
    if (testId == QLatin1String("npu")) {
        QJsonObject holder;
        if (firstWithName(d.value(QLatin1String("npus")).toArray(), holder))
            return tidyHardwareName(text(holder, "name"));
        return {};
    }
    if (testId == QLatin1String("ai"))
        return QStringLiteral("LLM, vision, speech");
    if (testId == QLatin1String("battery"))
        return QStringLiteral("Runs alone, on battery");
    return {};
}

} // namespace sb
