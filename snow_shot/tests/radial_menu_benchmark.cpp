// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/presentation/radialmenu/radialmenupopup.h"
#include "snow_shot/presentation/styles/thememanager.h"
#include "snow_shot/storage/applicationstorage.h"

#include <QApplication>
#include <QBackingStore>
#include <QElapsedTimer>
#include <QScreen>
#include <QTemporaryDir>
#include <QTimer>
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
    std::array<double, 200> warm{}, afterRelease{}, hover{}, ringSwitch{};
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
    // Run the production timeout before starting each sample, without timing the idle wait.
    auto* release = popup.findChild<QTimer*>(QStringLiteral("radialMenuReleaseTimer"));
    if (!release)
        qFatal("Missing radial menu release timer");
    release->setInterval(0);
    for (auto& sample : afterRelease) {
        popup.dismiss();
        app.processEvents();
        if (release->isActive() || !popup.isHidden() ||
            (popup.backingStore() && !popup.backingStore()->size().isEmpty()))
            qFatal("Expected the hidden radial menu to release its buffers");
        timer.restart();
        popup.openAt(center, *screen, tools, 3, false);
        sample = timeThroughPaint();
    }

    const auto report = [](const char* name, auto& samples) {
        std::sort(samples.begin(), samples.end());
        std::cout << ", " << name << " p50/p95 " << samples[samples.size() / 2 - 1] << "/"
                  << samples[samples.size() * 95 / 100 - 1] << " ms";
    };
    std::cout << "DPR " << popup.devicePixelRatioF() << ", cold open " << cold << " ms";
    report("warm open", warm);
    report("open after release", afterRelease);
    report("hover-to-paint", hover);
    report("ring change", ringSwitch);
    std::cout << '\n';
    popup.dismiss();
    storage.shutdown();
}
