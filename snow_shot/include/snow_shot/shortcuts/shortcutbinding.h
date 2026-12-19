#ifndef SNOW_SHOT_SHORTCUTS_SHORTCUTBINDING_H
#define SNOW_SHOT_SHORTCUTS_SHORTCUTBINDING_H

#include <QKeyCombination>
#include <QKeySequence>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QMap>
#include <QMetaType>
#include <QString>
#include <QStringList>

#include <optional>
#include <utility>

class QKeyEvent;

namespace snow_shot::shortcuts {

// Local commands follow physical keyboard positions. Native hotkeys retain
// platform registration semantics. Neither policy governs text editing.
enum class ShortcutPolicy { Native, Application };

enum class ShortcutPlatform {
    MacOS,
    Windows,
};

struct ShortcutBinding {
    QString portableText;
    QMap<ShortcutPlatform, quint32> physicalKeys;

    ShortcutBinding() = default;
    ShortcutBinding(QString portableTextValue) : portableText(std::move(portableTextValue)) {}

    friend bool operator==(const ShortcutBinding&, const ShortcutBinding&) = default;
};

using ShortcutBindingList = QList<ShortcutBinding>;
using ShortcutBindingMap = QMap<QString, ShortcutBindingList>;

[[nodiscard]] QString canonicalPortableText(const QString& text,
                                            bool allowModifierOnlyShift = false,
                                            bool allowModifierOnlyAlt = false,
                                            ShortcutPolicy policy = ShortcutPolicy::Native);
[[nodiscard]] ShortcutBinding canonicalBinding(const ShortcutBinding& binding,
                                               bool allowModifierOnlyShift = false,
                                               bool allowModifierOnlyAlt = false,
                                               ShortcutPolicy policy = ShortcutPolicy::Native);
[[nodiscard]] ShortcutBinding
bindingFromPortableText(const QString& text, bool allowModifierOnlyShift = false,
                        bool allowModifierOnlyAlt = false,
                        ShortcutPolicy policy = ShortcutPolicy::Native);
[[nodiscard]] ShortcutBinding recordApplicationShortcut(const QKeyEvent& event,
                                                        bool allowModifierOnlyShift = false,
                                                        bool allowModifierOnlyAlt = false);
[[nodiscard]] ShortcutBinding recordNativeShortcut(const QKeyEvent& event);
[[nodiscard]] ShortcutBindingList
bindingsFromPortableText(const QStringList& shortcuts, bool allowModifierOnlyShift = false,
                         int maximumItems = -1, bool allowModifierOnlyAlt = false,
                         ShortcutPolicy policy = ShortcutPolicy::Native);
[[nodiscard]] QStringList portableTextList(const ShortcutBindingList& bindings);
[[nodiscard]] QJsonObject shortcutBindingToJson(const ShortcutBinding& binding);
[[nodiscard]] ShortcutBinding
shortcutBindingFromJson(const QJsonValue& value, bool allowModifierOnlyShift, bool* valid = nullptr,
                        bool* changed = nullptr, bool allowModifierOnlyAlt = false,
                        ShortcutPolicy policy = ShortcutPolicy::Native);
[[nodiscard]] QJsonArray shortcutBindingsToJson(const ShortcutBindingList& bindings);
[[nodiscard]] ShortcutBindingList
shortcutBindingsFromJson(const QJsonValue& value, bool allowModifierOnlyShift,
                         int maximumItems = -1, bool* valid = nullptr, bool* changed = nullptr,
                         bool allowModifierOnlyAlt = false,
                         ShortcutPolicy policy = ShortcutPolicy::Native);
[[nodiscard]] bool bindingsConflict(const ShortcutBinding& first, const ShortcutBinding& second,
                                    ShortcutPolicy policy);
[[nodiscard]] std::optional<quint32> macVirtualKeyForBinding(const ShortcutBinding& binding);

} // namespace snow_shot::shortcuts

Q_DECLARE_METATYPE(snow_shot::shortcuts::ShortcutBinding)
Q_DECLARE_METATYPE(snow_shot::shortcuts::ShortcutBindingList)

#endif // SNOW_SHOT_SHORTCUTS_SHORTCUTBINDING_H
