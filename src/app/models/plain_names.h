// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QString>

namespace sb {

// A measurement's plain name for the screen, with its technical name kept next to it
// ("Sequential, 8 at once" with "Seq 1M Q8T1"). Display only: stored keys and labels
// never change, and a name that isn't known comes back as it is, with no technical
// part. Used on the running screen now; the test pages, Compare and the options
// sheet follow in later batches.
struct PlainName {
    QString plain;      // what to show first
    QString technical;  // the stored name, shown small beside it; empty when nothing was changed
};

PlainName plainMeasurementName(const QString &stored);

// The name a metric is shown under: its stored label; if that is empty or just the key ("int.rate"), the key in words
// ("Int rate") so no screen ever shows a raw key.
QString metricDisplayName(const QString &label, const QString &key);

} // namespace sb
