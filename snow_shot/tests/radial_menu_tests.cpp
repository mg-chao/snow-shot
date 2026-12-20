// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/presentation/radialmenu/radialmenucontroller.h"
#include "../src/presentation/radialmenu/radialmenupopup.h"
#include "snow_shot/presentation/globalactiontraits.h"
#include "snow_shot/presentation/globalshortcutmanager.h"
#include "snow_shot/presentation/styles/thememanager.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/settingsadapters.h"

#include <QApplication>
#include <QBackingStore>
#include <QCursor>
#include <QMouseEvent>
#include <QPainter>
#include <QScreen>
#include <QTemporaryDir>
#include <QElapsedTimer>
#include <QThread>
#include <QDeadlineTimer>
#include <QWindow>
#include <QTranslator>
#include <QtMath>
#include <cstdlib>
#include <iostream>

#ifdef Q_OS_MACOS
#include "snow_shot/platform/screenshotnative.h"
#import <AppKit/AppKit.h>
#elif defined(Q_OS_WIN)
#include "snow_shot/platform/windows/windowalwaysontop.h"
#include <qt_windows.h>
#endif

using namespace snow_shot::presentation;
namespace storage = snow_shot::storage;
namespace shortcuts = snow_shot::shortcuts;
namespace {
void require(bool condition, const char* reason) {
    if (!condition) {
        std::cerr << reason << '\n';
        std::exit(1);
    }
}

class Keys final : public GlobalShortcutBackend {
  public:
    void setActivationHandler(ActivationHandler value) override {
        activate = std::move(value);
    }
    GlobalShortcutValidationResult
    validateShortcut(const shortcuts::ShortcutBinding& binding) const override {
        return {binding.portableText, true, GlobalShortcutFailureReason::None, binding};
    }
    GlobalShortcutBackendResult
    registerShortcut(int id, const shortcuts::ShortcutBinding& binding) override {
        if (binding.portableText == QStringLiteral("Ctrl+F8"))
            trigger = id;
        else if (binding.portableText == QStringLiteral("Ctrl+Esc"))
            escapeTrigger = id;
        return {true, GlobalShortcutFailureReason::None, 0};
    }
    void unregisterShortcut(int) override {}
    std::optional<GlobalShortcutInputState> inputState(int id) const override {
        if (!available)
            return {};
        const bool usesEscape = escapeTrigger && id == escapeTrigger;
        return GlobalShortcutInputState{modifier || (usesEscape ? escapeDown : mainKey), escapeDown,
                                        usesEscape};
    }
    ActivationHandler activate;
    int trigger = 0;
    int escapeTrigger = 0;
    bool modifier = true;
    bool mainKey = true;
    bool available = true;
    bool escapeDown = false;
};

RadialMenuPopup* popup() {
    for (auto* widget : QApplication::topLevelWidgets())
        if (auto* p = qobject_cast<RadialMenuPopup*>(widget))
            return p;
    return nullptr;
}

void click(RadialMenuPopup& wheel, QPointF local) {
    const auto global = wheel.mapToGlobal(local);
    QMouseEvent press(QEvent::MouseButtonPress, local, global, Qt::LeftButton, Qt::LeftButton, {});
    QMouseEvent release(QEvent::MouseButtonRelease, local, global, Qt::LeftButton, {}, {});
    QCoreApplication::sendEvent(&wheel, &press);
    QCoreApplication::sendEvent(&wheel, &release);
}

void geometry() {
    const auto medium = radial::Layout::preferred(u"medium");
    constexpr qreal originalDepth = 127.0 / 3;
    require(qFuzzyCompare(medium.hub(), originalDepth) &&
                qFuzzyCompare(medium.ringDepth(), originalDepth * 1.2),
            "medium preserves the original cancel radius and enlarges both rings by 20%");
    require(qFuzzyCompare(radial::Layout::preferred(u"medium", 28).hub(), 255.0 / 3),
            "font scaling preserves the original cancel size at a larger font");
    const auto checkSize = [&](QStringView name, qreal scale, int diameter, int iconSize,
                               int cancelIconSize) {
        const auto layout = radial::Layout::preferred(name);
        require(
            layout.diameter() == diameter && qFuzzyCompare(layout.hub(), medium.hub() * scale) &&
                qFuzzyCompare(layout.ringBoundary(1) - layout.hub(), medium.ringDepth() * scale) &&
                qFuzzyCompare(layout.radius - layout.ringBoundary(1), medium.ringDepth() * scale),
            "each size scales the hub and both rings before rounding the window");
        require(layout.hit(layout.polar(layout.hub() - 0.01, 0)) == radial::cancel &&
                    layout.hit(layout.polar(layout.hub() + 0.01, 0)) == 0 &&
                    layout.hit(layout.polar(layout.ringBoundary(1) - 0.01, 0)) == 0 &&
                    layout.hit(layout.polar(layout.ringBoundary(1) + 0.01, 0)) == 8 &&
                    layout.hit(layout.polar(layout.radius + 0.01, 0)) == radial::outside,
                "each size has matching cancel, inner, outer and outside hit boundaries");
        radial::Renderer renderer;
        renderer.prepare(layout, storage::defaultRadialMenuLayout(),
                         styles::ThemeManager::instance().themeColorScheme(), QApplication::font(),
                         1.0, 0);
        require(renderer.icon(0).width() == iconSize && renderer.icon(8).width() == iconSize &&
                    renderer.icon(radial::cancel).width() == cancelIconSize,
                "tool and cancel icons each scale with their own button");
    };
    checkSize(u"small", 0.75, 218, 18, 10);
    checkSize(u"medium", 1.0, 290, 24, 13);
    checkSize(u"large", 1.25, 362, 30, 16);

    for (const bool showOuter : {false, true}) {
        const radial::Layout layout{medium.radius, showOuter};
        require(layout.ringCount() == (showOuter ? 2 : 1), "show up to two rings");
        for (int ring = 0; ring < layout.ringCount(); ++ring) {
            const qreal mid = (layout.ringBoundary(ring) + layout.ringBoundary(ring + 1)) * 0.5;
            for (int sector = 0; sector < 8; ++sector) {
                const int slot = ring * 8 + sector;
                for (auto offset : {-22.49, 0.0, 22.49})
                    require(layout.hit(layout.polar(mid, 45 * sector + offset)) == slot,
                            "each ring selects its own clockwise sector, including near its edges");
                const auto shape = layout.itemShape(slot);
                require(shape.contains(layout.itemCenter(slot)) &&
                            !shape.contains(layout.polar(mid, (sector + 1) * 45)),
                        "each painted wedge matches its own hit region");
            }
        }
    }
    const radial::Layout innerOnly{medium.radius, false};
    require(radial::capacity == 16 && innerOnly.itemCenter(0) == medium.itemCenter(0) &&
                innerOnly.hit(medium.itemCenter(8)) == radial::outside,
            "hiding the outer ring preserves inner geometry and excludes outer sectors");

    const QRect work(-1800, -420, 1100, 770);
    const int size = radial::Layout::preferred(u"large").diameter();
    for (const auto& point :
         {work.topLeft(), work.topRight(), work.bottomLeft(), work.bottomRight(), work.center()})
        require(work.contains(radial::Layout::placement(point, work, size)),
                "clamp all four corners on offset display");
    require(radial::Layout::placement(work.center(), work, size).topLeft() +
                    QPoint(size / 2, size / 2) ==
                work.center(),
            "centered when possible");
    require(radial::Layout::placement({0, 0}, {0, 0, 160, 100}, size).size() == QSize(100, 100),
            "shrink to fit small display");
}

void captions() {
    QFont preferred;
    preferred.setPixelSize(14);
    preferred.setWeight(QFont::Medium);
    const auto layout = radial::Layout::preferred(u"small");
    const qreal icon = 10, gap = 2;
    const auto bounds = layout.hubContentBounds(icon, gap);
    const QSizeF space(bounds.width(), bounds.height() - icon - gap);
    const auto insideHub = [&](QPointF point) {
        const auto delta = point - layout.center();
        return QPointF::dotProduct(delta, delta) < layout.hub() * layout.hub();
    };
    require(insideHub(bounds.bottomRight()) &&
                insideHub(bounds.topLeft() + QPointF(0, icon + gap)) &&
                insideHub({layout.center().x() - icon * 0.5, bounds.top()}),
            "the full text block and the close icon fit inside the circular center");
    const auto shortLabel = radial::Caption::fit(QStringLiteral("OCR"), preferred, space);
    require(shortLabel.font.pixelSize() == preferred.pixelSize(),
            "keep the preferred size for short labels");
    const QString nearFit = QStringLiteral("Preview");
    const qreal singleLineWidth = QFontMetricsF(preferred).horizontalAdvance(nearFit) * 0.9;
    const auto compact =
        radial::Caption::fit(nearFit, preferred, {singleLineWidth, space.height()});
    require(compact.font.pixelSize() < preferred.pixelSize() &&
                compact.text.size().height() <= qCeil(QFontMetricsF(compact.font).height()),
            "a short label just wider than the compact hub still fits on one line");
    for (const auto& label :
         {QStringLiteral("A long action label that needs several lines of text"),
          QString(60, u'W')}) {
        const auto caption = radial::Caption::fit(label, preferred, space);
        require(caption.text.text() == label && caption.font.pixelSize() < preferred.pixelSize() &&
                    caption.text.size().width() <= space.width() &&
                    caption.text.size().height() <= space.height(),
                "shrink the full wrapped caption to fit below the cancel icon");
    }
}

void interactions() {
    using Action = GlobalShortcutAction;
    auto* keys = new Keys;
    GlobalShortcutManager shortcuts(
        std::unique_ptr<GlobalShortcutBackend>(keys), nullptr, [] { return false; },
        [] { return false; });
    shortcuts.initialize();
    require(shortcuts.state(Action::RadialMenu).shortcuts.isEmpty(),
            "radial shortcut starts unassigned");
    require(shortcuts.setShortcuts(Action::RadialMenu,
                                   {QStringLiteral("Ctrl+F8"), QStringLiteral("Ctrl+Esc")}) &&
                keys->trigger && keys->escapeTrigger,
            "register test chords, including one with Escape");
    const auto area = QGuiApplication::primaryScreen()->availableGeometry();
    QPointF pointer = area.center();
    RadialMenuController controller(shortcuts, nullptr, [&] { return pointer; });
    QObject::connect(&shortcuts, &GlobalShortcutManager::bindingActivated, &controller,
                     [&](Action action, int id) {
                         if (action == Action::RadialMenu)
                             controller.activateShortcut(id);
                     });
    QList<Action> actions;
    QList<quint64> ended;
    int shown = 0;
    QObject::connect(&controller, &RadialMenuController::actionRequested, [&](Action action) {
        require(popup() && !popup()->isVisible(), "menu hidden before quick action");
        actions.append(action);
    });
    QObject::connect(&controller, &RadialMenuController::showMainWindowRequested, [&] {
        require(!popup()->isVisible(), "menu hidden before main window activation");
        ++shown;
    });
    QObject::connect(&controller, &RadialMenuController::gestureEnded,
                     [&](quint64 id) { ended.append(id); });

    controller.openPicker();
    auto* wheel = popup();
    require(wheel && wheel->isVisible() && wheel->highlighted() == radial::outside,
            "opens neutral");
    const auto layout = radial::Layout::preferred(u"medium");
    click(*wheel, {0, 0});
    require(wheel->isVisible() && actions.isEmpty(), "outside click keeps the menu open");
    click(*wheel, layout.center());
    require(!wheel->isVisible() && actions.isEmpty(), "center click cancels");
    const std::array expectedActions{Action::Screenshot,
                                     Action::ScreenshotDelay,
                                     Action::ScreenshotPinToScreen,
                                     Action::ScreenshotOcr,
                                     Action::ScreenshotCopy,
                                     Action::PinClipboardContent,
                                     Action::RestoreLastClosedWindows,
                                     Action::ScreenRecord};
    for (int i = 0; i < static_cast<int>(expectedActions.size()); ++i) {
        controller.openPicker();
        click(*wheel, layout.polar(layout.radius * 0.60, 45 * i));
        require(actions.size() == i + 1 &&
                    actions.last() == expectedActions[static_cast<std::size_t>(i)],
                "fixed inner commands dispatch once");
    }
    controller.openPicker();
    click(*wheel, layout.itemCenter(12));
    require(wheel->isVisible() && shown == 0 && actions.size() == 8,
            "clicking an empty outer sector leaves the picker open");
    click(*wheel, layout.itemCenter(8));
    require(!wheel->isVisible() && shown == 1, "the top outer sector opens the main window");

    actions.clear();
    pointer = area.topLeft();
    keys->activate(keys->trigger);
    controller.pollInput();
    require(wheel->highlighted() == radial::outside,
            "edge clamping never arms an untouched sector");
    keys->modifier = keys->mainKey = false;
    controller.pollInput();
    require(!wheel->isVisible() && actions.isEmpty(), "stationary release cancels");
    pointer = area.center();
    keys->modifier = keys->mainKey = true;
    keys->activate(keys->trigger);
    pointer = wheel->mapToGlobal(layout.itemCenter(2));
    controller.pollInput();
    require(wheel->highlighted() == 2, "point at a command before pressing Escape");
    keys->escapeDown = true;
    controller.pollInput();
    keys->activate(keys->trigger);
    require(!wheel->isVisible() && actions.isEmpty(),
            "Escape cancels an armed command and ignores repeats of the held shortcut");
    keys->modifier = keys->mainKey = keys->escapeDown = false;
    controller.pollInput();
    require(actions.isEmpty(), "releasing the cancelled shortcut cannot commit");

    pointer = area.center();
    keys->modifier = keys->escapeDown = true;
    keys->activate(keys->escapeTrigger);
    pointer = wheel->mapToGlobal(layout.itemCenter(2));
    controller.pollInput();
    require(wheel->isVisible() && wheel->highlighted() == 2,
            "Escape can be part of the activating shortcut");
    keys->escapeDown = keys->modifier = false;
    controller.pollInput();
    require(actions == QList<Action>{Action::ScreenshotPinToScreen},
            "an Escape shortcut still commits when released");
    actions.clear();

    pointer = area.center();
    keys->modifier = keys->mainKey = true;
    keys->activate(keys->trigger);
    pointer = wheel->mapToGlobal(layout.polar(layout.radius * 0.60, 90));
    keys->mainKey = false;
    controller.pollInput();
    require(wheel->highlighted() == 2 && wheel->isVisible(),
            "releasing primary key while modifier held only highlights");
    keys->modifier = false;
    controller.pollInput();
    require(actions == QList<Action>{Action::ScreenshotPinToScreen}, "last modifier commits");
    pointer = area.center();
    keys->modifier = keys->mainKey = true;
    keys->activate(keys->trigger);
    click(*wheel, layout.polar(layout.radius * 0.60, 135));
    keys->activate(keys->trigger);
    require(!wheel->isVisible() && actions.size() == 2,
            "held-key click commits once and drains repeats");
    keys->modifier = keys->mainKey = false;
    controller.pollInput();
    require(actions.size() == 2, "draining release cannot invoke another action");
    keys->modifier = true;
    keys->activate(keys->trigger);
    pointer = wheel->mapToGlobal(QPointF(-10, -10));
    keys->modifier = false;
    controller.pollInput();
    require(!wheel->isVisible() && actions.size() == 2, "outside key release cancels");
    pointer = area.center();
    keys->mainKey = true;
    keys->activate(keys->trigger);
    keys->available = false;
    controller.pollInput();
    require(!wheel->isVisible() && actions.size() == 2, "loss of native input cancels");

    keys->available = true;
    const auto finishShortcutAt = [&](int slot) {
        pointer = area.center();
        keys->mainKey = true;
        keys->activate(keys->trigger);
        pointer = wheel->mapToGlobal(layout.itemCenter(slot));
        keys->mainKey = keys->modifier = false;
        controller.pollInput();
    };
    finishShortcutAt(12);
    require(!wheel->isVisible() && actions.size() == 2 && shown == 1,
            "releasing the shortcut over an empty outer sector cancels");
    finishShortcutAt(8);
    require(!wheel->isVisible() && shown == 2, "shortcut release selects the outer command");

    using Kind = GlobalMouseDragEvent::Kind;
    const auto drag = [&](Kind kind, quint64 id, QPointF pos) {
        controller.handleGesture({kind, id, settings::SettingsGlobalMouseAction::RadialMenu, pos,
                                  GlobalMouseCoordinateSpace::DesktopPoints});
    };
    drag(Kind::Begin, 1, pointer);
    const auto at = [&](int angle) {
        return wheel->mapToGlobal(layout.polar(layout.radius * 0.60, angle));
    };
    drag(Kind::Finish, 1, at(315));
    require(actions.last() == Action::ScreenRecord && actions.size() == 3 &&
                ended == QList<quint64>{1},
            "fast drag uses terminal position and releases ownership");
    drag(Kind::Begin, 2, pointer);
    drag(Kind::Update, 2, at(225));
    require(wheel->highlighted() == 5, "native move highlights a sector");
    drag(Kind::Cancel, 1, pointer);
    require(wheel->isVisible(), "late cancel cannot close the next gesture");
    drag(Kind::Finish, 2, at(270));
    drag(Kind::Finish, 2, at(45));
    require(actions.size() == 4 && actions.last() == Action::RestoreLastClosedWindows &&
                ended.last() == 2,
            "release supersedes the last hover and duplicate finish");
    drag(Kind::Begin, 3, pointer);
    drag(Kind::Update, 3, at(180));
    drag(Kind::Finish, 3, wheel->mapToGlobal(layout.center()));
    require(actions.size() == 4 && !wheel->isVisible(), "drag back to center cancels");
    drag(Kind::Begin, 4, pointer);
    drag(Kind::Cancel, 4, at(180));
    require(actions.size() == 4 && ended.last() == 4, "cancel releases gesture ownership");
    drag(Kind::Begin, 5, pointer);
    drag(Kind::Finish, 5, wheel->mapToGlobal(layout.itemCenter(15)));
    require(!wheel->isVisible() && actions.size() == 4 && shown == 2,
            "releasing a drag over an empty sector cancels");
    drag(Kind::Begin, 6, pointer);
    drag(Kind::Finish, 6, wheel->mapToGlobal(layout.itemCenter(8)));
    require(shown == 3, "drag release selects the outer command");

    const storage::RadialMenuSettings preferences;
    storage::RadialMenuLayout sparse;
    sparse[7] = storage::radialMenuMainWindowId();
    sparse[15] = globalShortcutConfigurationKey(Action::ScreenshotOcrCopy);
    require(shortcuts.state(Action::ScreenshotOcrCopy).shortcuts.isEmpty(),
            "custom tool has no keyboard binding");
    pointer = area.center();
    controller.openPicker();
    require(preferences.setLayout(sparse), "save a sparse wheel layout");
    click(*wheel, layout.itemCenter(0));
    require(actions.last() == Action::Screenshot,
            "an already-open picker uses its original snapshot");

    controller.openPicker();
    click(*wheel, layout.itemCenter(0));
    require(wheel->isVisible() && actions.last() == Action::Screenshot,
            "a cleared inner sector stays empty after reopening");
    click(*wheel, layout.itemCenter(15));
    require(!wheel->isVisible() && actions.last() == Action::ScreenshotOcrCopy,
            "the last outer sector invokes the saved action with no keyboard binding");
    actions.clear();
    finishShortcutAt(15);
    pointer = area.center();
    drag(Kind::Begin, 7, pointer);
    drag(Kind::Finish, 7, wheel->mapToGlobal(layout.itemCenter(15)));
    require(actions == QList<Action>{Action::ScreenshotOcrCopy, Action::ScreenshotOcrCopy},
            "shortcut and gesture releases both use the saved outer assignment");

    sparse[15].clear();
    require(preferences.setLayout(sparse), "clear the last outer sector");
    controller.openPicker();
    const auto outer = layout.itemCenter(15).toPoint();
    const auto image = wheel->grab().toImage();
    require(image.pixelColor(qRound(outer.x() * image.devicePixelRatio()),
                             qRound(outer.y() * image.devicePixelRatio()))
                    .alpha() == 0,
            "the empty outer ring disappears");
    click(*wheel, layout.itemCenter(7));
    require(!wheel->isVisible() && shown == 4,
            "the main interface command can move to the inner ring without moving its center");
#if SNOW_SHOT_ENABLE_EXTENDED_FEATURES && SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    const storage::ExtendedFeaturesSettings extended;
    const bool wasTranslationEnabled = extended.translationPageEnabled();
    sparse[15] = globalShortcutConfigurationKey(Action::TranslateSelectedText);
    require(preferences.setLayout(sparse) && extended.setTranslationPageEnabled(false),
            "save a translation sector while the translation page is disabled");
    actions.clear();
    controller.openPicker();
    click(*wheel, layout.itemCenter(15));
    require(wheel->isVisible() && wheel->toolAt(15).isEmpty() && actions.isEmpty(),
            "the disabled translation sector is unavailable");
    require(extended.setTranslationPageEnabled(true) && wheel->toolAt(15) == sparse[15],
            "enabling translation makes the saved sector available in an open picker");
    require(extended.setTranslationPageEnabled(false) && wheel->toolAt(15).isEmpty() &&
                preferences.layout() == sparse,
            "disabling translation again preserves the saved assignment");
    require(extended.setTranslationPageEnabled(true), "enable translation before selecting it");
    click(*wheel, layout.itemCenter(15));
    require(!wheel->isVisible() && actions == QList<Action>{Action::TranslateSelectedText},
            "the restored sector dispatches translation");
    require(extended.setTranslationPageEnabled(wasTranslationEnabled),
            "restore the original translation setting");
#endif
    require(preferences.setLayout(storage::defaultRadialMenuLayout()),
            "restore the default wheel layout");
    for (const auto& name :
         {QStringLiteral("small"), QStringLiteral("large"), QStringLiteral("medium")}) {
        require(preferences.setButtonSize(name), "save a wheel button size");
        const auto resized = radial::Layout::preferred(name);
        controller.openPicker();
        require(wheel->width() == resized.diameter(), "the next picker uses the saved size");
        wheel->trackPointer(wheel->mapToGlobal(resized.polar(resized.hub() + 1, 0)));
        require(wheel->highlighted() == 0, "the resized tool is selectable next to Cancel");
        const auto actionCount = actions.size();
        click(*wheel, resized.polar(resized.hub() - 1, 0));
        require(!wheel->isVisible() && actions.size() == actionCount,
                "the resized cancel button closes the picker without invoking a tool");
    }
}

void requireSmoothRim(RadialMenuPopup& wheel, const radial::Layout& layout, const QImage& painted) {
    // grab() ignores the window mask. render() applies it, just like the native surface.
    const qreal dpr = painted.devicePixelRatio();
    QImage masked(painted.size(), QImage::Format_ARGB32_Premultiplied);
    masked.setDevicePixelRatio(dpr);
    masked.fill(Qt::transparent);
    wheel.render(&masked);
    const QPointF center = layout.center() * dpr;
    const qreal bandStart = (layout.radius - 2) * dpr;
    int blended = 0;
    for (int y = 0; y < painted.height(); ++y) {
        for (int x = 0; x < painted.width(); ++x) {
            const auto offset = QPointF(x + 0.5, y + 0.5) - center;
            if (QPointF::dotProduct(offset, offset) < bandStart * bandStart)
                continue;
            const int alpha = qAlpha(painted.pixel(x, y));
            require(qAlpha(masked.pixel(x, y)) == alpha,
                    "the native input mask preserves every antialiased pixel on the outer rim");
            if (alpha > 0 && alpha < 255)
                ++blended;
        }
    }
    require(blended > painted.width() && qAlpha(masked.pixel(0, 0)) == 0,
            "the circular silhouette blends into fully transparent corners");
}

void requireHighlightedHubArc(const QImage& frame, const radial::Layout& layout, int slot,
                              const styles::ThemeColorScheme& theme) {
    const auto distance = [](QColor a, QColor b) {
        return std::abs(a.red() - b.red()) + std::abs(a.green() - b.green()) +
               std::abs(a.blue() - b.blue());
    };
    for (const int angle : {-12, 0, 12}) {
        const auto point = layout.polar(layout.hub(), slot * radial::sectorDegrees + angle) *
                           frame.devicePixelRatio();
        const QPoint pixel(qFloor(point.x()), qFloor(point.y()));
        bool visible = false;
        for (int y = -1; y <= 1; ++y)
            for (int x = -1; x <= 1; ++x) {
                const auto color = frame.pixelColor(pixel + QPoint(x, y));
                visible |= distance(color, theme.map.colorPrimary) <
                           distance(color, theme.map.colorBorder);
            }
        require(visible, "the highlighted sector owns the shared border against the cancel area");
    }
}

void borderCoverage() {
    auto theme = styles::ThemeManager::instance().themeColorScheme();
    auto& colors = theme.map;
    colors.colorBgContainer = colors.colorBgElevated = colors.colorBgLayout = Qt::white;
    colors.colorPrimaryBg = colors.colorPrimaryBgHover = Qt::white;
    colors.colorBorder = Qt::black;
    colors.colorPrimary = Qt::blue;

    // Against a white face, the green channel measures coverage for black and blue
    // equally. Any leftover gray below the blue stroke also darkens its blue channel.
    const auto checkEdge = [](const QImage& neutral, const QImage& active, QPointF location) {
        const qreal dpr = neutral.devicePixelRatio();
        const QPoint center = (location * dpr).toPoint();
        const int extent = qCeil(1.5 * dpr);
        int neutralCoverage = 0;
        int activeCoverage = 0;
        for (int y = std::max(0, center.y() - extent);
             y <= std::min(center.y() + extent, active.height() - 1); ++y) {
            for (int x = std::max(0, center.x() - extent);
                 x <= std::min(center.x() + extent, active.width() - 1); ++x) {
                const auto pixel = active.pixel(x, y);
                require(qBlue(pixel) >= 252, "no gray outline remains underneath an active edge");
                neutralCoverage += 255 - qGreen(neutral.pixel(x, y));
                activeCoverage += 255 - qGreen(pixel);
            }
        }
        require(neutralCoverage > 255 &&
                    std::abs(activeCoverage - neutralCoverage) <= neutralCoverage / 12,
                "active and gray edges have the same antialiased stroke width");
    };

    for (const qreal dpr : {1.0, 1.5, 2.0}) {
        for (bool showOuter : {false, true}) {
            auto layout = radial::Layout::preferred(u"medium");
            layout.outerRingVisible = showOuter;
            const int size = layout.diameter();
            radial::Renderer renderer;
            renderer.prepare(layout, {}, theme, QApplication::font(), dpr, 0);
            const auto frame = [&](radial::Highlight highlight) {
                QImage image(qRound(size * dpr), qRound(size * dpr),
                             QImage::Format_ARGB32_Premultiplied);
                image.setDevicePixelRatio(dpr);
                image.fill(Qt::white);
                QPainter painter(&image);
                renderer.paint(painter, highlight);
                painter.end();
                return image;
            };
            const auto neutralHub = frame({});
            const auto activeHub = frame({.hovered = radial::cancel});
            for (int sector = 0; sector < radial::sectorsPerRing; ++sector)
                checkEdge(neutralHub, activeHub, layout.polar(layout.hub(), sector * 45));

            for (int slot = 0; slot < layout.ringCount() * radial::sectorsPerRing; ++slot) {
                const int ring = radial::Layout::ringOf(slot);
                const auto angle = radial::sectorDegrees * (slot % radial::sectorsPerRing);
                const auto inner = layout.ringBoundary(ring);
                const auto outer = layout.ringBoundary(ring + 1);
                const auto neutral = frame({.hovered = slot});
                const auto active = frame({.hovered = slot, .allowEmpty = true});
                for (const auto r : {inner, outer}) {
                    checkEdge(neutral, active, layout.polar(r, angle));
                    const auto other = (layout.polar(r, angle + 180) * dpr).toPoint();
                    const auto delta = qGreen(neutral.pixel(other)) - qGreen(active.pixel(other));
                    require(std::abs(delta) <= 3,
                            "a highlight leaves the gray outlines in other sectors in place");
                }
                const qreal halfSector = radial::sectorDegrees * 0.5;
                for (const auto edge : {angle - halfSector, angle + halfSector})
                    checkEdge(neutral, active, layout.polar((inner + outer) * 0.5, edge));
            }
        }
    }
}

void releaseHiddenMenu() {
    RadialMenuPopup wheel;
    auto* timer = wheel.findChild<QTimer*>(QStringLiteral("radialMenuReleaseTimer"));
    auto* screen = QGuiApplication::primaryScreen();
    const auto open = [&] {
        wheel.openAt(screen->availableGeometry().center(), *screen,
                     storage::defaultRadialMenuLayout(), 7, false);
        QApplication::processEvents();
    };
    open();
    const auto frame = wheel.grab().toImage();
    const auto id = wheel.internalWinId();
    wheel.dismiss();
    require(timer && timer->isActive() && id && wheel.internalWinId() == id,
            "dismissal preserves the menu ID for the dispatched action");
    open();
    require(!timer->isActive(), "a rapid reopen cancels idle cleanup");
    wheel.dismiss();
    timer->setInterval(0);
    QApplication::processEvents();
    require(!timer->isActive() && wheel.isHidden() &&
                (!wheel.backingStore() || wheel.backingStore()->size().isEmpty()),
            "an idle menu must release its backing pixels");
    if (QGuiApplication::platformName() == QStringLiteral("offscreen"))
        require(wheel.internalWinId() == id, "the offscreen menu reuses its native surface");
    open();
    require(wheel.grab().toImage() == frame, "reopening an idle menu rebuilds the same frame");
    wheel.dismiss();
}

void appearance() {
    auto& theme = styles::ThemeManager::instance();
    RadialMenuPopup wheel;
    auto* screen = QGuiApplication::primaryScreen();
    const auto pos = screen->availableGeometry().center();
    for (auto mode : {styles::ThemeMode::Light, styles::ThemeMode::Dark}) {
        theme.setThemeMode(mode);
        wheel.openAt(pos, *screen, storage::defaultRadialMenuLayout(), 7, false);
        require(wheel.size() == QSize(290, 290), "use medium at the default text size");
        const auto layout = radial::Layout::preferred(u"medium");
        const auto neutral = wheel.grab().toImage();
        requireSmoothRim(wheel, layout, neutral);
        const auto sample = [](const QImage& frame, QPointF point) {
            return frame.pixelColor((point * frame.devicePixelRatio()).toPoint());
        };
        const auto halfOpacity = [](const QColor& actual, const QColor& full) {
            return full.alpha() > 0 && std::abs(actual.alpha() * 2 - full.alpha()) <= 2;
        };
        const auto inner = layout.polar(layout.radius * 0.58, 55);
        const auto outer = layout.polar(layout.radius * 0.88, 12);
        const auto hub = layout.center() + QPointF(layout.hub() * 0.7, 0);
        wheel.trackPointer(wheel.mapToGlobal(inner));
        const auto onInner = wheel.grab().toImage();
        require(wheel.highlighted() == 1 && sample(onInner, inner) != sample(neutral, inner) &&
                    sample(onInner, inner).alpha() == sample(neutral, inner).alpha() &&
                    halfOpacity(sample(onInner, outer), sample(neutral, outer)) &&
                    sample(onInner, hub).alpha() == sample(neutral, hub).alpha(),
                "hovering the inner ring dims the complete outer ring and keeps the hub opaque");
        const qreal dpr = neutral.devicePixelRatio();
        const QPoint iconCenter = (layout.itemCenter(8) * dpr).toPoint();
        const int extent = qRound(12 * dpr);
        for (int y = -extent; y <= extent; ++y)
            for (int x = -extent; x <= extent; ++x) {
                const auto pixel = iconCenter + QPoint(x, y);
                require(halfOpacity(onInner.pixelColor(pixel), neutral.pixelColor(pixel)),
                        "inactive ring icons fade with their background");
            }
        require(wheel.accessibleDescription().contains(QStringLiteral("7")),
                "delay label uses the actual seconds");

        for (int slot = 0; slot < radial::sectorsPerRing; ++slot) {
            wheel.trackPointer(wheel.mapToGlobal(layout.itemCenter(slot)));
            requireHighlightedHubArc(wheel.grab().toImage(), layout, slot,
                                     theme.themeColorScheme());
        }
        for (const int slot : {8, 11}) {
            wheel.trackPointer(wheel.mapToGlobal(layout.itemCenter(slot)));
            const auto onOuter = wheel.grab().toImage();
            if (slot == 8)
                requireSmoothRim(wheel, layout, onOuter);
            require(wheel.highlighted() == (slot == 8 ? 8 : radial::outside) &&
                        sample(onOuter, outer).alpha() == sample(neutral, outer).alpha() &&
                        halfOpacity(sample(onOuter, inner), sample(neutral, inner)),
                    "the outer ring controls opacity even over an unassigned sector");
        }
        for (const auto neutralPoint : {layout.center(), QPointF(-12, -12)}) {
            wheel.trackPointer(wheel.mapToGlobal(layout.itemCenter(8)));
            wheel.trackPointer(wheel.mapToGlobal(neutralPoint));
            const auto restored = wheel.grab().toImage();
            require(sample(restored, inner) == sample(neutral, inner) &&
                        sample(restored, outer) == sample(neutral, outer),
                    "center and outside restore both rings to their original opacity");
        }
        wheel.hide();
    }
    for (const auto& lang : {QStringLiteral("en_US"), QStringLiteral("zh_CN"),
                             QStringLiteral("zh_TW"), QStringLiteral("ru")}) {
        QTranslator translator;
        require(translator.load(QStringLiteral(":/i18n/snow_shot_%1.qm").arg(lang)),
                "load supported catalog");
        QApplication::installTranslator(&translator);
        QApplication::processEvents();
        wheel.openAt(pos, *screen, storage::defaultRadialMenuLayout(), 7, false);
        static_cast<void>(wheel.grab());
        const auto layout = radial::Layout::preferred(u"medium");
        wheel.trackPointer(wheel.mapToGlobal(layout.polar(layout.radius * 0.6, 225)));
        const QString name = QCoreApplication::translate("SettingsCatalog", "Wheel menu");
        require(wheel.accessibleName() == name &&
                    (lang == QStringLiteral("en_US") || name != QStringLiteral("Wheel menu")) &&
                    wheel.accessibleDescription() ==
                        QCoreApplication::translate("SettingsCatalog",
                                                    "Pin clipboard content to screen"),
                "translated center caption and menu name");
        wheel.trackPointer(wheel.mapToGlobal(layout.itemCenter(8)));
        require(wheel.accessibleDescription() ==
                    QCoreApplication::translate("SettingsCatalog", "Show main interface"),
                "outer sectors use the same translated caption as inner sectors");
        wheel.hide();
        QApplication::removeTranslator(&translator);
    }
}
#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
#ifdef Q_OS_WIN
void nativeAlwaysOnTopSelection() {
    using namespace snow_shot::platform::windows;
    auto tools = storage::RadialMenuLayout{};
    tools[0] =
        globalShortcutConfigurationKey(GlobalShortcutAction::ToggleWindowUnderCursorAlwaysOnTop);
    require(storage::RadialMenuSettings().setLayout(tools), "configure a Windows wheel action");
    GlobalShortcutManager shortcuts;
    RadialMenuController controller(shortcuts);
    int selections = 0;
    QPoint selectedPoint;
    WId selectedWheel = 0;
    QObject::connect(&controller, &RadialMenuController::toggleWindowAlwaysOnTopRequested,
                     [&](QPoint point, WId wheel) {
                         require(popup() && !popup()->isVisible(),
                                 "the wheel is hidden before the native point is used");
                         ++selections;
                         selectedPoint = point;
                         selectedWheel = wheel;
                     });
    const QPoint originalCursor = QCursor::pos();
    for (auto* screen : QGuiApplication::screens()) {
        const QRect area = screen->availableGeometry();
        const QPoint center = area.center();
        QWidget underlay(nullptr, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
        underlay.setGeometry(radial::Layout::placement(center, area, 360));
        underlay.show();
        const auto target = reinterpret_cast<HWND>(underlay.winId());
        for (const bool topmost : {true, false}) {
            underlay.raise();
            QCursor::setPos(center);
            controller.openPicker();
            auto* wheel = popup();
            require(wheel && wheel->isVisible(), "open the wheel above the Windows test window");
            auto geometry = radial::Layout::preferred(u"medium");
            geometry.outerRingVisible = false;
            const QPointF clickPosition = geometry.itemCenter(0);
            const WId wheelId = wheel->internalWinId();
            POINT native{qRound(clickPosition.x() * wheel->devicePixelRatioF()),
                         qRound(clickPosition.y() * wheel->devicePixelRatioF())};
            require(ClientToScreen(reinterpret_cast<HWND>(wheelId), &native),
                    "map the selection through Windows client coordinates");
            const QPoint expected(native.x, native.y);
            require(WindowFromPhysicalPoint(native) == reinterpret_cast<HWND>(wheelId),
                    "the wheel covers the target at the selection point");
            QCursor::setPos(area.topLeft());
            const int previousSelections = selections;
            click(*wheel, clickPosition);
            require(selections == previousSelections + 1 && selectedWheel == wheelId &&
                        (selectedPoint - expected).manhattanLength() <= 2,
                    "the release point follows the wheel monitor even after the pointer moves");
            require(((GetWindowLongPtrW(target, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0) == topmost,
                    "the window starts with the expected topmost state");
            require(toggleWindowAtPointAlwaysOnTop(selectedPoint, selectedWheel) ==
                            WindowAlwaysOnTopResult::ChangeRequested &&
                        ((GetWindowLongPtrW(target, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0) != topmost,
                    "the native toggle changes the window beneath the dismissed wheel");
        }
    }
    QCursor::setPos(originalCursor);
}
#endif

bool nativeHit(QWidget& widget, QPoint global) {
#ifdef Q_OS_MACOS
    const auto point =
        NSMakePoint(global.x(), NSMaxY(NSScreen.screens.firstObject.frame) - global.y());
    auto* window = reinterpret_cast<NSView*>(widget.internalWinId()).window;
    return window && window.windowNumber > 0 &&
           [NSWindow windowNumberAtPoint:point belowWindowWithWindowNumber:0] ==
               window.windowNumber;
#else
    const HWND window = reinterpret_cast<HWND>(widget.winId());
    const QPoint local = widget.mapFromGlobal(global);
    POINT point{qRound(local.x() * widget.devicePixelRatioF()),
                qRound(local.y() * widget.devicePixelRatioF())};
    ClientToScreen(window, &point);
    return WindowFromPoint(point) == window;
#endif
}

void nativeSurfaces() {
    auto* screen = QGuiApplication::primaryScreen();
    auto center = screen->availableGeometry().center();
    QWidget underlay(nullptr, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
    underlay.setGeometry(radial::Layout::placement(center, screen->availableGeometry(), 420));
    underlay.setAutoFillBackground(true);
    underlay.show();
    underlay.raise();
    RadialMenuPopup menu;
    for (bool recording : {false, true}) {
#ifdef Q_OS_MACOS
        if (recording)
            snow_shot::platform::configureScreenRecordingToolbarWindow(&underlay);
        else
            snow_shot::platform::configureScreenshotOverlayWindow(&underlay);
#else
        Q_UNUSED(recording);
#endif
        menu.openAt(center, *screen, storage::defaultRadialMenuLayout(), 3, false);
        const auto layout = radial::Layout::preferred(u"medium");
        const auto corner = menu.mapToGlobal(QPoint(4, 4));
        const auto inner = menu.mapToGlobal(QPoint(menu.width() / 2, menu.height() / 5));
        QElapsedTimer waiting;
        waiting.start();
        while (waiting.elapsed() < 2500 &&
               !(nativeHit(menu, inner) && nativeHit(underlay, corner))) {
            QApplication::processEvents();
            QThread::msleep(2);
        }
        require(nativeHit(menu, inner), "native menu sits above capture and recording surfaces");
        require(nativeHit(underlay, corner),
                "native hit testing passes through the transparent corner");
        for (const int angle : {45, 135, 225, 315}) {
            const auto inside = menu.mapToGlobal(layout.polar(layout.radius - 2, angle)).toPoint();
            const auto outside = menu.mapToGlobal(layout.polar(layout.radius + 4, angle)).toPoint();
            require(nativeHit(menu, inside) && nativeHit(underlay, outside),
                    "native input follows the circular rim on every diagonal");
        }
        require(QApplication::activeWindow() != &menu, "opening the menu preserves focus");
        const QPoint outer = menu.mapToGlobal(layout.itemCenter(8)).toPoint();
        menu.trackPointer(inner);
        QApplication::processEvents();
        require(nativeHit(menu, outer), "a dimmed outer sector still receives native input");
        menu.dismiss();
        require(!menu.windowHandle()->isVisible(), "dismissal hides the window immediately");
        // WindowServer publishes hit-test snapshots on a compositor frame boundary.
        QDeadlineTimer deadline(2500);
        while (!nativeHit(underlay, inner) && !deadline.hasExpired()) {
            QApplication::processEvents();
            QThread::msleep(2);
        }
        require(nativeHit(underlay, inner), "the revealed window receives native input");
    }
}
#endif
} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QTemporaryDir dir;
    auto& store = storage::ApplicationStorage::instance();
    require(store.initialize({dir.filePath(QStringLiteral("bin")), dir.path()}).success,
            "initialize isolated settings");
    styles::ThemeManager::instance().initialize(app);
#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
    if (app.arguments().contains(QStringLiteral("--native"))) {
        nativeSurfaces();
#ifdef Q_OS_WIN
        nativeAlwaysOnTopSelection();
#endif
    } else
#endif
    {
        geometry();
        captions();
        interactions();
        borderCoverage();
        releaseHiddenMenu();
        appearance();
    }
    store.shutdown();
    return 0;
}
