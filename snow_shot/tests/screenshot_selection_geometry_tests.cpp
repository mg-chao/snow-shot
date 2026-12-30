#include "snow_shot/presentation/screenshotexportnaming.h"
#include "snow_shot/presentation/screenshotlivewindowrequest.h"
#include "snow_shot/platform/windows/monitorgeometry.h"
#include "snow_shot/presentation/historypinplacement.h"
#include "snow_shot/presentation/screenshotdisplaysession.h"
#include "snow_shot/presentation/screenshotgeometry.h"
#include "snow_shot/presentation/screenshotinteractionstate.h"
#include "snow_shot/presentation/screenshotresultcompositor.h"
#include "snow_shot/presentation/screenshotselectionpin.h"
#include "snow_shot/presentation/screenshotselectionmodel.h"
#include "snow_shot/presentation/screenshotstartupcontext.h"
#include "snow_shot/storage/capturehistorytypes.h"
#include "../src/presentation/toolbar/screenshottoolbarplacement.h"
#include "../src/presentation/capture/scrollingselectionmovement.h"
#include "../src/platform/screenshotwindownamereader_p.h"

#include <QGuiApplication>
#include <QRectF>
#include <QRegion>
#include <QScreen>

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <optional>
#include <utility>

namespace {
constexpr qreal kMinimumSelectionSize = 10.0;
constexpr qreal kExpectedAspectRatio = 0.5;
constexpr qreal kComparisonTolerance = 0.0001;

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

void exportWindowLookupUsesSelectionCenter() {
    const QList<QRect> bounds{{-700, 120, 500, 400}, {0, 0, 800, 600}};
    require(screenshotScreenNameForRegion(QRect(-230, 200, 30, 20), bounds) ==
                    QStringLiteral("Display-1") &&
                screenshotScreenNameForRegion(QRect(0, 200, 30, 20), bounds) ==
                    QStringLiteral("Display-2") &&
                screenshotScreenNameForRegion(QRect(-201, 200, 202, 20), bounds) ==
                    QStringLiteral("Multi") &&
                screenshotScreenNameForRegion(QRect(-200, 200, 200, 20), bounds).isEmpty(),
            "screen names respect negative origins, exact edges, gaps and spanning selections");
    ScreenshotDisplaySession displays;
    CapturedDisplayModel display;
    display.active = true;
    display.canvasRect = QRect(0, 0, 1600, 1200);
    display.physicalRect = QRect(-1600, -1200, 1600, 1200);
    display.logicalRect = QRect(-800, -600, 800, 600);
    displays.appendDisplay(display);
    ScreenshotGeometryMapper geometry;
    const std::uintptr_t excluded[] = {12, 34};
    int calls = 0;
    int applicationNameReads = 0;
    int windowNameReads = 0;
    QPointF hit;
    snow_shot::storage::ScreenshotWindowNameFields requestedFields;
    const snow_shot::storage::ScreenshotExportContext expected{QStringLiteral("App"),
                                                               QStringLiteral("Title")};
    const auto lookup = [&](const QPointF& point, std::span<const std::uintptr_t> ids,
                            snow_shot::storage::ScreenshotWindowNameFields fields) {
        ++calls;
        hit = point;
        requestedFields = fields;
        require(ids.size() == 2 && ids[0] == 12 && ids[1] == 34,
                "native lookup must receive the capture overlay exclusions");
        return snow_shot::platform::detail::readScreenshotWindowNames(
            fields,
            [&] {
                ++applicationNameReads;
                return expected.applicationName;
            },
            [&] {
                ++windowNameReads;
                return expected.windowName;
            });
    };
    const QRect selection(200, 100, 400, 200);
    require(screenshotWindowNamesForExport({}, QStringLiteral("{HOME}/{SCREEN}-{YYYY}"), selection,
                                           displays, geometry, excluded, lookup) ==
                    snow_shot::storage::ScreenshotExportContext{} &&
                calls == 0 && applicationNameReads == 0 && windowNameReads == 0,
            "templates without window variables must perform no window lookup");
    const auto names =
        screenshotWindowNamesForExport(QStringLiteral("/{AN}"), QStringLiteral("{WN}-{AN}"),
                                       selection, displays, geometry, excluded, lookup);
    require(names == expected && calls == 1 && hit == QPointF(-1200, -1000) &&
                requestedFields == snow_shot::storage::ScreenshotWindowNameFields{true, true} &&
                applicationNameReads == 1 && windowNameReads == 1,
            "both names must come from one lookup at the selection center in native pixels");
    displays.displayAt(0).canvasUsesPoints = true;
    require(screenshotWindowNamesForExport({}, QStringLiteral("{WN}"), selection, displays,
                                           geometry, excluded, lookup) ==
                    snow_shot::storage::ScreenshotExportContext{{}, expected.windowName} &&
                hit == QPointF(-600, -500) &&
                requestedFields == snow_shot::storage::ScreenshotWindowNameFields{false, true} &&
                applicationNameReads == 1 && windowNameReads == 2,
            "title-only exports must preserve point mapping without reading application metadata");
    require(
        screenshotWindowNamesForExport(QStringLiteral("/{AN}/{AN}"), {}, selection, displays,
                                       geometry, excluded, lookup) ==
                snow_shot::storage::ScreenshotExportContext{expected.applicationName, {}} &&
            requestedFields == snow_shot::storage::ScreenshotWindowNameFields{true, false} &&
            applicationNameReads == 2 && windowNameReads == 2,
        "application-only directories must read the application once without reading the title");
    require(screenshotWindowNamesForExport(QStringLiteral("/{WN}"), QStringLiteral("{WN}-{WN}"),
                                           selection, displays, geometry, excluded, lookup) ==
                    snow_shot::storage::ScreenshotExportContext{{}, expected.windowName} &&
                applicationNameReads == 2 && windowNameReads == 3,
            "repeated title variables across both templates must share one title read");
    const int before = calls;
    require(screenshotWindowNamesForExport({}, QStringLiteral("{an}-{wn}-{YYYY}"), selection,
                                           displays, geometry, excluded, lookup) ==
                    snow_shot::storage::ScreenshotExportContext{} &&
                calls == before,
            "lowercase lookalikes must not request native metadata");
    require(screenshotWindowNamesForExport({}, QStringLiteral("{AN}"), QRect(2000, 0, 20, 20),
                                           displays, geometry, excluded, lookup) ==
                    snow_shot::storage::ScreenshotExportContext{} &&
                calls == before,
            "a selection center outside displays must not select a nearby window");
    displays.setImageSources({display});
    require(screenshotWindowNamesForExport({}, QStringLiteral("{AN}"), selection, displays,
                                           geometry, excluded, lookup) ==
                    snow_shot::storage::ScreenshotExportContext{} &&
                calls == before,
            "restored history must never query the current desktop");
    displays.clear();
    require(names == expected, "export metadata must survive capture teardown");
}

void liveWindowTargetingUsesCenterThenClockwiseCorners() {
    using snow_shot::presentation::LiveWindowTarget;
    ScreenshotDisplaySession displays;
    CapturedDisplayModel display;
    display.active = true;
    display.geometryResolved = true;
    display.physicalRect = QRect(-1600, -100, 1600, 1000);
    display.logicalRect = QRect(-1280, -80, 1280, 800);
    display.logicalToPhysicalScale = 1.25;
    displays.appendDisplay(display);
    ScreenshotGeometryMapper geometry;
    geometry.rebuild(displays);
    const QVector<quintptr> excluded{12, 34, 56};
    const QRect selection(10, 20, 70, 50);
    const QVector<QPoint> expected{QPoint(-1555, -55), QPoint(-1590, -80), QPoint(-1521, -80),
                                   QPoint(-1521, -31), QPoint(-1590, -31)};
    for (int hitIndex = 0; hitIndex < expected.size(); ++hitIndex) {
        QVector<QPoint> probes;
        const auto request = screenshotLiveWindowRequest(
            selection, displays, geometry, excluded,
            [&](const QPoint& point,
                const QVector<quintptr>& ids) -> std::optional<LiveWindowTarget> {
                require(ids == excluded, "every native probe receives the exact helper exclusions");
                probes.push_back(point);
                if (probes.size() - 1 != hitIndex)
                    return std::nullopt;
                return LiveWindowTarget{quintptr(100 + hitIndex), 1, {}, point};
            });
        require(request && request->target.nativeId == quintptr(100 + hitIndex) &&
                    request->nativeSelection == QRect(-1590, -80, 70, 50) &&
                    probes == expected.mid(0, hitIndex + 1),
                "center has priority; only failed points advance through clockwise corners");
    }
    int failed = 0;
    require(!screenshotLiveWindowRequest(selection, displays, geometry, excluded,
                                         [&](const QPoint&, const QVector<quintptr>&) {
                                             ++failed;
                                             return std::optional(LiveWindowTarget{});
                                         }) &&
                failed == 5,
            "zero native identities are invalid and every failed probe leaves no request");
    ScreenshotSelectionModel model;
    model.setSelectionRegion(
        ScreenshotRegionGeometry(QRegion(QRect(10, 20, 10, 10)).united(QRect(70, 60, 10, 10))));
    const auto originalRegion = model.selectionRegion();
    const auto request =
        screenshotLiveWindowRequest(model.pixelSelection(), displays, geometry, excluded,
                                    [](const QPoint& point, const QVector<quintptr>&) {
                                        return std::optional(LiveWindowTarget{100, 1, {}, point});
                                    });
    require(request && request->nativeSelection == QRect(-1590, -80, 70, 50) &&
                request->target.hitPoint == expected.first() &&
                model.selectionRegion() == originalRegion,
            "nonrectangular selections target their entire bounding rectangle without editing it");
    displays.setImageSources({display});
    require(!screenshotLiveWindowRequest(
                selection, displays, geometry, excluded,
                [](const QPoint&, const QVector<quintptr>&) {
                    require(false, "restored screenshot sources must not query current windows");
                    return std::optional<LiveWindowTarget>();
                }),
            "history image sources cannot accidentally pin current desktop content");
}

void liveWindowTargetingPreservesDesktopPointsAndDisplayGaps() {
    using snow_shot::presentation::LiveWindowTarget;
    ScreenshotDisplaySession displays;
    CapturedDisplayModel left;
    left.active = true;
    left.geometryResolved = true;
    left.canvasUsesPoints = true;
    left.physicalRect = QRect(-1200, -200, 2400, 1600);
    left.logicalRect = QRect(-1200, -200, 1200, 800);
    left.backingScale = 2;
    displays.appendDisplay(left);
    CapturedDisplayModel right = left;
    right.physicalRect = QRect(300, 100, 1000, 800);
    right.logicalRect = right.physicalRect;
    right.backingScale = 1;
    displays.appendDisplay(right);
    ScreenshotGeometryMapper geometry;
    geometry.rebuild(displays);
    QVector<QPoint> probes;
    const auto lookup = [&](const QPoint& point, const QVector<quintptr>&) {
        probes.push_back(point);
        return std::optional(LiveWindowTarget{100, 1, {}, point});
    };
    const auto request =
        screenshotLiveWindowRequest(QRect(100, 100, 200, 100), displays, geometry, {}, lookup);
    require(request && request->target.hitPoint == QPoint(-1000, -50) &&
                request->nativeSelection == QRect(-1100, -100, 200, 100) && probes.size() == 1,
            "Retina backing pixels must not alter native desktop-point selections or hit points");
    probes.clear();
    const auto gap =
        screenshotLiveWindowRequest(QRect(1250, 350, 100, 100), displays, geometry, {}, lookup);
    require(!gap && probes.isEmpty(), "display gaps must never probe a nearest display");
    const auto spanning =
        screenshotLiveWindowRequest(QRect(1150, 350, 400, 100), displays, geometry, {}, lookup);
    require(spanning && probes.size() == 1 && probes.first() == QPoint(-50, 150) &&
                spanning->nativeSelection == QRect(-50, 150, 400, 100),
            "a gap center falls back to a real corner while preserving the entire selection");
}

void requireAspectRatio(const QRectF& selection, const char* message) {
    require(selection.width() >= kMinimumSelectionSize &&
                selection.height() >= kMinimumSelectionSize,
            "locked resize should respect the minimum selection size");
    require(std::abs(selection.height() / selection.width() - kExpectedAspectRatio) <
                kComparisonTolerance,
            message);
}

void selectionRevisionTracksGeometryEffectsAndNoOpRestoration() {
    ScreenshotSelectionModel selection;
    require(selection.changeRevision() == 0, "new selections should start without changes");
    const QRectF rectangle(10, 20, 120, 80);
    require(selection.setSelectionRect(rectangle) && selection.changeRevision() > 0,
            "replacing geometry must invalidate selection browsing");
    auto revision = selection.changeRevision();
    require(!selection.setSelectionRect(rectangle) && selection.changeRevision() == revision,
            "unchanged rectangle geometry must preserve selection browsing");
    require(selection.setCornerRadius(8) && selection.changeRevision() > revision,
            "corner radius changes must invalidate selection browsing");
    revision = selection.changeRevision();
    require(!selection.setCornerRadius(8) && selection.changeRevision() == revision,
            "identical corner radius must preserve selection browsing");
    require(selection.setShadowWidth(12) && selection.changeRevision() > revision,
            "shadow width changes must invalidate selection browsing");
    revision = selection.changeRevision();
    require(!selection.setShadowWidth(12) && selection.changeRevision() == revision,
            "identical shadow width must preserve selection browsing");
    selection.setShadowColor(QColor(20, 40, 60, 100));
    require(selection.changeRevision() > revision,
            "shadow color changes must invalidate selection browsing");
    revision = selection.changeRevision();
    selection.setShadowColor(QColor(20, 40, 60, 100));
    require(selection.changeRevision() == revision,
            "identical shadow color must preserve selection browsing");

    const QRect bounds(0, 0, 400, 300);
    require(selection.applyParams(selection.params(bounds), bounds) &&
                selection.changeRevision() == revision,
            "restoring identical params must not invalidate selection browsing");
    require(!selection.applyParams(selection.params(bounds), {}) &&
                selection.changeRevision() == revision,
            "unavailable restoration bounds must preserve the revision");
    require(selection.adjustFromToolbar(0, 0, 0, 0, bounds, 1) &&
                selection.changeRevision() == revision,
            "an unchanged toolbar adjustment must preserve selection browsing");
    selection.setShadowColor({});
    require(selection.changeRevision() > revision,
            "sanitizing a changed shadow color must invalidate selection browsing");
    revision = selection.changeRevision();
    selection.setShadowColor({});
    require(selection.changeRevision() == revision,
            "repeating an invalid color with the same fallback must preserve browsing");
    selection.setSelectionRect(rectangle.translated(1, 0));
    selection.setSelectionRect(rectangle);
    require(selection.changeRevision() > revision,
            "modifying then restoring geometry must still invalidate selection browsing");
    revision = selection.changeRevision();
    require(selection.setAspectRatioLockEnabled(true, 1) && selection.changeRevision() > revision,
            "changing the selection aspect lock must invalidate browsing");
    revision = selection.changeRevision();
    require(!selection.setAspectRatioLockEnabled(true, 1) && selection.changeRevision() == revision,
            "an identical aspect lock must preserve browsing");
}

void selectionRevisionTracksRegionsAndIgnoresPresentationCaches() {
    ScreenshotSelectionModel selection;
    const ScreenshotRegionGeometry region(
        QRegion(QRect(10, 20, 20, 30)).united(QRect(60, 20, 20, 30)));
    selection.setSelectionRegion(region);
    auto revision = selection.changeRevision();
    selection.setSelectionRegion(region);
    require(selection.changeRevision() == revision,
            "an identical multi-region replacement must preserve selection browsing");
    selection.beginRegionOperation(ScreenshotSelectionModel::RegionOperation::Add);
    require(selection.changeRevision() > revision,
            "starting a region operation must invalidate selection browsing");
    selection.setSelectionRect(QRectF(90, 20, 20, 30));
    revision = selection.changeRevision();
    auto cached = selection;
    static_cast<void>(cached.selectionRegion());
    static_cast<void>(cached.selectionRegionForMarquee(QRectF(91, 20, 20, 30)));
    cached.beginMoveDrag(QPointF(90, 20));
    require(cached.changeRevision() == revision,
            "render caches and move anchors must not change the selection revision");
    selection = cached;
    require(selection.changeRevision() == revision,
            "assigning cache-only changes must preserve selection browsing");
    selection.commitRegionOperation();
    require(selection.changeRevision() > revision,
            "committing a region operation must invalidate selection browsing");
    revision = selection.changeRevision();
    selection.setRegionType(ScreenshotRegionType::Polyline);
    require(selection.changeRevision() > revision,
            "changing the region type must invalidate selection browsing");
    revision = selection.changeRevision();
    selection.setRegionType(ScreenshotRegionType::Polyline);
    require(selection.changeRevision() == revision,
            "an unchanged region type must preserve selection browsing");
    QPainterPath path;
    path.addRect(QRectF(20, 20, 40, 30));
    const auto draft = ScreenshotRegionGeometry::fromPath(path, ScreenshotRegionType::Polyline);
    const QVector<QPointF> vertices{{20, 20}, {60, 20}, {60, 50}};
    selection.setDraftRegion(draft, vertices);
    require(selection.changeRevision() > revision,
            "creating a custom-region draft must invalidate selection browsing");
    revision = selection.changeRevision();
    selection.setDraftRegion(draft, vertices);
    require(selection.changeRevision() == revision,
            "an identical draft must preserve selection browsing");
    selection.setDraftRegion(draft, {{20, 20}, {60, 20}, {60, 50}, {20, 50}});
    require(selection.changeRevision() > revision,
            "editing draft vertices must invalidate browsing even with unchanged bounds");
}

void selectionRevisionAssignmentsRemainOwnedByTheDestination() {
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(10, 20, 120, 80));
    auto stale = selection;
    require(stale.changeRevision() == selection.changeRevision(),
            "candidate construction should preserve its source revision");
    require(selection.setCornerRadius(8), "seed a changed live selection");
    require(stale.setShadowWidth(12), "seed an independently changed candidate");
    require(stale.changeRevision() == selection.changeRevision(),
            "independent candidate changes should exercise a revision collision");
    auto revision = selection.changeRevision();
    selection = stale;
    require(selection.changeRevision() > revision && selection.cornerRadius() == 0 &&
                selection.shadowWidth() == 12,
            "candidate assignment must advance the destination despite matching revisions");
    revision = selection.changeRevision();
    selection = stale;
    require(selection.changeRevision() == revision,
            "identical candidate assignment must preserve the destination revision");
    selection = std::move(stale);
    require(selection.changeRevision() == revision,
            "identical move assignment must preserve the destination revision");
    auto replacement = selection;
    require(replacement.setCornerRadius(9), "seed a changed move candidate");
    selection = std::move(replacement);
    require(selection.changeRevision() > revision,
            "changed move assignment must advance the destination revision");
    revision = selection.changeRevision();
    selection.reset();
    require(selection.changeRevision() > revision && !selection.hasPixelSelection(),
            "resetting selection state must advance rather than clear the revision");
    revision = selection.changeRevision();
    selection.reset();
    require(selection.changeRevision() == revision,
            "resetting an already empty selection must preserve its revision");
}

