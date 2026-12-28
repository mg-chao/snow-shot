// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/storage/screenshottoolbarlayout.h"
#include "snow_shot/app/editionfeatures.h"
#include "snow_shot/storage/floatingtoolbarsettings.h"

#include <QJsonArray>
#include <QSet>
#include <algorithm>

namespace snow_shot::storage::toolbar {
namespace {
using Kind = ScreenshotToolbarLayoutKind;
using Layout = ScreenshotToolbarLayout;

constexpr std::pair<Kind, QStringView> keys[] = {
    {Kind::FloatingTools, u"floating_toolbar/layout"},
    {Kind::DrawingTools, u"screenshot_toolbar/layout"},
    {Kind::ActionTools, u"screenshot_toolbar/action_tools_layout"},
    {Kind::PinnedActionTools, u"pin_to_screen/action_tools_layout"},
    {Kind::ImageEditingActionTools, u"image_editing/action_tools_layout"},
    {Kind::RecordingActionTools, u"screen_recording/action_tools_layout"},
};

QVector<QStringList> drawingPositions() {
    return {
        {QStringLiteral("select")},
        {QStringLiteral("select-separator")},
        {QStringLiteral("shape")},
        {QStringLiteral("bracket"), QStringLiteral("angle"), QStringLiteral("distance"),
         QStringLiteral("line"), QStringLiteral("arrow")},
        {QStringLiteral("free-draw")},
        {QStringLiteral("magnifier"), QStringLiteral("spotlight"), QStringLiteral("highlighter")},
        {QStringLiteral("text")},
        {QStringLiteral("speech-bubble"), QStringLiteral("serial-number")},
        {QStringLiteral("filter")},
        {QStringLiteral("eraser")},
        {QStringLiteral("watermark")},
        {QStringLiteral("separator")},
        {QStringLiteral("undo")},
        {QStringLiteral("redo")},
    };
}

Layout actionLayout(Kind kind) {
    const bool capture = kind == Kind::ActionTools;
    const bool editor = kind == Kind::ImageEditingActionTools;
    Layout layout;
    auto& positions = layout.positions;
    positions.append({QStringLiteral("convert-to-html"), QStringLiteral("convert-to-markdown"),
                      QStringLiteral("latex-recognition"), QStringLiteral("barcode-recognition"),
                      QStringLiteral("document-recognition"), QStringLiteral("table-recognition")});
    if (capture) {
        positions.push_back({QStringLiteral("record-screen")});
        positions.push_back(
            {QStringLiteral("pin-window-to-screen"), QStringLiteral("pin-to-screen")});
    } else if (editor) {
        positions.push_back({QStringLiteral("pin-to-screen")});
    }
    positions.push_back({QStringLiteral("text-recognition")});
    positions.push_back({QStringLiteral("text-translation")});
    positions.push_back(
        {capture ? QStringLiteral("scrolling-screenshot") : QStringLiteral("separator")});

    QStringList save{QStringLiteral("open-in-another-app"),
                     QStringLiteral("image-editing"),
                     QStringLiteral("upload-to-cloud"),
                     QStringLiteral("airdrop"),
                     QStringLiteral("print"),
                     QStringLiteral("quick-save"),
                     QStringLiteral("save-as-file")};
    if (editor)
        save.removeAll(QStringLiteral("image-editing"));
    positions.push_back(save);
    if (capture) {
        positions.push_back({QStringLiteral("separator")});
        positions.push_back({QStringLiteral("cancel")});
    }
    positions.push_back({QStringLiteral("copy")});
    if (kind == Kind::PinnedActionTools) {
        positions.push_back({QStringLiteral("confirm-separator")});
        positions.push_back({QStringLiteral("confirm")});
    }
    for (auto& position : positions) {
        position.removeIf([](const QString& id) {
            return !app::editionActionToolAvailable(id) ||
                   (app::edition::isMini && id == QStringLiteral("text-recognition"));
        });
    }
    positions.removeIf([](const QStringList& position) { return position.isEmpty(); });
    if (app::edition::isMini)
        layout.hidden.append(QStringLiteral("text-recognition"));
    if (editor) {
        const QVector<QStringList> strips{{QStringLiteral("crop-rows")},
                                          {QStringLiteral("crop-columns")},
                                          {QStringLiteral("expand-rows")},
                                          {QStringLiteral("expand-columns")}};
        // In Mini the strip tools traditionally follow Copy.
        positions = app::edition::isMini ? positions + strips : strips + positions;
    }
    return layout;
}

Layout recordingLayout() {
    Layout layout;
    for (const auto& id :
         {QStringLiteral("start-stop"), QStringLiteral("pause-resume"), QStringLiteral("duration"),
          QStringLiteral("microphone"), QStringLiteral("system-audio"), QStringLiteral("separator"),
          QStringLiteral("open-folder"), QStringLiteral("close"), QStringLiteral("trim"),
          QStringLiteral("save"), QStringLiteral("copy")})
        layout.positions.push_back({id});
    return layout;
}

QStringList strings(const QJsonValue& value) {
    QStringList ids;
    for (const auto& id : value.toArray())
        if (id.isString())
            ids.push_back(id.toString());
    return ids;
}
} // namespace

QString key(Kind kind) {
    for (const auto& [candidate, name] : keys)
        if (kind == candidate)
            return name.toString();
    Q_UNREACHABLE();
}

std::optional<Kind> kindForKey(QStringView key) {
    for (const auto& [kind, name] : keys)
        if (key == name)
            return kind;
    return {};
}

QJsonObject toJson(const Layout& layout) {
    QJsonArray positions;
    for (const auto& position : layout.positions)
        positions.append(QJsonArray::fromStringList(position));
    return {{QStringLiteral("positions"), positions},
            {QStringLiteral("hidden"), QJsonArray::fromStringList(layout.hidden)}};
}

Layout fromJson(const QJsonObject& object) {
    Layout result;
    for (const auto& position : object.value(QStringLiteral("positions")).toArray())
        if (position.isArray())
            result.positions.push_back(strings(position));
    result.hidden = strings(object.value(QStringLiteral("hidden")));
    return result;
}

const Layout& defaultLayout(Kind kind) {
    switch (kind) {
    case Kind::DrawingTools: {
        static const Layout layout{drawingPositions(), {}};
        return layout;
    }
    case Kind::FloatingTools: {
        static const Layout layout = defaultFloatingToolbarLayout();
        return layout;
    }
    case Kind::RecordingActionTools: {
        static const Layout layout = recordingLayout();
        return layout;
    }
    case Kind::ActionTools: {
        static const Layout layout = actionLayout(Kind::ActionTools);
        return layout;
    }
    case Kind::PinnedActionTools: {
        static const Layout layout = actionLayout(Kind::PinnedActionTools);
        return layout;
    }
    case Kind::ImageEditingActionTools: {
        static const Layout layout = actionLayout(Kind::ImageEditingActionTools);
        return layout;
    }
    }
    Q_UNREACHABLE();
}

QStringList itemIds(Kind kind) {
    const auto& layout = defaultLayout(kind);
    QStringList ids;
    for (const auto& position : layout.positions)
        ids.append(position);
    ids.append(layout.hidden);
    return ids;
}

bool isSeparator(const QString& itemId) {
    return itemId == QStringLiteral("separator") || itemId == QStringLiteral("select-separator") ||
           itemId == QStringLiteral("confirm-separator");
}

bool requiresOwnPosition(const QString& itemId, Kind kind) {
    return isSeparator(itemId) ||
           (kind == Kind::RecordingActionTools && itemId == QStringLiteral("duration"));
}

namespace {
// A known item may occur exactly once, either on the toolbar or in the hidden list.
class Normalizer {
  public:
    explicit Normalizer(Kind kind) : kind(kind), defaults(defaultLayout(kind)) {
        for (const auto& position : defaults.positions)
            for (const auto& id : position)
                known.insert(id);
        for (const auto& id : defaults.hidden)
            known.insert(id);
    }

