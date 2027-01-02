// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/imageeditingerror.h"
#include "snow_shot/presentation/imageeditingwindow.h"
#include "snow_shot/presentation/screenshotopenwith.h"
#include <QCoreApplication>

namespace snow_shot::presentation {

QString ImageEditingError::text() const {
    if (const auto* detail = std::get_if<QString>(&m_value))
        return *detail;
    switch (std::get<Code>(m_value)) {
    case LoadFailed:
        return ImageEditingWindow::tr("The image could not be loaded");
    case ImageTooLarge:
        return ImageEditingWindow::tr(
            "The image is too large or there is not enough memory to load it");
    case FinderAccessDenied:
        return ImageEditingWindow::tr(
            "Allow Snow Shot to access Finder in System Settings > Privacy & Security > "
            "Automation, then try again");
    case FileManagerTimeout:
        return ImageEditingWindow::tr(
            "The file manager took too long to return the selected files. Please try again");
    case FileManagerUnavailable:
        return ImageEditingWindow::tr("The file manager is unavailable. Open it and try again");
    case FileSelectionFailed:
        return ImageEditingWindow::tr("Could not read the selected image files. Please try again");
    case StripIntersectsFilter:
        return ImageEditingWindow::tr("Rasterize first or choose a strip that does not cross a "
                                      "brush mosaic or a rotated mosaic");
    case EditFailed:
        return ImageEditingWindow::tr("The image edit could not be applied");
    case ExportPreparationFailed:
        return ImageEditingWindow::tr("The editing content could not be prepared for export");
    case ExportStartFailed:
        return ImageEditingWindow::tr("Export could not be started");
    case PrintingUnavailable:
        return ImageEditingWindow::tr("Printing is unavailable");
    case OpenWithLaunchFailed:
        return ScreenshotOpenWith::launchFailureMessage();
    case AirDropPreparationFailed:
        return QCoreApplication::translate("ScreenshotAirDropService",
                                           "The image could not be prepared for AirDrop");
    case UploadNotConfigured:
        return ImageEditingWindow::tr("Configure cloud upload before uploading an image");
    case NoRecognitionResult:
        return ImageEditingWindow::tr("No recognition result is available to export");
    }
    Q_UNREACHABLE();
}

} // namespace snow_shot::presentation
