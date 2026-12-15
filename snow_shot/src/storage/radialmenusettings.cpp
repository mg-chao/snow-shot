// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/storage/radialmenusettings.h"

#include "snow_shot/presentation/globalactiontraits.h"
#include "snow_shot/storage/applicationstorage.h"

#include <QSet>
#include <algorithm>

namespace snow_shot::storage {
const QStringList& radialMenuToolIds() {
    static const QStringList ids = [] {
        QStringList result;
        for (const auto& traits : presentation::globalActionTraitsCatalog) {
            const char* id = presentation::auxiliaryGlobalToolId(
                traits.action, presentation::AuxiliaryToolSurface::WheelMenu);
            if (id)
                result.push_back(QString::fromLatin1(id));
        }
        result.push_back(radialMenuMainWindowId());
        return result;
    }();
    return ids;
}

RadialMenuLayout defaultRadialMenuLayout() {
    using Action = presentation::GlobalShortcutAction;
    constexpr std::array innerRing{
        Action::Screenshot,
        Action::ScreenshotDelay,
        Action::ScreenshotPinToScreen,
        Action::ScreenshotOcr,
        Action::ScreenshotCopy,
        Action::PinClipboardContent,
        Action::RestoreLastClosedWindows,
        Action::ScreenRecord,
    };
    static_assert(innerRing.size() == radialMenuSectorsPerRing);
    RadialMenuLayout layout;
    std::transform(innerRing.begin(), innerRing.end(), layout.begin(),
                   presentation::globalShortcutConfigurationKey);
    layout[radialMenuSectorsPerRing] = radialMenuMainWindowId();
    return layout;
}

QJsonArray radialMenuLayoutToJson(const RadialMenuLayout& layout) {
    QJsonArray result;
    for (const auto& id : layout)
        result.append(id.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(id));
    return result;
}

RadialMenuLayout radialMenuLayoutFromJson(const QJsonArray& array) {
    const auto& ids = radialMenuToolIds();
    static const QSet<QString> known(ids.cbegin(), ids.cend());
    QSet<QString> assigned;
    RadialMenuLayout result;
    for (qsizetype index = 0; index < std::min<qsizetype>(radialMenuCapacity, array.size());
         ++index) {
        const auto id = array.at(index).toString();
        if (known.contains(id) && !assigned.contains(id)) {
            assigned.insert(id);
            result[static_cast<std::size_t>(index)] = id;
        }
    }
    return result;
}

RadialMenuLayout RadialMenuSettings::layout() const {
    const auto value = ApplicationStorage::instance().configuration().value(radialMenuLayoutKey());
    return value.isArray() ? radialMenuLayoutFromJson(value.toArray()) : defaultRadialMenuLayout();
}

bool RadialMenuSettings::setLayout(const RadialMenuLayout& layout) const {
    return ApplicationStorage::instance().configuration().setValue(radialMenuLayoutKey(),
                                                                   radialMenuLayoutToJson(layout));
}

QString RadialMenuSettings::buttonSize() const {
    return ApplicationStorage::instance()
        .configuration()
        .value(radialMenuButtonSizeKey())
        .toString();
}

bool RadialMenuSettings::setButtonSize(const QString& size) const {
    return ApplicationStorage::instance().configuration().setValue(radialMenuButtonSizeKey(), size);
}
} // namespace snow_shot::storage
