#include "snow_shot/presentation/components/icons/iconrenderutils.h"
#include "snow_shot/presentation/components/icons/snowshoticons.h"

#include "icon_renderer.h"
#include "antd_icons.h"

#include <QApplication>
#include <QColor>
#include <QImage>
#include <QLine>
#include <QPainter>
#include <QRegion>
#include <QSet>
#include <QStringList>
#include <QXmlStreamReader>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <stdexcept>

namespace {

QStringList renderWarnings;
QtMessageHandler previousMessageHandler = nullptr;

void captureRenderWarnings(QtMsgType type, const QMessageLogContext& context,
                           const QString& message) {
    if (type == QtWarningMsg || type == QtCriticalMsg)
        renderWarnings.append(message);
    if (previousMessageHandler != nullptr)
        previousMessageHandler(type, context, message);
}

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

QRect alphaBounds(const QImage& image) {
    QRect bounds;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            if (image.pixelColor(x, y).alpha() > 0) {
                bounds |= QRect(x, y, 1, 1);
            }
        }
    }
    return bounds;
}

bool containsOpaqueColor(const QImage& image, const QColor& expected) {
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const QColor actual = image.pixelColor(x, y);
            if (actual.alpha() == 255 && actual.rgb() == expected.rgb()) {
                return true;
            }
        }
    }
    return false;
}

bool containsOpaqueColorInRect(const QImage& image, const QColor& expected, const QRect& bounds) {
    const QRect clippedBounds = bounds.intersected(image.rect());
    for (int y = clippedBounds.top(); y <= clippedBounds.bottom(); ++y) {
        for (int x = clippedBounds.left(); x <= clippedBounds.right(); ++x) {
            const QColor actual = image.pixelColor(x, y);
            if (actual.alpha() == 255 && actual.rgb() == expected.rgb()) {
                return true;
            }
        }
    }
    return false;
}

int opaquePixelCount(const QImage& image, const QRect& bounds) {
    int count = 0;
    const QRect clippedBounds = bounds.intersected(image.rect());
    for (int y = clippedBounds.top(); y <= clippedBounds.bottom(); ++y) {
        for (int x = clippedBounds.left(); x <= clippedBounds.right(); ++x) {
            if (image.pixelColor(x, y).alpha() > 0) {
                ++count;
            }
        }
    }
    return count;
}

QPixmap render(const adqt::icons::IconRef& ref, const QSize& size, qreal dpr = 1.0) {
    adqt::icons::IconRenderRequest request;
    request.logicalSize = size;
    request.devicePixelRatio = dpr;
    return adqt::icons::renderIconPixmap(ref, request);
}

void everySnowShotEntryRenders() {
    namespace icons = snow_shot::presentation::icons::custom;
    adqt::icons::IconRenderer renderer;
    const auto registered = icons::registerWith(renderer);
    require(registered.ok(), "Snow Shot pack registration should succeed");
    const adqt::icons::IconPack* staticPack = icons::pack().staticPack();
    require(staticPack != nullptr && staticPack->entryCount == 247,
            "Snow Shot pack should contain all project-owned icon entries");
    require(adqt::icons::describeIcon(icons::outlined::FitToWindow()).key.name ==
                QStringLiteral("fit-to-window"),
            "fit to window should resolve to its project-owned icon");
    require(adqt::icons::describeIcon(icons::outlined::CreditsCoin()).key.name ==
                QStringLiteral("credits-coin"),
            "account credits should resolve to their project-owned coin icon");
    require(adqt::icons::describeIcon(icons::outlined::RecordingFollowMouse()).key.name ==
                QStringLiteral("recording-follow-mouse"),
            "follow mouse recording should resolve to its project-owned icon");
    require(adqt::icons::describeIcon(icons::outlined::PinWindowToScreen()).key.name ==
                QStringLiteral("pin-window-to-screen"),
            "live window pinning should resolve to its project-owned icon");
    require(adqt::icons::describeIcon(icons::outlined::PinToScreenManagement()).key.name ==
                QStringLiteral("pin-to-screen-management"),
            "pin management should resolve to its project-owned icon");
    require(adqt::icons::describeIcon(icons::outlined::BracketAnnotation()).key.name ==
                QStringLiteral("bracket-annotation"),
            "bracket annotation should resolve to its project-owned icon");
    require(adqt::icons::describeIcon(icons::outlined::ApplyCrop()).key.name ==
                QStringLiteral("apply-crop"),
            "applying a crop should resolve to its project-owned icon");
    require(adqt::icons::describeIcon(icons::outlined::CancelCrop()).key.name ==
                QStringLiteral("cancel-crop"),
            "canceling a crop should resolve to its project-owned icon");
    require(adqt::icons::describeIcon(icons::outlined::WindowUnderCursorAlwaysOnTop()).key.name ==
                QStringLiteral("window-under-cursor-always-on-top"),
            "window always-on-top should resolve to its project-owned icon");
    require(adqt::icons::describeIcon(icons::twotone::LiveWindowClosed()).key.name ==
                QStringLiteral("live-window-closed"),
            "closed live window status should resolve to its project-owned icon");
    require(adqt::icons::describeIcon(icons::twotone::LiveWindowMinimized()).key.name ==
                QStringLiteral("live-window-minimized"),
            "minimized live window status should resolve to its project-owned icon");
    require(adqt::icons::describeIcon(icons::twotone::LiveWindowUnavailable()).key.name ==
                QStringLiteral("live-window-unavailable"),
            "unavailable live window status should resolve to its project-owned icon");
    require(adqt::icons::describeIcon(icons::twotone::ScreenshotFeature()).key.name ==
                QStringLiteral("screenshot-feature"),
            "screenshot feature should retain its project-owned icon after new icons are added");
    require(adqt::icons::describeIcon(icons::outlined::TextType()).key.name ==
                QStringLiteral("text-type"),
            "recognition and translation switching should resolve to its project-owned icon");

    adqt::icons::IconRenderRequest request;
    request.logicalSize = QSize(32, 32);
    request.devicePixelRatio = 1.25;
    renderWarnings.clear();
    struct MessageCapture {
        MessageCapture() {
            previousMessageHandler = qInstallMessageHandler(captureRenderWarnings);
        }
        ~MessageCapture() {
            qInstallMessageHandler(previousMessageHandler);
        }
    } capture;
    for (std::size_t index = 0; index < staticPack->entryCount; ++index) {
        const auto ref = icons::pack().icon(index);
        require(ref.isValid(), "every Snow Shot pack entry should create a reference");
        const QPixmap pixmap = renderer.renderIconPixmap(ref, request);
        require(!pixmap.isNull() && pixmap.size() == QSize(40, 40) &&
                    qFuzzyCompare(pixmap.devicePixelRatio(), 1.25),
                "every Snow Shot pack entry should render at fractional DPR");
        require(!alphaBounds(pixmap.toImage()).isEmpty(),
                "every Snow Shot pack entry should have nonblank alpha bounds");
    }
    for (const auto& warning : renderWarnings)
        std::cerr << warning.toStdString() << '\n';
    require(renderWarnings.isEmpty(),
            "every Snow Shot icon must render without missing images or undefined references");
}

void outlinedGlyphsInheritControlStates() {
    using namespace adqt::icons;
    const auto* pack = snow_shot::presentation::icons::custom::pack().staticPack();
    IconRenderer renderer;
    const std::array modes{QIcon::Normal, QIcon::Active, QIcon::Selected, QIcon::Disabled};
    const std::array light{QColor("#262626"), QColor("#4096ff"), QColor("#1677ff"),
                           QColor(0, 0, 0, 64)};
    const std::array dark{QColor("#f0f0f0"), QColor("#3c89e8"), QColor("#1668dc"),
                          QColor(255, 255, 255, 64)};
    for (std::size_t index = 0; index < pack->entryCount; ++index) {
        const auto ref = pack->icon(index);
        if (ref.descriptor()->variant != "outlined") {
            continue;
        }
        require(ref.descriptor()->svg.find("viewBox=\"0 0 1024 1024\"") != std::string_view::npos,
                "outlined UI glyphs use the Ant Design grid");
        IconRenderRequest request;
        request.logicalSize = QSize(14, 14);
        const auto mask =
            renderer.renderIconPixmap(ref.withColors(IconColors::primary(Qt::white)), request)
                .toImage();
        int peakAlpha = 0;
        for (int y = 0; y < mask.height(); ++y)
            for (int x = 0; x < mask.width(); ++x)
                peakAlpha = std::max(peakAlpha, qAlpha(mask.pixel(x, y)));
        require(peakAlpha > 100, "a small default glyph must have visible foreground ink");
        for (const auto& colors : {light, dark}) {
            IconStatePalette palette;
            for (std::size_t i = 0; i < modes.size(); ++i) {
                request.mode = modes[i];
                request.state = modes[i] == QIcon::Selected ? QIcon::On : QIcon::Off;
                palette.set(request.mode, request.state, IconColors::primary(colors[i]));
                const auto image = renderer.renderIconPixmap(ref, request, palette)
                                       .toImage()
                                       .convertToFormat(QImage::Format_ARGB32_Premultiplied);
                for (int y = 0; y < image.height(); ++y) {
                    for (int x = 0; x < image.width(); ++x) {
                        const auto pixel = image.pixel(x, y);
                        const int alpha =
                            (qAlpha(mask.pixel(x, y)) * colors[i].alpha() + 127) / 255;
                        const auto expected = qPremultiply(
                            qRgba(colors[i].red(), colors[i].green(), colors[i].blue(), alpha));
                        require(qAbs(qAlpha(pixel) - alpha) <= 1 &&
                                    qAbs(qRed(pixel) - qRed(expected)) <= 2 &&
                                    qAbs(qGreen(pixel) - qGreen(expected)) <= 2 &&
                                    qAbs(qBlue(pixel) - qBlue(expected)) <= 2,
                                "each control state must tint the same small glyph silhouette");
                    }
                }
            }
        }
    }
}

void followMouseIconFollowsThemeAndToolbarMetrics() {
    namespace icons = snow_shot::presentation::icons::custom;
    const auto ref = icons::outlined::RecordingFollowMouse();
    require(adqt::icons::describeIcon(ref).key.name == QStringLiteral("recording-follow-mouse"),
            "follow mouse resolves to its dedicated tracking-frame icon");
    QImage preview(480, 200, QImage::Format_ARGB32_Premultiplied);
    preview.fill(Qt::white);
    QPainter painter(&preview);
    for (int row = 0; row < 2; ++row) {
        const QColor foreground = row == 0 ? QColor("#262626") : QColor("#f5f5f5");
        painter.fillRect(QRect(0, row * 100, 480, 100), row == 0 ? Qt::white : QColor("#141414"));
        int column = 0;
        for (const int size : {16, 20, 24, 32}) {
            for (const qreal dpr : {1.0, 1.25, 2.0}) {
                const auto image =
                    render(ref.withColors(adqt::icons::IconColors::primary(foreground)),
                           QSize(size, size), dpr)
                        .toImage();
                const auto bounds = alphaBounds(image);
                require(!bounds.isEmpty() && bounds.left() > 0 && bounds.top() > 0 &&
                            bounds.right() < image.width() - 1 &&
                            bounds.bottom() < image.height() - 1,
                        "follow mouse retains its clearance at toolbar sizes and fractional DPI");
                if (size >= 24)
                    require(containsOpaqueColor(image, foreground),
                            "follow mouse uses the supplied theme foreground");
            }
            const auto pixmap = render(ref.withColors(adqt::icons::IconColors::primary(foreground)),
                                       QSize(size, size));
            painter.drawPixmap(24 + column++ * 80, row * 100 + (100 - size) / 2, pixmap);
        }
        painter.drawPixmap(
            360, row * 100 + 10,
            render(ref.withColors(adqt::icons::IconColors::primary(foreground)), QSize(80, 80)));
    }
    painter.end();
    if (const auto path = qEnvironmentVariable("SNOW_FOLLOW_MOUSE_ICON_PREVIEW"); !path.isEmpty())
        require(preview.save(path), "save follow mouse icon inspection sheet");
}

