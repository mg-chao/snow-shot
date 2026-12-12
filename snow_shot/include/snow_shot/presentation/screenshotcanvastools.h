#pragma once

#include "snow_shot/presentation/screenshotcanvastoolmapping.h"
#include "snow_shot/presentation/screenshottoolpalette.h"
#include <array>
#include <functional>
#include <optional>

namespace snow_shot::presentation {
struct ScreenshotCanvasToolDescriptor {
    SnowCanvasTool canvasTool;
    ScreenshotActiveTool activeTool;
    ScreenshotToolPalette::Tool paletteTool;
    QLatin1StringView shortcut;
    void (ScreenshotToolPalette::*requested)();
};
#define SNOW_SHOT_CANVAS_TOOL(signal, appTool, canvasTool, shortcut, automation)                   \
    ScreenshotCanvasToolDescriptor{SnowCanvasTool::canvasTool, ScreenshotActiveTool::appTool,      \
                                   ScreenshotToolPalette::Tool::appTool,                           \
                                   QLatin1StringView(shortcut), &ScreenshotToolPalette::signal},
inline constexpr std::array screenshotCanvasTools{
#include "snow_shot/presentation/screenshotcanvastools.inc"
};
#undef SNOW_SHOT_CANVAS_TOOL

[[nodiscard]] inline std::optional<ScreenshotToolPalette::Tool>
paletteToolForCanvasTool(SnowCanvasTool tool) {
    for (const auto& descriptor : screenshotCanvasTools) {
        if (descriptor.canvasTool == tool)
            return descriptor.paletteTool;
    }
    return std::nullopt;
}

[[nodiscard]] inline ScreenshotToolPalette::Tool
paletteToolForActiveTool(ScreenshotActiveTool tool) {
    for (const auto& descriptor : screenshotCanvasTools) {
        if (descriptor.activeTool == tool)
            return descriptor.paletteTool;
    }
    switch (tool) {
    case ScreenshotActiveTool::Ocr:
        return ScreenshotToolPalette::Tool::Ocr;
    case ScreenshotActiveTool::TextTranslation:
        return ScreenshotToolPalette::Tool::TextTranslation;
    case ScreenshotActiveTool::Document:
        return ScreenshotToolPalette::Tool::Document;
    case ScreenshotActiveTool::Table:
        return ScreenshotToolPalette::Tool::Table;
    case ScreenshotActiveTool::Qr:
        return ScreenshotToolPalette::Tool::Qr;
    case ScreenshotActiveTool::Latex:
        return ScreenshotToolPalette::Tool::Latex;
    case ScreenshotActiveTool::Markdown:
        return ScreenshotToolPalette::Tool::Markdown;
    case ScreenshotActiveTool::Html:
        return ScreenshotToolPalette::Tool::Html;
    default:
        return ScreenshotToolPalette::Tool::Move;
    }
}

// Host callbacks retain recognition teardown, focus and capability policies.
inline void
bindScreenshotCanvasToolRequests(ScreenshotToolPalette& palette, QObject& owner,
                                 const std::function<void(SnowCanvasTool)>& activate,
                                 const std::function<bool(SnowCanvasTool)>& enabled = {}) {
    for (const auto& descriptor : screenshotCanvasTools) {
        if (enabled && !enabled(descriptor.canvasTool))
            continue;
        QObject::connect(&palette, descriptor.requested, &owner,
                         [activate, tool = descriptor.canvasTool]() { activate(tool); });
    }
}
} // namespace snow_shot::presentation
