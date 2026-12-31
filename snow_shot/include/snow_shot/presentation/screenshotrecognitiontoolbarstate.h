// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QString>

// Each publication replaces one complete part of the current recognition presentation.
// An idle session has no work or results, regardless of which providers are available.
struct ScreenshotRecognitionProgress {
    bool ocr = false;
    bool table = false;
    bool qr = false;
    bool latex = false;
    bool markdown = false;
    bool html = false;
    bool document = false;
    bool documentAvailable = false;

    [[nodiscard]] bool operator==(const ScreenshotRecognitionProgress&) const = default;
};

struct ScreenshotRecognitionTextState {
    enum class Mode { Preview, Editing, Translation, OverlayTranslation };
    bool available = false;
    Mode mode = Mode::Preview;
    // A translation may continue while the source editor is active.
    bool streaming = false;
    bool canUndo = false;
    bool canRedo = false;
    bool canReset = false;
    bool canChangeModel = false;
    bool canTypeset = false;
    QString formatting;
    QString punctuation;

    [[nodiscard]] bool translating() const {
        return mode == Mode::Translation || mode == Mode::OverlayTranslation;
    }
    [[nodiscard]] bool editing() const {
        return mode == Mode::Editing || mode == Mode::Translation;
    }
    [[nodiscard]] bool operator==(const ScreenshotRecognitionTextState&) const = default;
};

struct ScreenshotRecognitionTableState {
    bool available = false;
    bool canUndo = false;
    bool canRedo = false;
    bool canMerge = false;
    bool canSplit = false;
    bool canReset = false;

    [[nodiscard]] bool operator==(const ScreenshotRecognitionTableState&) const = default;
};

struct ScreenshotRecognitionLatexState {
    bool available = false;
    bool canUndo = false;
    bool canRedo = false;

    [[nodiscard]] bool operator==(const ScreenshotRecognitionLatexState&) const = default;
};