void airDropIconFollowsAntDesign() {
    namespace icons = snow_shot::presentation::icons::custom;
    for (const QColor color : {QColor(35, 35, 35), QColor(240, 240, 240)}) {
        const auto icon = icons::outlined::AirDrop(adqt::icons::IconColors::primary(color));
        require(adqt::icons::describeIcon(icon).colorModel ==
                    adqt::icons::IconColorModel::Monochrome,
                "AirDrop uses the monochrome theme pipeline");
        for (int size : {16, 20, 24, 32}) {
            for (qreal dpr : {1.0, 1.25, 2.0}) {
                const auto image = render(icon, QSize(size, size), dpr).toImage();
                const auto bounds = alphaBounds(image);
                require(!bounds.isEmpty() && bounds.left() > 0 &&
                            bounds.right() < image.width() - 1 && bounds.top() > 0 &&
                            bounds.bottom() < image.height(),
                        "AirDrop stays legible and unclipped at toolbar sizes and fractional DPR");
                require(std::abs(bounds.center().x() - image.rect().center().x()) <= 1,
                        "AirDrop remains optically centered");
                if (size >= 24)
                    require(containsOpaqueColor(image, color),
                            "AirDrop follows the requested theme color");
            }
        }
    }
    const QString previewPath = qEnvironmentVariable("SNOW_AIRDROP_ICON_PREVIEW");
    if (!previewPath.isEmpty()) {
        QImage preview(560, 180, QImage::Format_ARGB32_Premultiplied);
        QPainter painter(&preview);
        for (int row = 0; row < 2; ++row) {
            painter.fillRect(0, row * 90, 560, 90, row ? QColor(30, 30, 30) : QColor(Qt::white));
            const QColor color = row ? QColor(240, 240, 240) : QColor(35, 35, 35);
            painter.setPen(color);
            int x = 20;
            for (int size : {16, 20, 24, 32}) {
                painter.drawText(x, row * 90 + 20, QString::number(size) + QStringLiteral(" px"));
                painter.drawPixmap(
                    x, row * 90 + 36,
                    render(icons::outlined::Save(adqt::icons::IconColors::primary(color)),
                           QSize(size, size)));
                painter.drawPixmap(x + 40, row * 90 + 36,
                                   render(adqt::icons::antd::outlined::Printer(
                                              adqt::icons::IconColors::primary(color)),
                                          QSize(size, size)));
                painter.drawPixmap(
                    x + 80, row * 90 + 36,
                    render(icons::outlined::AirDrop(adqt::icons::IconColors::primary(color)),
                           QSize(size, size)));
                x += 135;
            }
        }
        painter.end();
        require(preview.save(previewPath), "save AirDrop toolbar icon preview");
    }
}

void recaptureIconUsesThemeColor() {
    namespace icons = snow_shot::presentation::icons::custom;
    for (const QColor color : {QColor(0, 166, 90), QColor(240, 240, 240)}) {
        const auto ref = icons::outlined::RefreshCapture(adqt::icons::IconColors::primary(color));
        require(adqt::icons::describeIcon(ref).colorModel ==
                    adqt::icons::IconColorModel::Monochrome,
                "Recapture must use the shared monochrome theme-color pipeline");
        const QImage image = render(ref, QSize(32, 32), 1.5).toImage();
        require(!alphaBounds(image).isEmpty() && containsOpaqueColor(image, color),
                "Recapture must render using the supplied theme color");
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x) {
                const QColor pixel = image.pixelColor(x, y);
                // Fractional SVG transforms can round an opaque overlap by one color level.
                require(pixel.alpha() != 255 || (std::abs(pixel.red() - color.red()) <= 1 &&
                                                 std::abs(pixel.green() - color.green()) <= 1 &&
                                                 std::abs(pixel.blue() - color.blue()) <= 1),
                        "Recapture must not retain any fixed SVG colors");
            }
        }
    }
}

void magnifierDecorationIconsFollowThemeAndToolbarMetrics() {
    namespace icons = snow_shot::presentation::icons::custom;
    const QList<adqt::icons::IconRef> refs{
        icons::outlined::MagnifierConnectionNone(), icons::outlined::MagnifierGradient(),
        icons::outlined::MagnifierSharp(), icons::outlined::SourceRegionOutline()};
    for (const auto& ref : refs) {
        const auto metadata = adqt::icons::describeIcon(ref);
        const auto svg = ref.descriptor()->svg;
        require(metadata.colorModel == adqt::icons::IconColorModel::Monochrome &&
                    svg.find("viewBox=\"0 0 1024 1024\"") != std::string_view::npos,
                "magnifier decoration icons share the Ant Design canvas and theme-color model");
        if (metadata.key.name != QStringLiteral("magnifier-sharp")) {
            require(svg.find("stroke-width=\"72\"") != std::string_view::npos &&
                        svg.find("stroke-linecap=\"round\"") != std::string_view::npos &&
                        svg.find("stroke-linejoin=\"round\"") != std::string_view::npos,
                    "outlined magnifier decorations share the rounded Ant Design stroke");
        }
        for (const QColor color :
             {QColor("#262626"), QColor("#f0f0f0"), QColor("#1677ff"), QColor("#bfbfbf")}) {
            for (qreal dpr : {1.0, 1.25, 1.5, 2.0}) {
                const QImage image = snow_shot::presentation::icons::renderTintedIconPixmap(
                                         ref, QSize(16, 16), dpr, color)
                                         .toImage()
                                         .convertToFormat(QImage::Format_ARGB32_Premultiplied);
                require(!image.isNull() && image.width() == qRound(16 * dpr) &&
                            !alphaBounds(image).isEmpty(),
                        "magnifier icons remain readable at toolbar sizes and fractional DPI");
                for (int y = 0; y < image.height(); ++y)
                    for (int x = 0; x < image.width(); ++x) {
                        // Gradient-stop premultiplication and interpolation each
                        // round to eight bits. Compare stored channels within their
                        // two-level bound; unpremultiplication amplifies that error.
                        const QRgb pixel = image.pixel(x, y);
                        const double alpha = qAlpha(pixel) / 255.0;
                        const int tolerance =
                            metadata.key.name == QStringLiteral("magnifier-gradient") &&
                                    qAlpha(pixel) < 255
                                ? 2
                                : 1;
                        require(std::abs(qRed(pixel) - qRound(color.red() * alpha)) <= tolerance &&
                                    std::abs(qGreen(pixel) - qRound(color.green() * alpha)) <=
                                        tolerance &&
                                    std::abs(qBlue(pixel) - qRound(color.blue() * alpha)) <=
                                        tolerance,
                                "stroke and translucent bridge use the supplied theme tint");
                    }
                if (metadata.key.name == QStringLiteral("magnifier-gradient")) {
                    const int bridgeAlpha =
                        qAlpha(image.pixel(qFloor(image.width() * 352.0 / 1024.0),
                                           qFloor(image.height() * 480.0 / 1024.0)));
                    require(bridgeAlpha > 0 && bridgeAlpha < 128,
                            "the theme-tinted bridge remains translucent between both icon frames");
                }
            }
        }
    }
    const QImage sharp = render(icons::outlined::MagnifierSharp(), QSize(16, 16)).toImage();
    const QRegion steps = QRegion(1, 9, 4, 4) + QRect(5, 5, 4, 8) + QRect(9, 1, 4, 12);
    for (int y = 0; y < sharp.height(); ++y) {
        for (int x = 0; x < sharp.width(); ++x) {
            require(qAlpha(sharp.pixel(x, y)) == (steps.contains(QPoint(x, y)) ? 255 : 0),
                    "sharp magnification renders three pixel-aligned steps at toolbar size");
        }
    }
}

void projectIconColorsAndModelsArePreserved() {
    namespace icons = snow_shot::presentation::icons::custom;
    const QColor primary(0, 166, 90);
    const QColor brandPurple(0x92, 0x54, 0xde);
    const auto logoRef = icons::brand::SnowShotLogo(adqt::icons::IconColors::primary(primary));
    const auto logoMetadata = adqt::icons::describeIcon(logoRef);
    require(logoMetadata.key.pack == QStringLiteral("snow-shot") &&
                logoMetadata.key.variant == QStringLiteral("brand") &&
                logoMetadata.colorModel == adqt::icons::IconColorModel::Monochrome,
            "Snow Shot logo should be a project-owned hybrid monochrome reference");
    const QImage logo = render(logoRef, QSize(200, 34)).toImage();
    require(containsOpaqueColor(logo, brandPurple) && containsOpaqueColor(logo, primary),
            "Snow Shot logo should preserve its fixed purple mark and themed text slot");

    const auto opacityRef = icons::outlined::Opacity(adqt::icons::IconColors::primary(primary));
    const auto opacityMetadata = adqt::icons::describeIcon(opacityRef);
    const QImage opacity = render(opacityRef, QSize(32, 32)).toImage();
    require(opacityMetadata.key.pack == QStringLiteral("snow-shot") &&
                opacityMetadata.key.name == QStringLiteral("opacity") &&
                containsOpaqueColor(opacity, primary),
            "opacity should render from the Snow Shot pack with its primary slot");

    const auto mouseRef = icons::outlined::Mouse(adqt::icons::IconColors::primary(primary));
    const auto mouseMetadata = adqt::icons::describeIcon(mouseRef);
    require(mouseMetadata.key.pack == QStringLiteral("snow-shot") &&
                mouseMetadata.key.name == QStringLiteral("mouse") &&
                containsOpaqueColor(render(mouseRef, QSize(32, 32)).toImage(), primary),
            "mouse should expose a tintable project-owned icon factory");

    for (const QColor& foreground : {QColor("#262626"), QColor("#f5f5f5")}) {
        const auto ref =
            icons::outlined::TransparentLayer(adqt::icons::IconColors::primary(foreground));
        for (int dpr : {1, 2}) {
            const QImage image = render(ref, QSize(16, 16), dpr).toImage();
            require(image.size() == QSize(16, 16) * dpr &&
                        image.pixelColor(5 * dpr, 7 * dpr) == foreground &&
                        image.pixelColor(8 * dpr, 10 * dpr) == foreground &&
                        image.pixelColor(8 * dpr, 7 * dpr).alpha() == 0 &&
                        image.pixelColor(5 * dpr, 10 * dpr).alpha() == 0,
                    "the two themed checkerboard cells stay distinct at menu size");
        }
    }

    const auto screenshotRef = icons::twotone::ScreenshotFeature();
    for (const int size : {16, 32}) {
        const QRect upperRight(size / 2, 0, size / 2, size / 2);
        const int inset = size / 16;
        for (const QColor& ink : {primary, QColor("#f5f5f5")}) {
            const QImage screenshot = snow_shot::presentation::icons::renderTintedIconPixmap(
                                          screenshotRef, QSize(size, size), 1.0, ink)
                                          .toImage();
            require(screenshot.rect()
                        .adjusted(inset, inset, -inset, -inset)
                        .contains(alphaBounds(screenshot)),
                    "the redrawn screenshot frame should retain its inset at menu sizes");
            require(containsOpaqueColor(screenshot, ink) &&
                        containsOpaqueColorInRect(screenshot, brandPurple, upperRight) &&
                        !containsOpaqueColorInRect(screenshot, ink, upperRight),
                    "tinting the main screenshot frame should keep the upper-right corner "
                    "solid purple");
        }
    }

    const auto appRef = icons::app::ApplicationIcon();
    const auto appMetadata = adqt::icons::describeIcon(appRef);
    const QImage appIcon = render(appRef, QSize(64, 64)).toImage();
    QSet<QRgb> opaqueColors;
    for (int y = 0; y < appIcon.height(); ++y) {
        for (int x = 0; x < appIcon.width(); ++x) {
            const QColor color = appIcon.pixelColor(x, y);
            if (color.alpha() == 255) {
                opaqueColors.insert(color.rgb());
            }
        }
    }
    require(appMetadata.colorModel == adqt::icons::IconColorModel::FullColor &&
                opaqueColors.size() > 4,
            "Snow Shot application icon should preserve full-color source pixels");
}

