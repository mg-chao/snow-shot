// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/presentation/radialmenu/radialmenupopup.h"
#include "snow_shot/presentation/styles/thememanager.h"
#include "snow_shot/storage/applicationstorage.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QScreen>
#include <QTemporaryDir>
#include <algorithm>
#include <array>
#include <iostream>

using namespace snow_shot::presentation;
namespace {
class PaintCounter final : public QObject {
  public:
    int frames = 0;

  private:
    bool eventFilter(QObject*, QEvent* event) override {
        if (event->type() == QEvent::Paint)
            ++frames;
        return false;
    }
};
} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QTemporaryDir temp;
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    if (!storage.initialize({temp.filePath(QStringLiteral("bin")), temp.path()}).success)
        return 1;
    styles::ThemeManager::instance().initialize(app);
    auto* screen = app.primaryScreen();
    const QPoint center = screen->availableGeometry().center();
    QElapsedTimer timer;
    PaintCounter paints;
    int lastFrame = paints.frames;
    const auto timeThroughPaint = [&] {
        app.processEvents();
        if (paints.frames == lastFrame)
            qFatal("Expected a radial menu paint");
        lastFrame = paints.frames;
        return static_cast<double>(timer.nsecsElapsed()) / 1e6;
    };

    timer.start();
    const auto tools = snow_shot::storage::defaultRadialMenuLayout();
    RadialMenuPopup popup;
    popup.installEventFilter(&paints);
    popup.openAt(center, *screen, tools, 3, false);
    const double cold = timeThroughPaint();
    const auto layout = radial::Layout::preferred(u"medium");
    std::array<double, 200> warm{}, hover{}, ringSwitch{};
    for (std::size_t i = 0; i < warm.size(); ++i) {
        popup.dismiss();
        timer.restart();
        popup.openAt(center, *screen, tools, 3, false);
        warm[i] = timeThroughPaint();

        const int sector = static_cast<int>(i % radial::sectorsPerRing);
        timer.restart();
        popup.trackPointer(popup.mapToGlobal(layout.itemCenter(sector)));
        hover[i] = timeThroughPaint();
        timer.restart();
        popup.trackPointer(popup.mapToGlobal(layout.itemCenter(radial::sectorsPerRing + sector)));
        ringSwitch[i] = timeThroughPaint();
    }
    std::sort(warm.begin(), warm.end());
    std::sort(hover.begin(), hover.end());
    std::sort(ringSwitch.begin(), ringSwitch.end());
    std::cout << "DPR " << popup.devicePixelRatioF() << ", cold open " << cold
              << " ms, warm open p50/p95 " << warm[99] << "/" << warm[189]
              << " ms, hover-to-paint p50/p95 " << hover[99] << "/" << hover[189]
              << " ms, ring change p50/p95 " << ringSwitch[99] << "/" << ringSwitch[189] << " ms\n";
    popup.dismiss();
    storage.shutdown();
}
