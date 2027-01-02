// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/app/edition.h"
#include "snow_shot/update/startupupdate.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include <cstdlib>
#include <iostream>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}
} // namespace

int main(int argc, char** argv) {
    using snow_shot::app::edition::isMini;
    using snow_shot::update::updateTransactionPending;
    // Any invocation of the helper reports pending. A clean result therefore
    // proves the startup probe skipped process creation.
    if (argc == 4 && QByteArray(argv[1]) == "--transaction-state") {
        std::cout << "pending\n";
        return 0;
    }
    QCoreApplication application(argc, argv);
    const auto executable = QCoreApplication::applicationFilePath();
    QTemporaryDir directory;
    require(directory.isValid(), "isolate the startup transaction probe");
    const QString root = directory.filePath(QStringLiteral("installation"));
    const auto full = QStringLiteral(".snow-shot-update");
    const auto mini = QStringLiteral(".snow-shot-mini-update");
    const QString work = QDir(root).filePath(isMini ? mini : full);
    require(QDir().mkpath(root) && updateTransactionPending(executable, root) == false,
            "a missing work directory skips the transaction helper");
    QFile other(QDir(root).filePath((isMini ? full : mini) + QStringLiteral("/journal.json")));
    require(QDir().mkpath(QFileInfo(other).absolutePath()) && other.open(QIODevice::WriteOnly) &&
                QDir().mkpath(work) && updateTransactionPending(executable, root) == false,
            "the other edition's journal does not trigger recovery");
    QFile journal(QDir(work).filePath(QStringLiteral("journal.json")));
    require(journal.open(QIODevice::WriteOnly) &&
                updateTransactionPending(executable, root) == true,
            "even an empty journal must go through the updater");
    require(journal.remove() && QDir().rmdir(work), "retire the test transaction");
    QFile unexpected(work);
    require(unexpected.open(QIODevice::WriteOnly) &&
                updateTransactionPending(executable, root) == true,
            "an unexpected work directory entry defers to the helper");
    return 0;
}