void interactionRevisionTracksSelectionReentryAndGestureBoundaries() {
    ScreenshotInteractionState interaction;
    auto revision = interaction.selectionModeRevision();
    interaction.beginCapture();
    require(interaction.selectionModeRevision() > revision,
            "new captures must invalidate selection browsing");
    revision = interaction.selectionModeRevision();
    interaction.enterOverlayVisible(true);
    require(interaction.selectionModeRevision() > revision,
            "entering initial smart selection must invalidate selection browsing");
    revision = interaction.selectionModeRevision();
    interaction.confirmSelection();
    interaction.setMoveTool(true, false);
    interaction.setCanvasTool(ScreenshotActiveTool::Shape);
    interaction.confirmSelection();
    require(interaction.editing() && interaction.activeTool() == ScreenshotActiveTool::Shape,
            "confirming new selection geometry must preserve the active editor");
    require(interaction.selectionModeRevision() == revision,
            "history confirmation and drawing-tool changes must preserve selection browsing");
    require(!interaction.enterSelectionDrag(ScreenshotSelectionDragMode::None) &&
                interaction.selectionModeRevision() == revision,
            "a rejected selection gesture must preserve selection browsing");
    require(interaction.enterSelectionDrag(ScreenshotSelectionDragMode::Right) &&
                interaction.selectionModeRevision() > revision,
            "starting a selection edit must invalidate browsing before geometry changes");
    revision = interaction.selectionModeRevision();
    require(interaction.enterSelectionDrag(ScreenshotSelectionDragMode::All) &&
                interaction.selectionModeRevision() == revision,
            "rebasing an active selection gesture must retain its revision");
    interaction.finishDrag();
    interaction.confirmSelection();
    require(interaction.selectionModeRevision() == revision && interaction.editing() &&
                interaction.activeTool() == ScreenshotActiveTool::Shape,
            "finishing and confirming selection edits must restore the editor and preserve its "
            "revision");
    interaction.returnToSelectionMode(true);
    require(interaction.selectionModeRevision() > revision,
            "returning to smart framing must invalidate browsing without a geometry change");
    revision = interaction.selectionModeRevision();
    interaction.returnToSelectionMode(false);
    require(interaction.selectionModeRevision() > revision,
            "returning to manual selection must invalidate selection browsing");
    revision = interaction.selectionModeRevision();
    interaction.setMoveTool(false, false);
    require(interaction.selectionModeRevision() > revision,
            "arming selection without existing geometry must invalidate selection browsing");
    revision = interaction.selectionModeRevision();
    interaction.enterScrollingCapture();
    require(interaction.selectionModeRevision() > revision,
            "entering scrolling capture must invalidate selection browsing");
    revision = interaction.selectionModeRevision();
    interaction.enterScrollingCapture();
    require(interaction.selectionModeRevision() == revision,
            "unchanged scrolling mode must preserve its revision");
    interaction.reset();
    require(interaction.selectionModeRevision() > revision,
            "retiring a capture must advance rather than clear the selection-mode revision");
}

QRectF lockedDragResult(ScreenshotSelectionDragMode dragMode, const QPointF& originPosition,
                        const QPointF& position,
                        const QRectF& bounds = QRectF(0.0, 0.0, 800.0, 600.0)) {
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(100.0, 100.0, 200.0, 100.0));
    selection.toggleAspectRatioLock(kMinimumSelectionSize);
    require(selection.aspectRatioLocked(), "selection should enable its aspect lock");
    selection.beginMoveDrag(originPosition);
    return selection.selectionRectForDrag(dragMode, position, bounds, kMinimumSelectionSize);
}

void lockedAspectRatioAppliesToEveryResizeHandle() {
    struct DragCase {
        ScreenshotSelectionDragMode dragMode;
        QPointF originPosition;
        QPointF position;
    };
    const DragCase cases[] = {
        {ScreenshotSelectionDragMode::TopLeft, QPointF(100.0, 100.0), QPointF(40.0, 60.0)},
        {ScreenshotSelectionDragMode::Top, QPointF(200.0, 100.0), QPointF(200.0, 50.0)},
        {ScreenshotSelectionDragMode::TopRight, QPointF(300.0, 100.0), QPointF(360.0, 60.0)},
        {ScreenshotSelectionDragMode::Right, QPointF(300.0, 150.0), QPointF(350.0, 150.0)},
        {ScreenshotSelectionDragMode::BottomRight, QPointF(300.0, 200.0), QPointF(360.0, 260.0)},
        {ScreenshotSelectionDragMode::Bottom, QPointF(200.0, 200.0), QPointF(200.0, 250.0)},
        {ScreenshotSelectionDragMode::BottomLeft, QPointF(100.0, 200.0), QPointF(40.0, 240.0)},
        {ScreenshotSelectionDragMode::Left, QPointF(100.0, 150.0), QPointF(50.0, 150.0)},
    };

    for (const DragCase& drag : cases) {
        requireAspectRatio(lockedDragResult(drag.dragMode, drag.originPosition, drag.position),
                           "locked resize should retain the original aspect ratio");
    }
}

void lockedResizeStaysInsideBoundsWithoutDistorting() {
    const QRectF bounds(0.0, 0.0, 500.0, 500.0);
    const QRectF selection = lockedDragResult(ScreenshotSelectionDragMode::BottomRight,
                                              QPointF(300.0, 200.0), QPointF(450.0, 400.0), bounds);

    requireAspectRatio(selection, "bounds should not distort a locked aspect ratio during resize");
    require(selection.left() == 100.0 && selection.top() == 100.0,
            "corner resize should retain the opposite corner as its anchor");
    require(selection.right() <= bounds.right() && selection.bottom() <= bounds.bottom(),
            "locked resize should remain inside the canvas bounds");
    require(std::abs(selection.width() - 400.0) < kComparisonTolerance &&
                std::abs(selection.height() - 200.0) < kComparisonTolerance,
            "locked resize should use the largest proportionate size within bounds");
}

void lockedResizeAllowsFlippingAcrossOppositeEdges() {
    const QRectF horizontallyFlipped = lockedDragResult(
        ScreenshotSelectionDragMode::Right, QPointF(300.0, 150.0), QPointF(50.0, 150.0));
    requireAspectRatio(horizontallyFlipped,
                       "horizontal flip should retain the locked aspect ratio");
    require(std::abs(horizontallyFlipped.left() - 50.0) < kComparisonTolerance &&
                std::abs(horizontallyFlipped.right() - 100.0) < kComparisonTolerance,
            "crossing the left edge should flip a right-edge resize around its anchor");

    const QRectF verticallyFlipped = lockedDragResult(ScreenshotSelectionDragMode::Bottom,
                                                      QPointF(200.0, 200.0), QPointF(200.0, 50.0));
    requireAspectRatio(verticallyFlipped, "vertical flip should retain the locked aspect ratio");
    require(std::abs(verticallyFlipped.top() - 50.0) < kComparisonTolerance &&
                std::abs(verticallyFlipped.bottom() - 100.0) < kComparisonTolerance,
            "crossing the top edge should flip a bottom-edge resize around its anchor");
}

void lockedCornerResizeCanFlipBothAxes() {
    const QRectF flipped = lockedDragResult(ScreenshotSelectionDragMode::BottomRight,
                                            QPointF(300.0, 200.0), QPointF(50.0, 50.0));

    requireAspectRatio(flipped, "corner flip should retain the locked aspect ratio");
    require(std::abs(flipped.left()) < kComparisonTolerance &&
                std::abs(flipped.top() - 50.0) < kComparisonTolerance &&
                std::abs(flipped.right() - 100.0) < kComparisonTolerance &&
                std::abs(flipped.bottom() - 100.0) < kComparisonTolerance,
            "crossing both opposite edges should flip a corner resize on both axes");
}

void unlockedResizeCanChangeAspectRatio() {
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(100.0, 100.0, 200.0, 100.0));
    selection.beginMoveDrag(QPointF(300.0, 150.0));

    const QRectF resized =
        selection.selectionRectForDrag(ScreenshotSelectionDragMode::Right, QPointF(350.0, 150.0),
                                       QRectF(0.0, 0.0, 800.0, 600.0), kMinimumSelectionSize);
    require(resized.width() == 250.0 && resized.height() == 100.0,
            "unlocked resize should continue to change dimensions independently");
}

void changedAspectRatioResizeTracksDrivenAxis() {
    const QRectF origin(300, 300, 150, 100);
    const QRectF bounds(0, 0, 1000, 1000);
    struct DragCase {
        ScreenshotSelectionDragMode mode;
        QPointF press;
        QPointF pointer;
        QRectF expected;
    };
    const DragCase cases[] = {
        {ScreenshotSelectionDragMode::Bottom, QPointF(375, 400), QPointF(375, 450),
         QRectF(300, 300, 150, 150)},
        {ScreenshotSelectionDragMode::Top, QPointF(375, 300), QPointF(375, 250),
         QRectF(300, 250, 150, 150)},
        {ScreenshotSelectionDragMode::Right, QPointF(450, 350), QPointF(400, 350),
         QRectF(300, 300, 100, 100)},
        {ScreenshotSelectionDragMode::Left, QPointF(300, 350), QPointF(350, 350),
         QRectF(350, 300, 100, 100)},
        {ScreenshotSelectionDragMode::BottomRight, QPointF(450, 400), QPointF(450, 450),
         QRectF(300, 300, 150, 150)},
        {ScreenshotSelectionDragMode::BottomLeft, QPointF(300, 400), QPointF(300, 450),
         QRectF(300, 300, 150, 150)},
        {ScreenshotSelectionDragMode::TopRight, QPointF(450, 300), QPointF(450, 250),
         QRectF(300, 250, 150, 150)},
        {ScreenshotSelectionDragMode::TopLeft, QPointF(300, 300), QPointF(300, 250),
         QRectF(300, 250, 150, 150)},
        {ScreenshotSelectionDragMode::Bottom, QPointF(375, 400), QPointF(375, 250),
         QRectF(350, 250, 50, 50)},
        {ScreenshotSelectionDragMode::Top, QPointF(375, 300), QPointF(375, 450),
         QRectF(350, 400, 50, 50)},
        {ScreenshotSelectionDragMode::BottomRight, QPointF(450, 400), QPointF(250, 250),
         QRectF(250, 250, 50, 50)},
    };
    for (const auto& drag : cases) {
        const QRectF resized = draggedScreenshotSelectionRect(
            drag.mode, origin, drag.press, drag.pointer, bounds, kMinimumSelectionSize, 1.0);
        require(resized == drag.expected,
                "changing the ratio must preserve the driven edge and opposite resize anchor");
    }

    using Preset = ScreenshotSelectionAspectRatioPreset;
    for (const auto preset : {Preset::Square, Preset::Landscape3x2, Preset::Landscape4x3,
                              Preset::Landscape16x9, Preset::Landscape16x10, Preset::Portrait2x3,
                              Preset::Portrait3x4, Preset::Portrait9x16, Preset::Portrait10x16}) {
        const qreal ratio = screenshotSelectionAspectRatioHeightOverWidth(preset);
        const QRectF resized = draggedScreenshotSelectionRect(
            ScreenshotSelectionDragMode::BottomRight, origin, QPointF(450, 400), QPointF(440, 450),
            bounds, kMinimumSelectionSize, ratio);
        require(resized.topLeft() == origin.topLeft() &&
                    std::abs(resized.bottom() - 450) < kComparisonTolerance &&
                    std::abs(resized.height() / resized.width() - ratio) < kComparisonTolerance,
                "a vertically driven corner must follow the pointer for every requested ratio");
        const QRectF horizontal = draggedScreenshotSelectionRect(
            ScreenshotSelectionDragMode::BottomRight, origin, QPointF(450, 400), QPointF(500, 390),
            bounds, kMinimumSelectionSize, ratio);
        require(horizontal.topLeft() == origin.topLeft() && horizontal.right() == 500 &&
                    std::abs(horizontal.height() / horizontal.width() - ratio) <
                        kComparisonTolerance,
                "a horizontally driven corner must follow the pointer for every requested ratio");
    }

    const QRectF minimum = draggedScreenshotSelectionRect(
        ScreenshotSelectionDragMode::Right, origin, QPointF(450, 350), QPointF(301, 350), bounds,
        kMinimumSelectionSize, 0.5);
    require(minimum == QRectF(300, 345, 20, 10),
            "a changed ratio must apply the minimum to both resulting dimensions");
    const QRectF minimumSquare = draggedScreenshotSelectionRect(
        ScreenshotSelectionDragMode::Bottom, origin, QPointF(375, 400), QPointF(375, 302), bounds,
        kMinimumSelectionSize, 1.0);
    require(minimumSquare == QRectF(370, 300, 10, 10),
            "a vertically driven ratio change must stop at the requested minimum size");
    const QRectF smallerBounds(0, 0, 500, 500);
    const QRectF bounded = draggedScreenshotSelectionRect(
        ScreenshotSelectionDragMode::Bottom, origin, QPointF(375, 400), QPointF(375, 800),
        smallerBounds, kMinimumSelectionSize, 1.0);
    require(smallerBounds.contains(bounded) && bounded.top() == origin.top() &&
                std::abs(bounded.width() - 200) < kComparisonTolerance &&
                std::abs(bounded.height() - 200) < kComparisonTolerance,
            "a changed ratio must shrink proportionally at the canvas edge");
}