void miniLogoPreservesTheWordmarkAndAddsRoundedVectorLettering() {
    namespace icons = snow_shot::presentation::icons::custom;
    const auto mini = icons::brand::SnowShotMiniLogo();
    const auto svg = mini.descriptor()->svg;
    require(svg.find("<text") == std::string_view::npos &&
                svg.find("<image") == std::string_view::npos,
            "Mini branding must scale without installed fonts or embedded raster images");
    for (const QColor color : {QColor(32, 34, 38), QColor(240, 240, 242)}) {
        const auto colors = adqt::icons::IconColors::primary(color);
        for (const qreal scale : {1.0, 2.0, 3.0}) {
            const QImage original =
                render(icons::brand::SnowShotLogo(colors), QSize(100, 17), scale).toImage();
            const QImage extended =
                render(icons::brand::SnowShotMiniLogo(colors), QSize(142, 17), scale).toImage();
            // The italic w ends at 51.64 and the S starts at 56.13 in the SVG view box.
            for (int x = qRound(52 * scale); x < qRound(56 * scale); ++x) {
                for (int y = 0; y < original.height(); ++y) {
                    require(qAlpha(original.pixel(x, y)) == 0,
                            "Snow and Shot must have a visible word space");
                }
            }
            require(extended.copy(original.rect()) == original,
                    "Mini must preserve the original Snow Shot artwork and its themed text");
        }
    }
    for (const qreal scale : {1.0, 1.25, 1.5, 1.75, 2.0, 3.0}) {
        const QImage image = render(mini, QSize(117, 14), scale).toImage();
        int letterCount = 0;
        bool previousColumnHasInk = false;
        for (int x = qRound(image.width() * 104.0 / 142.0); x < image.width(); ++x) {
            bool columnHasInk = false;
            for (int y = 0; y < image.height(); ++y) {
                columnHasInk |= image.pixelColor(x, y).alpha() >= 80;
            }
            if (columnHasInk && !previousColumnHasInk) {
                ++letterCount;
            }
            previousColumnHasInk = columnHasInk;
        }
        require(letterCount == 4,
                "all four Mini letters must remain separated at the small title bar size");
    }
}

void recognitionIconsComeFromAntDesign() {
    const auto* pack = snow_shot::presentation::icons::custom::pack().staticPack();
    require(pack->find("outlined", "ocr-translate") == nullptr &&
                pack->find("outlined", "scan-qrcode") == nullptr,
            "translation and QR recognition should have a single source in the Ant Design pack");
    const QColor tint(0, 166, 90);
    for (const auto& ref :
         {adqt::icons::antd::outlined::Translation(), adqt::icons::antd::outlined::Qrcode()}) {
        const QImage image =
            snow_shot::presentation::icons::renderTintedIconPixmap(ref, QSize(14, 14), 2.0, tint)
                .toImage();
        require(containsOpaqueColor(image, tint),
                "recognition glyphs should render with the control tint at marker size");
    }
}

void openInAnotherAppUsesAntDesignGrid() {
    namespace icons = snow_shot::presentation::icons::custom::outlined;
    const QSize size(24, 24);
    const QImage grid = render(adqt::icons::antd::outlined::Appstore(), size).toImage();
    const QImage open = render(icons::OpenInAnotherApp(), size).toImage();
    const QRect left(0, 0, 12, 24);
    const QRect bottomRight(12, 12, 12, 12);
    require(open.copy(left) == grid.copy(left) && open.copy(bottomRight) == grid.copy(bottomRight),
            "Open in another app keeps the three Ant Design app squares at toolbar size");
    require(qAlpha(open.pixel(16, 7)) > 128 && qAlpha(open.pixel(16, 4)) > 128 &&
                qAlpha(open.pixel(19, 7)) > 128 && qAlpha(open.pixel(13, 7)) == 0 &&
                qAlpha(open.pixel(16, 10)) == 0,
            "an outward arrow replaces the upper-right square");
}

void serialNumberIsBalancedInsideItsRing() {
    namespace icons = snow_shot::presentation::icons::custom::outlined;
    const QImage serial = render(icons::ToolSerialNumber(), QSize(16, 16)).toImage();
    require(qAlpha(serial.pixel(8, 1)) > 100 && qAlpha(serial.pixel(8, 3)) < 30 &&
                qAlpha(serial.pixel(8, 8)) > 100 && qAlpha(serial.pixel(6, 10)) > 60 &&
                qAlpha(serial.pixel(9, 10)) > 60 && qAlpha(serial.pixel(8, 12)) < 30,
            "the numeral stem and foot should stay separate from the ring at toolbar size");

    for (const int size : {14, 16, 20, 24, 32}) {
        const QImage image = render(icons::ToolSerialNumber(), QSize(size, size)).toImage();
        // Measure the digit in the open center. The circular rim would mask a misplaced numeral.
        const QRect digit = image.rect().adjusted(size / 3, size / 4, -size / 3, -size / 4);
        const QPointF center(size / 2.0, size / 2.0);
        QPointF moment;
        int ink = 0;
        for (int y = digit.top(); y <= digit.bottom(); ++y) {
            for (int x = digit.left(); x <= digit.right(); ++x) {
                const int alpha = qAlpha(image.pixel(x, y));
                moment += (QPointF(x + 0.5, y + 0.5) - center) * alpha;
                ink += alpha;
            }
        }
        require(ink > 0 && qAbs(moment.x()) <= ink * size / 80.0 &&
                    qAbs(moment.y()) <= ink * size / 80.0,
                "the numeral's visual weight should stay centered at menu and toolbar sizes");
    }
}

void watermarkPreservesItsOriginalStripeLayout() {
    namespace icons = snow_shot::presentation::icons::custom::outlined;
    const QImage pattern = render(icons::ToolWatermark(), QSize(256, 256)).toImage();
    // Centerline endpoints of the six strokes in the original artwork, on a 256 px grid.
    const std::array originalStripes{QLine(25, 61, 61, 25),     QLine(25, 144, 144, 25),
                                     QLine(25, 231, 108, 148),  QLine(148, 108, 231, 25),
                                     QLine(112, 231, 231, 112), QLine(195, 231, 231, 195)};
    constexpr qreal layoutScale = 7.0 / 8.0;
    const QPoint center(pattern.width() / 2, pattern.height() / 2);
    const QPoint along(2, -2);
    for (const QLine& stripe : originalStripes) {
        const QPoint start = center + (stripe.p1() - center) * layoutScale;
        const QPoint end = center + (stripe.p2() - center) * layoutScale;
        require(qAlpha(pattern.pixel(start + along)) > 200 &&
                    qAlpha(pattern.pixel(end - along)) > 200 &&
                    qAlpha(pattern.pixel(start - along)) < 30 &&
                    qAlpha(pattern.pixel(end + along)) < 30,
                "all six watermark strokes should scale together about the icon center");
    }

    const QImage toolbar = render(icons::ToolWatermark(), QSize(24, 24)).toImage();
    require(toolbar.rect().adjusted(3, 3, -3, -3).contains(alphaBounds(toolbar)),
            "the watermark should leave a three-pixel margin in the 24 px toolbar slot");

    const QImage watermark = render(icons::ToolWatermark(), QSize(14, 14)).toImage();
    require(qAlpha(watermark.pixel(3, 10)) > 120 && qAlpha(watermark.pixel(10, 3)) > 120 &&
                qAlpha(watermark.pixel(6, 7)) < 30 && qAlpha(watermark.pixel(7, 6)) < 30 &&
                qAlpha(watermark.pixel(3, 8)) < 30,
            "the middle watermark stripe should have a clear break and space beside it");
}

void recordingOptionsShareTheToolbarIconScale() {
    namespace icons = snow_shot::presentation::icons::custom::outlined;
    const auto alphaSum = [](const QImage& image) {
        int sum = 0;
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x) {
                sum += qAlpha(image.pixel(x, y));
            }
        }
        return sum;
    };
    const QSize slot(18, 18);
    for (const qreal dpr : {1.0, 2.0}) {
        const QImage gear = render(adqt::icons::antd::outlined::Setting(), slot, dpr).toImage();
        const QSize gearBounds = alphaBounds(gear).size();
        const int gearSpan = std::max(gearBounds.width(), gearBounds.height());
        const int gearInk = alphaSum(gear);
        for (const auto& icon :
             {icons::LaserPointer(), icons::RecordingClick(), icons::RecordingCursor(),
              icons::RecordingKeyboard(), icons::RecordingFollowMouse(), icons::RecordingCamera(),
              icons::RecordingPostProcessing(), icons::RecorderDelay(),
              icons::RecordingRenderSettings()}) {
            const QImage image = render(icon, slot, dpr).toImage();
            const QSize bounds = alphaBounds(image).size();
            const int span = std::max(bounds.width(), bounds.height());
            const int ink = alphaSum(image);
            // Open pointers naturally use less ink than the gear or a frame with internal details.
            require(span >= gearSpan - qRound(2.5 * dpr) && span <= gearSpan + qRound(dpr) &&
                        ink >= gearInk * 0.60 && ink <= gearInk * 1.10,
                    "recording glyphs should occupy a similar span and weight to Settings");
        }
    }
    const QImage click = render(icons::RecordingClick(), slot).toImage();
    require(qAlpha(click.pixel(9, 9)) < 35 && qAlpha(click.pixel(6, 6)) > 120,
            "the click pointer should retain its open center and visible tip at toolbar size");
}

void annotationCheckAndCrossAreDistinctInOneColor() {
    namespace icons = snow_shot::presentation::icons::custom::outlined;
    for (const int size : {14, 16, 24}) {
        const auto ink = adqt::icons::IconColors::primary(Qt::black);
        const QImage check = render(icons::ToolCheckMark(ink), QSize(size, size)).toImage();
        const QImage cross = render(icons::ToolCrossMark(ink), QSize(size, size)).toImage();
        const int third = size / 3;
        const QRect upperLeft(0, 0, third, third);
        const QRect lowerRight(size - third, size - third, third, third);
        const QRect leftArm(0, size / 2 - 1, third, 3);
        require(opaquePixelCount(check, leftArm) > 0 && opaquePixelCount(check, upperLeft) == 0 &&
                    opaquePixelCount(check, lowerRight) == 0,
                "the check mark should retain its short left arm and open corners");
        require(opaquePixelCount(cross, upperLeft) > 0 && opaquePixelCount(cross, lowerRight) > 0 &&
                    qAlpha(cross.pixel(size / 2, size / 2)) > 120,
                "the cross mark should retain both diagonals and a solid intersection");
    }
}

