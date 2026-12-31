// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/screenshotrecognitionsessioncontroller.h"
#include "snow_shot/presentation/screenshottoolpalette.h"

// Hosts add their own text, progress and visibility actions. Resolve the palette
// at publication time because the host can replace or release its toolbar.
[[nodiscard]] inline ScreenshotRecognitionSessionActions
makeScreenshotRecognitionToolbarActions(auto toolbarPalette) {
    ScreenshotRecognitionSessionActions actions;
    actions.ownsTextFormattingPopup = [toolbarPalette](QWidget* widget) {
        const auto* palette = toolbarPalette();
        return palette && palette->ownsTextFormattingPopup(widget);
    };
    actions.setTableEditingState = [toolbarPalette](const ScreenshotRecognitionTableState& table) {
        if (auto* palette = toolbarPalette())
            palette->setTableEditingState(table);
    };
    actions.setLatexEditingState = [toolbarPalette](const ScreenshotRecognitionLatexState& latex) {
        if (auto* palette = toolbarPalette())
            palette->setLatexEditingState(latex);
    };
    actions.setTextTargetLanguage = [toolbarPalette](const QString& language) {
        if (auto* palette = toolbarPalette())
            palette->setTextTargetLanguage(language);
    };
    actions.setTextTranslationServices = [toolbarPalette](const QVector<SnowShotChatModel>& models,
                                                          const QString& selection, bool loading) {
        if (auto* palette = toolbarPalette())
            palette->setTextTranslationServices(models, selection, loading);
    };
    actions.setRecognitionModelState =
        [toolbarPalette](int mode, const ScreenshotRecognitionModelState& state) {
            auto* palette = toolbarPalette();
            if (!palette)
                return;
            using Mode = ScreenshotRecognitionMode;
            using Tool = ScreenshotToolPalette::Tool;
            switch (static_cast<Mode>(mode)) {
            case Mode::Table:
                return palette->setRecognitionModelState(Tool::Table, state);
            case Mode::Latex:
                return palette->setRecognitionModelState(Tool::Latex, state);
            case Mode::Markdown:
                return palette->setRecognitionModelState(Tool::Markdown, state);
            case Mode::Html:
                return palette->setRecognitionModelState(Tool::Html, state);
            case Mode::Document:
                return palette->setRecognitionModelState(Tool::Document, state);
            case Mode::Text:
            case Mode::Qr:
                return;
            }
        };
    return actions;
}
