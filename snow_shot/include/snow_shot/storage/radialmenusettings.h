// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QJsonArray>
#include <QMetaType>
#include <QStringList>
#include <array>

namespace snow_shot::storage {
inline constexpr int radialMenuSectorsPerRing = 8;
inline constexpr int radialMenuCapacity = 2 * radialMenuSectorsPerRing;
using RadialMenuLayout = std::array<QString, radialMenuCapacity>;

[[nodiscard]] inline QString radialMenuLayoutKey() {
    return QStringLiteral("radial_menu/layout");
}

[[nodiscard]] inline QString radialMenuButtonSizeKey() {
    return QStringLiteral("radial_menu/button_size");
}

[[nodiscard]] inline QString radialMenuMainWindowId() {
    return QStringLiteral("tray.show-main-window");
}

[[nodiscard]] const QStringList& radialMenuToolIds();
[[nodiscard]] RadialMenuLayout defaultRadialMenuLayout();
[[nodiscard]] QJsonArray radialMenuLayoutToJson(const RadialMenuLayout& layout);
[[nodiscard]] RadialMenuLayout radialMenuLayoutFromJson(const QJsonArray& array);

class RadialMenuSettings final {
  public:
    [[nodiscard]] RadialMenuLayout layout() const;
    bool setLayout(const RadialMenuLayout& layout) const;
    [[nodiscard]] QString buttonSize() const;
    bool setButtonSize(const QString& size) const;
};
} // namespace snow_shot::storage

Q_DECLARE_METATYPE(snow_shot::storage::RadialMenuLayout)
