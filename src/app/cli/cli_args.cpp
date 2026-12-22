// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/cli/cli_args.h"

#include "syntheon_version.h"

#include <QRegularExpression>

namespace sb::cli {

namespace {

struct Spec {
    QLatin1StringView longName;
    QChar shortName;
    bool takesValue;   // exactly one value
    bool takesList;    // one or more values, until the next switch
    bool repeatable;
};

constexpr Spec kSpecs[] = {
    {QLatin1StringView("cli"), u'c', false, false, false},
    {QLatin1StringView("tests"), u't', false, true, false},
    {QLatin1StringView("subtests"), u's', false, true, true},
    {QLatin1StringView("set"), u'p', true, false, true},
    {QLatin1StringView("json"), u'j', false, false, false},
    {QLatin1StringView("output"), u'o', true, false, false},
    {QLatin1StringView("raw"), u'r', false, false, false},
    {QLatin1StringView("no-history"), u'n', false, false, false},
    {QLatin1StringView("npu-fetch"), u'f', false, false, false},
    {QLatin1StringView("accept-amd-license"), u'A', false, false, false},
    {QLatin1StringView("accept-qualcomm-license"), u'Q', false, false, false},
    {QLatin1StringView("quiet"), u'q', false, false, false},
    {QLatin1StringView("list"), u'l', false, false, false},
    {QLatin1StringView("help"), u'h', false, false, false},
    {QLatin1StringView("version"), u'V', false, false, false},
};

const Spec *byLong(const QString &name)
{
    for (const Spec &s : kSpecs)
        if (name == s.longName)
            return &s;
    return nullptr;
}

const Spec *byShort(QChar c)
{
    for (const Spec &s : kSpecs)
        if (c == s.shortName)
            return &s;
    return nullptr;
}

const QRegularExpression &idPattern()
{
    static const QRegularExpression re(QStringLiteral("^[a-z][a-z0-9_]*$"));
    return re;
}

} // namespace

QStringList Args::impliedTests() const
{
    QStringList out = tests;
    for (const QString &s : subtests) {
        const QString test = s.section(u'.', 0, 0);
        if (!out.contains(test))
            out << test;
    }
    return out;
}

bool wantsCli(const QStringList &args)
{
    for (const QString &a : args) {
        if (a == QLatin1StringView("--cli") || a == QLatin1StringView("--list") || a == QLatin1StringView("--help")
            || a == QLatin1StringView("--version"))
            return true;
        // A short cluster such as -cj or -l; "--" long names are covered above.
        if (a.size() >= 2 && a[0] == u'-' && a[1] != u'-' && (a.contains(u'c') || a.contains(u'l') || a.contains(u'h') || a.contains(u'V')))
            return true;
    }
    return false;
}

ParseResult parse(const QStringList &args)
{
    ParseResult r;
    Args &a = r.args;
    QStringList seen;  // long names given

    const auto fail = [&r](const QString &message) {
        r.error = message;
        return r;
    };

    QStringList pendingList;  // the values of -t/-s, as typed
    // Handles one switch; `value` is its single value (takesValue) or empty.
    const auto apply = [&](const Spec &s, const QString &value) -> QString {
        const QString name = s.longName;
        if (!s.repeatable && seen.contains(name))
            return QStringLiteral("--%1 was given twice.").arg(name);
        seen << name;
        if (name == QLatin1StringView("cli")) a.cli = true;
        else if (name == QLatin1StringView("json")) a.json = true;
        else if (name == QLatin1StringView("raw")) a.raw = true;
        else if (name == QLatin1StringView("no-history")) a.noHistory = true;
        else if (name == QLatin1StringView("npu-fetch")) a.npuFetch = true;
        else if (name == QLatin1StringView("accept-amd-license")) a.acceptAmd = true;
        else if (name == QLatin1StringView("accept-qualcomm-license")) a.acceptQualcomm = true;
        else if (name == QLatin1StringView("quiet")) a.quiet = true;
        else if (name == QLatin1StringView("list")) a.list = true;
        else if (name == QLatin1StringView("help")) a.help = true;
        else if (name == QLatin1StringView("version")) a.version = true;
        else if (name == QLatin1StringView("output")) a.output = value;
        else if (name == QLatin1StringView("set")) {
            const int eq = value.indexOf(u'=');
            const QString key = value.left(eq);
            const QString v = value.mid(eq + 1);
            static const QRegularExpression keyRe(QStringLiteral("^[a-z][a-z0-9_]*\\.[a-z][a-z0-9_]*$"));
            if (eq < 1 || !keyRe.match(key).hasMatch())
                return QStringLiteral("--set wants <test>.<option>=<value>, not \"%1\".").arg(value);
            if (key.endsWith(QLatin1StringView(".subtests")))
                return QStringLiteral("Pick sub-tests with -s, not with --set.");
            for (const auto &p : std::as_const(a.sets))
                if (p.first == key)
                    return QStringLiteral("%1 was set twice.").arg(key);
            a.sets.append({key, v});
        }
        return {};
    };

    for (int i = 0; i < args.size(); ++i) {
        const QString &tok = args[i];
        if (tok.size() < 2 || tok[0] != u'-')
            return fail(QStringLiteral("Unexpected argument \"%1\". Tests go after -t.").arg(tok));

        // The switch(es) in this token.
        QList<const Spec *> specs;
        QString inlineValue;
        bool hasInline = false;
        if (tok.startsWith(QLatin1StringView("--"))) {
            QString name = tok.mid(2);
            const int eq = name.indexOf(u'=');
            if (eq >= 0) {
                inlineValue = name.mid(eq + 1);
                hasInline = true;
                name = name.left(eq);
            }
            const Spec *s = byLong(name);
            if (!s)
                return fail(QStringLiteral("Unknown switch \"%1\".").arg(tok));
            specs << s;
        } else {
            for (int k = 1; k < tok.size(); ++k) {
                const Spec *s = byShort(tok[k]);
                if (!s)
                    return fail(QStringLiteral("Unknown switch \"-%1\".").arg(tok[k]));
                if ((s->takesValue || s->takesList) && k != tok.size() - 1)
                    return fail(QStringLiteral("-%1 takes a value and must be last in \"%2\".").arg(tok[k], tok));
                specs << s;
            }
        }

        for (const Spec *s : specs) {
            if (s->takesList) {
                QStringList values;
                if (hasInline)
                    values = inlineValue.split(u',', Qt::KeepEmptyParts);
                while (!hasInline && i + 1 < args.size() && !args[i + 1].startsWith(u'-')) {
                    ++i;
                    values << args[i].split(u',', Qt::KeepEmptyParts);
                }
                if (values.isEmpty())
                    return fail(QStringLiteral("--%1 needs at least one value.").arg(QString(s->longName)));
                const bool tests = s->longName == QLatin1StringView("tests");
                const QString dupe = apply(*s, {});
                if (!dupe.isEmpty())
                    return fail(dupe);
                for (QString v : std::as_const(values)) {
                    v = v.trimmed().toLower();
                    if (v.isEmpty())
                        return fail(QStringLiteral("An empty name in --%1.").arg(QString(s->longName)));
                    if (tests) {
                        if (v == QLatin1StringView("all")) {
                            a.allTests = true;
                            continue;
                        }
                        if (!idPattern().match(v).hasMatch())
                            return fail(QStringLiteral("\"%1\" isn't a test name.").arg(v));
                        if (a.tests.contains(v))
                            return fail(QStringLiteral("%1 is named twice.").arg(v));
                        a.tests << v;
                    } else {
                        static const QRegularExpression sub(QStringLiteral("^[a-z][a-z0-9_]*\\.[a-z][a-z0-9_]*$"));
                        if (!sub.match(v).hasMatch())
                            return fail(QStringLiteral("--subtests wants <test>.<sub-test>, not \"%1\".").arg(v));
                        if (a.subtests.contains(v))
                            return fail(QStringLiteral("%1 is named twice.").arg(v));
                        a.subtests << v;
                    }
                }
            } else if (s->takesValue) {
                QString value;
                if (hasInline) {
                    value = inlineValue;
                } else {
                    if (i + 1 >= args.size() || args[i + 1].startsWith(u'-'))
                        return fail(QStringLiteral("--%1 needs a value.").arg(QString(s->longName)));
                    value = args[++i];
                }
                if (value.isEmpty())
                    return fail(QStringLiteral("--%1 needs a value.").arg(QString(s->longName)));
                const QString err = apply(*s, value);
                if (!err.isEmpty())
                    return fail(err);
            } else {
                if (hasInline)
                    return fail(QStringLiteral("--%1 takes no value.").arg(QString(s->longName)));
                const QString err = apply(*s, {});
                if (!err.isEmpty())
                    return fail(err);
            }
        }
    }

    // Combinations (design §2).
    if (a.help || a.version) {
        if (args.size() != 1)
            return fail(QStringLiteral("--help and --version can't be combined with other switches."));
        return r;
    }
    const bool runSwitch = !a.tests.isEmpty() || a.allTests || !a.subtests.isEmpty() || !a.sets.isEmpty() || a.json
                           || !a.output.isEmpty() || a.raw || a.noHistory || a.npuFetch || a.acceptAmd || a.acceptQualcomm;
    if (a.list) {
        if (runSwitch)
            return fail(QStringLiteral("--list can't be combined with switches that run tests."));
        return r;
    }
    if (!a.cli)
        return fail(QStringLiteral("Add -c (--cli) to run without the window."));
    if (!a.allTests && a.tests.isEmpty() && a.subtests.isEmpty())
        return fail(QStringLiteral("Say which tests to run: -t cpu ram storage gpu npu, or -t all."));
    if (a.allTests && !a.tests.isEmpty())
        return fail(QStringLiteral("\"all\" can't be combined with other test names."));
    if (a.raw && !a.json)
        return fail(QStringLiteral("--raw needs --json."));
    if (!a.output.isEmpty() && !a.json)
        return fail(QStringLiteral("--output needs --json."));
    if ((a.acceptAmd || a.acceptQualcomm) && !a.npuFetch)
        return fail(QStringLiteral("The licence switches (-A, -Q) only go with -f (--npu-fetch)."));
    return r;
}

QString versionText()
{
    return QStringLiteral("Syntheon %1 (%2), result schema 1.0\n")
        .arg(QStringLiteral(SYNTHEON_DISPLAY_VERSION), QStringLiteral(SYNTHEON_BUILD_ID));
}

QString helpText()
{
    return QStringLiteral(
        "Syntheon %1: run benchmarks without the window\n"
        "\n"
        "Usage: Syntheon -c -t <tests> [options]\n"
        "       Syntheon -l | -h | -V\n"
        "\n"
        "Tests: cpu ram storage gpu npu, or all. Runs are recorded in History.\n"
        "\n"
        "  -c, --cli                    Run without a window (needed for everything below)\n"
        "  -t, --tests <ids>            Tests to run: cpu ram storage gpu npu, or all\n"
        "  -s, --subtests <test.sub>    Run only these sub-tests, e.g. -s storage.rnd4k_q1t1\n"
        "                               (a test with some sub-tests run has no total score)\n"
        "  -p, --set <test.opt=value>   Set an option, e.g. -p storage.file_size=16g\n"
        "  -j, --json                   Write the results as JSON (to -o, or to the screen)\n"
        "  -o, --output <file>          The JSON file\n"
        "  -r, --raw                    Add every measured window's raw value to the JSON\n"
        "  -n, --no-history             Remove the run from History after clean completion\n"
        "                               and successful output (if requested)\n"
        "  -f, --npu-fetch              Install the NPU runtime and download the model pack\n"
        "                               if they're missing (needs a network connection)\n"
        "  -A, --accept-amd-license     Accept AMD's Ryzen AI runtime licence\n"
        "                               (https://ryzenai.docs.amd.com/en/latest/licenses.html)\n"
        "  -Q, --accept-qualcomm-license  Accept Qualcomm's AI runtime licence\n"
        "  -q, --quiet                  Hide benchmark progress and success messages\n"
        "                               (warnings, failures and NPU setup can still appear)\n"
        "  -l, --list                   Show the tests, sub-tests and options on this PC\n"
        "  -h, --help                   Show this help\n"
        "  -V, --version                Show the version and the result schema version\n"
        "\n"
        "Exit codes: 0 all ran · 1 error · 2 bad arguments · 3 some not available\n"
        "            4 interrupted · 5 Syntheon already running · 6 can't write output · 7 run as root\n"
        "\n"
        "Examples:\n"
        "  Syntheon -c -t cpu ram -j -o results.json\n"
        "  Syntheon -c -t storage -s storage.rnd4k_q1t1 -p storage.drive=/mnt/data -n\n"
        "  Syntheon -c -t npu -f -A -j -o npu.json\n"
        "\n"
        "Windows: run it from an administrator terminal as\n"
        "  start /wait Syntheon.exe -c -t cpu -j -o results.json\n")
        .arg(QStringLiteral(SYNTHEON_DISPLAY_VERSION));
}

} // namespace sb::cli
