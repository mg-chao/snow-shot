// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "translation_test_support.h"
#include "snow_shot/presentation/screenshotrecognitionsessioncontroller.h"
#include <QApplication>
#include <QMimeData>

namespace translation_tests {
inline QImage prepareClipboardImage(ScreenshotRecognitionSessionController& session) {
    const auto publication =
        ScreenshotClipboardService::reservePublication(QApplication::clipboard());
    QImage image;
    require(session.prepareClipboardCopy(ScreenshotRecognitionCopy::Result, nullptr, publication,
                                         [&](auto mime, const QString& error) {
                                             require(error.isEmpty() && mime && mime->hasImage() &&
                                                         !mime->hasText(),
                                                     "the translation prepares only an image");
                                             image = qvariant_cast<QImage>(mime->imageData());
                                         }),
            "accept translation image copy");
    waitUntil([&] { return !image.isNull(); }, "finish translation image copy");
    return image;
}
} // namespace translation_tests