void flipIconsShowMirroredShapesWithoutDividers() {
    namespace icons = snow_shot::presentation::icons::custom;
    for (const QColor tint : {QColor(31, 31, 31), QColor(240, 240, 240), QColor(22, 119, 255)}) {
        const auto colors = adqt::icons::IconColors::primary(tint);
        const auto horizontalRef = icons::outlined::FlipHorizontal(colors);
        const auto verticalRef = icons::outlined::FlipVertical(colors);
        const auto horizontalMetadata = adqt::icons::describeIcon(horizontalRef);
        const auto verticalMetadata = adqt::icons::describeIcon(verticalRef);
        require(horizontalMetadata.key.pack == QStringLiteral("snow-shot") &&
                    horizontalMetadata.key.name == QStringLiteral("flip-horizontal") &&
                    verticalMetadata.key.pack == QStringLiteral("snow-shot") &&
                    verticalMetadata.key.name == QStringLiteral("flip-vertical"),
                "both flip operations should resolve to their dedicated project assets");
        for (const int size : {16, 20, 24, 32}) {
            for (const qreal dpr : {1.0, 1.25, 2.0}) {
                for (const auto& ref : {horizontalRef, verticalRef}) {
                    const QImage image = render(ref, QSize(size, size), dpr).toImage();
                    require(!alphaBounds(image).isEmpty() && containsOpaqueColor(image, tint),
                            "flip icons should remain visible and theme-aware at toolbar sizes");
                }
            }
        }
        const QImage horizontal = render(horizontalRef, QSize(64, 64)).toImage();
        const QImage vertical = render(verticalRef, QSize(64, 64)).toImage();
        require(opaquePixelCount(horizontal, QRect(29, 0, 6, 64)) == 0 &&
                    opaquePixelCount(vertical, QRect(0, 29, 64, 6)) == 0,
                "flip icons should leave the space between mirrored shapes free of dividers");
        require(horizontal.pixelColor(25, 32).alpha() > 0 &&
                    horizontal.pixelColor(38, 32).alpha() > 0 &&
                    horizontal.pixelColor(20, 40).alpha() == 0 &&
                    horizontal.pixelColor(43, 40).alpha() == 0 &&
                    vertical.pixelColor(31, 25).alpha() > 0 &&
                    vertical.pixelColor(31, 38).alpha() > 0 &&
                    vertical.pixelColor(23, 20).alpha() == 0 &&
                    vertical.pixelColor(23, 43).alpha() == 0,
                "both icons should retain two outlined mirrored panels in the correct orientation");
        require(horizontal.pixelColor(10, 14).alpha() == 0 &&
                    horizontal.pixelColor(53, 14).alpha() == 0 &&
                    horizontal.pixelColor(22, 12).alpha() > 0 &&
                    horizontal.pixelColor(41, 12).alpha() > 0 &&
                    vertical.pixelColor(49, 10).alpha() == 0 &&
                    vertical.pixelColor(49, 53).alpha() == 0 &&
                    vertical.pixelColor(51, 22).alpha() > 0 &&
                    vertical.pixelColor(51, 41).alpha() > 0,
                "the clipped outer corners should visibly reverse across the reflection direction");
    }
}

void conversionIconsUseTheSuppliedProjectAssets() {
    namespace icons = snow_shot::presentation::icons::custom::outlined;
    for (const QColor tint : {QColor(24, 24, 24), QColor(240, 240, 240)}) {
        const auto colors = adqt::icons::IconColors::primary(tint);
        for (const auto& ref : {icons::Markdown(colors), icons::Html(colors)}) {
            const auto metadata = adqt::icons::describeIcon(ref);
            require(metadata.key.pack == QStringLiteral("snow-shot") &&
                        (metadata.key.name == QStringLiteral("markdown") ||
                         metadata.key.name == QStringLiteral("html")),
                    "conversion icons resolve to the supplied project vector assets");
            for (const qreal dpr : {1.0, 1.5, 2.0}) {
                const QImage image = render(ref, QSize(20, 20), dpr).toImage();
                require(!alphaBounds(image).isEmpty() && containsOpaqueColor(image, tint),
                        "conversion icons remain nonblank and theme-aware at toolbar sizes and "
                        "fractional DPR");
            }
        }
    }
}

void fileLabelsShareTheOriginalFoldedPage() {
    namespace icons = snow_shot::presentation::icons::custom::outlined;
    const std::array formats{icons::Markdown(), icons::Html(), icons::DocumentRecognition()};
    for (const int side : {16, 32}) {
        const QRect fold(0, 0, side, side * 3 / 8);
        const QRect foot(0, side * 13 / 16, side, side * 3 / 16);
        const QRect ribbon(0, side * 7 / 16, side, side / 4);
        const QImage page = render(formats.front(), QSize(side, side)).toImage();
        QList<QImage> labels;
        for (const auto& format : formats) {
            const QImage image = render(format, QSize(side, side)).toImage();
            require(image.copy(fold) == page.copy(fold) && image.copy(foot) == page.copy(foot),
                    "the three format labels should share the original fold and page foot");
            require(qAlpha(image.pixel(side / 10, side * 9 / 16)) > 180 &&
                        qAlpha(image.pixel(side - 1 - side / 10, side * 9 / 16)) > 180,
                    "the format ribbon should extend past both edges of the sheet");
            const QImage label = image.copy(ribbon);
            for (const auto& other : labels) {
                int differences = 0;
                for (int y = 0; y < label.height(); ++y)
                    for (int x = 0; x < label.width(); ++x)
                        if (qAbs(qAlpha(label.pixel(x, y)) - qAlpha(other.pixel(x, y))) >= 64)
                            ++differences;
                require(differences >= 4, "file format lettering should differ at menu size");
            }
            labels.append(label);
        }
    }
}

void scrollingIconsUseTheRequestedOrientations() {
    namespace icons = snow_shot::presentation::icons::custom;
    const QColor tint(0, 166, 90);
    const auto colors = adqt::icons::IconColors::primary(tint);
    const auto horizontalRef = icons::outlined::ScrollingHorizontal(colors);
    const auto verticalRef = icons::outlined::ScrollingVertical(colors);
    const auto autoScrollRef = icons::outlined::AutoScroll(colors);
    require(adqt::icons::describeIcon(autoScrollRef).key.name == QStringLiteral("auto-scroll") &&
                containsOpaqueColor(render(autoScrollRef, QSize(32, 32)).toImage(), tint),
            "auto-scroll must render the supplied project asset with its requested color");
    const auto horizontalMetadata = adqt::icons::describeIcon(horizontalRef);
    const auto verticalMetadata = adqt::icons::describeIcon(verticalRef);
    const QImage horizontal = render(horizontalRef, QSize(64, 64)).toImage();
    const QImage vertical = render(verticalRef, QSize(64, 64)).toImage();
    const QRect horizontalBounds = alphaBounds(horizontal);
    const QRect verticalBounds = alphaBounds(vertical);

    require(horizontalMetadata.key.name == QStringLiteral("scrolling-horizontal") &&
                verticalMetadata.key.name == QStringLiteral("scrolling-vertical"),
            "scrolling mode icons should resolve to their project assets");
    require(std::abs(horizontalBounds.width() - verticalBounds.height()) <= 1 &&
                std::abs(horizontalBounds.height() - verticalBounds.width()) <= 1,
            "vertical scrolling should be the horizontal asset rotated by 90 degrees");
    require(containsOpaqueColor(horizontal, tint) && containsOpaqueColor(vertical, tint),
            "scrolling mode icons should inherit their requested primary color");
}

void circularArrowheadsFollowTheirArcs() {
    namespace icons = snow_shot::presentation::icons::custom::outlined;
    struct Arrowhead {
        adqt::icons::IconRef icon;
        QPoint tip;
        QPoint tangent;
    };
    const std::array<Arrowhead, 6> heads{{
        {icons::AutoScroll(), {864, 338}, {1, 1}},
        {icons::AutoScroll(), {160, 686}, {-1, -1}},
        {icons::RecordingReplay(), {160, 338}, {-1, 1}},
        {icons::RefreshCapture(), {686, 485}, {1, 1}},
        {icons::RefreshCapture(), {338, 607}, {-1, -1}},
        {icons::Restart(), {683, 199}, {-1, -1}},
    }};
    for (const auto& [icon, tip, tangent] : heads) {
        const QImage image = render(icon, QSize(256, 256)).toImage();
        const QPoint center = tip - 24 * tangent;
        const QPoint normal(-tangent.y(), tangent.x());
        for (const int side : {-1, 1}) {
            // Sample on both sides of the tangent, inside and just outside the arrowhead.
            const QPoint inside = center + side * 12 * normal;
            const QPoint outside = center + side * 40 * normal;
            require(qAlpha(image.pixel(inside.x() / 4, inside.y() / 4)) > 190 &&
                        qAlpha(image.pixel(outside.x() / 4, outside.y() / 4)) < 60,
                    "both sides of each circular arrowhead should taper towards its tangent");
        }
    }
    const QImage restart = render(icons::Restart(), QSize(16, 16)).toImage();
    require(qAlpha(restart.pixel(8, 3)) > 100 && qAlpha(restart.pixel(9, 3)) < 40 &&
                qAlpha(restart.pixel(11, 3)) > 100,
            "the restart arrow and power stem should remain separate at menu size");
}

void arrowheadIconsFaceTheirRespectiveEndpoints() {
    namespace icons = snow_shot::presentation::icons::custom;
    const auto* pack = icons::pack().staticPack();
    QList<QImage> smallMarkers;
    for (const char* name :
         {"standard", "bar", "dot", "circle", "circle-outline", "indented-triangle", "triangle",
          "triangle-outline", "diamond", "diamond-outline", "crowfoot-one", "crowfoot-many",
          "crowfoot-one-or-many", "none"}) {
        const std::string endName = std::string("arrowhead-") + name;
        const std::string startName = endName + "-start";
        const auto small = render(pack->icon("outlined", endName), QSize(14, 14)).toImage();
        for (const auto& previous : smallMarkers) {
            int distinctPixels = 0;
            for (int y = 0; y < small.height(); ++y) {
                for (int x = small.width() / 2; x < small.width(); ++x) {
                    if (qAbs(qAlpha(small.pixel(x, y)) - qAlpha(previous.pixel(x, y))) >= 48)
                        ++distinctPixels;
                }
            }
            require(distinctPixels >= 2, "each small arrowhead should retain a distinct marker");
        }
        smallMarkers.append(small);
        for (const qreal dpr : {1.0, 1.5, 2.0}) {
            const auto end = render(pack->icon("outlined", endName), QSize(40, 20), dpr).toImage();
            const auto start =
                render(pack->icon("outlined", startName), QSize(40, 20), dpr).toImage();
            require(!alphaBounds(start).isEmpty() && !alphaBounds(end).isEmpty(),
                    "both arrowhead endpoints should render");
            const QString previewDirectory = qEnvironmentVariable("SNOW_ARROWHEAD_PREVIEW_DIR");
            if (!previewDirectory.isEmpty() && std::string_view(name) == "indented-triangle" &&
                dpr == 2.0) {
                require(start.save(previewDirectory + QStringLiteral("/indented-start.png")) &&
                            end.save(previewDirectory + QStringLiteral("/indented-end.png")),
                        "save requested indented triangle icon previews");
            }
            qint64 difference = 0;
            for (int y = 0; y < end.height(); ++y) {
                for (int x = 0; x < end.width(); ++x) {
                    difference += std::abs(end.pixelColor(x, y).alpha() -
                                           start.pixelColor(end.width() - 1 - x, y).alpha());
                }
            }
            require(difference <= end.width() * end.height() * 2,
                    "start arrowhead should horizontally mirror its end arrowhead");
            // The marker glyph (head, bar, dot, ...) must sit at the boundary the option
            // names: the end variant on the right of the tail line, start on the left.
            const QRect leftHalf(0, 0, end.width() / 2, end.height());
            const QRect rightHalf(end.width() - end.width() / 2, 0, end.width() / 2, end.height());
            require(opaquePixelCount(end, rightHalf) > opaquePixelCount(end, leftHalf),
                    "end arrowhead should place its marker on the right of the tail");
            require(opaquePixelCount(start, leftHalf) > opaquePixelCount(start, rightHalf),
                    "start arrowhead should place its marker on the left of the tail");
        }
    }
}