void persistedAspectRatioLockConstrainsNewMarquee() {
    ScreenshotSelectionModel selection;
    require(selection.setAspectRatioLockEnabled(true, kMinimumSelectionSize) &&
                selection.aspectRatioLocked(),
            "the aspect-ratio lock should be enabled before a selection exists");
    selection.setSelectionStartEnd(QPointF(40.0, 50.0), QPointF(40.0, 50.0));
    selection.beginMoveDrag(QPointF(40.0, 50.0));

    const QRectF marquee =
        selection.selectionRectForDrag(ScreenshotSelectionDragMode::Marquee, QPointF(160.0, 90.0),
                                       QRectF(0.0, 0.0, 800.0, 600.0), kMinimumSelectionSize);
    require(std::abs(marquee.width() - marquee.height()) < kComparisonTolerance,
            "a persisted aspect-ratio lock should constrain a new marquee to a square");

    selection.setSelectionRect(marquee);
    require(selection.setAspectRatioLockEnabled(true, kMinimumSelectionSize),
            "confirming the marquee should derive its concrete aspect ratio");
    selection.clearSelection();
    require(selection.aspectRatioLocked(),
            "clearing a selection should preserve the enabled aspect-ratio preference");
}

void aspectRatioPresetsPreserveWidthAndExactGeometry() {
    using Preset = ScreenshotSelectionAspectRatioPreset;
    const Preset presets[] = {Preset::Square,        Preset::Landscape3x2,   Preset::Landscape4x3,
                              Preset::Landscape16x9, Preset::Landscape16x10, Preset::Portrait2x3,
                              Preset::Portrait3x4,   Preset::Portrait9x16,   Preset::Portrait10x16};
    const QRectF bounds(0, 0, 1000, 1000);
    for (const Preset preset : presets) {
        require(screenshotSelectionAspectRatioPresetFromId(
                    screenshotSelectionAspectRatioPresetId(preset)) == preset,
                "preset identifiers should round-trip independently of translated labels");
        ScreenshotSelectionModel selection;
        selection.setSelectionRect(QRectF(100, 80, 101, 50));
        require(selection.setAspectRatioPreset(preset, bounds, 1.0),
                "choosing a ratio should update geometry and enable its lock");
        const QRectF resized = selection.normalizedSelection();
        const qreal ratio = screenshotSelectionAspectRatioHeightOverWidth(preset);
        require(resized.topLeft() == QPointF(100, 80) && resized.width() == 101,
                "ratio presets should preserve width and the leading corner when they fit");
        require(std::abs(resized.height() - 101 * ratio) < kComparisonTolerance,
                "preset height should retain fractional canvas geometry");
        require(selection.aspectRatioLocked() && selection.aspectRatioPreset() == preset,
                "the active preset should authoritatively enable the aspect lock");
        require(!selection.setAspectRatioPreset(preset, bounds, 1.0),
                "reapplying an unchanged ratio should avoid redundant state updates");
        selection.beginMoveDrag(resized.bottomRight());
        const QRectF dragged =
            selection.selectionRectForDrag(ScreenshotSelectionDragMode::BottomRight,
                                           resized.bottomRight() + QPointF(30, 20), bounds, 1.0);
        require(std::abs(dragged.height() / dragged.width() - ratio) < kComparisonTolerance,
                "subsequent pointer resizing should preserve the chosen exact ratio");
    }
    require(screenshotSelectionAspectRatioPresetFromId(QStringLiteral("invalid")) == Preset::Free &&
                screenshotSelectionAspectRatioPresetId(Preset::Free) == QStringLiteral("free"),
            "unknown identifiers should use the initial Free choice");
    ScreenshotSelectionModel fractional;
    fractional.setSelectionRect(QRectF(100, 80, 101, 50));
    static_cast<void>(fractional.setAspectRatioPreset(Preset::Landscape16x9, bounds, 1.0));
    require(fractional.normalizedSelection().height() == 56.8125 &&
                fractional.pixelSelection() == QRect(100, 80, 101, 57),
            "ratio-exact fractional edges should retain the established outward pixel rounding");
}

void closestAspectRatioPresetUsesUnconstrainedRectangle() {
    using Preset = ScreenshotSelectionAspectRatioPreset;
    require(screenshotSelectionClosestAspectRatioPreset(QRectF(0, 0, 100, 100)) == Preset::Square &&
                screenshotSelectionClosestAspectRatioPreset(QRectF(0, 0, 150, 100)) ==
                    Preset::Landscape3x2 &&
                screenshotSelectionClosestAspectRatioPreset(QRectF(0, 0, 130, 100)) ==
                    Preset::Landscape4x3 &&
                screenshotSelectionClosestAspectRatioPreset(QRectF(0, 0, 170, 100)) ==
                    Preset::Landscape16x9 &&
                screenshotSelectionClosestAspectRatioPreset(QRectF(0, 0, 160, 100)) ==
                    Preset::Landscape16x10 &&
                screenshotSelectionClosestAspectRatioPreset(QRectF(0, 0, 100, 150)) ==
                    Preset::Portrait2x3 &&
                screenshotSelectionClosestAspectRatioPreset(QRectF(0, 0, 75, 100)) ==
                    Preset::Portrait3x4 &&
                screenshotSelectionClosestAspectRatioPreset(QRectF(0, 0, 100, 170)) ==
                    Preset::Portrait9x16 &&
                screenshotSelectionClosestAspectRatioPreset(QRectF(0, 0, 100, 160)) ==
                    Preset::Portrait10x16,
            "closest preset must cover every landscape and portrait ratio");
    require(screenshotSelectionClosestAspectRatioPreset(QRectF(0, 0, 7, 8)) == Preset::Square,
            "equal distances must prefer the toolbar's first preset");
    require(screenshotSelectionClosestAspectRatioPreset(QRectF(0, 0, 0, 100)) == Preset::Free &&
                screenshotSelectionClosestAspectRatioPreset(
                    QRectF(0, 0, std::numeric_limits<qreal>::infinity(), 100)) == Preset::Free,
            "invalid rectangles must not choose a preset");

    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(10, 20, 150, 100));
    const QRectF geometry = selection.normalizedSelection();
    require(selection.setDraggedAspectRatioPreset(Preset::Landscape3x2) &&
                selection.normalizedSelection() == geometry && selection.aspectRatioLocked() &&
                selection.aspectRatioPreset() == Preset::Landscape3x2 &&
                !selection.setDraggedAspectRatioPreset(Preset::Landscape3x2),
            "adopting a snapped drag preset must preserve its preview geometry");

    const QRectF bounds(0, 0, 320, 180);
    selection.clearSelection();
    selection.setSelectionStartEnd(QPointF(250, 150), QPointF(250, 150));
    selection.beginMoveDrag(QPointF(250, 150));
    const QRectF raw = selection.selectionRectForDrag(ScreenshotSelectionDragMode::Marquee,
                                                      QPointF(600, 400), bounds, 1.0, 0.0);
    const Preset nearest = screenshotSelectionClosestAspectRatioPreset(raw);
    const QRectF snapped = selection.selectionRectForDrag(
        ScreenshotSelectionDragMode::Marquee, QPointF(600, 400), bounds, 1.0,
        screenshotSelectionAspectRatioHeightOverWidth(nearest));
    require(nearest != Preset::Free && bounds.contains(snapped) &&
                qFuzzyCompare(snapped.height() / snapped.width(),
                              screenshotSelectionAspectRatioHeightOverWidth(nearest)),
            "a snapped marquee must remain bounded without distorting its chosen preset");
}

void aspectRatioPresetsFitCanvasWithoutDistortion() {
    using Preset = ScreenshotSelectionAspectRatioPreset;
    const QRectF bounds(10, 20, 800, 600);
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(100, 500, 200, 80));
    static_cast<void>(selection.setAspectRatioPreset(Preset::Portrait2x3, bounds, 1.0));
    require(selection.normalizedSelection() == QRectF(100, 320, 200, 300),
            "a taller preset should move upward only enough to fit while preserving width");
    selection.setSelectionRect(QRectF(100, 100, 700, 100));
    static_cast<void>(selection.setAspectRatioPreset(Preset::Portrait9x16, bounds, 1.0));
    const QRectF fitted = selection.normalizedSelection();
    require(std::abs(fitted.width() - 337.5) < kComparisonTolerance &&
                std::abs(fitted.height() - 600) < kComparisonTolerance &&
                std::abs(fitted.top() - bounds.top()) < kComparisonTolerance &&
                fitted.left() == 100 && bounds.contains(fitted),
            "an oversized preset should fit by shrinking both dimensions proportionally");
    selection.setSelectionRect(QRectF(100, 100, 1, 1));
    static_cast<void>(selection.setAspectRatioPreset(Preset::Landscape16x9, bounds, 1.0));
    const QRectF minimum = selection.normalizedSelection();
    require(std::abs(minimum.width() - 16.0 / 9.0) < kComparisonTolerance &&
                minimum.height() >= 1.0,
            "a tiny preset should minimally grow its width to retain a one-pixel height");

    ScreenshotSelectionModel impossible;
    impossible.setSelectionRect(QRectF(0, 0, 1, 1));
    require(!impossible.setAspectRatioPreset(Preset::Landscape16x9, QRectF(0, 0, 1, 1), 1.0) &&
                impossible.normalizedSelection() == QRectF(0, 0, 1, 1) &&
                !impossible.aspectRatioLocked() && impossible.aspectRatioPreset() == Preset::Free,
            "an impossible minimum-size fit should leave geometry and lock unchanged");
}

void aspectRatioPresetLifecyclePreservesExplicitAndCustomLocks() {
    using Preset = ScreenshotSelectionAspectRatioPreset;
    const QRectF bounds(0, 0, 1000, 1000);
    ScreenshotSelectionModel selection;
    require(selection.aspectRatioPreset() == Preset::Free && !selection.aspectRatioLocked(),
            "a new selection model should initially use Free without locking");
    require(selection.setAspectRatioPreset(Preset::Landscape3x2, bounds, 1.0),
            "a remembered preset should arm before a selection exists");
    selection.clearSelection();
    selection.setSelectionStartEnd(QPointF(20, 30), QPointF(20, 30));
    selection.beginMoveDrag(QPointF(20, 30));
    const QRectF marquee = selection.selectionRectForDrag(ScreenshotSelectionDragMode::Marquee,
                                                          QPointF(220, 80), bounds, 1.0);
    require(std::abs(marquee.height() / marquee.width() - 2.0 / 3.0) < kComparisonTolerance,
            "clearing the old rectangle should preserve the remembered marquee ratio");
    selection.setSelectionRect(QRectF(100, 100, 300, 100));
    require(!selection.setAspectRatioLockEnabled(true, 1.0),
            "restoring enabled locking should preserve the already-active explicit ratio");
    require(selection.finalizeAspectRatio(bounds, 1.0) &&
                selection.normalizedSelection() == QRectF(100, 100, 300, 200),
            "confirming a smart-selected rectangle should apply the remembered ratio");
    require(!selection.finalizeAspectRatio(bounds, 1.0),
            "confirming an already-matching rectangle should avoid redundant updates");
    const QRectF beforeFree = selection.normalizedSelection();
    require(selection.setAspectRatioPreset(Preset::Free, bounds, 1.0) &&
                !selection.aspectRatioLocked() && selection.normalizedSelection() == beforeFree,
            "choosing Free should unlock without modifying the selected rectangle");
    selection.toggleAspectRatioLock(1.0);
    require(selection.aspectRatioLocked() && selection.aspectRatioPreset() == Preset::Free,
            "manual locking should retain Free as a custom-ratio choice");
    selection.beginMoveDrag(beforeFree.bottomRight());
    const QRectF custom = selection.selectionRectForDrag(
        ScreenshotSelectionDragMode::Right, beforeFree.bottomRight() + QPointF(30, 0), bounds, 1.0);
    require(std::abs(custom.height() / custom.width() - 2.0 / 3.0) < kComparisonTolerance,
            "manual locking should continue to derive the current rectangle's aspect ratio");
    static_cast<void>(selection.setAspectRatioPreset(Preset::Square, bounds, 1.0));
    selection.toggleAspectRatioLock(1.0);
    require(!selection.aspectRatioLocked() && selection.aspectRatioPreset() == Preset::Free,
            "manually unlocking should return an explicit preset to Free");

    static_cast<void>(selection.setAspectRatioPreset(Preset::Square, bounds, 1.0));
    selection.setSelectionRect(QRectF(30, 40, 240, 120));
    selection.clearAspectRatioPresetForReplacement();
    require(selection.normalizedSelection() == QRectF(30, 40, 240, 120) &&
                selection.aspectRatioPreset() == Preset::Free && selection.aspectRatioLocked(),
            "exact replacements should preserve geometry and retain an enabled custom lock");
    selection.beginMoveDrag(QPointF(270, 100));
    const QRectF replaced = selection.selectionRectForDrag(ScreenshotSelectionDragMode::Right,
                                                           QPointF(290, 100), bounds, 1.0);
    require(std::abs(replaced.height() / replaced.width() - 0.5) < kComparisonTolerance,
            "replacement locking should derive the replacement rectangle's custom ratio");
    static_cast<void>(selection.setAspectRatioPreset(Preset::Square, bounds, 1.0));
    ScreenshotSelectionParams params;
    params.selection = QRect(20, 40, 300, 100);
    params.lockAspectRatio = true;
    params.lockDragAspectRatio = true;
    require(selection.applyParams(params, bounds.toRect()) &&
                selection.aspectRatioPreset() == Preset::Free &&
                selection.normalizedSelection() == QRectF(params.selection),
            "restored parameters should clear the active preset and preserve exact geometry");
    selection.reset();
    require(selection.aspectRatioPreset() == Preset::Free && !selection.aspectRatioLocked(),
            "capture reset should clear the active model's preset before preferences reload");
}

