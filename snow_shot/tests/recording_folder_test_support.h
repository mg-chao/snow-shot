// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/platform/filemanager.h"

#include <QDesktopServices>
#include <QObject>
#include <QStringList>
#include <QUrl>

class RecordingFolderTestReceiver final : public QObject {
    Q_OBJECT
  public:
    RecordingFolderTestReceiver() {
        QDesktopServices::setUrlHandler(QStringLiteral("file"), this, "open");
    }
    ~RecordingFolderTestReceiver() override {
        QDesktopServices::unsetUrlHandler(QStringLiteral("file"));
    }

    // Exercise the real selection and containing-folder fallback without launching the OS shell.
    snow_shot::platform::FileManagerLauncher launcher() {
        return {[this](const QUrl& url) {
                    open(url);
                    return url.toLocalFile() != unavailableDirectory;
                },
                [](const QString&) { return true; },
                [this](const QString& path) {
                    files.append(path);
                    return unavailableDirectory.isEmpty();
                }};
    }

    QStringList files;
    QStringList directories;
    QString unavailableDirectory;

  public slots:
    void open(const QUrl& url) {
        directories.append(url.toLocalFile());
    }
};