void filledDiamondsWidenFromTheirShafts() {
    namespace icons = snow_shot::presentation::icons::custom::outlined;
    for (const bool start : {false, true}) {
        const auto ref = start ? icons::ArrowheadDiamondStart() : icons::ArrowheadDiamond();
        const QImage image = render(ref, QSize(256, 256)).toImage();
        int previousCoverage = 0;
        // Walk from the shaft towards the widest part of the diamond.
        for (int offset = image.width() / 8; offset < image.width() * 2 / 3; ++offset) {
            const int x = start ? image.width() - 1 - offset : offset;
            int coverage = 0;
            for (int y = 0; y < image.height(); ++y)
                coverage += qAlpha(image.pixel(x, y));
            require(coverage + 32 >= previousCoverage,
                    "a solid diamond should widen continuously where it meets the shaft");
            previousCoverage = coverage;
        }
    }
}

void indentedTriangleCornersAreSymmetric() {
    namespace icons = snow_shot::presentation::icons::custom;
    const auto* pack = icons::pack().staticPack();
    for (const char* name : {"arrowhead-indented-triangle", "arrowhead-indented-triangle-start"}) {
        const auto* descriptor = pack->find("outlined", name);
        require(descriptor != nullptr, "indented triangle SVG should be registered");
        QXmlStreamReader xml(
            QByteArray(descriptor->svg.data(), static_cast<qsizetype>(descriptor->svg.size())));
        QString headPath;
        while (!xml.atEnd()) {
            if (xml.readNext() == QXmlStreamReader::StartElement &&
                xml.name() == QLatin1String("path")) {
                headPath = xml.attributes().value(QLatin1String("d")).toString().trimmed();
            }
        }
        // Qt joins coincident endpoints even without Z, but browsers leave two butt caps.
        require(!xml.hasError() && headPath.endsWith(QLatin1Char('z'), Qt::CaseInsensitive),
                "the arrowhead outline must explicitly close so all SVG renderers join its corner");
        const QImage image = render(pack->icon("outlined", name), QSize(400, 200)).toImage();
        qint64 difference = 0;
        for (int y = 0; y < image.height() / 2; ++y) {
            for (int x = 0; x < image.width(); ++x) {
                difference += std::abs(image.pixelColor(x, y).alpha() -
                                       image.pixelColor(x, image.height() - 1 - y).alpha());
            }
        }
        const QString previewDirectory = qEnvironmentVariable("SNOW_ARROWHEAD_PREVIEW_DIR");
        if (!previewDirectory.isEmpty()) {
            require(image.save(previewDirectory + QLatin1Char('/') + QString::fromLatin1(name) +
                               QStringLiteral("-corners.png")),
                    "save enlarged arrowhead corner preview");
        }
        // A closed stroke joins both base corners identically. Allow only minor raster rounding.
        require(difference <= image.width() * 2,
                "indented triangle base corners should be complete and vertically symmetric");
    }
}

void imageStitchingIconFollowsAntDesign() {
    namespace icons = snow_shot::presentation::icons::custom;
    const auto icon = icons::outlined::ImageStitching();
    const auto* descriptor = icon.descriptor();
    require(descriptor && descriptor->colorModel == adqt::icons::IconColorModel::Monochrome,
            "stitching icon belongs to the themed monochrome icon pack");
    const QByteArray svg(descriptor->svg.data(), static_cast<qsizetype>(descriptor->svg.size()));
    require(svg.contains("viewBox=\"0 0 1024 1024\"") && svg.contains("stroke-width=\"72\"") &&
                svg.contains("rx=\"72\"") && !svg.contains("<text") && !svg.contains("<image"),
            "stitching icon uses the Ant Design grid, weight and rounded vector geometry");
    QImage preview(384, 128, QImage::Format_ARGB32_Premultiplied);
    preview.fill(Qt::transparent);
    QPainter painter(&preview);
    for (int row = 0; row < 2; ++row) {
        const QColor color = row ? QColor("#f0f0f0") : QColor("#262626");
        painter.fillRect(QRect(0, row * 64, 384, 64), row ? QColor("#141414") : Qt::white);
        int column = 0;
        for (int size : {16, 20, 32}) {
            for (qreal dpr : {1.0, 1.25, 2.0}) {
                const QImage pixels =
                    render(icons::outlined::ImageStitching(adqt::icons::IconColors::primary(color)),
                           QSize(size, size), dpr)
                        .toImage();
                const QRect bounds = alphaBounds(pixels);
                require(!bounds.isEmpty() && bounds.left() > 0 &&
                            bounds.right() < pixels.width() - 1 &&
                            containsOpaqueColor(pixels, color),
                        "stitching icon stays legible, padded and themed at menu sizes and "
                        "fractional DPI");
            }
            painter.drawPixmap(
                column++ * 128 + 24, row * 64 + (64 - size) / 2,
                render(icons::outlined::ImageStitching(adqt::icons::IconColors::primary(color)),
                       QSize(size, size)));
        }
    }
    painter.end();
    if (const auto path = qEnvironmentVariable("SNOW_STITCHING_ICON_PREVIEW"); !path.isEmpty())
        require(preview.save(path), "save stitching icon light/dark inspection sheet");
}

void imageComparisonKeepsDividerAndArrowsDistinct() {
    const auto icon = snow_shot::presentation::icons::custom::outlined::ImageComparison();
    for (qreal dpr : {1.0, 1.25, 1.5, 2.0}) {
        const auto image = render(icon, QSize(18, 18), dpr).toImage();
        const int y = image.height() / 2;
        int segments = 0;
        bool inStroke = false;
        for (int x = 0; x < image.width(); ++x) {
            const bool ink = qAlpha(image.pixel(x, y)) >= 128;
            if (ink && !inStroke)
                ++segments;
            inStroke = ink;
        }
        require(segments == 5,
                "the frame sides, two arrows and divider stay separate at preview toolbar size");
    }
}

void imageCompressionArrowsStaySeparatedAtMenuSize() {
    namespace icons = snow_shot::presentation::icons::custom;
    for (const QColor& color : {QColor("#262626"), QColor("#f0f0f0")}) {
        const auto icon =
            icons::outlined::ImageCompression(adqt::icons::IconColors::primary(color));
        for (qreal dpr : {1.0, 1.25, 2.0}) {
            const QImage image = render(icon, QSize(16, 16), dpr).toImage();
            require(containsOpaqueColor(image, color), "compression icon uses the menu text color");
            const int side = image.width();
            const QRect upperArrow(side * 3 / 4, side / 4, side / 4, side / 4);
            const QRect gap(upperArrow.left(), side / 2, upperArrow.width(), 1);
            require(opaquePixelCount(image, upperArrow) > 0 &&
                        opaquePixelCount(image, upperArrow.translated(0, side / 4)) > 0 &&
                        opaquePixelCount(image, gap) == 0,
                    "opposing compression arrows remain visible with a clear gap");
        }
    }
}

void spreadsheetIconFollowsAntDesign() {
    namespace icons = snow_shot::presentation::icons::custom;
    const auto ref = icons::outlined::OpenSpreadsheetFile();
    const auto* descriptor = ref.descriptor();
    require(descriptor && descriptor->colorModel == adqt::icons::IconColorModel::Monochrome,
            "spreadsheet uses the monochrome theme pipeline");
    const QByteArray svg(descriptor->svg.data(), static_cast<qsizetype>(descriptor->svg.size()));
    require(svg.contains("viewBox=\"0 0 1024 1024\"") && svg.contains("stroke-width=\"72\"") &&
                svg.contains("__ADQT_SLOT_PRIMARY__"),
            "spreadsheet follows the Ant Design grid and outline weight");
    const QRect bounds = alphaBounds(render(ref, QSize(1024, 1024)).toImage());
    require(bounds.left() >= 64 && bounds.top() >= 64 && bounds.right() < 960 &&
                bounds.bottom() < 960,
            "spreadsheet keeps the Ant Design safe margin");
    QImage preview(440, 256, QImage::Format_ARGB32_Premultiplied);
    preview.fill(Qt::white);
    QPainter painter(&preview);
    const QList<QColor> colors{QColor("#262626"), QColor("#f0f0f0"), QColor("#1677ff"),
                               QColor("#bfbfbf")};
    for (int row = 0; row < colors.size(); ++row) {
        const QColor color = colors[row];
        painter.fillRect(QRect(0, row * 64, 440, 64), row == 1 ? QColor("#141414") : Qt::white);
        int column = 0;
        for (int size : {14, 16, 20, 32}) {
            for (qreal dpr : {1.0, 1.25, 1.5, 2.0}) {
                const QImage pixels = render(icons::outlined::OpenSpreadsheetFile(
                                                 adqt::icons::IconColors::primary(color)),
                                             QSize(size, size), dpr)
                                          .toImage();
                require(!alphaBounds(pixels).isEmpty(),
                        "spreadsheet remains legible at menu sizes");
                for (int y = 0; y < pixels.height(); ++y) {
                    for (int x = 0; x < pixels.width(); ++x) {
                        const QColor pixel = pixels.pixelColor(x, y);
                        if (pixel.alpha() > 128)
                            require(qAbs(pixel.red() - color.red()) <= 2 &&
                                        qAbs(pixel.green() - color.green()) <= 2 &&
                                        qAbs(pixel.blue() - color.blue()) <= 2,
                                    "spreadsheet inherits menu foreground color at every DPI");
                    }
                }
            }
            painter.drawPixmap(24 + column++ * 90, row * 64 + (64 - size) / 2,
                               render(icons::outlined::OpenSpreadsheetFile(
                                          adqt::icons::IconColors::primary(color)),
                                      QSize(size, size)));
        }
    }
    painter.end();
    adqt::icons::IconRenderRequest disabled;
    disabled.logicalSize = QSize(20, 20);
    disabled.mode = QIcon::Disabled;
    adqt::icons::IconStatePalette palette;
    palette.set(QIcon::Disabled, QIcon::Off, adqt::icons::IconColors::primary(colors.last()));
    require(containsOpaqueColor(adqt::icons::renderIconPixmap(ref, disabled, palette).toImage(),
                                colors.last()),
            "spreadsheet supports the menu's disabled palette");
    if (const auto path = qEnvironmentVariable("SNOW_SPREADSHEET_ICON_PREVIEW"); !path.isEmpty())
        require(preview.save(path), "save spreadsheet icon visual inspection sheet");
}

