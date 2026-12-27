// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/storage/imageeditingsettings.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/configurationstore.h"

#include <QJsonObject>

namespace snow_shot::storage {
namespace {
const QString kCropEffect = QStringLiteral("image_editing/crop_effect");
const QString kStyle = QStringLiteral("style");
const QString kSize = QStringLiteral("size");
const QString kGapColor = QStringLiteral("gap_color");
} // namespace

ImageCropEffect ImageEditingSettings::cropEffect() const {
    ImageCropEffect effect;
    auto& storage = ApplicationStorage::instance();
    if (!storage.isInitialized())
        return effect;
    const auto values = storage.configuration().value(kCropEffect).toObject();
    using Style = ImageCropEffect::Style;
    const auto style = static_cast<Style>(values.value(kStyle).toInt());
    switch (style) {
    case Style::None:
    case Style::Sawtooth:
    case Style::TornPaper:
    case Style::Wave:
        effect.style = style;
        break;
    }
    const int size = values.value(kSize).toInt();
    if (size >= ImageCropEffect::minimumSize && size <= ImageCropEffect::maximumSize)
        effect.size = size;
    const QColor color(values.value(kGapColor).toString());
    if (color.isValid())
        effect.gapColor = color;
    return effect;
}

bool ImageEditingSettings::updateCropEffect(const ImageCropEffect& previous,
                                            const ImageCropEffect& current) const {
    if (previous == current)
        return true;
    auto& storage = ApplicationStorage::instance();
    if (!storage.isInitialized())
        return false;
    auto& configuration = storage.configuration();
    auto values = configuration.value(kCropEffect).toObject();
    if (previous.style != current.style)
        values.insert(kStyle, static_cast<int>(current.style));
    if (previous.size != current.size)
        values.insert(kSize, current.size);
    if (previous.gapColor != current.gapColor)
        values.insert(kGapColor, current.gapColor.name(QColor::HexArgb));
    return configuration.setValue(kCropEffect, values);
}

} // namespace snow_shot::storage
