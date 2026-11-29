// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/screenshottoolbarlayoutmodel.h"
#include "snow_shot/presentation/settings/settingscatalog.h"

namespace snow_shot::presentation::toolbar_layout {
[[nodiscard]] inline adqt::icons::IconRef icon(const EditorDescriptor& descriptor) {
    return descriptor.iconOverride.isValid() ? descriptor.iconOverride : icon(descriptor.icon);
}

[[nodiscard]] inline const QVector<EditorDescriptor>& floatingToolbarEditorDescriptors() {
    static const auto descriptors = [] {
        auto result = actionDescriptors();
        const auto ids = storage::floatingToolbarItemIds();
        result.removeIf([&ids](const EditorDescriptor& item) {
            return !ids.contains(QString::fromLatin1(item.id));
        });
        for (auto& item : result) {
            if (QLatin1String(item.id) == QLatin1String("record-screen")) {
                item.translationContext = "FloatingToolbar";
                item.label = QT_TRANSLATE_NOOP("FloatingToolbar", "Screen recording");
            }
        }
        result.prepend({"screenshot-delay", "FloatingToolbar",
                        QT_TRANSLATE_NOOP("FloatingToolbar", "Run after %1 seconds"),
                        Icon::ScreenshotDelay});
        result.prepend({"screenshot", "FloatingToolbar",
                        QT_TRANSLATE_NOOP("FloatingToolbar", "Screenshot"), Icon::Screenshot});
        result.append({"screenshot-history", "FloatingToolbar",
                       QT_TRANSLATE_NOOP("FloatingToolbar", "Screenshot history"),
                       Icon::ScreenshotHistory});
        result.append({"global-canvas", "FloatingToolbar",
                       QT_TRANSLATE_NOOP("FloatingToolbar", "Full-screen canvas"),
                       Icon::FullScreenCanvas});
        result.append({"stitch-selected-images", "FloatingToolbar",
                       QT_TRANSLATE_NOOP("FloatingToolbar", "Stitch selected images"),
                       Icon::ImageStitching});
        result.append({"split-selected-images", "FloatingToolbar",
                       QT_TRANSLATE_NOOP("FloatingToolbar", "Split selected images"),
                       Icon::ImageSplitting});
        result.append({"edit-selected-images", "FloatingToolbar",
                       QT_TRANSLATE_NOOP("FloatingToolbar", "Edit selected images"),
                       Icon::ImageEditing});
        for (const auto& traits : globalActionTraitsCatalog) {
            const char* id =
                auxiliaryGlobalToolId(traits.action, AuxiliaryToolSurface::FloatingToolbar);
            if (!id || traits.floatingToolbarId)
                continue;
            if (const auto* tool = settings::builtInShortcutTool(traits.action))
                result.append({id, tool->label.context, tool->label.source, Icon::Shape,
                               tool->iconFactory()});
        }
        return result;
    }();
    return descriptors;
}
} // namespace snow_shot::presentation::toolbar_layout
