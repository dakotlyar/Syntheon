// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QJsonObject>
#include <QString>

namespace sb {

// The short hardware lines on the Test page (Phase UI design §8, items 1 to 5).
// They read a snapshot's JSON (SystemInfo::toJson(), or a stored run's
// SystemSnapshot::data), never this PC, so a stored run shows its own parts.
// Display only: nothing here is stored or changes a name in the data.

// "Intel(R) Core(TM) Ultra 7 268V" -> "Core Ultra 7 268V". Unknown shapes pass
// through trimmed; a name over `maxLength` characters ends in "…".
QString tidyHardwareName(const QString &raw, int maxLength = 40);

// The CPU's name for the page heading ("Ryzen 7 7800X3D"). Empty if unknown.
QString machineTitle(const QJsonObject &snapshotData);

// "Intel Arc 140V · 32 GB · Windows 11": the first GPU, the memory and the OS.
// Parts that aren't known are left out.
QString machineSubtitle(const QJsonObject &snapshotData);

// One test's line on its card: cpu "8 cores, 8 threads", ram "32 GB LPDDR5X",
// storage "1 TB NVMe", gpu "Intel Arc 140V", npu its name, ai and battery fixed
// words. `pick` is what the Options sheet picked: for storage the drive's mount
// (the Drive option's value), for gpu the GPU's name. Empty when not known.
QString hardwareText(const QString &testId, const QJsonObject &snapshotData, const QString &pick = {});

// The memory's size by the one rule the Test page uses: the modules' sum when they are known, else the total ("32 GB", "31.5 GB").
QString memorySizeText(const QJsonObject &snapshotData);

// An SMBIOS form factor for display: "SODIMM" and "DIMM" stay as they are, "Row Of Chips" (memory soldered to the board) is
// "soldered", anything else is lower case ("Chip" -> "chip"). Empty stays empty.
QString tidyFormFactor(const QString &smbios);

// A size under 1 GB in MB ("128 MB"), else in GB with one decimal when it isn't whole ("16 GB", "1.5 GB").
QString smallSizeText(qint64 bytes);

// "1 TB", "512 GB", "31.5 GB" (decimal units, as drives and memory are sold).
QString sizeText(double bytes);

} // namespace sb
