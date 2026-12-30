// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/platform/applicationpicker.h"
#include "snow_shot/platform/applicationpath.h"

#include <QCoreApplication>
#include <QFileDialog>
#include <QFileInfo>
#include <qt_windows.h>

#include <utility>

namespace snow_shot::platform {
void chooseApplicationPath(QWidget* parent, std::function<void(QString)> completion) {
    auto* dialog = new QFileDialog(
        parent, QCoreApplication::translate("SpecificAppsSettings", "Add app"), QString(),
        QCoreApplication::translate("SpecificAppsSettings", "Applications (*.exe)"));
    dialog->setFileMode(QFileDialog::ExistingFile);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    QObject::connect(dialog, &QDialog::finished, dialog,
                     [dialog, completion = std::move(completion)](int result) {
                         completion(result == QDialog::Accepted ? dialog->selectedFiles().value(0)
                                                                : QString());
                     });
    dialog->open();
}

bool isSelectableApplication(const QString& path) {
    const QString normalized = normalizedApplicationPath(path);
    if (normalized.isEmpty())
        return false;
    // A mapped network share can have a drive letter too.
    const wchar_t root[]{static_cast<wchar_t>(normalized.front().unicode()), L':', L'\\', L'\0'};
    return GetDriveTypeW(root) != DRIVE_REMOTE && QFileInfo(normalized).isFile();
}
} // namespace snow_shot::platform