void thoughtBubbleIconFollowsAntDesign() {
    namespace icons = snow_shot::presentation::icons::custom;
    const auto ref = icons::outlined::ShapeThoughtBubble();
    const auto* descriptor = ref.descriptor();
    require(descriptor && descriptor->colorModel == adqt::icons::IconColorModel::Monochrome,
            "thought bubble uses the monochrome theme pipeline");
    const QByteArray svg(descriptor->svg.data(), static_cast<qsizetype>(descriptor->svg.size()));
    require(svg.contains("viewBox=\"0 0 1024 1024\"") && svg.contains("stroke-width=\"72\"") &&
                svg.contains("__ADQT_SLOT_PRIMARY__"),
            "thought bubble follows the Ant Design grid and outline weight");
    const QRect bounds = alphaBounds(render(ref, QSize(1024, 1024)).toImage());
    require(bounds.left() >= 64 && bounds.top() >= 64 && bounds.right() < 960 &&
                bounds.bottom() < 960,
            "thought bubble keeps the Ant Design safe margin");
    QImage preview(440, 256, QImage::Format_ARGB32_Premultiplied);
    preview.fill(Qt::white);
    QPainter painter(&preview);
    const QList<QColor> colors{QColor("#262626"), QColor("#f0f0f0"), QColor("#1677ff"),
                               QColor("#bfbfbf")};
    for (int row = 0; row < colors.size(); ++row) {
        const QColor color = colors[row];
        painter.fillRect(QRect(0, row * 64, 440, 64), row == 1 ? QColor("#141414") : Qt::white);
        int column = 0;
        for (int size : {14, 16, 20, 32}) {
            for (qreal dpr : {1.0, 1.25, 1.5, 2.0}) {
                const QImage pixels = render(icons::outlined::ShapeThoughtBubble(
                                                 adqt::icons::IconColors::primary(color)),
                                             QSize(size, size), dpr)
                                          .toImage();
                require(!alphaBounds(pixels).isEmpty(),
                        "thought bubble remains legible at menu sizes");
                for (int y = 0; y < pixels.height(); ++y) {
                    for (int x = 0; x < pixels.width(); ++x) {
                        const QColor pixel = pixels.pixelColor(x, y);
                        if (pixel.alpha() > 128)
                            require(qAbs(pixel.red() - color.red()) <= 2 &&
                                        qAbs(pixel.green() - color.green()) <= 2 &&
                                        qAbs(pixel.blue() - color.blue()) <= 2,
                                    "thought bubble inherits menu foreground color at every DPI");
                    }
                }
            }
            painter.drawPixmap(
                12 + column * 108, row * 64 + (64 - size) / 2,
                render(icons::outlined::ShapeDiamond(adqt::icons::IconColors::primary(color)),
                       QSize(size, size)));
            painter.drawPixmap(
                48 + column++ * 108, row * 64 + (64 - size) / 2,
                render(icons::outlined::ShapeThoughtBubble(adqt::icons::IconColors::primary(color)),
                       QSize(size, size)));
        }
    }
    painter.end();
    adqt::icons::IconRenderRequest disabled;
    disabled.logicalSize = QSize(20, 20);
    disabled.mode = QIcon::Disabled;
    adqt::icons::IconStatePalette palette;
    palette.set(QIcon::Disabled, QIcon::Off, adqt::icons::IconColors::primary(colors.last()));
    require(containsOpaqueColor(adqt::icons::renderIconPixmap(ref, disabled, palette).toImage(),
                                colors.last()),
            "thought bubble supports the menu's disabled palette");
    if (const auto path = qEnvironmentVariable("SNOW_THOUGHT_BUBBLE_ICON_PREVIEW"); !path.isEmpty())
        require(preview.save(path), "save thought bubble icon visual inspection sheet");
}

void revealIconFollowsAntDesign() {
    namespace icons = snow_shot::presentation::icons::custom;
    const auto ref = icons::outlined::RevealInFolder();
    const auto* descriptor = ref.descriptor();
    require(descriptor && descriptor->colorModel == adqt::icons::IconColorModel::Monochrome,
            "reveal uses the monochrome theme pipeline");
    const QByteArray svg(descriptor->svg.data(), static_cast<qsizetype>(descriptor->svg.size()));
    require(svg.contains("viewBox=\"0 0 1024 1024\"") && svg.contains("stroke-width=\"72\"") &&
                svg.contains("__ADQT_SLOT_PRIMARY__"),
            "reveal follows the Ant Design grid and outline weight");
    const QRect bounds = alphaBounds(render(ref, QSize(1024, 1024)).toImage());
    require(bounds.left() >= 64 && bounds.top() >= 64 && bounds.right() < 960 &&
                bounds.bottom() < 960,
            "reveal keeps the Ant Design safe margin");
    QImage preview(440, 256, QImage::Format_ARGB32_Premultiplied);
    preview.fill(Qt::white);
    QPainter painter(&preview);
    const QList<QColor> colors{QColor("#262626"), QColor("#f0f0f0"), QColor("#1677ff"),
                               QColor("#bfbfbf")};
    for (int row = 0; row < colors.size(); ++row) {
        const QColor color = colors[row];
        painter.fillRect(QRect(0, row * 64, 440, 64), row == 1 ? QColor("#141414") : Qt::white);
        int column = 0;
        for (int size : {14, 16, 20, 32}) {
            for (qreal dpr : {1.0, 1.25, 1.5, 2.0}) {
                const QImage pixels =
                    render(icons::outlined::RevealInFolder(adqt::icons::IconColors::primary(color)),
                           QSize(size, size), dpr)
                        .toImage();
                require(!alphaBounds(pixels).isEmpty(), "reveal remains legible at menu sizes");
                for (int y = 0; y < pixels.height(); ++y) {
                    for (int x = 0; x < pixels.width(); ++x) {
                        const QColor pixel = pixels.pixelColor(x, y);
                        if (pixel.alpha() > 128)
                            require(qAbs(pixel.red() - color.red()) <= 2 &&
                                        qAbs(pixel.green() - color.green()) <= 2 &&
                                        qAbs(pixel.blue() - color.blue()) <= 2,
                                    "reveal inherits menu foreground color at every DPI");
                    }
                }
            }
            painter.drawPixmap(
                24 + column++ * 90, row * 64 + (64 - size) / 2,
                render(icons::outlined::RevealInFolder(adqt::icons::IconColors::primary(color)),
                       QSize(size, size)));
        }
    }
    painter.end();
    adqt::icons::IconRenderRequest disabled;
    disabled.logicalSize = QSize(20, 20);
    disabled.mode = QIcon::Disabled;
    adqt::icons::IconStatePalette palette;
    palette.set(QIcon::Disabled, QIcon::Off, adqt::icons::IconColors::primary(colors.last()));
    require(containsOpaqueColor(adqt::icons::renderIconPixmap(ref, disabled, palette).toImage(),
                                colors.last()),
            "reveal supports the menu's disabled palette");
    if (const auto path = qEnvironmentVariable("SNOW_REVEAL_ICON_PREVIEW"); !path.isEmpty())
        require(preview.save(path), "save reveal icon visual inspection sheet");
}

void cropIconsFollowAntDesign() {
    namespace icons = snow_shot::presentation::icons::custom::outlined;
    const std::array refs{icons::CropVertical(),   icons::CropHorizontal(),
                          icons::ExpandVertical(), icons::ExpandHorizontal(),
                          icons::ApplyCrop(),      icons::CancelCrop(),
                          icons::CropEffectSize()};
    QImage preview(240 * static_cast<int>(refs.size()), 160, QImage::Format_ARGB32_Premultiplied);
    QPainter painter(&preview);
    for (int row = 0; row < 2; ++row) {
        const QColor foreground(row == 0 ? "#262626" : "#f0f0f0");
        painter.fillRect(QRect(0, row * 80, preview.width(), 80),
                         row == 0 ? Qt::white : QColor("#141414"));
        for (std::size_t index = 0; index < refs.size(); ++index) {
            const auto ref = refs[index].withColors(adqt::icons::IconColors::primary(foreground));
            const auto bounds = alphaBounds(render(ref, QSize(1024, 1024)).toImage());
            require(QRect(64, 64, 896, 896).contains(bounds),
                    "crop icons respect Ant Design bleed");
            int column = 0;
            for (int size : {16, 24, 48}) {
                for (qreal dpr : {1.0, 1.5, 2.0}) {
                    const QImage pixels = render(ref, QSize(size, size), dpr).toImage();
                    require(!alphaBounds(pixels).isEmpty() &&
                                containsOpaqueColor(pixels, foreground),
                            "crop icons render with theme colors at toolbar sizes and scales");
                }
                painter.drawPixmap(static_cast<int>(index) * 240 + column * 72 + (72 - size) / 2,
                                   row * 80 + (80 - size) / 2, render(ref, QSize(size, size)));
                ++column;
            }
        }
    }
    painter.end();
    for (const int size : {14, 16}) {
        const auto crop = render(refs[0], QSize(size, size)).toImage();
        const auto expand = render(refs[2], QSize(size, size)).toImage();
        const int mid = size / 2;
        const int gap = size * 35 / 100;
        require(qAlpha(crop.pixel(size / 5, mid)) > 70 && qAlpha(crop.pixel(mid, mid)) > 70 &&
                    qAlpha(crop.pixel(size - 1 - size / 5, mid)) > 70 &&
                    qAlpha(crop.pixel(gap, mid)) < 38 &&
                    qAlpha(crop.pixel(size - 1 - gap, mid)) < 38,
                "three dashes should remain separated at the smallest crop sizes");
        require(crop.copy(0, 0, size, mid - 2) == expand.copy(0, 0, size, mid - 2) &&
                    crop.copy(0, mid + 2, size, mid - 2) ==
                        expand.copy(0, mid + 2, size, mid - 2) &&
                    qAlpha(expand.pixel(mid, mid - 2)) > qAlpha(crop.pixel(mid, mid - 2)) + 45,
                "expand should add a clear cross to the shared crop frame");
    }
    require(render(refs[0], QSize(24, 24)).toImage() != render(refs[1], QSize(24, 24)).toImage(),
            "crop directions are visually distinct at toolbar size");
    require(
        render(refs[2], QSize(16, 16)).toImage() != render(refs[3], QSize(16, 16)).toImage() &&
            render(refs[2], QSize(16, 16)).toImage() != render(refs[0], QSize(16, 16)).toImage() &&
            render(refs[3], QSize(16, 16)).toImage() != render(refs[1], QSize(16, 16)).toImage(),
        "expansion marks distinguish insertion directions and cropping at toolbar size");
    require(render(icons::ApplyCrop(), QSize(16, 16)).toImage() !=
                render(icons::CancelCrop(), QSize(16, 16)).toImage(),
            "apply and cancel have distinct marks at menu size");
    if (const auto path = qEnvironmentVariable("SNOW_CROP_ICON_PREVIEW"); !path.isEmpty())
        require(preview.save(path), "save crop icon visual inspection sheet");
}