void lockedToolbarWheelResizeFitsBothDimensionsTogether() {
    using Preset = ScreenshotSelectionAspectRatioPreset;
    const QRectF bounds(0, 0, 400, 300);
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(300, 240, 100, 50));
    static_cast<void>(selection.setAspectRatioPreset(Preset::Landscape3x2, bounds, 1.0));
    const QPointF anchor = selection.normalizedSelection().topLeft();
    require(selection.adjustFromToolbar(0, 0, 1, 0, bounds, 1.0),
            "locked width wheel edits should remain valid at canvas boundaries");
    const QRectF widthEdit = selection.normalizedSelection();
    require(widthEdit.topLeft() == anchor && widthEdit.right() <= bounds.right() &&
                widthEdit.bottom() <= bounds.bottom() &&
                std::abs(widthEdit.height() / widthEdit.width() - 2.0 / 3.0) < kComparisonTolerance,
            "bounded width wheel edits should preserve their anchor and selected ratio");
    require(selection.adjustFromToolbar(0, 0, 0, 1, bounds, 1.0),
            "locked height wheel edits should remain valid at canvas boundaries");
    const QRectF heightEdit = selection.normalizedSelection();
    require(heightEdit.topLeft() == anchor && heightEdit.right() <= bounds.right() &&
                heightEdit.bottom() <= bounds.bottom() &&
                std::abs(heightEdit.height() / heightEdit.width() - 2.0 / 3.0) <
                    kComparisonTolerance,
            "bounded height wheel edits should limit both dimensions without distorting the ratio");
    require(selection.adjustFromToolbar(0, 0, -1, 0, bounds, 1.0) &&
                selection.normalizedSelection().width() < widthEdit.width(),
            "locked width wheel edits should still shrink proportionally away from canvas edges");
}

void grabAdjustmentSnapsOnlyTheDraggedEdgesToThePressPosition() {
    const QRectF selection(100.0, 100.0, 200.0, 100.0);
    const QRectF bounds(0.0, 0.0, 800.0, 600.0);
    struct GrabCase {
        ScreenshotSelectionDragMode dragMode;
        QPointF position;
        QRectF expected;
    };
    const GrabCase cases[] = {
        {ScreenshotSelectionDragMode::TopLeft, QPointF(97.0, 104.0),
         QRectF(97.0, 104.0, 203.0, 96.0)},
        {ScreenshotSelectionDragMode::Top, QPointF(200.0, 96.0), QRectF(100.0, 96.0, 200.0, 104.0)},
        {ScreenshotSelectionDragMode::TopRight, QPointF(303.0, 104.0),
         QRectF(100.0, 104.0, 204.0, 96.0)},
        {ScreenshotSelectionDragMode::Right, QPointF(304.0, 150.0),
         QRectF(100.0, 100.0, 205.0, 100.0)},
        {ScreenshotSelectionDragMode::BottomRight, QPointF(303.0, 196.0),
         QRectF(100.0, 100.0, 204.0, 97.0)},
        {ScreenshotSelectionDragMode::Bottom, QPointF(200.0, 204.0),
         QRectF(100.0, 100.0, 200.0, 105.0)},
        {ScreenshotSelectionDragMode::BottomLeft, QPointF(97.0, 196.0),
         QRectF(97.0, 100.0, 203.0, 97.0)},
        {ScreenshotSelectionDragMode::Left, QPointF(96.0, 150.0),
         QRectF(96.0, 100.0, 204.0, 100.0)},
    };

    for (const GrabCase& grab : cases) {
        require(grabAdjustedScreenshotSelectionRect(grab.dragMode, selection, grab.position, bounds,
                                                    kMinimumSelectionSize) == grab.expected,
                "the grab adjustment must move only the pressed edges onto the pointer cell");
    }
    for (const ScreenshotSelectionDragMode unchanged :
         {ScreenshotSelectionDragMode::All, ScreenshotSelectionDragMode::Marquee,
          ScreenshotSelectionDragMode::None}) {
        require(grabAdjustedScreenshotSelectionRect(unchanged, selection, QPointF(304.0, 150.0),
                                                    bounds, kMinimumSelectionSize) == selection,
                "whole-selection and marquee drags must not adjust the selection at press");
    }
}

void grabAdjustmentRespectsBoundsAndMinimumSize() {
    const QRectF selection(10.0, 10.0, 20.0, 20.0);
    require(grabAdjustedScreenshotSelectionRect(ScreenshotSelectionDragMode::Right, selection,
                                                QPointF(35.0, 20.0), QRectF(0.0, 0.0, 32.0, 32.0),
                                                kMinimumSelectionSize) ==
                QRectF(10.0, 10.0, 22.0, 20.0),
            "the grab adjustment must clamp the snapped border to the canvas bounds");
    require(grabAdjustedScreenshotSelectionRect(ScreenshotSelectionDragMode::Bottom, selection,
                                                QPointF(20.0, 12.0), QRectF(0.0, 0.0, 800.0, 600.0),
                                                kMinimumSelectionSize)
                    .height() == kMinimumSelectionSize,
            "the grab adjustment must keep the selection at its minimum size");
}

void positionFollowDragTracksThePointerAfterGrabAdjustment() {
    const QRectF bounds(0.0, 0.0, 800.0, 600.0);
    const QPointF press(304.0, 150.0); // 4 px right of the border, inside the 8 px hit tolerance

    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(100.0, 100.0, 200.0, 100.0));
    const QRectF adjusted = grabAdjustedScreenshotSelectionRect(
        ScreenshotSelectionDragMode::Right, selection.normalizedSelection(), press, bounds,
        kMinimumSelectionSize);
    require(adjusted == QRectF(100.0, 100.0, 205.0, 100.0),
            "the grab adjustment must move the pressed border onto the pointer cell at press");
    selection.setSelectionRect(adjusted);
    selection.beginMoveDrag(press);
    require(selection.selectionRectForDrag(ScreenshotSelectionDragMode::Right, press, bounds,
                                           kMinimumSelectionSize) == adjusted,
            "pressing must not move the selection beyond the grab adjustment");
    const QRectF dragged = selection.selectionRectForDrag(
        ScreenshotSelectionDragMode::Right, QPointF(340.0, 150.0), bounds, kMinimumSelectionSize);
    require(dragged == QRectF(100.0, 100.0, 241.0, 100.0),
            "the dragged border must sit on the pointer cell while the opposite border stays "
            "anchored");

    ScreenshotSelectionModel locked;
    locked.setSelectionRect(QRectF(100.0, 100.0, 200.0, 100.0));
    locked.toggleAspectRatioLock(kMinimumSelectionSize);
    locked.setSelectionRect(adjusted);
    locked.beginMoveDrag(press);
    const QRectF lockedDragged = locked.selectionRectForDrag(
        ScreenshotSelectionDragMode::Right, QPointF(340.0, 150.0), bounds, kMinimumSelectionSize);
    require(lockedDragged.left() == 100.0 &&
                std::abs(lockedDragged.right() - 341.0) < kComparisonTolerance,
            "locked position-follow resize must anchor the opposite border on the pointer cell");
    requireAspectRatio(lockedDragged,
                       "locked position-follow resize should retain the original aspect ratio");
}

void movementFollowDragKeepsThePressTimeGrabOffset() {
    const QRectF bounds(0.0, 0.0, 800.0, 600.0);
    const QPointF press(304.0, 150.0);

    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(100.0, 100.0, 200.0, 100.0));
    selection.beginMoveDrag(press);
    require(selection.selectionRectForDrag(ScreenshotSelectionDragMode::Right, press, bounds,
                                           kMinimumSelectionSize) ==
                QRectF(100.0, 100.0, 200.0, 100.0),
            "movement-follow drags must not adjust the selection at press");
    require(selection.selectionRectForDrag(ScreenshotSelectionDragMode::Right,
                                           QPointF(340.0, 150.0), bounds, kMinimumSelectionSize) ==
                QRectF(100.0, 100.0, 236.0, 100.0),
            "movement-follow drags must keep the press-time grab offset on the dragged border");
}

void selectionShadowDefaultsToRequestedColor() {
    const QColor expected(0x33, 0x33, 0x33);

    ScreenshotSelectionModel selection;
    require(selection.shadowColor() == expected,
            "new selections should default to #333333 shadow color");

    ScreenshotSelectionParams params;
    require(params.shadowColor == expected,
            "selection params should default to #333333 shadow color");

    selection.setShadowColor(QColor());
    require(selection.shadowColor() == expected,
            "invalid selection shadow colors should fall back to #333333");
    selection.reset();
    require(selection.shadowColor() == expected,
            "reset selections should restore the #333333 shadow color");
}

void marqueeDragUsesTheSharedGeometryTransactionWithoutMinimumInflation() {
    ScreenshotSelectionModel selection;
    selection.setSelectionStartEnd(QPointF(40.0, 50.0), QPointF(40.0, 50.0));
    selection.beginMoveDrag(QPointF(40.0, 50.0));

    const QRectF marquee =
        selection.selectionRectForDrag(ScreenshotSelectionDragMode::Marquee, QPointF(43.0, 54.0),
                                       QRectF(0.0, 0.0, 100.0, 100.0), kMinimumSelectionSize);
    require(marquee == QRectF(40.0, 50.0, 4.0, 5.0),
            "marquee drags must span the pointer cells inclusively without resize minimums");
    require(screenshotPixelRectForSelection(marquee) == QRect(40, 50, 4, 5),
            "the inclusive marquee span must convert to its exact pixel rectangle");
    require(selection
                .selectionRectForDrag(ScreenshotSelectionDragMode::Marquee, QPointF(40.0, 50.0),
                                      QRectF(0.0, 0.0, 100.0, 100.0), kMinimumSelectionSize)
                .isEmpty(),
            "pressing and releasing on the same pointer cell must not create a selection");
    require(!screenshotSelectionDragAnchor(marquee, ScreenshotSelectionDragMode::Marquee,
                                           QPointF(43.0, 54.0), kMinimumSelectionSize)
                 .has_value(),
            "marquee drags must sample the color picker at the pointer, not a resize handle");
    require(screenshotSelectionDragModeForPoint(QRectF(10.0, 10.0, 20.0, 20.0), QPointF(50.0, 50.0),
                                                false, 8.0, kMinimumSelectionSize) ==
                ScreenshotSelectionDragMode::BottomRight,
            "Move must classify a distant outside point as a directional resize");
    require(screenshotSelectionDragModeForPoint(QRectF(10.0, 10.0, 20.0, 20.0), QPointF(32.0, 32.0),
                                                false, 8.0, kMinimumSelectionSize) ==
                ScreenshotSelectionDragMode::BottomRight,
            "a point near the border must keep its directional resize handle");
}

void marqueeDragSelectsSinglePixelStrips() {
    const QRectF bounds(0.0, 0.0, 200.0, 200.0);

    ScreenshotSelectionModel selection;
    selection.setSelectionStartEnd(QPointF(40.0, 50.0), QPointF(40.0, 50.0));
    selection.beginMoveDrag(QPointF(40.0, 50.0));
    selection.setSelectionRect(selection.selectionRectForDrag(
        ScreenshotSelectionDragMode::Marquee, QPointF(43.0, 50.0), bounds, kMinimumSelectionSize));
    require(selection.pixelSelection() == QRect(40, 50, 4, 1) && selection.hasPixelSelection(),
            "a marquee kept on one pointer row must select that single pixel row");

    selection.setSelectionRect(selection.selectionRectForDrag(
        ScreenshotSelectionDragMode::Marquee, QPointF(36.0, 50.0), bounds, kMinimumSelectionSize));
    require(selection.pixelSelection() == QRect(36, 50, 5, 1),
            "a reverse marquee kept on one pointer row must still select that single pixel row");

    selection.setSelectionRect(selection.selectionRectForDrag(
        ScreenshotSelectionDragMode::Marquee, QPointF(40.0, 54.0), bounds, kMinimumSelectionSize));
    require(selection.pixelSelection() == QRect(40, 50, 1, 5),
            "a marquee kept on one pointer column must select that single pixel column");

    ScreenshotSelectionModel seeded;
    seeded.setSelectionStartEnd(QPointF(10.4, 70.6), QPointF(60.6, 70.6));
    require(seeded.pixelSelection() == QRect(10, 71, 52, 1),
            "pointer-seeded horizontal strips must select the shared pointer row");

    const QRectF lockedStrip = draggedScreenshotSelectionRect(
        ScreenshotSelectionDragMode::Marquee, QRectF(), QPointF(40.0, 50.0), QPointF(70.0, 50.0),
        bounds, kMinimumSelectionSize, 0.01);
    require(lockedStrip == QRectF(40.0, 50.0, 100.0, 1.0),
            "a locked marquee kept on one pointer row must grow until the pressed cell's row "
            "satisfies the ratio");
}

void marqueeDragCanMaintainAnAspectRatio() {
    const QRectF bounds(0.0, 0.0, 200.0, 200.0);
    const QRectF square = draggedScreenshotSelectionRect(
        ScreenshotSelectionDragMode::Marquee, QRectF(), QPointF(40.0, 50.0), QPointF(70.0, 100.0),
        bounds, kMinimumSelectionSize, 1.0);
    require(square == QRectF(40.0, 50.0, 51.0, 51.0),
            "locked marquee drags should expand the shorter pointer span proportionally");

    const QRectF flipped = draggedScreenshotSelectionRect(
        ScreenshotSelectionDragMode::Marquee, QRectF(), QPointF(100.0, 100.0), QPointF(40.0, 50.0),
        bounds, kMinimumSelectionSize, 0.5);
    require(std::abs(flipped.width() - 101.0) < kComparisonTolerance &&
                std::abs(flipped.height() - 50.5) < kComparisonTolerance && flipped.left() == 0.0 &&
                std::abs(flipped.top() - 50.5) < kComparisonTolerance,
            "locked marquee drags must keep the pressed cell inside when crossing both axes");

    const QRectF clipped = draggedScreenshotSelectionRect(
        ScreenshotSelectionDragMode::Marquee, QRectF(), QPointF(180.0, 180.0),
        QPointF(240.0, 230.0), bounds, kMinimumSelectionSize, 1.0);
    require(clipped == QRectF(180.0, 180.0, 20.0, 20.0),
            "locked marquee drags should remain inside the canvas bounds");
}

void marqueeDragReachesTheFullCanvasAtTheExtremePointerPosition() {
    const QRectF bounds(0.0, 0.0, 3840.0, 2160.0);

    ScreenshotSelectionModel selection;
    selection.setSelectionStartEnd(QPointF(0.0, 0.0), QPointF(0.0, 0.0));
    selection.beginMoveDrag(QPointF(0.0, 0.0));
    selection.setSelectionRect(selection.selectionRectForDrag(ScreenshotSelectionDragMode::Marquee,
                                                              QPointF(3839.0, 2159.0), bounds,
                                                              kMinimumSelectionSize));
    require(selection.pixelSelection() == QRect(0, 0, 3840, 2160),
            "a marquee dragged onto the last pointer cell must cover the whole canvas");

    ScreenshotSelectionModel reversed;
    reversed.setSelectionStartEnd(QPointF(3839.0, 2159.0), QPointF(3839.0, 2159.0));
    reversed.beginMoveDrag(QPointF(3839.0, 2159.0));
    reversed.setSelectionRect(reversed.selectionRectForDrag(
        ScreenshotSelectionDragMode::Marquee, QPointF(0.0, 0.0), bounds, kMinimumSelectionSize));
    require(reversed.pixelSelection() == QRect(0, 0, 3840, 2160),
            "a marquee dragged from the last pointer cell must cover the whole canvas");
}

