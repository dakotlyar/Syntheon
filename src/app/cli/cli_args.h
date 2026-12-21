// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

namespace sb::cli {

// Exit codes (Phase 5 design §2). Stable: Benchy reads them.
enum ExitCode {
    kOk = 0,
    kError = 1,
    kBadArguments = 2,
    kNotAvailable = 3,
    kInterrupted = 4,
    kInUse = 5,
    kCannotWriteOutput = 6,
    kRoot = 7,
};

struct Args {
    bool cli = false;
    bool help = false, version = false, list = false;
    bool allTests = false;
    QStringList tests;     // ids as typed (lower case), in the order given, no duplicates
    QStringList subtests;  // "<test>.<sub>"
    QVector<QPair<QString, QString>> sets;  // "<test>.<option>" and the value
    bool json = false;
    QString output;
    bool raw = false, noHistory = false, npuFetch = false;
    bool acceptAmd = false, acceptQualcomm = false;
    bool quiet = false;

    // The tests to run: `tests` plus the test of every sub-test named; empty means "all" was asked.
    QStringList impliedTests() const;
};

struct ParseResult {
    Args args;
    QString error;  // non-empty: print it and exit 2
    bool ok() const { return error.isEmpty(); }
};

// Strict, and pure (no Qt application, no environment, no files). Anything it
// doesn't know, a switch given twice, or a value that is missing is an error:
// a mis-quoted path from a script must fail, never run something else.
// `args` is argv without the program name.
ParseResult parse(const QStringList &args);

// True if `args` has anything that asks for a command-line run (so a launch of the
// window never silently swallows it).
bool wantsCli(const QStringList &args);

QString helpText();
QString versionText();

} // namespace sb::cli
