// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/app/editionfeatures.h"
#include "snow_shot/storage/settingsadapters.h"

namespace snow_shot::storage {

// The settings preview and the stored layout must offer exactly the same tools.
inline ScreenshotToolbarLayout defaultImageEditingToolbarLayout() {
    const QVector<QStringList> stripPositions{{QStringLiteral("crop-rows")},
                                              {QStringLiteral("crop-columns")},
                                              {QStringLiteral("expand-rows")},
                                              {QStringLiteral("expand-columns")}};
    ScreenshotToolbarLayout layout{
        {{QStringLiteral("convert-to-html"), QStringLiteral("convert-to-markdown"),
          QStringLiteral("latex-recognition"), QStringLiteral("barcode-recognition"),
          QStringLiteral("document-recognition"), QStringLiteral("table-recognition")},
         {QStringLiteral("pin-to-screen")},
         {QStringLiteral("text-recognition")},
         {QStringLiteral("text-translation")},
         {QStringLiteral("separator")},
         {QStringLiteral("upload-to-cloud"), QStringLiteral("airdrop"), QStringLiteral("print"),
          QStringLiteral("quick-save"), QStringLiteral("save-as-file")},
         {QStringLiteral("copy")}},
        {}};
    for (auto& position : layout.positions) {
        position.removeIf([](const QString& id) {
            return !app::editionActionToolAvailable(id) ||
                   (app::edition::isMini && id == QStringLiteral("text-recognition"));
        });
    }
    layout.positions.removeIf([](const QStringList& position) { return position.isEmpty(); });
    // Mini has no recognition stack, so its strip tools traditionally follow Copy.
    if (app::edition::isMini) {
        layout.hidden.append(QStringLiteral("text-recognition"));
        layout.positions.append(stripPositions);
    } else {
        layout.positions = stripPositions + layout.positions;
    }
    return layout;
}

inline QStringList imageEditingToolbarItemIds() {
    const auto layout = defaultImageEditingToolbarLayout();
    QStringList ids;
    for (const auto& position : layout.positions)
        ids.append(position);
    ids.append(layout.hidden);
    return ids;
}

} // namespace snow_shot::storage