void lockedMarqueeDragReachesTheFullCanvasAtTheExtremePointerPosition() {
    const QRectF bounds(0.0, 0.0, 3840.0, 2160.0);
    constexpr qreal kCanvasAspectRatio = 2160.0 / 3840.0;

    ScreenshotSelectionModel selection;
    selection.setSelectionStartEnd(QPointF(0.0, 0.0), QPointF(0.0, 0.0));
    selection.beginMoveDrag(QPointF(0.0, 0.0));
    selection.setSelectionRect(selection.selectionRectForDrag(
        ScreenshotSelectionDragMode::Marquee, QPointF(3839.0, 2159.0), bounds,
        kMinimumSelectionSize, kCanvasAspectRatio));
    require(selection.pixelSelection() == QRect(0, 0, 3840, 2160),
            "a locked marquee dragged onto the last pointer cell must cover the whole canvas");

    ScreenshotSelectionModel reversed;
    reversed.setSelectionStartEnd(QPointF(3839.0, 2159.0), QPointF(3839.0, 2159.0));
    reversed.beginMoveDrag(QPointF(3839.0, 2159.0));
    reversed.setSelectionRect(
        reversed.selectionRectForDrag(ScreenshotSelectionDragMode::Marquee, QPointF(0.0, 0.0),
                                      bounds, kMinimumSelectionSize, kCanvasAspectRatio));
    require(reversed.pixelSelection() == QRect(0, 0, 3840, 2160),
            "a locked marquee dragged from the last pointer cell must cover the whole canvas");
}

void lockedMarqueeDragStaysInsideTheCanvasFromExclusiveEdgePointerCells() {
    const QRectF bounds(0.0, 0.0, 3840.0, 2160.0);
    constexpr qreal kCanvasAspectRatio = 2160.0 / 3840.0;

    // Pointer positions at the canvas edge round onto the exclusive boundary
    // cell (3840/2160), where no real pixel exists; the locked marquee must
    // anchor on the last real pixel instead of growing past the canvas.
    const QRectF reversed = draggedScreenshotSelectionRect(
        ScreenshotSelectionDragMode::Marquee, QRectF(), QPointF(3839.5, 2159.5), QPointF(0.0, 0.0),
        bounds, kMinimumSelectionSize, kCanvasAspectRatio);
    require(reversed == QRectF(0.0, 0.0, 3840.0, 2160.0),
            "a locked reverse marquee anchored on the exclusive edge cell must stay the whole "
            "canvas");

    const QRectF singleAxis = draggedScreenshotSelectionRect(
        ScreenshotSelectionDragMode::Marquee, QRectF(), QPointF(3840.0, 1079.4),
        QPointF(0.0, 500.0), bounds, kMinimumSelectionSize, kCanvasAspectRatio);
    require(singleAxis == QRectF(1920.0, 0.0, 1920.0, 1080.0),
            "a locked marquee with one anchor on the exclusive edge must keep the pressed real "
            "pixel inside the canvas");
}

void marqueeDragIgnoresCoordinateRoundTripNoise() {
    const QRectF bounds(0.0, 0.0, 2880.0, 1620.0);

    ScreenshotSelectionModel selection;
    selection.setSelectionStartEnd(QPointF(0.0, 0.0), QPointF(0.0, 0.0));
    selection.beginMoveDrag(QPointF(0.0, 0.0));
    selection.setSelectionRect(selection.selectionRectForDrag(ScreenshotSelectionDragMode::Marquee,
                                                              QPointF(2879.0 - 1e-9, 1619.0 + 1e-9),
                                                              bounds, kMinimumSelectionSize));
    require(selection.pixelSelection() == QRect(0, 0, 2880, 1620),
            "logical-to-physical round-trip noise must not shrink the pointer cell span");
}

void followModeGrabReachesTheFullCanvasAtTheExtremePointerPosition() {
    const QRectF selection(0.0, 0.0, 3838.0, 2158.0);
    const QRectF bounds(0.0, 0.0, 3840.0, 2160.0);
    const QRectF grabbed =
        grabAdjustedScreenshotSelectionRect(ScreenshotSelectionDragMode::BottomRight, selection,
                                            QPointF(3839.0, 2159.0), bounds, kMinimumSelectionSize);
    require(grabbed == QRectF(0.0, 0.0, 3840.0, 2160.0),
            "a follow-mode grab onto the last pointer cell must keep that cell inside the "
            "selection");
}

void pointerSeededSelectionsAddressWholePointerCells() {
    ScreenshotSelectionModel selection;
    selection.setSelectionStartEnd(QPointF(10.4, 20.4), QPointF(30.6, 40.6));
    require(selection.normalizedSelection() == QRectF(10.0, 20.0, 22.0, 22.0),
            "pointer-seeded selections must span both pointer cells inclusively");
    require(selection.pixelSelection() == QRect(10, 20, 22, 22),
            "pointer-seeded selections must convert to their exact pixel rectangle");

    selection.setSelectionStartEnd(QPointF(15.7, 25.7), QPointF(15.7, 25.7));
    require(!selection.hasPixelSelection(),
            "a click on a single pointer cell must not create a selection");
}

void lockedMovementFollowResizeKeepsTheExactRatioOnWholePixels() {
    const QRectF bounds(0.0, 0.0, 800.0, 600.0);

    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(100.0, 100.0, 220.0, 100.0));
    selection.toggleAspectRatioLock(kMinimumSelectionSize);
    // Press exactly on the bottom-right border: the grab offset is zero, so the
    // dominant dragged border must keep tracking the pointer delta while the
    // ratio-exact width of this drag stays fractional.
    selection.beginMoveDrag(QPointF(320.0, 200.0));
    const QRectF dragged =
        selection.selectionRectForDrag(ScreenshotSelectionDragMode::BottomRight,
                                       QPointF(350.0, 237.0), bounds, kMinimumSelectionSize);
    require(dragged.topLeft() == QPointF(100.0, 100.0) &&
                std::abs(dragged.bottom() - 237.0) < kComparisonTolerance,
            "movement-follow locked resize must preserve the press-time grab offset");
    require(std::abs(dragged.right() - 401.4) < kComparisonTolerance,
            "locked resize must keep the exact ratio on the non-dominant axis");
    require(std::abs(dragged.height() / dragged.width() - 100.0 / 220.0) < kComparisonTolerance,
            "locked resize should retain the original aspect ratio");
    const QRect pixels = screenshotPixelRectForSelection(dragged);
    require(pixels == QRect(100, 100, 302, 137),
            "fractional locked edges must capture through the last covered pixel");
}

CapturedDisplayModel syntheticDisplay(const QRect& physicalRect, const QRect& canvasRect) {
    CapturedDisplayModel display;
    display.physicalRect = physicalRect;
    display.canvasRect = canvasRect;
    display.logicalRect = physicalRect;
    display.active = true;
    return display;
}

void physicalPointerTravelAcrossDisplays() {
    ScreenshotGeometryMapper geometry;
    ScreenshotDisplaySession points;
    const auto addDisplay = [&](int left, qreal scale) {
        CapturedDisplayModel display;
        display.active = true;
        display.canvasUsesPoints = true;
        display.backingScale = scale;
        display.capturedLogicalRect = QRect(left, -40, 100, 160);
        display.physicalRect = QRect(display.capturedLogicalRect.topLeft(),
                                     display.capturedLogicalRect.size() * scale);
        points.appendDisplay(display);
    };
    addDisplay(-100, 2.0);
    addDisplay(0, 1.0);
    addDisplay(100, 1.5);
    geometry.rebuild(points);
    const auto travel = [&](QPointF from, QPointF to) {
        return geometry.physicalDeltaForLogicalSegment(points, from, to);
    };
    const QPointF from(-2, 0);
    const QPointF to(104, 53);
    // The horizontal components span 2, 100 and 4 points at the respective scales.
    require(travel(from, to) == QPointF(110, 55) && travel(to, from) == QPointF(-110, -55),
            "coalesced diagonal motion must count each display once in either direction");
    require(travel(from, QPointF(0, 1)) + travel(QPointF(0, 1), QPointF(100, 51)) +
                    travel(QPointF(100, 51), to) ==
                travel(from, to),
            "receiving intermediate events exactly on a seam must preserve pixel travel");
    require(travel(QPointF(-1, 50), QPointF(1, 50)) == QPointF(3, 0) &&
                travel(QPointF(100, 10), QPointF(100, 10.25)) == QPointF(0, 0.375),
            "crossing sideways must preserve the other axis and fractional backing pixels");

    ScreenshotDisplaySession pixels;
    auto left = syntheticDisplay(QRect(-1600, 0, 1600, 1200), QRect(0, 0, 1600, 1200));
    left.logicalRect = QRect(-1600, 0, 800, 600);
    left.logicalToPhysicalScale = 2;
    pixels.appendDisplay(left);
    pixels.appendDisplay(syntheticDisplay(QRect(0, 0, 800, 600), QRect(1600, 0, 800, 600)));
    require(geometry.physicalDeltaForLogicalSegment(pixels, QPointF(-802, 10), QPointF(3, 20)) ==
                QPointF(7, 0),
            "a Windows logical desktop gap must not contribute extra physical travel");
}

void globalMouseDesktopPointsMapAcrossMixedScaleDisplays() {
    ScreenshotDisplaySession displays;
    auto left = syntheticDisplay(QRect(-2400, -400, 2400, 1800), QRect(0, 0, 2400, 1800));
    left.logicalRect = QRect(-1200, -200, 1200, 900);
    displays.appendDisplay(left);
    auto right = syntheticDisplay(QRect(0, 0, 1920, 1080), QRect(2400, 400, 1920, 1080));
    right.logicalRect = QRect(0, 0, 1920, 1080);
    displays.appendDisplay(right);
    ScreenshotGeometryMapper geometry;
    const auto begin = geometry.physicalPositionForLogicalPoint(displays, QPointF(-1100.5, -100.5));
    const auto finish = geometry.physicalPositionForLogicalPoint(displays, QPoint(300, 200));
    require(begin == QPoint(-2201, -201) && finish == QPoint(300, 200),
            "Quartz desktop points must map independently on Retina and non-Retina displays");
    require(
        geometry.canvasPositionForPhysicalPoint(displays, begin) == QPointF(199, 199) &&
            geometry.canvasPositionForPhysicalPoint(displays, finish) == QPointF(2700, 600),
        "cross-display global drags must preserve capture pixel endpoints and negative origins");
    require(geometry.physicalPositionForLogicalPoint(displays, QPoint(0, 50)) == QPoint(0, 50),
            "the logical shared edge belongs to the adjacent display without double scaling");
    require(
        geometry.canvasPositionForLogicalPoint(displays, QPointF(-1100.25, -100.25)) ==
                QPointF(199.5, 199.5) &&
            geometry.canvasPositionForLogicalPoint(displays, QPointF(300.25, 200.25)) ==
                QPointF(2700.25, 600.25),
        "recognition drags must map fractional global positions directly across display scales");
    require(geometry.canvasPositionForLogicalPoint(displays, QPointF(0, 50)) == QPointF(2400, 450),
            "recognition drags must use the adjacent display at a shared logical edge");
    require(geometry.canvasPositionForLogicalPoint(displays, QPointF(-1300.25, -200)) ==
                QPointF(-200.5, 0),
            "out-of-display drags must retain their delta until the selection applies its bounds");
    ScreenshotDisplaySession fractional;
    left.logicalToPhysicalScale = 1.5;
    fractional.appendDisplay(left);
    require(
        geometry.canvasPositionForLogicalPoint(fractional, QPointF(-1100.25, -100.25)) ==
            QPointF(149.625, 149.625),
        "recognition drags must use the captured device scale rather than rounded window sizes");
    const QPointF canvasPoint(149.625, 149.625);
    require(geometry.canvasPositionForLogicalPoint(
                fractional, geometry.logicalPositionForCanvasPoint(left, canvasPoint)) ==
                canvasPoint,
            "global drag mapping must invert display presentation without quantizing the pointer");
    snow_shot::capture_detail::ScrollingSelectionMovement movement;
    require(
        movement.begin(ScreenshotScrollingRecognitionMode::Horizontal,
                       ScreenshotScrollingRecognitionMode::Horizontal, QRect(199, 199, 600, 400),
                       geometry.canvasPositionForLogicalPoint(displays, QPointF(-1100.5, -100.5))),
        "begin mixed-DPI scrolling movement");
    require(movement.update(geometry.canvasPositionForLogicalPoint(displays, QPoint(300, 200)),
                            QRect(0, 0, 4320, 1800)) == QRect(2700, 199, 600, 400),
            "scrolling movement must cross mixed-DPI displays without scaling or off-axis drift");
    ScreenshotDisplaySession empty;
    require(geometry.physicalPositionForLogicalPoint(empty, QPoint(-10, 20)) == QPoint(-10, 20),
            "coordinate conversion must have a stable fallback before display capture is ready");
    require(geometry.canvasPositionForLogicalPoint(empty, QPointF(-10.25, 20.5)) ==
                QPointF(-10.25, 20.5),
            "logical canvas mapping must preserve fractions before display capture is ready");
}

void physicalPointMappingUsesHalfOpenMonitorBounds() {
    ScreenshotDisplaySession displays;
    displays.appendDisplay(syntheticDisplay(QRect(0, 0, 100, 100), QRect(0, 0, 100, 100)));
    displays.appendDisplay(syntheticDisplay(QRect(100, 0, 200, 100), QRect(100, 0, 200, 100)));

    ScreenshotGeometryMapper geometry;
    require(geometry.displayForPhysicalPoint(displays, QPointF(50, 50)) == &displays.displayAt(0),
            "physical pointer inside the first monitor selected the wrong display");
    require(geometry.displayForPhysicalPoint(displays, QPointF(100, 50)) == &displays.displayAt(1),
            "the shared monitor edge must belong to the next half-open display");
    require(geometry.displayForPhysicalPoint(displays, QPointF(300, 50)) == nullptr,
            "a pointer on the exclusive right edge must not select a monitor");
}

void selectorDisplayIdentityPreventsMixedScaleCrossMapping() {
    ScreenshotDisplaySession displays;
    auto first = syntheticDisplay(QRect(0, 0, 200, 200), QRect(0, 0, 100, 100));
    first.stableId = QStringLiteral("display:1");
    first.canvasRect = QRect(0, 0, 200, 200);
    auto second = syntheticDisplay(QRect(100, 0, 100, 100), QRect(100, 0, 100, 100));
    second.stableId = QStringLiteral("display:2");
    second.canvasRect = QRect(200, 0, 100, 100);
    displays.appendDisplay(first);
    displays.appendDisplay(second);
    ScreenshotGeometryMapper geometry;
    const QRectF rect(120, 20, 20, 20);
    require(geometry.canvasRectForPhysicalRect(displays, rect, QStringLiteral("display:1")) == rect,
            "Retina selector output must remain on the queried display");
    require(geometry.canvasRectForPhysicalRect(displays, rect, QStringLiteral("display:2")) ==
                QRectF(220, 20, 20, 20),
            "secondary display output must map using its own canvas origin");
    require(
        geometry.canvasRectForPhysicalRect(displays, rect, QStringLiteral("display:3")).isEmpty(),
        "obsolete display output must not select a different monitor");
}

