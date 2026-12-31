// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/screenshotocrtexteditingsession.h"

#include <QElapsedTimer>
#include <QGuiApplication>

#include <algorithm>
#include <iostream>

namespace {
using snow_shot::OcrCaseConversion;

bool measure(int lines, bool sparse, OcrCaseConversion command) {
    const auto line = QStringLiteral("Read straße, ﬂowers and ÉCOLE in the snow!");
    QString source;
    ScreenshotOcrTextSelection selection;
    for (int i = 0; i < lines; ++i) {
        if (i != 0)
            source += u'\n';
        if (sparse && i % 2 == 0)
            selection.ranges.append({static_cast<int>(source.size()) + 5, 14});
        source += line;
    }
    ScreenshotOcrTextEditingSession session(source);
    if (sparse)
        session.setTransforms(QStringLiteral("remove"), QStringLiteral("full"));
    const auto before = session.text();
    QVector<qint64> samples;
    for (int i = -5; i < 100; ++i) {
        QElapsedTimer timer;
        timer.start();
        const auto mapped = session.mapSourceSelection(selection);
        if (!mapped || !session.convertCase(command, *mapped))
            return false;
        const auto elapsed = timer.nsecsElapsed();
        if (session.text() == before)
            return false;
        session.undo();
        if (session.text() != before)
            return false;
        if (i >= 0)
            samples.append(elapsed);
    }
    std::ranges::sort(samples);
    std::cout << (command == OcrCaseConversion::Uppercase ? "upper" : "title") << ','
              << source.size() << ',' << selection.ranges.size() << ','
              << static_cast<double>(samples.at(49)) / 1e6 << ','
              << static_cast<double>(samples.at(94)) / 1e6 << '\n';
    return true;
}
} // namespace

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    std::cout << "command,utf16_units,selected_ranges,p50_ms,p95_ms\n";
    for (const auto command : {OcrCaseConversion::Uppercase, OcrCaseConversion::TitleCase}) {
        if (!measure(10, false, command) || !measure(1000, false, command) ||
            !measure(1000, true, command))
            return 1;
    }
    return 0;
}