    Layout run(const Layout& input) {
        for (const auto& items : input.positions)
            addPosition(items);
        for (const auto& id : input.hidden)
            hide(id);
        for (const auto& id : defaults.hidden)
            hide(id);
        if (kind == Kind::DrawingTools)
            migrateDrawing();
        if (kind == Kind::ActionTools || kind == Kind::PinnedActionTools ||
            kind == Kind::ImageEditingActionTools)
            migrateActions();
        for (const auto& position : defaults.positions)
            addPosition(position);
        return std::move(result);
    }

  private:
    bool missing(const QString& id) const {
        return known.contains(id) && !positioned.contains(id) && !hidden.contains(id);
    }

    void hide(const QString& id) {
        if (!missing(id))
            return;
        result.hidden.push_back(id);
        hidden.insert(id);
    }

    void addPosition(const QStringList& items) {
        QStringList group;
        for (const auto& id : items) {
            if (!missing(id))
                continue;
            positioned.insert(id);
            if (requiresOwnPosition(id, kind)) {
                if (!group.isEmpty()) {
                    result.positions.push_back(group);
                    group.clear();
                }
                result.positions.push_back({id});
            } else {
                group.push_back(id);
            }
        }
        if (!group.isEmpty())
            result.positions.push_back(group);
    }