void batchedSelectorRectanglesPreserveClippingAndDisplayIdentity() {
    ScreenshotDisplaySession displays;
    auto first = syntheticDisplay(QRect(-200, -100, 200, 200), QRect(-100, -50, 100, 100));
    first.stableId = QStringLiteral("display:1");
    first.canvasRect = QRect(0, 0, 100, 100);
    auto second = syntheticDisplay(QRect(0, -100, 100, 200), QRect(0, -100, 100, 200));
    second.stableId = QStringLiteral("display:2");
    second.canvasRect = QRect(100, 0, 100, 200);
    auto inactive = second;
    inactive.stableId = QStringLiteral("display:3");
    inactive.active = false;
    displays.appendDisplay(first);
    displays.appendDisplay(second);
    displays.appendDisplay(inactive);
    ScreenshotGeometryMapper geometry;
    const QVector<QRectF> physical{QRectF(-300, -200, 500, 400),
                                   QRectF(-50.5, -25.5, 100, 50),
                                   QRectF(500, 500, 50, 50),
                                   {},
                                   QRectF(-200, -100, 1, 1)};
    for (const QString& identity : {QString(), QStringLiteral("display:1"),
                                    QStringLiteral("display:2"), QStringLiteral("display:3")}) {
        const auto canvas = geometry.canvasRectsForPhysicalRects(displays, physical, identity);
        require(canvas.size() == physical.size(),
                "batch mapping must preserve every path position");
        for (qsizetype index = 0; index < physical.size(); ++index)
            require(canvas.at(index) ==
                        geometry.canvasRectForPhysicalRect(displays, physical.at(index), identity),
                    "batch mapping must preserve clipping, fractional edges and queried display "
                    "identity");
    }
    require(geometry.canvasRectsForPhysicalRects(displays, {}).isEmpty(),
            "an empty selector path must map to an empty path");
}

void unchangedSelectionRectanglesPreserveReplacementSemantics() {
    ScreenshotSelectionModel selection;
    const QRectF rect(10, 20, 80, 60);
    require(selection.setSelectionRect(rect) && !selection.setSelectionRect(rect),
            "identical rectangle writes must report no displayed change");
    const QRegion custom = QRegion(rect.toRect()).subtracted(QRect(20, 30, 10, 10));
    selection.setSelectionRegion(custom);
    require(selection.setSelectionRect(rect) &&
                selection.selectionRegion() == QRegion(rect.toRect()),
            "a matching bounding rectangle must replace a custom region");
    selection.setDraftRegion(ScreenshotRegionGeometry(custom),
                             {rect.topLeft(), rect.bottomRight()});
    require(selection.setSelectionRect(rect) && !selection.constructionActive() &&
                selection.draftVertices().isEmpty() &&
                selection.selectionRegion() == QRegion(rect.toRect()),
            "a matching bounding rectangle must clear draft construction");
    for (auto operation : {ScreenshotSelectionModel::RegionOperation::Add,
                           ScreenshotSelectionModel::RegionOperation::Subtract}) {
        selection.setSelectionRegion(custom);
        selection.beginRegionOperation(operation);
        require(selection.setSelectionRect(rect), "first pending operand must change the marquee");
        const auto preview = selection.selectionRegion();
        require(
            !selection.setSelectionRect(rect) && selection.regionOperation() == operation &&
                selection.confirmedRegion() == ScreenshotRegionGeometry(custom) &&
                selection.selectionRegion() == preview,
            "an identical operand must preserve the pending operation and its confirmed region");
        require(selection.setSelectionRect({}) &&
                    selection.confirmedRegion() == ScreenshotRegionGeometry(custom) &&
                    selection.selectionRegion() == ScreenshotRegionGeometry(custom),
                "clearing a pending operand must preserve the confirmed region");
        selection.setSelectionRect(rect);
        static_cast<void>(selection.selectionRegion());
        selection.cancelRegionOperation();
        require(!selection.regionOperationActive() &&
                    selection.selectionRegion() == ScreenshotRegionGeometry(custom),
                "cancelling an operation with the same marquee bounds must invalidate its composed "
                "preview");
    }
}

void physicalWindowRectIsClippedAndMappedAcrossMonitors() {
    ScreenshotDisplaySession displays;
    displays.appendDisplay(syntheticDisplay(QRect(0, 0, 100, 100), QRect(0, 0, 100, 100)));
    displays.appendDisplay(syntheticDisplay(QRect(100, 0, 200, 100), QRect(100, 0, 200, 100)));

    ScreenshotGeometryMapper geometry;
    const QRectF windowRect(-25.0, 20.0, 350.0, 60.0);
    const QRectF canvasRect = geometry.canvasRectForPhysicalRect(displays, windowRect);
    require(canvasRect == QRectF(0.0, 20.0, 300.0, 60.0),
            "a cross-monitor window must be clipped to visible desktop geometry");

    const QRectF offDesktopRect(-80.0, -80.0, 40.0, 40.0);
    require(geometry.canvasRectForPhysicalRect(displays, offDesktopRect).isEmpty(),
            "a fully off-screen window must produce an empty selection geometry");
}

void dragAnchorDoesNotReplaceTheActualCursorPosition() {
    const QRectF selection(10.0, 10.0, 40.0, 40.0);
    // QRectF selections use half-open bounds, so the bottom-right screenshot
    // pixel is one unit inside the geometric edge returned by bottomRight().
    const QPointF cursorPosition(selection.right() - 1.0, selection.bottom() - 1.0);
    const std::optional<QPointF> anchor = screenshotSelectionDragAnchor(
        selection, ScreenshotSelectionDragMode::BottomRight, cursorPosition, 10.0);

    require(anchor.has_value() && anchor.value() == selection.bottomRight(),
            "bottom-right drags should keep the picker sample anchored to the handle");
    require(cursorPosition != anchor.value(),
            "a handle anchor must remain distinct from the cursor position used for navigation");
}

void shadowWidthPreservesSelectionAndToolbarPlacement() {
    const ScreenshotGeometryMapper geometry;
    ScreenshotToolbarPlacementSnapshot toolbar;
    toolbar.bottom.mainToolbarContentRect = QRect(0, 0, 300, 40);
    toolbar.bottom.occupiedContentRect = QRect(0, 0, 300, 80);
    toolbar.top.mainToolbarContentRect = QRect(0, 40, 300, 40);
    toolbar.top.occupiedContentRect = QRect(0, 0, 300, 80);
    for (const qreal scale : {1.0, 1.25, 1.5, 2.0}) {
        CapturedDisplayModel display;
        display.active = true;
        display.logicalRect = QRect(-1200, 0, 1200, 900);
        display.physicalRect =
            QRect(-qRound(1200 * scale), 0, qRound(1200 * scale), qRound(900 * scale));
        display.canvasRect = display.physicalRect;
        for (const int bottom : {400, 800, 880}) {
            ScreenshotSelectionModel selection;
            selection.setSelectionRect(
                QRectF(-900 * scale, 100 * scale, 600 * scale, (bottom - 100) * scale));
            const QRectF originalSelection = selection.normalizedSelection();
            const QRect originalPixels = selection.pixelSelection();
            ScreenshotToolbarPresentationState state;
            state.selectionPixels = originalPixels;
            state.selectionCanvas = originalSelection;
            const auto baseline = snow_shot::presentation::screenshotToolbarPlacement(
                state, geometry, &display, toolbar, display.logicalRect, 4);
            require(baseline.usesTopRightPlacement == (bottom == 880),
                    "fixture must cover both bottom and top toolbar placement");
            for (const int width : {1, 8, 32, 64, 0}) {
                static_cast<void>(selection.setShadowWidth(width));
                require(selection.normalizedSelection() == originalSelection &&
                            selection.pixelSelection() == originalPixels,
                        "shadow width must preserve the selection area and capture pixels");
                state.effectWidth = selection.shadowWidth();
                const auto placement = snow_shot::presentation::screenshotToolbarPlacement(
                    state, geometry, &display, toolbar, display.logicalRect, 4);
                require(placement.contentPosition == baseline.contentPosition &&
                            placement.usesTopRightPlacement == baseline.usesTopRightPlacement,
                        "shadow width must not move the toolbar or change its placement side");
            }
        }
    }
}
void toolbarAtDisplaySeamStaysOutsideTheSelection() {
    for (const QPoint origin : {QPoint(0, 0), QPoint(1600, 120), QPoint(-1600, -120)}) {
        for (const qreal backingScale : {1.0, 2.0}) {
            ScreenshotDisplaySession displays;
            for (const QRect bounds : {QRect(origin - QPoint(1600, 0), QSize(1600, 900)),
                                       QRect(origin, QSize(1600, 900))}) {
                CapturedDisplayModel display;
                display.active = true;
                display.canvasUsesPoints = true;
                display.capturedLogicalRect = bounds;
                display.physicalRect = bounds;
                display.backingScale = backingScale;
                displays.appendDisplay(std::move(display));
            }
            ScreenshotGeometryMapper geometry;
            geometry.rebuild(displays);
            const auto& display = displays.displayAt(1);
            ScreenshotToolbarPlacementSnapshot toolbar;
            toolbar.bottom = {QRect(100, 0, 700, 40), QRect(200, 44, 600, 44),
                              QRect(100, 0, 700, 88)};
            toolbar.top = {QRect(100, 48, 700, 40), QRect(200, 0, 600, 44), QRect(100, 0, 700, 88)};
            for (const int top : {200, 760}) {
                const QRect selection(origin + QPoint(0, top), QSize(200, 120));
                ScreenshotToolbarPresentationState state;
                state.selectionPixels = selection.translated(-geometry.canvasOrigin());
                state.selectionCanvas = state.selectionPixels;
                require(geometry.displayForCanvasRect(displays, state.selectionCanvas) == &display,
                        "a selection flush with the seam must belong to the right-hand display");
                const auto placement = snow_shot::presentation::screenshotToolbarPlacement(
                    state, geometry, &display, toolbar, display.logicalRect, 4);
                require(placement.usesTopRightPlacement == (top == 760),
                        "seam adjustment must choose the side with enough vertical space");
                const auto& layout = placement.usesTopRightPlacement ? toolbar.top : toolbar.bottom;
                const QRect occupied =
                    layout.occupiedContentRect.translated(placement.contentPosition);
                require(display.logicalRect.contains(occupied) &&
                            occupied.left() == selection.left() && !occupied.intersects(selection),
                        "a seam-clamped toolbar must stay on the selected display and outside the "
                        "capture region regardless of backing scale");
            }
        }
    }
}

void screenshotToolbarInsetsRightAndBottomOnlyInFallback() {
    constexpr int gap = 4;
    const ScreenshotGeometryMapper geometry;
    CapturedDisplayModel display;
    display.active = true;
    display.logicalRect = QRect(-1200, -900, 1200, 900);
    display.canvasRect = QRect(0, 0, 1800, 1350);
    const QRect& bounds = display.logicalRect;
    ScreenshotToolbarPlacementSnapshot toolbar;
    toolbar.bottom = {QRect(100, 0, 200, 40), QRect(0, 44, 300, 36), QRect(0, 0, 300, 80)};
    toolbar.top = {QRect(100, 40, 200, 40), QRect(0, 0, 300, 36), QRect(0, 0, 300, 80)};

    const auto place = [&](const QRect& selection) {
        ScreenshotToolbarPresentationState state;
        state.selectionPixels = selection;
        state.selectionCanvas = selection;
        return snow_shot::presentation::screenshotToolbarPlacement(state, geometry, &display,
                                                                   toolbar, bounds, gap);
    };

    for (const auto& [selectionWidth, expectedRightGap] :
         {std::pair{1800, gap}, std::pair{1794, gap}, std::pair{1785, 9}}) {
        const auto placement = place(QRect(0, 0, selectionWidth, 1350));
        const QRect occupied =
            toolbar.bottom.occupiedContentRect.translated(placement.contentPosition);
        require(!placement.usesTopRightPlacement && bounds.contains(occupied),
                "fallback must use the bottom layout and keep both toolbar rows on the display");
        require(bounds.right() - occupied.right() == expectedRightGap &&
                    bounds.bottom() - occupied.bottom() == gap,
                "fallback must apply the logical margin independently to both occupied edges");
    }

    const auto below = place(QRect(0, 150, 1800, 300));
    const auto above = place(QRect(0, 1200, 1800, 150));
    require(!below.usesTopRightPlacement && above.usesTopRightPlacement &&
                toolbar.bottom.occupiedContentRect.translated(below.contentPosition).right() ==
                    bounds.right() &&
                toolbar.top.occupiedContentRect.translated(above.contentPosition).right() ==
                    bounds.right(),
            "fitting bottom and top anchors must keep their original display-edge positions");
}

void logicalPinSelectionUsesDesktopBounds() {
    ScreenshotDisplaySession displays;
    for (const auto& entry :
         {std::pair{QRect(-800, -300, 800, 600), 2.0}, std::pair{QRect(0, 0, 1000, 700), 1.0}}) {
        CapturedDisplayModel display;
        display.active = true;
        display.canvasUsesPoints = true;
        display.capturedLogicalRect = entry.first;
        display.physicalRect = entry.first;
        display.backingScale = entry.second;
        display.image = QImage(QSize(qRound(entry.first.width() * entry.second),
                                     qRound(entry.first.height() * entry.second)),
                               QImage::Format_RGB32);
        display.image.fill(Qt::white);
        displays.appendDisplay(std::move(display));
    }
    ScreenshotGeometryMapper geometry;
    geometry.rebuild(displays);
    for (const QRect desktop :
         {QRect(-700, -220, 301, 201), QRect(100, 80, 300, 200), QRect(-20, 40, 100, 101)}) {
        const QRect selection = desktop.translated(-geometry.canvasOrigin());
        for (const int padding : {0, 7}) {
            const QSize surfaceSize = selection.size() + QSize(padding * 2, padding * 2);
            const auto placement = geometry.pinnedImagePlacement(displays, selection, surfaceSize,
                                                                 QPoint(padding, padding));
            require(placement.valid &&
                        placement.geometry.nativeGeometry ==
                            desktop.adjusted(-padding, -padding, padding, padding) &&
                        placement.geometry.initialWindowSize == surfaceSize,
                    "logical pin selection must retain negative origins, mixed display bounds and "
                    "effects");
        }
        const auto spec = screenshotSelectionRenderSpec(displays, selection);
        const qreal expectedScale = desktop.x() < 0 ? 2. : 1.;
        require(spec.isValid() && spec.scale == expectedScale &&
                    spec.pixelSize == QSize(qRound(selection.width() * expectedScale),
                                            qRound(selection.height() * expectedScale)),
                "logical geometry must retain the highest intersecting source resolution");
    }
}
} // namespace

snow_shot::storage::CaptureHistoryRecord historyRecord(const QRect& selection, const QSize& image,
                                                       int shadowWidth) {
    snow_shot::storage::CaptureHistoryRecord record;
    record.selection.rectangle = selection;
    record.selection.shadowWidth = shadowWidth;
    record.selection.shadowColor = QColor(0x33, 0x33, 0x33);
    record.result = snow_shot::storage::CaptureHistoryResultRecord{image, 1};
    record.scrolling = false;
    record.desktopGeometry = snow_shot::storage::CaptureHistoryDesktopGeometry{};
    return record;
}

