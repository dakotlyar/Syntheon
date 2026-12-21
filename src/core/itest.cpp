// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/itest.h"

#include <QDir>
#include <QStringList>
#include <QUuid>

namespace sb {

void SubTestHandle::begin()
{
    m_ctx.subTestBegin(m_id);
}

void SubTestHandle::end(Status status)
{
    m_ctx.subTestEnd(m_id, status);
}

QString RunContext::registerTargetScratchDir(const QString &parentDir)
{
    // The default (a test/mock context without a sink): the same hidden-name
    // shape, created with a fresh uuid and not registered anywhere.
    const QString path = QDir(parentDir).filePath(QStringLiteral(".syntheon-storage-")
                                                  + QUuid::createUuid().toString(QUuid::WithoutBraces));
    QDir().mkpath(path);
    return path;
}

OptionSchema effectiveOptionSchema(const ITest &test, const ProbeContext &ctx, const Availability &availability)
{
    OptionSchema schema = test.options(ctx, availability);

    OptionDef subTests;
    subTests.key = kSubTestsOptionKey;
    subTests.label = QStringLiteral("Sub-tests");
    subTests.kind = OptionKind::MultiSelect;
    subTests.minSelected = 1;
    QStringList defaults;
    for (const SubTestInfo &s : test.info().subTests) {
        if (!s.userSelectable)
            continue;
        OptionItem item{s.id, s.name};
        const auto reason = availability.subTestUnavailable.constFind(s.id);
        if (reason != availability.subTestUnavailable.cend()) {
            item.enabled = false;
            item.disabledReason = *reason;
        } else if (s.defaultOn) {
            defaults.append(s.id);
        }
        subTests.items.append(item);
    }
    if (subTests.items.isEmpty()) {
        // Sub-tests that can run alone, picked from the command line: a hidden option the window never draws.
        OptionDef alone;
        alone.key = kSubTestsOptionKey;
        alone.label = QStringLiteral("Sub-tests");
        alone.kind = OptionKind::MultiSelect;
        alone.hidden = true;
        alone.minSelected = 0;  // none = every sub-test
        for (const SubTestInfo &s : test.info().subTests) {
            if (!s.runAlone)
                continue;
            OptionItem item{s.id, s.name};
            const auto reason = availability.subTestUnavailable.constFind(s.id);
            if (reason != availability.subTestUnavailable.cend()) {
                item.enabled = false;
                item.disabledReason = *reason;
            }
            alone.items.append(item);
        }
        if (!alone.items.isEmpty())
            schema.options.append(alone);
        return schema;
    }

    subTests.defaultValue = defaults;
    schema.options.prepend(subTests);
    return schema;
}

} // namespace sb
