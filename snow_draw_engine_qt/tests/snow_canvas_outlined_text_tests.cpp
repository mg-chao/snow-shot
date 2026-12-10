#include "snow_canvas_outlined_text_fixture.h"

#include <iostream>
#include <cstdlib>

namespace {
using namespace snow_canvas_text_render;
using outlined_text_fixture::Fixture;

void require(bool ok, const char* message) {
    if (!ok) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

// Native raster and transparent-layer composition round fractional coverage independently.
void compare(const QImage& a, const QImage& b, const char* scenario) {
    int large = 0, ink = 0, maximum = 0;
    qint64 totalDifference = 0;
    for (int y = 0; y < a.height(); ++y) {
        const auto* l = reinterpret_cast<const QRgb*>(a.constScanLine(y));
        const auto* r = reinterpret_cast<const QRgb*>(b.constScanLine(y));
        for (int x = 0; x < a.width(); ++x) {
            if (l[x] || r[x])
                ++ink;
            const int d = std::max(
                {std::abs(qAlpha(l[x]) - qAlpha(r[x])), std::abs(qRed(l[x]) - qRed(r[x])),
                 std::abs(qGreen(l[x]) - qGreen(r[x])), std::abs(qBlue(l[x]) - qBlue(r[x]))});
            maximum = qMax(maximum, d);
            totalDifference += d;
            if (d > 4)
                ++large;
        }
    }
    // Qt quantizes antialiased stroke joins in device coordinates. Translating
    // a path into a tight tile can change coverage at a few individual edge pixels.
    const bool matches = ink > 100 && large * 100 <= ink && totalDifference * 2 <= 3 * ink;
    if (!matches)
        std::cerr << scenario << " comparison ink=" << ink << " different=" << large
                  << " max=" << maximum << " total=" << totalDifference << '\n';
    require(matches, "settled glyphs and outlines must match native Qt coverage");
}

void settledAndInteraction() {
    PaintCache cache;
    Fixture f;
    const auto first = f.frame(&cache);
    compare(first, f.frame(nullptr), "initial");
    const auto cold = cache.statistics();
    require(cold.outlineBuilds == 4 && cold.foregroundTiles == 4,
            "build the four visual lines once");
    require(first == f.frame(&cache), "repaint must be stable");
    f.item.stroke.a = 144;
    compare(f.frame(&cache, PaintQuality::Edit), f.frame(nullptr), "outline alpha");
    require(cache.statistics().outlineBuilds == cold.outlineBuilds &&
                !cache.statistics().distanceFields,
            "changing outline alpha reuses native geometry");
    f.item.stroke.a = 255;
    f.frame(&cache);
    const auto warm = cache.statistics();
    f.position += QPointF(11.25, 7.5);
    f.frame(&cache, PaintQuality::Transform);
    f.angle = 24;
    f.zoom = 1.25;
    f.frame(&cache, PaintQuality::Transform);
    require(cache.statistics().outlineBuilds == cold.outlineBuilds &&
                cache.statistics().foregroundTiles == cold.foregroundTiles &&
                cache.statistics().outlineTiles == warm.outlineTiles,
            "warm transforms must reuse the raster layers");
    f.item.font_size *= 1.125;
    f.item.width *= 1.125;
    f.frame(&cache, PaintQuality::Transform);
    require(cache.statistics().foregroundLines == cold.foregroundLines &&
                cache.statistics().outlineBuilds == cold.outlineBuilds,
            "a text scale handle reuses pixels while Qt measures the new font and wrap width");
    f.dpr = 1.5;
    // Finish any bounded refinement batches.
    for (int i = 0; i < 10; ++i) {
        cache.takeRefinementBounds();
        f.frame(&cache);
        if (!cache.hasPendingRefinement())
            break;
    }
    compare(f.frame(&cache), f.frame(nullptr), "scaled");
    const auto beforeWidth = cache.statistics();
    f.item.stroke_width = 8;
    const auto medium = f.frame(&cache, PaintQuality::Edit);
    f.item.stroke_width = 7;
    require(medium != f.frame(&cache, PaintQuality::Edit), "slider reflects the latest width");
    const auto width = cache.statistics();
    require(width.foregroundTiles == beforeWidth.foregroundTiles &&
                width.outlineBuilds == beforeWidth.outlineBuilds && width.distanceFields == 4,
            "width edits reuse sharp text and distance fields");
    f.item.stroke = {18, 108, 70, 255};
    f.frame(&cache, PaintQuality::Edit);
    require(cache.statistics().previewTiles == width.previewTiles &&
                cache.statistics().distanceFields == width.distanceFields,
            "recolor reuses coverage");
    f.lines[1] += QStringLiteral("追加");
    f.updateText();
    auto before = cache.statistics();
    f.frame(&cache, PaintQuality::Edit);
    require(cache.statistics().foregroundLines == before.foregroundLines + 1 &&
                cache.statistics().distanceFields == before.distanceFields + 1,
            "one edited line is rasterized");
    f.lines.prepend(QStringLiteral("Insert"));
    f.updateText();
    before = cache.statistics();
    f.frame(&cache, PaintQuality::Edit);
    require(cache.statistics().foregroundLines == before.foregroundLines + 1,
            "inserting a line keeps shifted visual lines");
    for (int i = 0; i < 12; ++i) {
        cache.takeRefinementBounds();
        f.frame(&cache);
        if (!cache.hasPendingRefinement())
            break;
    }
    compare(f.frame(&cache), f.frame(nullptr), "edited");
    f.item.stroke.a = 137;
    f.item.opacity = 0.65;
    compare(f.frame(&cache), f.frame(nullptr), "translucent");
    require(cache.statistics().retainedBytes > 0 &&
                cache.statistics().retainedBytes <= PaintCache::rasterBudget,
            "bounded retained storage");
    cache.prune(nullptr, 0);
    require(cache.statistics().retainedBytes == 0, "removed text releases its pixels");
}
void wrappingAndEviction() {
    Fixture f;
    f.item.font_size = 22;
    f.lines = {QStringLiteral("first"),
               QStringLiteral("a longer paragraph with words to wrap across several lines"),
               QStringLiteral("tail")};
    f.updateText();
    PaintCache cache;
    f.frame(&cache);
    auto before = cache.statistics();
    f.item.width = 210;
    f.frame(&cache, PaintQuality::Edit);
    PaintCache cold;
    f.frame(&cold);
    const auto changedLines = cache.statistics().foregroundLines - before.foregroundLines;
    if (changedLines + 2 > cold.statistics().foregroundLines)
        std::cerr << "reflowed " << changedLines << " of " << cold.statistics().foregroundLines
                  << " visual lines\n";
    require(changedLines > 0 && changedLines + 2 <= cold.statistics().foregroundLines,
            "wrapping one paragraph preserves the first and final lines");
    for (int i = 0; i < 12; ++i) {
        cache.takeRefinementBounds();
        f.frame(&cache);
        if (!cache.hasPendingRefinement())
            break;
    }
    compare(f.frame(&cache), f.frame(nullptr), "wrapped");

    f.dpr = 2;
    f.item.text_mirrored = true;
    f.angle = -13;
    f.item.text_italic = true;
    f.item.text_horizontal_align = SNOW_TEXT_HORIZONTAL_ALIGN_RIGHT;
    compare(f.frame(&cold), f.frame(nullptr), "reflected");
    // Exceed the raster budget with distinct live elements, then repaint the oldest.
    for (std::uint32_t id = 10; id < 45; ++id) {
        f.item.element_id.index = id;
        f.frame(&cache);
        require(cache.statistics().retainedBytes <= PaintCache::rasterBudget,
                "enforce the viewport pixel budget");
    }
    before = cache.statistics();
    f.item.element_id.index = 10;
    f.frame(&cache);
    require(cache.statistics().foregroundLines > before.foregroundLines,
            "old pixels are evicted under pressure");
    cache.prune(nullptr, 0);
    require(!cache.statistics().retainedBytes && !cache.statistics().layoutBytes,
            "deleting text releases its pixels, recordings and layout");
}

} // namespace
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    outlined_text_fixture::installFonts();
    settledAndInteraction();
    wrappingAndEviction();
    return 0;
}