ScreenshotPinnedSelectionRequest
placeHistoryPin(ScreenshotDisplaySession& displays,
                const snow_shot::storage::CaptureHistoryRecord& record, const QRect& selection,
                const char* message) {
    ScreenshotGeometryMapper geometry;
    geometry.rebuild(displays);
    ScreenshotResultStyle style{record.selection.cornerRadius, record.selection.shadowWidth,
                                record.selection.shadowColor};
    style.borderType = record.selection.borderType;
    style.borderWidth = record.selection.borderWidth;
    style.shadowOffset = record.selection.shadowOffset;
    style.borderOffset = record.selection.borderOffset;
    auto captured = record;
    captured.desktopGeometry = snow_shot::storage::CaptureHistoryDesktopGeometry{
        geometry.canvasOrigin(), displays.displayAt(0).canvasUsesPoints};
    const auto actual =
        snow_shot::presentation::historySelectionPinPlacement(captured, displays, geometry);
    const auto live = screenshotSelectionPinRequest(displays, geometry, selection, style);
    const auto layout = ScreenshotResultCompositor::layoutForContent(selection.size(), style);
    const auto expected = geometry.pinnedImagePlacement(
        displays, selection, layout.outputRect.size(), layout.contentRect.topLeft());
    const QRectF expectedSurface = QRectF(selection).marginsAdded(layout.effectInsets);
    require(layout.isValid() && expected.valid &&
                actual.geometry.nativeGeometry == live.geometry.nativeGeometry &&
                actual.geometry.canvasSourceRect == live.geometry.canvasSourceRect &&
                actual.surfaceCanvasRect == live.surfaceCanvasRect &&
                actual.contentCanvasRect == live.contentCanvasRect &&
                actual.initialWindowSize == live.initialWindowSize &&
                actual.selection == live.selection &&
                actual.geometry.nativeGeometry == expected.geometry.nativeGeometry &&
                actual.initialWindowSize == layout.outputRect.size() &&
                actual.surfaceCanvasRect == expectedSurface &&
                actual.surfaceCanvasRect.size() == QSizeF(actual.initialWindowSize),
            message);
    return actual;
}

void historyPinPreservesDesktopCoordinatesAcrossLayoutChanges() {
    for (const bool points : {false, true}) {
        ScreenshotDisplaySession displays;
        for (const QRect bounds : {QRect(-1920, -1080, 1920, 1080), QRect(0, 0, 1920, 1080)}) {
            CapturedDisplayModel display;
            display.active = true;
            display.physicalRect = bounds;
            display.canvasUsesPoints = points;
            if (points) {
                display.capturedLogicalRect = bounds;
                display.backingScale = 2.0;
            }
            displays.appendDisplay(std::move(display));
        }
        ScreenshotGeometryMapper geometry;
        geometry.rebuild(displays);
        auto record = historyRecord(QRect(100, 100, 200, 100), QSize(216, 116), 8);
        record.desktopGeometry =
            snow_shot::storage::CaptureHistoryDesktopGeometry{QPoint(), points};
        auto request =
            snow_shot::presentation::historySelectionPinPlacement(record, displays, geometry);
        require(request.geometry.nativeGeometry == QRect(92, 92, 216, 116) &&
                    request.selection == QRect(2020, 1180, 200, 100),
                "adding displays left and above must not move a saved pin on the original monitor");

        // A removed left/top display must not cause its coordinates to be interpreted on
        // the remaining monitor. A capture on the remaining monitor still restores there.
        ScreenshotDisplaySession remaining;
        CapturedDisplayModel primary;
        primary.active = true;
        primary.physicalRect = QRect(0, 0, 1920, 1080);
        primary.canvasUsesPoints = points;
        primary.capturedLogicalRect = points ? primary.physicalRect : QRect();
        remaining.appendDisplay(std::move(primary));
        geometry.rebuild(remaining);
        record.desktopGeometry->canvasOrigin = QPoint(-1920, -1080);
        record.selection.rectangle = QRect(2020, 1180, 200, 100);
        request =
            snow_shot::presentation::historySelectionPinPlacement(record, remaining, geometry);
        require(request.geometry.nativeGeometry == QRect(92, 92, 216, 116),
                "removing other monitors must preserve a pin's absolute desktop position");
        record.selection.rectangle = QRect(100, 100, 200, 100);
        require(snow_shot::presentation::historySelectionPinPlacement(record, remaining, geometry)
                    .geometry.nativeGeometry.isEmpty(),
                "a selection on a removed monitor must use fallback placement");
        record.desktopGeometry->canvasOrigin = QPoint();
        record.selection.rectangle = QRect(-20, 100, 100, 50);
        request =
            snow_shot::presentation::historySelectionPinPlacement(record, remaining, geometry);
        require(request.geometry.nativeGeometry == QRect(-28, 92, 116, 66),
                "partly visible selections must retain their position and shadow padding");
        record.desktopGeometry->canvasOrigin = QPoint(std::numeric_limits<int>::max(), 0);
        record.selection.rectangle = QRect(100, 100, 200, 100);
        require(snow_shot::presentation::historySelectionPinPlacement(record, remaining, geometry)
                    .geometry.nativeGeometry.isEmpty(),
                "persisted coordinates must not wrap when converting into the current canvas");
        record.desktopGeometry->canvasOrigin = QPoint();
        record.desktopGeometry->canvasUsesPoints = !points;
        require(snow_shot::presentation::historySelectionPinPlacement(record, remaining, geometry)
                    .geometry.nativeGeometry.isEmpty(),
                "pixel and point coordinate spaces must not be mixed");
        record.desktopGeometry.reset();
        require(!snow_shot::presentation::historyRecordSupportsSelectionPin(record),
                "records without capture-time desktop geometry must use fallback placement");
    }
}

void historyPinMatchesScreenshotSelectionPlacement() {
    {
        ScreenshotDisplaySession displays;
        CapturedDisplayModel display;
        display.active = true;
        display.physicalRect = QRect(0, 0, 1920, 1080);
        displays.appendDisplay(std::move(display));
        const auto plain =
            placeHistoryPin(displays, historyRecord(QRect(40, 50, 200, 100), QSize(200, 100), 0),
                            QRect(40, 50, 200, 100),
                            "a shadowless history selection must use the recorded "
                            "rectangle");
        require(plain.geometry.nativeGeometry == QRect(40, 50, 200, 100),
                "a shadowless history pin must keep the selection position and size");
        auto editable = historyRecord(QRect(40, 50, 200, 100), QSize(200, 100), 0);
        editable.selection.region = QRegion(40, 50, 50, 100) + QRect(190, 50, 50, 100);
        editable.selection.layoutCompaction = {true, 3};
        const auto restored = placeHistoryPin(displays, editable, editable.selection.rectangle,
                                              "re-pinning preserves the original island positions");
        require(!restored.layoutChanged() && restored.rasterFrame &&
                    restored.rasterFrame->sourceSize == restored.initialWindowSize,
                "the history pin window and outline use the same rendered layout");
        const auto shadowed =
            placeHistoryPin(displays, historyRecord(QRect(40, 50, 200, 100), QSize(216, 116), 8),
                            QRect(40, 50, 200, 100),
                            "a shadowed history selection must match screenshot pin placement");
        require(shadowed.geometry.nativeGeometry == QRect(32, 42, 216, 116) &&
                    shadowed.initialWindowSize == QSize(216, 116),
                "shadow padding must expand the history pin the same way as a screenshot pin");
        auto shifted = historyRecord(QRect(40, 50, 200, 100), QSize(216, 111), 4);
        shifted.selection.shadowOffset = QPoint(12, -7);
        shifted.selection.borderOffset = QPoint(-15, 8);
        const auto shadowPin = placeHistoryPin(displays, shifted, shifted.selection.rectangle,
                                               "history pins retain asymmetric shadow padding");
        require(shadowPin.geometry.nativeGeometry == QRect(40, 39, 216, 111),
                "the pin's origin subtracts the leading insets only");
        shifted.selection.borderType = ScreenshotSelectionBorderType::Border;
        shifted.selection.borderWidth = 3;
        shifted.result = snow_shot::storage::CaptureHistoryResultRecord{QSize(218, 111), 1};
        const auto borderPin = placeHistoryPin(displays, shifted, shifted.selection.rectangle,
                                               "a border pin ignores the stored shadow offset");
        require(borderPin.geometry.nativeGeometry == QRect(22, 50, 218, 111),
                "a shifted border must not move the selected desktop pixels");
    }
    {
        ScreenshotDisplaySession displays;
        CapturedDisplayModel display;
        display.active = true;
        display.physicalRect = QRect(-1920, 0, 1920, 1080);
        displays.appendDisplay(std::move(display));
        const auto placed = placeHistoryPin(
            displays, historyRecord(QRect(100, 80, 300, 200), QSize(300, 200), 0),
            QRect(100, 80, 300, 200),
            "a selection on a negative-origin display must keep its desktop position");
        require(placed.geometry.nativeGeometry == QRect(-1820, 80, 300, 200),
                "negative display origins must be added back to the recorded canvas selection");
    }
    {
        ScreenshotDisplaySession displays;
        CapturedDisplayModel display;
        display.active = true;
        display.canvasUsesPoints = true;
        display.capturedLogicalRect = QRect(-800, -300, 800, 600);
        display.physicalRect = display.capturedLogicalRect;
        display.backingScale = 2.0;
        displays.appendDisplay(std::move(display));
        const auto placed =
            placeHistoryPin(displays, historyRecord(QRect(100, 80, 120, 60), QSize(256, 136), 4),
                            QRect(100, 80, 120, 60),
                            "a point-space history selection must match screenshot pin placement");
        require(placed.geometry.nativeGeometry == QRect(-704, -224, 128, 68) &&
                    placed.initialWindowSize == QSize(128, 68) &&
                    placed.surfaceCanvasRect.size() == QSizeF(128, 68) &&
                    placed.geometry.nativeGeometry.size() != QSize(256, 136),
                "high-dpi history pins must keep the logical selection size, including shadow");
    }
    {
        ScreenshotDisplaySession displays;
        CapturedDisplayModel display;
        display.active = true;
        display.canvasUsesPoints = true;
        display.capturedLogicalRect = QRect(0, 0, 800, 600);
        display.physicalRect = display.capturedLogicalRect;
        display.backingScale = 1.5;
        displays.appendDisplay(std::move(display));
        const QRect selection(10, 20, 101, 50);
        const QSize image(156, 79);
        const auto placed =
            placeHistoryPin(displays, historyRecord(selection, image, 1), selection,
                            "a fractional-scale history selection must keep the canvas surface");
        require(placed.initialWindowSize == QSize(103, 52) &&
                    placed.surfaceCanvasRect == QRectF(9, 19, 103, 52) &&
                    placed.geometry.nativeGeometry.size() == placed.initialWindowSize &&
                    placed.initialWindowSize != image,
                "fractional scale must pin the selection surface, not the bitmap pixel size");
    }
    {
        ScreenshotDisplaySession displays;
        CapturedDisplayModel display;
        display.active = true;
        display.physicalRect = QRect(0, 0, 1920, 1080);
        displays.appendDisplay(std::move(display));
        ScreenshotGeometryMapper geometry;
        geometry.rebuild(displays);
        auto scrolling = historyRecord(QRect(20, 30, 300, 200), QSize(300, 2400), 0);
        scrolling.scrolling = true;
        auto legacy = historyRecord(QRect(40, 50, 200, 100), QSize(200, 100), 0);
        legacy.scrolling = std::nullopt;
        auto imported = historyRecord(QRect(40, 50, 200, 100), QSize(200, 100), 0);
        imported.contentKind = snow_shot::storage::CaptureHistoryContentKind::Image;
        const auto scrollingPin =
            snow_shot::presentation::historySelectionPinPlacement(scrolling, displays, geometry);
        const auto legacyPin =
            snow_shot::presentation::historySelectionPinPlacement(legacy, displays, geometry);
        const auto imagePin =
            snow_shot::presentation::historySelectionPinPlacement(imported, displays, geometry);
        const auto offScreen = snow_shot::presentation::historySelectionPinPlacement(
            historyRecord(QRect(5000, 5000, 80, 40), QSize(80, 40), 0), displays, geometry);
        require(scrollingPin.geometry.nativeGeometry.isEmpty() &&
                    legacyPin.geometry.nativeGeometry.isEmpty() &&
                    imagePin.geometry.nativeGeometry.isEmpty() &&
                    offScreen.geometry.nativeGeometry.isEmpty(),
                "scrolling captures, marker-less records, imported images, and off-desktop "
                "selections must not use selection placement");
        // The marker, not the bitmap size, decides: the same tall image pins at its selection
        // once the record says the capture was not scrolling.
        const auto marked = placeHistoryPin(
            displays, historyRecord(QRect(20, 30, 300, 200), QSize(300, 2400), 0),
            QRect(20, 30, 300, 200),
            "a non-scrolling record must keep selection placement regardless of image size");
        require(marked.geometry.nativeGeometry == QRect(20, 30, 300, 200),
                "a non-scrolling record with a tall image must pin at the recorded selection");
    }
}

void historyPinDesktopUsesNativeMonitorRects() {
    int argc = 1;
    char argument[] = "history-pin-desktop";
    char* argv[] = {argument, nullptr};
    QGuiApplication application(argc, argv);
    const QList<QScreen*> screens = QGuiApplication::screens();
    require(!screens.isEmpty(), "history pin desktop needs a screen");

    // A rectangle unlike anything Qt reports for the screen, so an accidental fallback to
    // pre-capture geometry cannot pass.
    const QRect monitor(1919, -1079, 1234, 555);
    auto displays = snow_shot::presentation::historyPinDisplaySession(
        screens, [&monitor](const QScreen&) { return monitor; });
    require(displays.size() == screens.size(), "history pin desktop must include every screen");
#ifdef Q_OS_WIN
    for (qsizetype index = 0; index < displays.size(); ++index) {
        require(displays.displayAt(index).physicalRect == monitor,
                "history pin desktop must use the native monitor rectangle, not Qt geometry");
    }

    ScreenshotGeometryMapper geometry;
    geometry.rebuild(displays);
    const QRect selection(4, 8, 64, 40);
    auto record = historyRecord(selection, selection.size(), 0);
    record.desktopGeometry->canvasOrigin = geometry.canvasOrigin();
    const auto placed =
        snow_shot::presentation::historySelectionPinPlacement(record, displays, geometry);
    require(placed.isPrepared() &&
                placed.geometry.nativeGeometry == selection.translated(geometry.canvasOrigin()),
            "history pin must return to the recorded selection on the native desktop");

    // One unreadable monitor fails the whole desktop instead of pinning from mixed spaces.
    const auto failed = snow_shot::presentation::historyPinDisplaySession(
        screens, [](const QScreen&) { return QRect(); });
    require(failed.size() == 0, "an unreadable monitor must fail the whole history pin desktop");

    // The real query needs the native Windows platform; offscreen runs skip it.
    if (QGuiApplication::platformName() == QStringLiteral("windows")) {
        for (QScreen* screen : screens) {
            const QRect native = snow_shot::platform::windows::nativeMonitorRect(*screen);
            require(!native.isEmpty(), "the native monitor rectangle must be available");
            const auto qt = ScreenshotGeometryMapper::preCaptureDisplayModel(*screen);
            require(qt.physicalRect == native,
                    "capture startup must use native bounds even when logical extents round");
            require(qt.logicalRect == screen->geometry() &&
                        qt.logicalToPhysicalScale == screen->devicePixelRatio(),
                    "native bounds must preserve Qt's independent logical geometry and DPI");
            CapturedDisplayModel frame;
            frame.name = QStringLiteral("native-device");
            frame.stableId = QStringLiteral("native-display");
            frame.physicalRect = native;
            require(matchStartupDisplays({qt}, {0}, {frame}, [](const auto&) { return true; })
                        .has_value(),
                    "friendly Qt names must bind to native capture bounds at fractional DPI");
        }
    }
#endif
}

void selectionResultPixelSizeMatchesExportLayout() {
    const QSize selection(101, 50);
    const qreal scale = 1.5;
    const int shadowWidth = 1;
    const QSize content = screenshotSelectionRenderedPixelSize(selection, scale);
    const auto style = ScreenshotResultCompositor::scaledStyle(
        ScreenshotResultStyle{0, shadowWidth, QColor(0x33, 0x33, 0x33)}, scale);
    const int shadowPixels = style.effectWidth();
    const auto layout = ScreenshotResultCompositor::layoutForContent(content, style);
    require(content == QSize(152, 75) && shadowPixels == 2 && layout.isValid() &&
                layout.outputRect.size() == QSize(156, 79),
            "export pixel size must use the render spec and compositor layout");
    require(screenshotSelectionRenderedPixelSize(QSize(1, 1), 1.1) == QSize(2, 2),
            "composited selections ceil partial pixels");
}

