// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/run_meta.h"

#include "syntheon_version.h"

namespace sb {

RunMeta makeRunMeta(const SystemSnapshot &system, const QString &npuPackSource, const QString &npuCacheRoot)
{
    RunMeta meta;
    meta.appVersion = QStringLiteral(SYNTHEON_DISPLAY_VERSION);
    meta.appBuild = QStringLiteral(SYNTHEON_BUILD_ID);
    meta.system = system;
    meta.npuPackSource = npuPackSource;
    meta.npuCacheRoot = npuCacheRoot;
    return meta;
}

} // namespace sb
