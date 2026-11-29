// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QFont>
#include <QFontMetricsF>
#include <QStaticText>
#include <QTextOption>
#include <QtMath>

namespace snow_shot::presentation::radial {
struct Caption {
    QFont font;
    QStaticText text;

    // The caller supplies the preferred pixel font and the space below the cancel icon.
    [[nodiscard]] static Caption fit(const QString& label, const QFont& preferred,
                                     const QSizeF& bounds) {
        Caption caption{preferred, QStaticText(label)};
        caption.text.setTextFormat(Qt::PlainText);
        QTextOption option(Qt::AlignHCenter);
        option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        caption.text.setTextOption(option);
        caption.text.setTextWidth(bounds.width());
        // Keep a short label on one line when a small size reduction is enough.
        const qreal lineWidth = QFontMetricsF(preferred).horizontalAdvance(label);
        if (lineWidth > bounds.width() && lineWidth <= bounds.width() * 1.2)
            caption.font.setPixelSize(
                qMax(1, qFloor(preferred.pixelSize() * bounds.width() / lineWidth)));
        for (;;) {
            caption.text.prepare({}, caption.font);
            const auto size = caption.text.size();
            const int pixels = caption.font.pixelSize();
            if ((size.width() <= bounds.width() && size.height() <= bounds.height()) || pixels <= 1)
                return caption;
            caption.font.setPixelSize(pixels - 1);
        }
    }
};
} // namespace snow_shot::presentation::radial