void historyBorderAppearanceDoesNotDependOnPlacement() {
    auto record = historyRecord(QRect(5000, 5000, 100, 50), QSize(232, 132), 8);
    record.selection.cornerRadius = 12;
    record.desktopGeometry.reset();
    const auto appearance = snow_shot::presentation::historySelectionBorderAppearance(record);
    require(appearance && appearance->hasShadow && appearance->cornerRadius == 12 &&
                appearance->sourceSize == QSize(116, 66) &&
                appearance->contentRect == QRectF(8, 8, 100, 50),
            "history fallback must retain capture-time appearance and logical-to-raster scale");
    record.selection.region = QRegion(5000, 5000, 20, 50).united(QRegion(5080, 5000, 20, 50));
    record.selection.layoutCompaction = {true, 3};
    const auto original = snow_shot::presentation::historySelectionBorderAppearance(record);
    require(original && original->sourceSize == QSize(116, 66) &&
                original->contentRect == QRectF(8, 8, 100, 50),
            "editable history uses the rendered layout despite the compaction preference");
    record.result->layout.compaction = record.selection.layoutCompaction;
    const auto compacted = snow_shot::presentation::historySelectionBorderAppearance(record);
    require(compacted && compacted->sourceSize == QSize(75, 66) &&
                compacted->contentRect == QRectF(8, 8, 59, 50),
            "history appearance uses compacted dimensions without altering source selection");
    record.selection.region.reset();
    record.selection.layoutCompaction = {};
    record.scrolling = true;
    record.result->imageSize = QSize(232, 1016);
    const auto scrolling = snow_shot::presentation::historySelectionBorderAppearance(record);
    require(scrolling && scrolling->contentRect == QRectF(16, 16, 200, 984) &&
                scrolling->cornerRadius == 24,
            "scrolling history must derive content height from its saved raster");
    record.contentKind = snow_shot::storage::CaptureHistoryContentKind::Image;
    require(!snow_shot::presentation::historySelectionBorderAppearance(record),
            "imported history images must not inherit selection settings");
}

void selectionDisplayUnitsPreserveGeometryAndOrigins() {
    using Unit = ScreenshotSelectionDisplayUnit;
    ScreenshotGeometryMapper geometry;
    for (const qreal dpi : {1.0, 1.25, 1.5, 2.0}) {
        ScreenshotDisplaySession displays;
        CapturedDisplayModel left;
        left.active = true;
        left.physicalRect = QRect(-1000, -200, 1000, 800);
        left.canvasRect = QRect(0, 0, 1000, 800);
        left.logicalRect = QRect(-1000, -200, 800, 640);
        left.logicalToPhysicalScale = dpi;
        displays.appendDisplay(left);
        auto right = left;
        right.physicalRect = QRect(0, -200, 1600, 1000);
        right.canvasRect = QRect(1000, 0, 1600, 1000);
        right.logicalToPhysicalScale = 2.0;
        displays.appendDisplay(right);
        const QRect selection(101, 51, 101, 53);
        const auto physical = screenshotSelectionDisplayConversion(geometry, displays, selection,
                                                                   Unit::PhysicalPixels);
        const auto logical = screenshotSelectionDisplayConversion(geometry, displays, selection,
                                                                  Unit::LogicalPixels);
        require(physical.selection.position == QPointF(101, 51) &&
                    physical.selection.size == QSizeF(101, 53),
                "physical display must preserve capture-relative geometry");
        require(std::abs(logical.scale - 1.0 / dpi) < 0.00001 &&
                    std::abs(logical.selection.size.width() - 101.0 / dpi) < 0.00001 &&
                    std::abs(logical.selection.position.x() - 101.0 / dpi) < 0.00001,
                "logical selection must divide coordinates and size by the owner's DPI factor");
        const auto picker =
            screenshotMagnifierDisplayPosition(geometry, right, QPoint(101, -99), logical);
        require(std::abs(picker.x() - 101.0 / dpi) < 0.00001 &&
                    std::abs(picker.y() + 99.0 / dpi) < 0.00001,
                "magnifier on another monitor must retain desktop origin and use selection scale");
        for (const auto& conversion : {physical, logical}) {
            require(screenshotMagnifierRelativeDisplayPosition(
                        geometry, left, QPoint(-899, -149), selection, conversion) == QPointF(0, 0),
                    "selection top-left must be relative origin despite desktop offsets");
            require(screenshotMagnifierRelativeDisplayPosition(geometry, right, QPoint(101, -99),
                                                               selection, conversion) ==
                        QPointF(1000, 50) * conversion.scale,
                    "cross-monitor relative coordinates must use the selection scale");
            require(screenshotMagnifierRelativeDisplayPosition(geometry, left, QPoint(-999, -199),
                                                               selection, conversion) ==
                        QPointF(-100, -50) * conversion.scale,
                    "samples above and left of selection must retain negative offsets");
            require(screenshotMagnifierRelativeDisplayPosition(
                        geometry, left, QPoint(-899, -149), QRect(91, 31, 200, 200), conversion) ==
                        QPointF(10, 20) * conversion.scale,
                    "moved and resized selection must immediately change relative origin");
            require(!screenshotMagnifierRelativeDisplayPosition(geometry, left, QPoint(-899, -149),
                                                                {}, conversion),
                    "empty selection must not provide a relative coordinate");
        }
        const auto noSelection = screenshotSelectionDisplayConversion(geometry, displays, {},
                                                                      Unit::LogicalPixels, &right);
        require(noSelection.scale == 0.5, "without selection use the sampling monitor scale");
        const auto centeredRight = screenshotSelectionDisplayConversion(
            geometry, displays, QRect(900, 50, 300, 101), Unit::LogicalPixels);
        require(centeredRight.scale == 0.5,
                "mixed-DPI selection must belong to its center monitor");
        const auto centerInGap = screenshotSelectionDisplayConversion(
            geometry, displays, QRect(900, 790, 100, 100), Unit::LogicalPixels);
        require(std::abs(centerInGap.scale - 1.0 / dpi) < 0.00001,
                "a center outside displays must use the existing corner fallback");
        const auto outside = screenshotSelectionDisplayConversion(
            geometry, displays, QRect(-100, 0, 50, 50), Unit::LogicalPixels);
        require(std::isfinite(outside.scale) && outside.scale > 0,
                "selection owner fallback must provide a usable scale outside displays");
    }
    require(screenshotSelectionDisplayValue(80.8) == QStringLiteral("81") &&
                screenshotSelectionDisplayValue(67.3333) == QStringLiteral("67") &&
                screenshotSelectionDisplayValue(50.0) == QStringLiteral("50") &&
                screenshotSelectionDisplayValue(-0.04) == QStringLiteral("0") &&
                screenshotSelectionDisplayValue(-79.26) == QStringLiteral("-79") &&
                screenshotSelectionDisplayValue(50.5) == QStringLiteral("51") &&
                screenshotSelectionDisplayValue(-50.5) == QStringLiteral("-51") &&
                screenshotSelectionDisplayValue(67.1) == screenshotSelectionDisplayValue(67.4),
            "display formatting must round to whole numbers without decimals or negative zero");
}

void pointCanvasDisplayUnitsMatchExport() {
    using Unit = ScreenshotSelectionDisplayUnit;
    ScreenshotGeometryMapper geometry;
    for (const qreal backing : {1.0, 1.5, 2.0}) {
        ScreenshotDisplaySession displays;
        CapturedDisplayModel left;
        left.active = true;
        left.canvasUsesPoints = true;
        left.logicalRect = QRect(-500, -100, 500, 400);
        left.canvasRect = QRect(0, 0, 500, 400);
        left.physicalRect = QRect(-1000, -200, qRound(500 * backing), qRound(400 * backing));
        left.backingScale = backing;
        left.image = QImage(left.physicalRect.size(), QImage::Format_RGB32);
        displays.appendDisplay(left);
        auto right = left;
        right.logicalRect = QRect(0, -100, 500, 400);
        right.canvasRect = QRect(500, 0, 500, 400);
        right.physicalRect = right.logicalRect;
        right.backingScale = 1.0;
        right.image = QImage(500, 400, QImage::Format_RGB32);
        displays.appendDisplay(right);
        for (const QRect selection :
             {QRect(50, 50, 101, 53), QRect(450, 50, 151, 53), QRect(550, 50, 101, 53)}) {
            const auto before = screenshotSelectionRenderSpec(displays, selection);
            const auto physical = screenshotSelectionDisplayConversion(
                geometry, displays, selection, Unit::PhysicalPixels);
            const auto logical = screenshotSelectionDisplayConversion(geometry, displays, selection,
                                                                      Unit::LogicalPixels);
            require(before.isValid() && physical.selection.size == QSizeF(before.pixelSize) &&
                        physical.scale == before.scale &&
                        physical.selection.position == QPointF(selection.topLeft()) * before.scale,
                    "physical readout must use export scale and ceiled dimensions");
            require(logical.scale == 1.0 && logical.selection.size == QSizeF(selection.size()) &&
                        logical.selection.position == selection.topLeft(),
                    "logical readout must preserve point canvas geometry");
            require(
                screenshotMagnifierDisplayPosition(geometry, left, left.physicalRect.topLeft(),
                                                   physical) ==
                    QPointF(left.logicalRect.topLeft()) * before.scale,
                "point-backed magnifier must convert to desktop points before selection scaling");
            for (const auto& conversion : {physical, logical}) {
                require(
                    screenshotMagnifierRelativeDisplayPosition(
                        geometry, left, left.physicalRect.topLeft(), selection, conversion) ==
                        -QPointF(selection.topLeft()) * conversion.scale,
                    "point canvas relative origin must use canvas coordinates and export scale");
                require(screenshotMagnifierRelativeDisplayPosition(
                            geometry, right, right.physicalRect.topLeft(), selection, conversion) ==
                            (QPointF(500, 0) - QPointF(selection.topLeft())) * conversion.scale,
                        "mixed backing scales must preserve a common relative canvas origin");
            }
            require(screenshotSelectionRenderSpec(displays, selection).pixelSize ==
                        before.pixelSize,
                    "display conversions must not change export dimensions");
        }
    }
}

void displayOwnerPreservesProbePriority() {
    ScreenshotDisplaySession displays;
    const auto append = [&](const QRect& bounds) {
        CapturedDisplayModel display;
        display.active = true;
        display.canvasRect = bounds;
        displays.appendDisplay(display);
    };
    // Session order deliberately opposes probe priority.
    append(QRect(90, 90, 20, 20));
    append(QRect(90, 0, 20, 20));
    append(QRect(0, 0, 20, 20));
    append(QRect(40, 40, 20, 20));
    append(QRect(40, 40, 20, 20));
    ScreenshotGeometryMapper geometry;
    const QRect selection(0, 0, 100, 100);
    require(geometry.displayForCanvasRect(displays, selection) == &displays.displayAt(3),
            "center must outrank earlier corners, with session order breaking overlap ties");
    displays.displayAt(3).active = false;
    displays.displayAt(4).active = false;
    require(geometry.displayForCanvasRect(displays, selection) == &displays.displayAt(2),
            "top-left must outrank earlier top-right and bottom-right displays");
    displays.displayAt(2).active = false;
    require(geometry.displayForCanvasRect(displays, selection) == &displays.displayAt(1),
            "top-right must outrank bottom-right");
    require(geometry.displayForCanvasRect(displays, QRect(200, 0, 10, 10)) ==
                &displays.displayAt(1),
            "selections outside all displays must retain the nearest-center fallback");
    displays.displayAt(0).active = false;
    displays.displayAt(1).active = false;
    require(geometry.displayForCanvasRect(displays, selection) == nullptr,
            "inactive displays must never own a selection");
}

int main() {
    exportWindowLookupUsesSelectionCenter();
    liveWindowTargetingUsesCenterThenClockwiseCorners();
    liveWindowTargetingPreservesDesktopPointsAndDisplayGaps();
    selectionRevisionTracksGeometryEffectsAndNoOpRestoration();
    selectionRevisionTracksRegionsAndIgnoresPresentationCaches();
    selectionRevisionAssignmentsRemainOwnedByTheDestination();
    interactionRevisionTracksSelectionReentryAndGestureBoundaries();
    displayOwnerPreservesProbePriority();
    selectionDisplayUnitsPreserveGeometryAndOrigins();
    pointCanvasDisplayUnitsMatchExport();
    historyBorderAppearanceDoesNotDependOnPlacement();
    historyPinPreservesDesktopCoordinatesAcrossLayoutChanges();
    selectionResultPixelSizeMatchesExportLayout();
    historyPinMatchesScreenshotSelectionPlacement();
    logicalPinSelectionUsesDesktopBounds();
    shadowWidthPreservesSelectionAndToolbarPlacement();
    toolbarAtDisplaySeamStaysOutsideTheSelection();
    screenshotToolbarInsetsRightAndBottomOnlyInFallback();
    lockedAspectRatioAppliesToEveryResizeHandle();
    lockedResizeStaysInsideBoundsWithoutDistorting();
    lockedResizeAllowsFlippingAcrossOppositeEdges();
    lockedCornerResizeCanFlipBothAxes();
    unlockedResizeCanChangeAspectRatio();
    changedAspectRatioResizeTracksDrivenAxis();
    persistedAspectRatioLockConstrainsNewMarquee();
    aspectRatioPresetsPreserveWidthAndExactGeometry();
    closestAspectRatioPresetUsesUnconstrainedRectangle();
    aspectRatioPresetsFitCanvasWithoutDistortion();
    aspectRatioPresetLifecyclePreservesExplicitAndCustomLocks();
    lockedToolbarWheelResizeFitsBothDimensionsTogether();
    grabAdjustmentSnapsOnlyTheDraggedEdgesToThePressPosition();
    grabAdjustmentRespectsBoundsAndMinimumSize();
    positionFollowDragTracksThePointerAfterGrabAdjustment();
    movementFollowDragKeepsThePressTimeGrabOffset();
    marqueeDragUsesTheSharedGeometryTransactionWithoutMinimumInflation();
    marqueeDragSelectsSinglePixelStrips();
    marqueeDragCanMaintainAnAspectRatio();
    marqueeDragReachesTheFullCanvasAtTheExtremePointerPosition();
    lockedMarqueeDragReachesTheFullCanvasAtTheExtremePointerPosition();
    lockedMarqueeDragStaysInsideTheCanvasFromExclusiveEdgePointerCells();
    marqueeDragIgnoresCoordinateRoundTripNoise();
    followModeGrabReachesTheFullCanvasAtTheExtremePointerPosition();
    pointerSeededSelectionsAddressWholePointerCells();
    lockedMovementFollowResizeKeepsTheExactRatioOnWholePixels();
    selectionShadowDefaultsToRequestedColor();
    physicalPointerTravelAcrossDisplays();
    globalMouseDesktopPointsMapAcrossMixedScaleDisplays();
    physicalPointMappingUsesHalfOpenMonitorBounds();
    physicalWindowRectIsClippedAndMappedAcrossMonitors();
    selectorDisplayIdentityPreventsMixedScaleCrossMapping();
    batchedSelectorRectanglesPreserveClippingAndDisplayIdentity();
    unchangedSelectionRectanglesPreserveReplacementSemantics();
    dragAnchorDoesNotReplaceTheActualCursorPosition();
    historyPinDesktopUsesNativeMonitorRects();
    return 0;
}