void imageSplittingIconFollowsAntDesign() {
    namespace icons = snow_shot::presentation::icons::custom;
    const auto ref = icons::outlined::ImageSplitting();
    const auto* descriptor = ref.descriptor();
    require(descriptor && descriptor->colorModel == adqt::icons::IconColorModel::Monochrome,
            "splitting icon uses the shared monochrome theme pipeline");
    const QByteArray svg(descriptor->svg.data(), static_cast<qsizetype>(descriptor->svg.size()));
    require(svg.contains("viewBox=\"0 0 1024 1024\"") && svg.contains("stroke-width=\"72\"") &&
                svg.contains("__ADQT_SLOT_PRIMARY__") && !svg.contains("<text") &&
                !svg.contains("<image"),
            "splitting uses the Ant Design canvas, outline weight and themed vector geometry");
    const QImage geometry = render(ref, QSize(1024, 1024)).toImage();
    require(alphaBounds(geometry) == QRect(64, 176, 896, 672),
            "splitting respects the 64-unit bleed and horizontal image proportions");
    require(opaquePixelCount(geometry, QRect(448, 0, 128, 1024)) == 0,
            "a clear central cut separates the two image panels");
    QImage preview(384, 192, QImage::Format_ARGB32_Premultiplied);
    preview.fill(Qt::transparent);
    QPainter painter(&preview);
    for (int row = 0; row < 3; ++row) {
        const QColor color = row == 0   ? QColor("#262626")
                             : row == 1 ? QColor("#f0f0f0")
                                        : QColor("#bfbfbf");
        painter.fillRect(QRect(0, row * 64, 384, 64), row == 1 ? QColor("#141414") : Qt::white);
        int column = 0;
        for (int size : {16, 20, 32}) {
            for (qreal dpr : {1.0, 1.25, 2.0}) {
                const auto colors = adqt::icons::IconColors::primary(color);
                const QImage pixels =
                    render(icons::outlined::ImageSplitting(colors), QSize(size, size), dpr)
                        .toImage();
                const QRect bounds = alphaBounds(pixels);
                require(!pixels.isNull() && !bounds.isEmpty() && bounds.left() > 0 &&
                            bounds.right() < pixels.width() - 1 &&
                            containsOpaqueColor(pixels, color),
                        "splitting stays padded and themed at menu sizes and fractional DPI");
                require(
                    opaquePixelCount(pixels, QRect(pixels.width() / 2, 0, 1, pixels.height())) == 0,
                    "the split remains visible at menu sizes and fractional DPI");
            }
            painter.drawPixmap(
                column++ * 128 + 24, row * 64 + (64 - size) / 2,
                render(icons::outlined::ImageSplitting(adqt::icons::IconColors::primary(color)),
                       QSize(size, size)));
        }
    }
    painter.end();
    adqt::icons::IconRenderRequest disabled;
    disabled.logicalSize = QSize(20, 20);
    disabled.mode = QIcon::Disabled;
    const QColor disabledColor(QStringLiteral("#bfbfbf"));
    adqt::icons::IconStatePalette palette;
    palette.set(QIcon::Disabled, QIcon::Off, adqt::icons::IconColors::primary(disabledColor));
    const QImage disabledPixels = adqt::icons::renderIconPixmap(ref, disabled, palette).toImage();
    require(!disabledPixels.isNull() && containsOpaqueColor(disabledPixels, disabledColor),
            "splitting icon supports the supplied disabled-state palette");
    if (const auto path = qEnvironmentVariable("SNOW_SPLITTING_ICON_PREVIEW"); !path.isEmpty())
        require(preview.save(path),
                "save splitting icon light, dark and disabled inspection sheet");
}

void brushModeIconsRenderWithDistinctPressureAndThemeColors() {
    namespace icons = snow_shot::presentation::icons::custom;
    const QList<adqt::icons::IconRef> refs{icons::outlined::BrushRegular(),
                                           icons::outlined::BrushPressureSensitive()};
    for (const auto& ref : refs) {
        require(adqt::icons::describeIcon(ref).colorModel ==
                    adqt::icons::IconColorModel::Monochrome,
                "brush mode icons use the shared monochrome theme-color pipeline");
        const QRect bounds = alphaBounds(render(ref, QSize(1024, 1024)).toImage());
        require(bounds.left() >= 64 && bounds.top() >= 64 && bounds.right() < 960 &&
                    bounds.bottom() < 960,
                "brush mode artwork preserves the Ant Design 64-unit safe margin");
    }
    const QImage regular = render(refs[0], QSize(1024, 1024)).toImage();
    const QImage pressure = render(refs[1], QSize(1024, 1024)).toImage();
    // At each wave extremum the tangent is horizontal, so a vertical sample
    // measures brush width without including the stroke's diagonal projection.
    const auto widthAt = [](const QImage& image, int x) {
        int width = 0;
        for (int y = 0; y < image.height(); ++y)
            if (image.pixelColor(x, y).alpha() >= 128)
                ++width;
        return width;
    };
    const int regularFirst = widthAt(regular, 320);
    require(std::abs(widthAt(regular, 704) - regularFirst) <= 2,
            "the regular brush keeps a constant width across the wave");
    require(widthAt(pressure, 320) < regularFirst,
            "the pressure-sensitive brush starts lighter than the regular brush");
    require(widthAt(pressure, 704) > regularFirst * 1.5,
            "the pressure-sensitive brush ends with a visibly heavier stroke");
    for (const QColor color :
         {QColor("#262626"), QColor("#f0f0f0"), QColor("#1677ff"), QColor("#bfbfbf")}) {
        for (int size : {16, 20, 24, 32}) {
            for (qreal dpr : {1.0, 1.25, 1.5, 2.0}) {
                QList<QImage> images;
                for (const auto& ref : refs) {
                    const QImage image =
                        render(ref.withColors(adqt::icons::IconColors::primary(color)),
                               QSize(size, size), dpr)
                            .toImage();
                    const QRect bounds = alphaBounds(image);
                    require(!bounds.isEmpty() && bounds.left() > 0 &&
                                bounds.right() < image.width() - 1,
                            "both brush modes stay visible and unclipped at toolbar sizes");
                    for (int y = 0; y < image.height(); ++y)
                        for (int x = 0; x < image.width(); ++x) {
                            const QColor pixel = image.pixelColor(x, y);
                            if (pixel.alpha() >= 128)
                                require(
                                    std::abs(pixel.red() - color.red()) <= 2 &&
                                        std::abs(pixel.green() - color.green()) <= 2 &&
                                        std::abs(pixel.blue() - color.blue()) <= 2,
                                    "brush icons respect light, dark, active and disabled tints");
                        }
                    images.append(image);
                }
                require(images[0] != images[1],
                        "regular and pressure-sensitive modes remain distinct at every scale");
            }
        }
    }
    if (const auto path = qEnvironmentVariable("SNOW_BRUSH_ICON_PREVIEW"); !path.isEmpty()) {
        QImage preview(960, 520, QImage::Format_ARGB32_Premultiplied);
        preview.fill(QColor("#ffffff"));
        QPainter painter(&preview);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QColor("#595959"));
        painter.setFont(QFont(QStringLiteral("Segoe UI"), 11));
        painter.drawText(QPoint(40, 36), QStringLiteral("SNOW SHOT  /  BRUSH MODES"));
        painter.setPen(QColor("#f0f0f0"));
        painter.drawLine(480, 68, 480, 360);
        for (int mode = 0; mode < 2; ++mode) {
            const int x = mode * 480;
            painter.drawPixmap(
                x + 128, 72,
                render(refs[mode].withColors(adqt::icons::IconColors::primary(QColor("#262626"))),
                       QSize(224, 224)));
            painter.setPen(QColor("#262626"));
            painter.setFont(QFont(QStringLiteral("Segoe UI"), 16, QFont::DemiBold));
            painter.drawText(QRect(x, 276, 480, 36), Qt::AlignCenter,
                             mode ? QStringLiteral("Pressure-sensitive brush")
                                  : QStringLiteral("Regular brush"));
            painter.setPen(QColor("#8c8c8c"));
            painter.setFont(QFont(QStringLiteral("Segoe UI"), 10));
            painter.drawText(QRect(x, 316, 480, 24), Qt::AlignCenter,
                             mode ? QStringLiteral("Smoothly increasing stroke width")
                                  : QStringLiteral("Consistent 72-unit stroke width"));
        }
        for (int row = 0; row < 2; ++row) {
            const int y = 376 + row * 72;
            const QColor background = row ? QColor("#141414") : QColor("#f5f5f5");
            const QColor foreground = row ? QColor("#f0f0f0") : QColor("#262626");
            painter.fillRect(QRect(0, y, 960, 72), background);
            painter.setPen(QColor("#8c8c8c"));
            painter.setFont(QFont(QStringLiteral("Segoe UI"), 9));
            painter.drawText(QPoint(40, y + 41),
                             row ? QStringLiteral("DARK") : QStringLiteral("LIGHT"));
            for (int mode = 0; mode < 2; ++mode) {
                int column = 0;
                for (int size : {16, 20, 24, 32}) {
                    painter.drawPixmap(
                        mode * 480 + 140 + column++ * 56, y + (72 - size) / 2,
                        render(refs[mode].withColors(adqt::icons::IconColors::primary(foreground)),
                               QSize(size, size)));
                }
                painter.drawPixmap(mode * 480 + 390, y + 24,
                                   render(refs[mode].withColors(
                                              adqt::icons::IconColors::primary(QColor("#1677ff"))),
                                          QSize(24, 24)));
            }
        }
        painter.end();
        require(preview.save(path), "save the brush icon light/dark inspection sheet");
    }
}

void numericFormatIconsRenderAtToolbarSizes() {
    namespace icons = snow_shot::presentation::icons::custom;
    QImage preview(600, 240, QImage::Format_ARGB32_Premultiplied);
    preview.fill(Qt::white);
    QPainter painter(&preview);
    const QColor backgrounds[] = {QColor("#ffffff"), QColor("#141414"), QColor("#e6f4ff"),
                                  QColor("#f5f5f5")};
    const QColor foregrounds[] = {QColor("#262626"), QColor("#f0f0f0"), QColor("#1677ff"),
                                  QColor("#bfbfbf")};
    for (int row = 0; row < 4; ++row) {
        painter.fillRect(QRect(0, row * 60, 600, 60), backgrounds[row]);
        const auto colors = adqt::icons::IconColors::primary(foregrounds[row]);
        const QList<adqt::icons::IconRef> refs = {
            icons::outlined::SequenceNumberNumericArabic(colors),
            icons::outlined::SequenceNumberNumericRoman(colors),
            icons::outlined::SequenceNumberNumericLowercaseLetters(colors),
            icons::outlined::SequenceNumberNumericUppercaseLetters(colors),
            icons::outlined::SequenceNumberNumericChinese(colors)};
        for (int column = 0; column < refs.size(); ++column) {
            const auto* descriptor = refs[column].descriptor();
            require(descriptor != nullptr, "numeric icon is registered");
            const QByteArray svg(descriptor->svg.data(),
                                 static_cast<qsizetype>(descriptor->svg.size()));
            require(svg.contains("0 0 1024 1024") && !svg.contains("<text"),
                    "numeric icons use an Ant Design grid and vector paths");
            for (qreal dpr : {1.0, 1.5, 2.0}) {
                const QPixmap pixmap = render(refs[column], QSize(16, 16), dpr);
                require(!pixmap.isNull() && opaquePixelCount(pixmap.toImage(), pixmap.rect()) > 0,
                        "every numeric icon paints at normal and fractional DPI");
            }
            painter.drawPixmap(column * 120 + 24, row * 60 + 22,
                               render(refs[column], QSize(16, 16)));
            painter.drawPixmap(column * 120 + 60, row * 60 + 14,
                               render(refs[column], QSize(32, 32)));
        }
    }
    painter.end();
    if (const auto path = qEnvironmentVariable("SNOW_SERIAL_NUMBER_ICON_PREVIEW"); !path.isEmpty())
        require(preview.save(path), "save numeric icon inspection sheet");
}

