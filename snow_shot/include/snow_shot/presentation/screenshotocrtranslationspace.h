// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/screenshotocrpresentation.h"

#include <QImage>
#include <QSet>
#include <functional>
#include <memory>

namespace snow_shot::presentation {

// Immutable, shared by overlays with the same source pixels, canvas and OCR grouping.
// The analysis retains geometry and luminance limits, never the source image.
[[nodiscard]] std::shared_ptr<const TranslationSpace>
analyzeTranslationSpace(const QImage& image, const QRectF& canvas,
                        const QVector<ScreenshotOcrLine>& lines,
                        const std::function<bool()>& cancelled = {});

[[nodiscard]] bool matchesTranslationSpace(const TranslationSpace& space, const QImage& image,
                                           const QRectF& canvas,
                                           const QVector<ScreenshotOcrLine>& lines);

// The worker and clipboard renderer both fit in the original canvas. A mapped view
// consumes the resulting relative rectangles without changing the source geometry.
struct TranslationLayoutInput {
    QImage image;
    QRectF canvas;
    QVector<ScreenshotOcrLine> lines;
    QSet<int> pending{};

    [[nodiscard]] std::shared_ptr<const TranslationSpace>
    resolveSpace(const std::shared_ptr<const TranslationSpace>& cached,
                 const std::function<bool()>& cancelled = {}) const;
};

// One fitter per stream. Reuse is private to the worker and keyed by the actual layout
// inputs. A fresh fitter produces the same result for exports and restored overlays.
class TranslationFitter final {
  public:
    explicit TranslationFitter(std::shared_ptr<const TranslationSpace> space);
    ~TranslationFitter();

    // One unit-space rectangle per line, empty for the original fit. An empty vector
    // means cancellation or invalid geometry. No UI or selection state is mutated.
    [[nodiscard]] QVector<QRectF> fit(const QVector<ScreenshotOcrLine>& lines, const QFont& font,
                                      const QColor& defaultInk, const QSet<int>& pending = {},
                                      const std::function<bool()>& cancelled = {});

  private:
    struct Cache;
    std::shared_ptr<const TranslationSpace> m_space;
    std::unique_ptr<Cache> m_cache;
};

} // namespace snow_shot::presentation
