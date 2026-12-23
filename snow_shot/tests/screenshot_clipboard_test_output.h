// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/screenshotclipboardappearance.h"
#include "snow_shot/presentation/screenshotclipboardplacement.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QImage>
#include <QMimeData>
#include <QUrl>
#ifdef Q_OS_WIN
#include <QDeadlineTimer>
#include <QScopeGuard>
#include <QThread>
#pragma push_macro("CopyFile")
#include <qt_windows.h>
#include <shellapi.h>
#pragma pop_macro("CopyFile")
#endif

struct ScreenshotTestClipboardOutput {
    QImage image;
    QString filePath;
    bool operator==(const ScreenshotTestClipboardOutput&) const = default;
};

struct ScreenshotTestClipboardMetadata {
    std::optional<ScreenshotClipboardPlacement> placement;
    std::optional<ScreenshotClipboardAppearance> appearance;
};

// Image exports publish to the native Windows clipboard even with the offscreen QPA plugin.
inline ScreenshotTestClipboardOutput
readScreenshotClipboardOutput(ScreenshotTestClipboardMetadata* metadata = nullptr) {
    if (metadata)
        *metadata = {};
#ifdef Q_OS_WIN
    QDeadlineTimer deadline(2000);
    while (!OpenClipboard(nullptr)) {
        if (deadline.hasExpired())
            return {};
        QThread::msleep(1);
    }
    const auto close = qScopeGuard([] { CloseClipboard(); });
    const auto bytes = [](const wchar_t* format, SIZE_T limit) -> QByteArray {
        const auto handle =
            static_cast<HGLOBAL>(GetClipboardData(RegisterClipboardFormatW(format)));
        const auto size = handle ? GlobalSize(handle) : 0;
        if (!size || size > limit)
            return {};
        const auto* data = static_cast<const char*>(GlobalLock(handle));
        if (!data)
            return {};
        const auto unlock = qScopeGuard([handle] { GlobalUnlock(handle); });
        return QByteArray(data, static_cast<qsizetype>(size));
    };
    const auto png = bytes(L"PNG", QByteArray::maxSize());
    QString path;
    const auto drop = static_cast<HDROP>(GetClipboardData(CF_HDROP));
    if (drop && DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0) > 0) {
        const UINT length = DragQueryFileW(drop, 0, nullptr, 0);
        path.resize(length + 1);
        DragQueryFileW(drop, 0, reinterpret_cast<LPWSTR>(path.data()), length + 1);
        path.resize(length);
    }
    if (metadata) {
        metadata->placement = decodeScreenshotClipboardPlacement(
            bytes(L"SnowShotScreenshotPlacement", kScreenshotClipboardPlacementMaximumBytes));
        metadata->appearance = decodeScreenshotClipboardAppearance(
            bytes(L"SnowShotScreenshotAppearance", kScreenshotClipboardAppearanceMaximumBytes));
    }
    return {QImage::fromData(png, "PNG"), path};
#else
    const auto* mime = QGuiApplication::clipboard()->mimeData();
    if (!mime)
        return {};
    if (metadata) {
        metadata->placement = readScreenshotClipboardPlacement(mime);
        metadata->appearance = readScreenshotClipboardAppearance(mime);
    }
    const auto png = mime->data(QStringLiteral("image/png"));
    return {png.isEmpty() ? QGuiApplication::clipboard()->image() : QImage::fromData(png, "PNG"),
            mime->hasUrls() ? mime->urls().constFirst().toLocalFile() : QString{}};
#endif
}