    // New actions follow their anchor even when the user moved or hid its group.
    // An explicit placement or hidden preference always wins.
    template <typename Index>
    void addToGroup(const QString& id, const QString& anchor, Index index) {
        if (!missing(id))
            return;
        if (hidden.contains(anchor)) {
            hide(id);
            return;
        }
        for (auto& group : result.positions) {
            const auto at = group.indexOf(anchor);
            if (at >= 0) {
                group.insert(index(group, at), id);
                positioned.insert(id);
                return;
            }
        }
    }

    void migrateActions();
    void migrateRecognition();
    void migrateDrawing();

    Kind kind;
    const Layout& defaults;
    Layout result;
    QSet<QString> known;
    QSet<QString> positioned;
    QSet<QString> hidden;
};

void Normalizer::migrateActions() {
    const auto first = [](const QStringList&, qsizetype) { return 0; };
    const auto before = [](const QStringList&, qsizetype at) { return at; };
    const QString save = QStringLiteral("save-as-file");
    const QString quick = QStringLiteral("quick-save");
    const QString print = QStringLiteral("print");
    addToGroup(QStringLiteral("upload-to-cloud"), save, first);
    addToGroup(quick, save, before);
    addToGroup(print, save, [&](const QStringList& group, qsizetype at) {
        const auto index = group.indexOf(quick);
        return index >= 0 ? std::min(index, at) : at;
    });
    addToGroup(QStringLiteral("pin-window-to-screen"), QStringLiteral("pin-to-screen"), before);
    addToGroup(QStringLiteral("airdrop"), save, [&](const QStringList& group, qsizetype at) {
        const auto printIndex = group.indexOf(print);
        if (printIndex >= 0)
            return printIndex;
        const auto quickIndex = group.indexOf(quick);
        return quickIndex >= 0 ? quickIndex : at;
    });
    // Popovers display the stored stack in reverse, with Save as the trigger.
    addToGroup(QStringLiteral("image-editing"), save, first);
    addToGroup(QStringLiteral("open-in-another-app"), save, first);
    if (kind != Kind::ImageEditingActionTools) {
        migrateRecognition();
        addToGroup(QStringLiteral("latex-recognition"), QStringLiteral("convert-to-markdown"),
                   [](const QStringList&, qsizetype at) { return at + 1; });
    }
    addToGroup(QStringLiteral("document-recognition"), QStringLiteral("table-recognition"), before);
}

void Normalizer::migrateRecognition() {
    const auto& defaultLayout = defaults.positions;
    if (kind == Kind::ActionTools && !result.positions.isEmpty() &&
        known.contains(QStringLiteral("convert-to-markdown"))) {
        // Upgrade earlier defaults without changing custom placements.
        auto previousScreenshotDefault = defaultLayout;
        if (known.contains(QStringLiteral("cancel"))) {
            previousScreenshotDefault.removeIf([](const QStringList& position) {
                return position == QStringList{QStringLiteral("separator")} ||
                       position == QStringList{QStringLiteral("cancel")} ||
                       position == QStringList{QStringLiteral("copy")};
            });
        }
        auto previousDefault = previousScreenshotDefault;
        previousDefault[0] = {QStringLiteral("barcode-recognition"),
                              QStringLiteral("table-recognition")};
        previousDefault.insert(1, QStringList{QStringLiteral("convert-to-markdown")});
        previousDefault.insert(2, QStringList{QStringLiteral("convert-to-html")});
        auto previousGroupedDefault = previousScreenshotDefault;
        previousGroupedDefault[0] = {
            QStringLiteral("table-recognition"), QStringLiteral("barcode-recognition"),
            QStringLiteral("convert-to-markdown"), QStringLiteral("convert-to-html")};
        if (result.hidden.isEmpty() &&
            (result.positions == previousDefault || result.positions == previousGroupedDefault)) {
            result.positions = defaultLayout;
            for (const QStringList& position : defaultLayout) {
                for (const QString& itemId : position) {
                    positioned.insert(itemId);
                }
            }
        }
        qsizetype recognitionPosition = -1;
        for (const QString& anchor :
             {QStringLiteral("barcode-recognition"), QStringLiteral("table-recognition")}) {
            for (qsizetype index = 0; index < result.positions.size(); ++index) {
                if (result.positions.at(index).contains(anchor)) {
                    recognitionPosition = index;
                    break;
                }
            }
            if (recognitionPosition >= 0) {
                break;
            }
        }
        for (const QString& itemId :
             {QStringLiteral("convert-to-markdown"), QStringLiteral("convert-to-html")}) {
            if (recognitionPosition >= 0 && !positioned.contains(itemId) &&
                !hidden.contains(itemId)) {
                result.positions[recognitionPosition].push_back(itemId);
                positioned.insert(itemId);
            }
        }
    }
    // Upgrade the previous default recognition group, preserving custom arrangements.
    for (QStringList& position : result.positions) {
        if (position == QStringList{QStringLiteral("convert-to-html"),
                                    QStringLiteral("latex-recognition"),
                                    QStringLiteral("convert-to-markdown"),
                                    QStringLiteral("barcode-recognition"),
                                    QStringLiteral("table-recognition")}) {
            position.swapItemsAt(1, 2);
        }
    }
}

void Normalizer::migrateDrawing() {
    const auto& defaultLayout = defaults.positions;
    auto previousDrawingDefaults = defaultLayout;
    QStringList missingAnnotations;
    for (const QString& id : {QStringLiteral("bracket"), QStringLiteral("angle"),
                              QStringLiteral("distance"), QStringLiteral("magnifier")}) {
        if (missing(id)) {
            missingAnnotations.push_back(id);
            for (auto& position : previousDrawingDefaults)
                position.removeAll(id);
        }
    }
    for (auto& position : previousDrawingDefaults) {
        for (const QString& id : result.hidden)
            position.removeAll(id);
    }
    previousDrawingDefaults.removeIf(
        [](const QStringList& position) { return position.isEmpty(); });
    if (!missingAnnotations.isEmpty() && result.positions == previousDrawingDefaults) {
        result.positions = defaultLayout;
        for (auto& position : result.positions) {
            for (const QString& id : result.hidden)
                position.removeAll(id);
        }
        result.positions.removeIf([](const QStringList& position) { return position.isEmpty(); });
        for (const QString& id : missingAnnotations)
            positioned.insert(id);
    }
    // These controls used to be fixed ahead of the configurable drawing positions.
    for (const QString& itemId : {QStringLiteral("select-separator"), QStringLiteral("select")}) {
        if (missing(itemId)) {
            result.positions.prepend({itemId});
            positioned.insert(itemId);
        }
    }
    const QString magnifier = QStringLiteral("magnifier");
    if (known.contains(magnifier) && !positioned.contains(magnifier) &&
        !hidden.contains(magnifier)) {
        qsizetype anchor = -1;
        bool joined = false;
        for (qsizetype index = 0; index < result.positions.size(); ++index) {
            auto& position = result.positions[index];
            const bool hasHighlight = position.contains(QStringLiteral("highlighter"));
            const bool hasSpotlight = position.contains(QStringLiteral("spotlight"));
            if (hasHighlight && hasSpotlight) {
                position.prepend(magnifier);
                joined = true;
                break;
            }
            if (hasHighlight || hasSpotlight)
                anchor = index;
        }
        if (!joined) {
            qsizetype insertion = anchor + 1;
            if (anchor < 0) {
                insertion = result.positions.size();
                for (qsizetype index = 0; index < result.positions.size(); ++index) {
                    const auto& position = result.positions[index];
                    if (position.contains(QStringLiteral("separator")) ||
                        position.contains(QStringLiteral("undo")) ||
                        position.contains(QStringLiteral("redo"))) {
                        insertion = index;
                        break;
                    }
                }
            }
            result.positions.insert(insertion, {magnifier});
        }
        positioned.insert(magnifier);
    }
}

} // namespace

Layout normalizedLayout(const Layout& input, Kind kind) {
    const auto& defaults = defaultLayout(kind);
    if ((input.positions.isEmpty() && input.hidden.isEmpty()) || input == defaults)
        return defaults;
    return Normalizer(kind).run(input);
}
} // namespace snow_shot::storage::toolbar