void borderFillIconMatchesToolbarGeometry() {
    namespace icons = snow_shot::presentation::icons::custom;
    QImage preview(480, 144, QImage::Format_ARGB32_Premultiplied);
    QPainter painter(&preview);
    for (int row = 0; row < 2; ++row) {
        const QColor foreground(row ? "#f0f0f0" : "#595959");
        painter.fillRect(0, row * 72, 480, 72, QColor(row ? "#141414" : "#ffffff"));
        int column = 0;
        for (int size : {16, 20, 32}) {
            for (double dpr : {1.0, 1.25, 2.0}) {
                const auto ref =
                    icons::outlined::FillBorder(adqt::icons::IconColors::primary(foreground));
                const auto pixmap = render(ref, QSize(size, size), dpr);
                const auto image = pixmap.toImage();
                require(!pixmap.isNull() && opaquePixelCount(image, image.rect()) > 0,
                        "Border icon paints at toolbar sizes and fractional DPI");
                require(image.pixelColor(image.width() / 2, image.height() / 2).alpha() == 0,
                        "Border icon has an empty center");
                const QRect bounds = alphaBounds(image);
                require(qAbs(bounds.width() - bounds.height()) <= 1,
                        "Border uses a balanced square silhouette");
                painter.drawPixmap(12 + column++ * 52, row * 72 + (72 - size) / 2, pixmap);
            }
        }
    }
    painter.end();
    if (const auto path = qEnvironmentVariable("SNOW_BORDER_FILL_ICON_PREVIEW"); !path.isEmpty())
        require(preview.save(path), "save Border icon inspection sheet");
}

void distanceUnitIconsFollowThemeAtToolbarSizes() {
    namespace icons = snow_shot::presentation::icons::custom::outlined;
    // The k ascender skews the bounds of km. Measure the visual center of the ink instead.
    for (const auto& unit : {icons::DistanceUnitMm(), icons::DistanceUnitCm(),
                             icons::DistanceUnitM(), icons::DistanceUnitKm()}) {
        for (qreal dpr : {1.0, 1.25, 1.5, 2.0}) {
            const QImage image = render(unit, QSize(18, 18), dpr).toImage();
            qreal moment = 0;
            int ink = 0;
            for (int y = 0; y < image.height(); ++y) {
                for (int x = 0; x < image.width(); ++x) {
                    const int alpha = qAlpha(image.pixel(x, y));
                    moment += (y + 0.5 - image.height() / 2.0) * alpha;
                    ink += alpha;
                }
            }
            require(ink > 0 && qAbs(moment) <= ink * image.height() / 128.0,
                    "inline distance units should be optically centered vertically");
        }
    }

    const QList<adqt::icons::IconRef> refs{
        icons::DistanceUnitPx(), icons::DistanceUnitPt(), icons::DistanceUnitUm(),
        icons::DistanceUnitMm(), icons::DistanceUnitCm(), icons::DistanceUnitM(),
        icons::DistanceUnitKm(), icons::DistanceUnitIn(), icons::DistanceUnitFt()};
    const int columnWidth = 104;
    QImage preview(columnWidth * static_cast<int>(refs.size()), 160,
                   QImage::Format_ARGB32_Premultiplied);
    preview.fill(Qt::white);
    QPainter painter(&preview);
    for (int row = 0; row < 2; ++row) {
        const QColor foreground = row ? QColor("#f0f0f0") : QColor("#262626");
        painter.fillRect(QRect(0, row * 80, preview.width(), 80),
                         row ? QColor("#141414") : QColor("#ffffff"));
        for (int index = 0; index < refs.size(); ++index) {
            const auto ref = refs[index].withColors(adqt::icons::IconColors::primary(foreground));
            require(adqt::icons::describeIcon(ref).colorModel ==
                        adqt::icons::IconColorModel::Monochrome,
                    "distance unit icons use theme colors");
            int offset = 2;
            for (int size : {14, 16, 20, 32}) {
                const auto pixmap = render(ref, QSize(size, size));
                const QImage image = pixmap.toImage();
                require(!alphaBounds(image).isEmpty() &&
                            (size == 14 || containsOpaqueColor(image, foreground)),
                        "each unit icon renders clearly in light and dark themes");
                int letters = 0;
                bool previousColumnHasInk = false;
                for (int x = 0; x < size; ++x) {
                    bool hasInk = false;
                    for (int y = 0; y < size; ++y)
                        hasInk |= qAlpha(image.pixel(x, y)) >= 85;
                    if (hasInk && !previousColumnHasInk)
                        ++letters;
                    previousColumnHasInk = hasInk;
                }
                const bool meters = ref.descriptor()->name == "distance-unit-m";
                require(letters == (meters ? 1 : 2),
                        "neighboring letters in each unit should have a visible gap");
                painter.drawPixmap(index * columnWidth + offset, row * 80 + (80 - size) / 2,
                                   pixmap);
                offset += size + 4;
            }
        }
    }
    painter.end();
    if (const auto path = qEnvironmentVariable("SNOW_DISTANCE_UNIT_ICON_PREVIEW"); !path.isEmpty())
        require(preview.save(path), "save distance unit icon preview");
}

void liveWindowStatusIconsRetainWindowFrame() {
    namespace icons = snow_shot::presentation::icons::custom;
    const auto colors = adqt::icons::IconColors::twoTone(QColor("#595959"), QColor("#faad14"));
    const adqt::icons::IconRef refs[] = {icons::twotone::LiveWindowClosed(colors),
                                         icons::twotone::LiveWindowMinimized(colors),
                                         icons::twotone::LiveWindowUnavailable(colors)};
    QImage preview(576, 192, QImage::Format_ARGB32_Premultiplied);
    preview.fill(Qt::white);
    QPainter painter(&preview);
    for (int index = 0; index < 3; ++index) {
        const auto pixmap = render(refs[index], QSize(192, 192));
        painter.drawPixmap(index * 192, 0, pixmap);
    }
    painter.end();
    if (const auto path = qEnvironmentVariable("SNOW_LIVE_WINDOW_ICON_PREVIEW"); !path.isEmpty())
        require(preview.save(path), "save live window status icon inspection sheet");
    for (const auto& ref : refs) {
        for (const qreal dpr : {1.0, 1.5, 2.0}) {
            const auto image = render(ref, QSize(96, 96), dpr).toImage();
            require(image.pixelColor(qRound(44 * dpr), qRound(14 * dpr)).alpha() > 100,
                    "live window status artwork retains the top window border");
            require(image.pixelColor(qRound(44 * dpr), qRound(32 * dpr)).alpha() > 100,
                    "live window status artwork retains the title bar divider");
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    QApplication application(argc, argv);
    try {
        if (application.arguments().contains(QStringLiteral("--follow-mouse-only"))) {
            followMouseIconFollowsThemeAndToolbarMetrics();
            return 0;
        }
        followMouseIconFollowsThemeAndToolbarMetrics();
        if (application.arguments().contains(QStringLiteral("--live-window-status-only"))) {
            liveWindowStatusIconsRetainWindowFrame();
            return 0;
        }
        if (application.arguments().contains(QStringLiteral("--distance-units-only"))) {
            distanceUnitIconsFollowThemeAtToolbarSizes();
            return 0;
        }
        if (application.arguments().contains(QStringLiteral("--airdrop-only"))) {
            airDropIconFollowsAntDesign();
            return 0;
        }
        if (application.arguments().contains(QStringLiteral("--thought-bubble-only"))) {
            thoughtBubbleIconFollowsAntDesign();
            return 0;
        }
        thoughtBubbleIconFollowsAntDesign();
        spreadsheetIconFollowsAntDesign();
        if (application.arguments().contains(QStringLiteral("--spreadsheet-only")))
            return 0;
        if (application.arguments().contains(QStringLiteral("--flip-icons-only"))) {
            flipIconsShowMirroredShapesWithoutDividers();
            return 0;
        }
        cropIconsFollowAntDesign();
        if (application.arguments().contains(QStringLiteral("--crop-icons-only"))) {
            return 0;
        }
        revealIconFollowsAntDesign();
        if (application.arguments().contains(QStringLiteral("--reveal-only"))) {
            everySnowShotEntryRenders();
            return 0;
        }
        borderFillIconMatchesToolbarGeometry();
        if (application.arguments().contains(QStringLiteral("--border-fill-only"))) {
            return 0;
        }
        imageSplittingIconFollowsAntDesign();
        if (application.arguments().contains(QStringLiteral("--image-splitting-only"))) {
            everySnowShotEntryRenders();
            return 0;
        }
        brushModeIconsRenderWithDistinctPressureAndThemeColors();
        if (application.arguments().contains(QStringLiteral("--brush-icons-only"))) {
            everySnowShotEntryRenders();
            return 0;
        }
        imageComparisonKeepsDividerAndArrowsDistinct();
        imageCompressionArrowsStaySeparatedAtMenuSize();
        imageStitchingIconFollowsAntDesign();
        if (application.arguments().contains(QStringLiteral("--image-stitching-only"))) {
            everySnowShotEntryRenders();
            return 0;
        }
        magnifierDecorationIconsFollowThemeAndToolbarMetrics();
        numericFormatIconsRenderAtToolbarSizes();
        if (application.arguments().contains(QStringLiteral("--recapture-only"))) {
            recaptureIconUsesThemeColor();
            return 0;
        }
        recaptureIconUsesThemeColor();
        if (application.arguments().contains(QStringLiteral("--ocr-translate-only"))) {
            recognitionIconsComeFromAntDesign();
            return 0;
        }
        if (application.arguments().contains(QStringLiteral("--all-entries-only"))) {
            everySnowShotEntryRenders();
            return 0;
        }
        liveWindowStatusIconsRetainWindowFrame();
        everySnowShotEntryRenders();
        outlinedGlyphsInheritControlStates();
        distanceUnitIconsFollowThemeAtToolbarSizes();
        arrowheadIconsFaceTheirRespectiveEndpoints();
        filledDiamondsWidenFromTheirShafts();
        indentedTriangleCornersAreSymmetric();
        conversionIconsUseTheSuppliedProjectAssets();
        fileLabelsShareTheOriginalFoldedPage();
        projectIconColorsAndModelsArePreserved();
        miniLogoPreservesTheWordmarkAndAddsRoundedVectorLettering();
        recognitionIconsComeFromAntDesign();
        openInAnotherAppUsesAntDesignGrid();
        serialNumberIsBalancedInsideItsRing();
        watermarkPreservesItsOriginalStripeLayout();
        recordingOptionsShareTheToolbarIconScale();
        annotationCheckAndCrossAreDistinctInOneColor();
        scrollingIconsUseTheRequestedOrientations();
        circularArrowheadsFollowTheirArcs();
        flipIconsShowMirroredShapesWithoutDividers();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
