#include "../src/presentation/radialmenu/radialmenurenderer.h"
#include "physical_key_test_support.h"
#include "settings_shortcut_backend.h"
#include "snow_shot/platform/applicationpicker.h"
#include "snow_shot/presentation/components/settingspagewidget.h"
#include "snow_shot/presentation/components/specificappssettingswidget.h"
#include "snow_shot/presentation/components/formfields.h"
#include "snow_shot/presentation/components/pathinput.h"
#include "snow_shot/presentation/components/toolbareditorsettingswidget.h"
#include "snow_shot/presentation/globalshortcutmanager.h"
#include "snow_shot/presentation/focusedinputcontroller.h"
#include "snow_shot/presentation/screenshottoolbarlayoutmodel.h"
#include "snow_shot/presentation/languagemanager.h"
#include "snow_shot/presentation/settings/settingsbackend.h"
#include "snow_shot/presentation/settings/settingsruntimesession.h"
#include "snow_shot/presentation/settings/settingsformfield.h"
#include "widgets/alert.h"
#include "widgets/descriptions.h"
#include "widgets/modal.h"
#include "snow_shot/presentation/styles/thememanager.h"
#include "snow_shot/presentation/screenshotclipboardcontent.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/configurationarchive.h"
#include "widgets/scroll_area.h"
#include "widgets/color_picker.h"
#include "widgets/select.h"
#include "widgets/slider.h"
#include <QListView>
#include <QLineEdit>
#include "widgets/switch.h"
#include "widgets/button.h"
#include "antd_icons.h"
#include "widgets/checkbox.h"
#include "snow_shot/presentation/components/sectionheaderwidget.h"
#include "snow_shot/storage/configurationschema.h"
#include "snow_shot/storage/configurationstore.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/presentation/components/shortcutkeyrow.h"

#include <QApplication>
#include <QDir>
#include <QEventLoop>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEvent>
#include <QFontDatabase>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QKeyEvent>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QMimeData>
#include <QMouseEvent>
#include <QVBoxLayout>
#include <QMap>
#include <QProxyStyle>
#include <QResizeEvent>
#include <QPixmap>
#include <QPainter>
#include <QPalette>
#include <QPointer>
#include <QScrollArea>
#include <QScrollBar>
#include <QSet>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>
#include <QtTest/QTest>
#include <QTranslator>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <iostream>
#include <memory>

namespace settings = snow_shot::presentation::settings;

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

void drainEvents() {
    for (int i = 0; i < 4; ++i) {
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
}

class LayoutStabilityProbe final : public QObject {
  public:
    explicit LayoutStabilityProbe(adqt::widgets::AdScrollArea& scroll,
                                  QWidget* stableTrayControls = nullptr)
        : bar(scroll.verticalScrollBar()), content(scroll.contentWidget()),
          initialSize(content->size()), initialValue(scroll.verticalScrollBar()->value()),
          initialMaximum(scroll.verticalScrollBar()->maximum()),
          initialFocus(QApplication::focusWidget()) {
        content->installEventFilter(this);
        if (stableTrayControls != nullptr) {
            for (auto* widget : stableTrayControls->findChildren<QWidget*>()) {
                if (widget->objectName().startsWith(QStringLiteral("settings-tray-menu-option-")) ||
                    widget->objectName().startsWith(
                        QStringLiteral("settings-tray-menu-options-separator-"))) {
                    observedControls.insert(widget);
                    widget->installEventFilter(this);
                }
            }
        }
        QObject::connect(scroll.verticalScrollBar(), &QScrollBar::valueChanged, this,
                         [this](int value) { values.push_back(value); });
        QObject::connect(
            scroll.verticalScrollBar(), &QScrollBar::rangeChanged, this,
            [this](int minimum, int maximum) { ranges.push_back({minimum, maximum}); });
        QObject::connect(
            qApp, &QApplication::focusChanged, this, [this](QWidget*, QWidget* focused) {
                focusNames.push_back(focused ? focused->objectName() : QStringLiteral("<none>"));
                if (focused != nullptr && focused != initialFocus.data())
                    redirectedFocus = true;
            });
    }

    void verify(const QString& label, bool diagnosticOnly) const {
        std::cerr << label.toStdString() << ": initial=" << initialSize.width() << 'x'
                  << initialSize.height() << ", scroll=" << initialValue << '/' << initialMaximum
                  << ", resizes=" << sizes.size() << ", values=" << values.size()
                  << ", ranges=" << ranges.size() << ", focus=" << focusNames.size()
                  << ", controls=" << controlChanges.size() << '\n';
        for (const auto& size : sizes)
            std::cerr << "  resized to " << size.width() << 'x' << size.height() << '\n';
        for (int value : values)
            std::cerr << "  scroll value " << value << '\n';
        for (const auto& range : ranges)
            std::cerr << "  scroll range " << range.first << ':' << range.second << '\n';
        for (const auto& name : focusNames)
            std::cerr << "  focus " << name.toStdString() << '\n';
        for (const auto& change : controlChanges)
            std::cerr << "  control " << change.toStdString() << '\n';
        if (!diagnosticOnly) {
            require(sizes.isEmpty(), "same-height settings edits must not resize page content");
            require(values.isEmpty(), "same-height settings edits must not move the page");
            require(ranges.isEmpty(),
                    "same-height settings edits must not change the scroll range");
            require(focusNames.isEmpty() && QApplication::focusWidget() == initialFocus,
                    "editing a settings control must retain focus throughout the update");
            require(controlChanges.isEmpty(),
                    "checking a tray option must retain divider visibility and option geometry");
        }
    }

    void verifyFinalGeometry(const QString& label, bool diagnosticOnly,
                             bool allowFocusedReparenting = false) const {
        verify(label, true);
        if (diagnosticOnly)
            return;
        const QSize finalSize = content->size();
        const QPair<int, int> finalRange{bar->minimum(), bar->maximum()};
        const int finalValue = qBound(bar->minimum(), initialValue, bar->maximum());
        require(sizes.size() <= 1,
                "settings topology edits must publish the completed content size only once");
        for (const QSize& size : sizes)
            require(size == finalSize, "settings topology edits must not publish partial geometry");
        require(ranges.size() <= 1,
                "settings topology edits must publish the completed scroll range only once");
        for (const auto& range : ranges)
            require(range == finalRange, "settings topology edits must not publish partial ranges");
        require(values.size() <= 1 && bar->value() == finalValue,
                "settings topology edits may only clamp scrolling to the completed range");
        for (int value : values)
            require(value == finalValue,
                    "settings topology edits must not scroll through incomplete content");
        if (allowFocusedReparenting) {
            require(
                !redirectedFocus && QApplication::focusWidget() == initialFocus,
                "reparenting the focused tool must restore it without focusing another control");
        } else {
            require(focusNames.isEmpty() && QApplication::focusWidget() == initialFocus,
                    "settings topology edits must preserve the unaffected control's focus");
        }
    }

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (watched == content && event->type() == QEvent::Resize)
            sizes.push_back(static_cast<QResizeEvent*>(event)->size());
        if (observedControls.contains(watched)) {
            QString change;
            switch (event->type()) {
            case QEvent::Move:
                change = QStringLiteral("move");
                break;
            case QEvent::Resize:
                change = QStringLiteral("resize");
                break;
            case QEvent::Hide:
                change = QStringLiteral("hide");
                break;
            case QEvent::Show:
                change = QStringLiteral("show");
                break;
            default:
                break;
            }
            if (!change.isEmpty())
                controlChanges.push_back(watched->objectName() + QLatin1Char(' ') + change);
        }
        return QObject::eventFilter(watched, event);
    }

  private:
    QScrollBar* bar;
    QWidget* content;
    QSize initialSize;
    int initialValue;
    int initialMaximum;
    QPointer<QWidget> initialFocus;
    QVector<QSize> sizes;
    QVector<int> values;
    QVector<QPair<int, int>> ranges;
    QStringList focusNames;
    QSet<QObject*> observedControls;
    QStringList controlChanges;
    bool redirectedFocus = false;
};

void materializeAllSections(SettingsPageWidget& page, const settings::SettingsRegistry& registry) {
    for (const auto& section : registry.catalog().page(page.pageId())->sections) {
        page.reveal({page.pageId(), section.id, {}});
        drainEvents();
    }
}

void lazyTraySelectionKeepsPageStable(const settings::SettingsRegistry& registry,
                                      settings::SettingsRuntimeSession& session,
                                      bool diagnosticOnly) {
    for (const QString& optionId :
         {QStringLiteral("quick.screenshot"), QStringLiteral("tray.exit")}) {
        SettingsPageWidget page(registry, QStringLiteral("desktop-tools"), session);
        page.resize(880, 360);
        page.show();
        drainEvents();
        auto* checkbox = page.findChild<adqt::widgets::AdCheckbox*>(
            QStringLiteral("settings-tray-menu-option-") + optionId);
        auto* scroll = page.findChild<adqt::widgets::AdScrollArea*>();
        auto* grid = page.findChild<QWidget*>(QStringLiteral("settings-tray-menu-options-grid"));
        require(checkbox != nullptr && scroll != nullptr && grid != nullptr,
                "lazy tray fixture materializes its initial tray section");
        scroll->ensureWidgetVisible(checkbox);
        checkbox->setFocus(Qt::MouseFocusReason);
        drainEvents();
        require(QApplication::focusWidget() == checkbox, "lazy tray fixture focuses its checkbox");
        std::cerr << "lazy tray " << optionId.toStdString() << ": floating editor="
                  << (page.findChild<QWidget*>(
                          QStringLiteral("settings-floating-toolbar-editor")) != nullptr)
                  << '\n';
        const bool original = checkbox->isChecked();
        for (int pass = 0; pass < 2; ++pass) {
            LayoutStabilityProbe probe(*scroll, grid);
            checkbox->click();
            drainEvents();
            require(checkbox->isChecked() == (pass == 0 ? !original : original),
                    "lazy tray edit changes and restores its selection");
            probe.verify(QStringLiteral("lazy tray %1 %2").arg(optionId).arg(pass), diagnosticOnly);
        }
    }
}

void everyTrayOptionRemainsSelected(const settings::SettingsRegistry& registry,
                                    settings::SettingsRuntimeSession& session) {
    require(session.applySwitchValue(settings::SettingsSwitchBinding::TranslationPageEnabled, true),
            "enable all optional tray choices");
    SettingsPageWidget page(registry, QStringLiteral("desktop-tools"), session);
    page.resize(880, 360);
    page.show();
    page.reveal({page.pageId(), QStringLiteral("tray"), QStringLiteral("tray.menu-options")});
    drainEvents();
    QVariantList expected;
    for (const auto& group : registry.catalog().trayMenuGroups()) {
        for (const auto& option : group.options) {
            auto* checkbox = page.findChild<adqt::widgets::AdCheckbox*>(
                QStringLiteral("settings-tray-menu-option-") + option.id);
            require(checkbox != nullptr, "every catalog option must have a tray checkbox");
            if (!checkbox->isChecked())
                checkbox->click();
            drainEvents();
            expected.append(option.id);
        }
    }
    require(session.multiSelectValue(settings::SettingsMultiSelectBinding::TrayMenuOptions) ==
                expected,
            "checking every tray checkbox must retain every selection in the settings session");
    require(snow_shot::storage::ApplicationStorage::instance()
                    .configuration()
                    .value(QStringLiteral("tray/menu_options"))
                    .toArray() == QJsonArray::fromVariantList(expected),
            "checking every tray checkbox must persist every selection without truncation");
    for (const auto& option : expected) {
        auto* checkbox = page.findChild<adqt::widgets::AdCheckbox*>(
            QStringLiteral("settings-tray-menu-option-") + option.toString());
        require(checkbox->isChecked(), "all tray checkboxes, including Exit, must remain checked");
    }
}

void traySelectionKeepsPageStable(const settings::SettingsRegistry& registry,
                                  settings::SettingsRuntimeSession& session, bool diagnosticOnly) {
    SettingsPageWidget page(registry, QStringLiteral("desktop-tools"), session);
    page.resize(880, 360);
    page.show();
    materializeAllSections(page, registry);
    page.reveal({page.pageId(), QStringLiteral("tray"), QStringLiteral("tray.menu-options")});
    drainEvents();
    auto* checkbox = page.findChild<adqt::widgets::AdCheckbox*>(
        QStringLiteral("settings-tray-menu-option-tray.exit"));
    auto* scroll = page.findChild<adqt::widgets::AdScrollArea*>();
    auto* grid = page.findChild<QWidget*>(QStringLiteral("settings-tray-menu-options-grid"));
    require(checkbox != nullptr && scroll != nullptr && grid != nullptr,
            "tray stability fixture is materialized");
    scroll->ensureWidgetVisible(checkbox);
    checkbox->setFocus(Qt::MouseFocusReason);
    drainEvents();
    require(QApplication::focusWidget() == checkbox, "tray stability fixture focuses its checkbox");
    const bool original = checkbox->isChecked();
    for (int pass = 0; pass < 2; ++pass) {
        LayoutStabilityProbe probe(*scroll, grid);
        checkbox->click();
        drainEvents();
        require(checkbox->isChecked() == (pass == 0 ? !original : original),
                "tray stability edit changes and restores the selected option");
        probe.verify(QStringLiteral("tray checkbox %1").arg(pass), diagnosticOnly);
    }
    const auto binding = settings::SettingsSwitchBinding::TranslationPageEnabled;
    const bool translationEnabled = session.switchValue(binding);
    auto* translation = page.findChild<adqt::widgets::AdCheckbox*>(
        QStringLiteral("settings-tray-menu-option-quick.translate-selected-text"));
    require(translation != nullptr, "tray translation option exists even when hidden");
    const auto originalSelection =
        session.multiSelectValue(settings::SettingsMultiSelectBinding::TrayMenuOptions);
    for (int pass = 0; pass < 2; ++pass) {
        const bool enabled = pass == 0 ? !translationEnabled : translationEnabled;
        LayoutStabilityProbe probe(*scroll);
        require(session.applySwitchValue(binding, enabled), "change translation option visibility");
        drainEvents();
        require(translation->isVisible() == enabled &&
                    session.multiSelectValue(
                        settings::SettingsMultiSelectBinding::TrayMenuOptions) == originalSelection,
                "translation visibility updates retain all tray selections");
        probe.verifyFinalGeometry(QStringLiteral("tray translation visibility %1").arg(pass),
                                  diagnosticOnly);
    }
    {
        LayoutStabilityProbe probe(*scroll, grid);
        require(session.applySwitchValue(binding, translationEnabled),
                "resubmit unchanged translation option visibility");
        drainEvents();
        probe.verify(QStringLiteral("tray unchanged visibility"), diagnosticOnly);
    }
}

void toolbarTopologyKeepsPageStable(const QString& fieldId,
                                    settings::SettingsRuntimeSession& session,
                                    snow_shot::storage::ScreenshotToolbarLayoutKind kind,
                                    SettingsPageWidget& page, QWidget& row,
                                    adqt::widgets::AdScrollArea& scroll, bool diagnosticOnly) {
    namespace layout = snow_shot::presentation::toolbar_layout;
    const auto original = session.toolbarLayout(kind);
    int targetPosition = -1;
    for (int index = 0; index < original.positions.size(); ++index) {
        const auto& position = original.positions.at(index);
        if (!position.isEmpty() && !layout::requiresOwnPosition(position.constLast(), kind) &&
            (targetPosition < 0 ||
             position.size() > original.positions.at(targetPosition).size())) {
            targetPosition = index;
        }
    }
    require(targetPosition >= 0, "toolbar topology fixture has a stackable position");
    int sourcePosition = -1;
    for (int index = static_cast<int>(original.positions.size()) - 1; index >= 0; --index) {
        const auto& position = original.positions.at(index);
        if (index != targetPosition && !position.isEmpty() &&
            !layout::requiresOwnPosition(position.constLast(), kind)) {
            sourcePosition = index;
            break;
        }
    }
    require(sourcePosition >= 0, "toolbar topology fixture has a tool to move");
    QString focusId;
    for (int index = 0; index < original.positions.size(); ++index) {
        if (index != targetPosition && index != sourcePosition) {
            focusId = original.positions.at(index).constLast();
            break;
        }
    }
    require(!focusId.isEmpty(), "toolbar topology fixture has an unaffected tool");
    adqt::widgets::AdButton* focusedButton = nullptr;
    for (auto* button : row.findChildren<adqt::widgets::AdButton*>()) {
        if (button->property("screenshotToolbarItemId").toString() == focusId) {
            focusedButton = button;
            break;
        }
    }
    require(focusedButton != nullptr && focusedButton->isVisible(),
            "toolbar topology fixture finds its unaffected tool");
    scroll.ensureWidgetVisible(focusedButton);
    focusedButton->setFocus(Qt::MouseFocusReason);
    drainEvents();
    require(QApplication::focusWidget() == focusedButton,
            "toolbar topology fixture focuses its unaffected tool");
    const QString movedId = original.positions.at(sourcePosition).constLast();
    bool focusedToolMoves = false;
    const auto apply = [&](const snow_shot::storage::ScreenshotToolbarLayout& candidate,
                           const QString& action) {
        LayoutStabilityProbe probe(scroll);
        require(session.applyToolbarLayout(kind, candidate), "apply toolbar topology edit");
        drainEvents();
        require(session.toolbarLayout(kind) == candidate, "toolbar topology edit persists");
        require(focusedButton->isVisible() && page.isAncestorOf(focusedButton),
                "toolbar topology edits retain the same visible tool");
        probe.verifyFinalGeometry(fieldId + QLatin1Char(' ') + action, diagnosticOnly,
                                  focusedToolMoves);
    };
    const auto stacked =
        layout::stackItemInPosition(original, kind, movedId, targetPosition,
                                    static_cast<int>(original.positions.at(targetPosition).size()));
    require(stacked != original, "toolbar topology fixture increases the largest stack");
    apply(stacked, QStringLiteral("stack"));
    const auto unstacked = layout::moveItemToPosition(stacked, kind, movedId,
                                                      static_cast<int>(stacked.positions.size()));
    apply(unstacked, QStringLiteral("unstack"));
    const auto hidden = layout::moveItemToHidden(unstacked, kind, movedId,
                                                 static_cast<int>(unstacked.hidden.size()));
    apply(hidden, QStringLiteral("hide"));
    const auto shown = layout::moveItemToPosition(hidden, kind, movedId,
                                                  static_cast<int>(hidden.positions.size()));
    apply(shown, QStringLiteral("show"));
    require(session.applyToolbarLayout(kind, original), "restore toolbar topology fixture");
    drainEvents();
    adqt::widgets::AdButton* movedButton = nullptr;
    for (auto* button : row.findChildren<adqt::widgets::AdButton*>()) {
        if (button->property("screenshotToolbarItemId").toString() == movedId) {
            movedButton = button;
            break;
        }
    }
    require(movedButton != nullptr && movedButton->isVisible(),
            "focused source fixture finds the tool to move");
    focusedButton = movedButton;
    scroll.ensureWidgetVisible(focusedButton);
    focusedButton->setFocus(Qt::MouseFocusReason);
    drainEvents();
    require(QApplication::focusWidget() == focusedButton,
            "focused source fixture focuses the tool being moved");
    focusedToolMoves = true;
    apply(stacked, QStringLiteral("focused source stack"));
    apply(unstacked, QStringLiteral("focused source unstack"));
    apply(hidden, QStringLiteral("focused source hide"));
    apply(shown, QStringLiteral("focused source show"));
    require(session.applyToolbarLayout(kind, original), "restore focused source topology fixture");
    drainEvents();
}

void toolbarReorderingKeepsPageStable(const settings::SettingsRegistry& registry,
                                      settings::SettingsRuntimeSession& session,
                                      bool diagnosticOnly) {
    using Kind = snow_shot::storage::ScreenshotToolbarLayoutKind;
    struct Fixture {
        Kind kind;
        const char* fieldId;
    };
    for (const auto& fixture :
         {Fixture{Kind::DrawingTools, "interface.toolbar.drawing-toolbar-editor"},
          Fixture{Kind::ActionTools, "interface.screenshot.screenshot-toolbar-editor"},
          Fixture{Kind::RecordingActionTools,
                  "interface.screen-recording.recording-toolbar-editor"},
          Fixture{Kind::PinnedActionTools, "interface.pin-to-screen.pinned-toolbar-editor"},
          Fixture{Kind::ImageEditingActionTools,
                  "interface.image-editing.image-editing-toolbar-editor"},
          Fixture{Kind::FloatingTools, "interface.floating-toolbar.editor"}}) {
        const QString fieldId = QString::fromLatin1(fixture.fieldId);
        const auto* descriptor = registry.field(fieldId);
        require(descriptor != nullptr, "toolbar stability field is registered");
        SettingsPageWidget page(registry, descriptor->pageId, session);
        page.resize(880, 360);
        page.show();
        materializeAllSections(page, registry);
        page.reveal({page.pageId(), descriptor->sectionId, fieldId});
        drainEvents();
        auto* row = page.findChild<QWidget*>(
            settings::generatedObjectName(QStringLiteral("settings-item"), fieldId));
        auto* scroll = page.findChild<adqt::widgets::AdScrollArea*>();
        require(row != nullptr && scroll != nullptr, "toolbar stability fixture is materialized");
        adqt::widgets::AdButton* focusedButton = nullptr;
        for (auto* button : row->findChildren<adqt::widgets::AdButton*>()) {
            if (button->isVisible() && button->property("screenshotToolbarItemId").isValid()) {
                focusedButton = button;
                break;
            }
        }
        require(focusedButton != nullptr, "toolbar stability fixture has a visible tool");
        scroll->ensureWidgetVisible(focusedButton);
        focusedButton->setFocus(Qt::MouseFocusReason);
        drainEvents();
        require(QApplication::focusWidget() == focusedButton,
                "toolbar stability fixture focuses its tool");
        const auto original = session.toolbarLayout(fixture.kind);
        auto reordered = original;
        require(reordered.positions.size() > 1, "toolbar stability fixture has two positions");
        reordered.positions.swapItemsAt(0, 1);
        {
            LayoutStabilityProbe probe(*scroll);
            require(session.applyToolbarLayout(fixture.kind, reordered),
                    "reorder toolbar positions");
            drainEvents();
            require(session.toolbarLayout(fixture.kind) == reordered,
                    "toolbar position edit persists the reordered layout");
            probe.verify(fieldId, diagnosticOnly);
        }
        require(session.applyToolbarLayout(fixture.kind, original), "restore toolbar positions");
        drainEvents();
        toolbarTopologyKeepsPageStable(fieldId, session, fixture.kind, page, *row, *scroll,
                                       diagnosticOnly);
    }
}

void settingsRowsHaveOnlySectionSpacing(const settings::SettingsRegistry& registry,
                                        settings::SettingsRuntimeSession& session) {
    SettingsPageWidget page(registry, QStringLiteral("general-appearance"), session);
    page.resize(880, 760);
    page.show();
    drainEvents();
    const auto metric =
        snow_shot::presentation::styles::ThemeManager::instance().themeColorScheme().metricAlias;
    const auto verifyRows = [&] {
        QWidget* previous = nullptr;
        for (const QString& id :
             {QStringLiteral("interface.theme"), QStringLiteral("interface.theme-primary-color"),
              QStringLiteral("interface.app-font")}) {
            auto* row = page.findChild<QWidget*>(
                settings::generatedObjectName(QStringLiteral("settings-item"), id));
            require(row != nullptr, "general settings row exists");
            auto* field =
                row->findChild<snow_shot::presentation::components::form_fields::FormField*>();
            require(field != nullptr, "general settings row uses the shared field");
            QLabel* title = nullptr;
            QLabel* description = nullptr;
            for (auto* label : row->findChildren<QLabel*>()) {
                if (label->text() == field->metadata().label.translated())
                    title = label;
                if (label->text() == field->metadata().description.translated())
                    description = label;
            }
            require(title != nullptr && description != nullptr,
                    "general settings row presents its title and description");
            const int copyHeight = title->heightForWidth(title->width()) + metric.marginXXS +
                                   description->heightForWidth(description->width());
            require(
                row->height() == qMax(copyHeight, field->controlWidget()->height()),
                "settings rows fit their wrapped copy and control without a form bottom margin");
            if (previous) {
                require(row->y() - previous->y() - previous->height() == metric.paddingLG,
                        "the settings section alone owns spacing between its rows");
            }
            previous = row;
        }
    };
    verifyRows();
    for (int width : {640, 1040, 880}) {
        page.resize(width, 760);
        drainEvents();
        verifyRows();
    }
    auto& languageManager = snow_shot::presentation::LanguageManager::instance();
    for (const QString& language :
         {QStringLiteral("zh_CN"), QStringLiteral("zh_TW"), QStringLiteral("en_US")}) {
        require(languageManager.setLanguage(language), "change the settings row language");
        // Font fallback can change line height. Include layout requests posted
        // by child labels while Qt is delivering the language change.
        QCoreApplication::processEvents(QEventLoop::AllEvents, 1000);
        verifyRows();
    }
}

class CountingStyle final : public QProxyStyle {
  public:
    int polishes = 0;
    void polish(QWidget* widget) override {
        ++polishes;
        QProxyStyle::polish(widget);
    }
};

class TestTranslator final : public QTranslator {
  public:
    bool isEmpty() const override {
        return false;
    }
    QString translate(const char* context, const char* source, const char*, int) const override {
        return qstrcmp(context, "SettingsCatalog") == 0
                   ? QStringLiteral("Translated: ") + QString::fromUtf8(source)
                   : QString();
    }
};

void variableDescriptionLinks(const settings::SettingsRegistry& registry,
                              settings::SettingsRuntimeSession& session) {
    using adqt::widgets::AdDescriptions;
    auto& language = snow_shot::presentation::LanguageManager::instance();
    QWidget owner;
    auto* layout = new QVBoxLayout(&owner);
    owner.resize(880, 760);
    const QStringList ids{QStringLiteral("screenshot-output.image-save-directory"),
                          QStringLiteral("screen-recording-output.video-save-directory"),
                          QStringLiteral("screenshot-output.manual-filename-format"),
                          QStringLiteral("screenshot-output.auto-filename-format"),
                          QStringLiteral("screen-recording-output.video-filename-format")};
    QVector<settings::SettingsFormField*> fields;
    for (const QString& id : ids) {
        const auto* descriptor = registry.field(id);
        require(descriptor != nullptr, "variable-capable settings must be registered");
        snow_shot::presentation::components::form_fields::Options options;
        options.parent = &owner;
        options.presentation =
            snow_shot::presentation::components::form_fields::Presentation::SettingsRow;
        auto* field = settings::SettingsFormField::create(*descriptor, session, options);
        require(field != nullptr && field->controller()->metadata().descriptionAction.isValid(),
                "all five supported settings must provide a description action");
        fields.push_back(field);
        layout->addWidget(field->viewWidget());
    }
    owner.show();
    drainEvents();
    QTemporaryDir browseDirectory;
    const QString pathTemplate = browseDirectory.filePath(QStringLiteral("{AN}/{WN}/{'resolved'}"));
    const QString resolved = browseDirectory.filePath(QStringLiteral("Unknown/Unknown/resolved"));
    require(browseDirectory.isValid() && QDir().mkpath(resolved), "browse fixture must exist");
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    for (auto* field : {fields.at(0), fields.at(1)}) {
        auto* path = qobject_cast<DirectoryPathInput*>(field->editor());
        require(path != nullptr, "image and recording directories must expose path editors");
        path->setText(pathTemplate);
        bool inspectedPicker = false;
        QTimer::singleShot(0, &owner, [&] {
            for (auto* widget : QApplication::topLevelWidgets()) {
                if (auto* dialog = qobject_cast<QFileDialog*>(widget)) {
                    require(dialog->directory().absolutePath() == resolved,
                            "directory picker resolves window variables without recording context");
                    inspectedPicker = true;
                    dialog->reject();
                }
            }
        });
        path->browseButton()->click();
        require(inspectedPicker && path->text() == pathTemplate,
                "canceling the directory picker must preserve the stored template");
    }
    for (auto* field : fields) {
        auto* description =
            field->viewWidget()->findChild<QLabel*>(QStringLiteral("formFieldDescription"));
        require(description && description->wordWrap() &&
                    description->text().endsWith(QStringLiteral("Variable description</a>")) &&
                    description->textInteractionFlags().testFlag(Qt::LinksAccessibleByKeyboard) &&
                    !field->editor()->accessibleDescription().contains(QStringLiteral("<a")),
                "help must follow the description and remain accessible without exposing markup");
        description->setFocus(Qt::TabFocusReason);
        QTest::keyClick(description, Qt::Key_Return);
        drainEvents();
        auto* modal = field->viewWidget()->findChild<adqt::widgets::AdModal*>(
            QStringLiteral("settingsVariableDescriptionModal"));
        require(modal && modal->isOpen() && modal->centered() &&
                    modal->standardButtons() == adqt::widgets::AdModal::StandardButton::Ok &&
                    modal->contentWidget(),
                "keyboard activation must open a centered help modal with one button");
        const bool directory = qobject_cast<DirectoryPathInput*>(field->editor()) != nullptr;
        const auto groups = modal->contentWidget()->findChildren<AdDescriptions*>();
        require(groups.size() == (directory ? 2 : 1),
                "only directory templates include the system folders group");
        auto* scroll = qobject_cast<adqt::widgets::AdScrollArea*>(modal->contentWidget());
        require(
            scroll && scroll->viewport()->height() == scroll->contentWidget()->height(),
            "help must fit the reference without scrolling or excess space at the default size");
        const auto entries = [](AdDescriptions* group) {
            QMap<QString, QString> result;
            for (int i = 0; i < group->count(); ++i) {
                const auto item = group->itemAt(i);
                result.insert(item.label, item.content);
            }
            return result;
        };
        require(entries(groups.first()) ==
                    QMap<QString, QString>{
                        {QStringLiteral("{YYYY-MM-DD}"), QStringLiteral("Date and time")},
                        {QStringLiteral("{AN}"), QStringLiteral("Application name")},
                        {QStringLiteral("{WN}"), QStringLiteral("Window name")},
                        {QStringLiteral("{SCREEN}"),
                         QStringLiteral("Source display (Display-1, Display-2, or Multi)")}},
                "each capture variable must be paired with its meaning");
        if (directory) {
            auto* folders = groups.last();
            require(entries(folders) ==
                            QMap<QString, QString>{
                                {QStringLiteral("{HOME}"), QStringLiteral("Home")},
                                {QStringLiteral("{DESKTOP}"), QStringLiteral("Desktop")},
                                {QStringLiteral("{PICTURES}"), QStringLiteral("Pictures")},
                                {QStringLiteral("{DOCUMENTS}"), QStringLiteral("Documents")},
                                {QStringLiteral("{VIDEOS}"), QStringLiteral("Videos")},
                                {QStringLiteral("{DOWNLOADS}"), QStringLiteral("Downloads")}} &&
                        folders->extra() == QStringLiteral("Path prefix only") &&
                        folders->effectiveColumn() == 2,
                    "the system folders group must identify all six path prefixes");
            modal->setPreferredWidth(400);
            drainEvents();
            require(folders->effectiveColumn() == 1,
                    "system folders must reflow to one column in a narrow dialog");
            modal->setPreferredWidth(520);
            drainEvents();
            const QSize originalSize = owner.size();
            owner.resize(owner.width(), 316);
            drainEvents();
            auto* bar = scroll->verticalScrollBar();
            bar->setValue(bar->maximum());
            require(bar->value() > 0 &&
                        scroll->viewport()->rect().contains(
                            folders->mapTo(scroll->viewport(), folders->rect().bottomLeft())) &&
                        owner.rect().contains(modal->acceptButton()->mapTo(
                            &owner, modal->acceptButton()->rect().bottomRight())),
                    "a short window must scroll to the last folder and keep OK in view");
            owner.resize(originalSize);
            drainEvents();
        }
        require(language.setLanguage(field == fields.constFirst() ? QStringLiteral("zh_CN")
                                                                  : QStringLiteral("zh_TW")),
                "switch open help to Chinese");
        drainEvents();
        const auto translated = modal->contentWidget()->findChildren<AdDescriptions*>();
        const QString title =
            QCoreApplication::translate("SettingsVariableHelp", "Variable description");
        const QString dateAndTime =
            QCoreApplication::translate("SettingsVariableHelp", "Date and time");
        require(
            title != QStringLiteral("Variable description") && modal->windowTitle() == title &&
                description->text().contains(title) && translated.size() == groups.size() &&
                dateAndTime != QStringLiteral("Date and time") &&
                entries(translated.first()).value(QStringLiteral("{YYYY-MM-DD}")) == dateAndTime,
            "open help must translate its title, link and meanings while keeping literal tokens");
        const QString snapshot = qEnvironmentVariable("SNOW_VARIABLE_HELP_SNAPSHOT");
        if (field == fields.constFirst() && !snapshot.isEmpty()) {
            auto* panel = owner.findChild<QWidget*>(QStringLiteral("ad-modal-panel"));
            require(panel && panel->grab().save(snapshot), "help modal snapshot must save");
        }
        require(language.setLanguage(QStringLiteral("en_US")), "restore the settings language");
        drainEvents();
        modal->acceptButton()->click();
        drainEvents();
        require(!field->viewWidget()->findChild<adqt::widgets::AdModal*>(
                    QStringLiteral("settingsVariableDescriptionModal")),
                "accepting help must release the modal");
    }
    auto* first = fields.constFirst();
    auto* firstDescription =
        first->viewWidget()->findChild<QLabel*>(QStringLiteral("formFieldDescription"));
    firstDescription->setFocus(Qt::TabFocusReason);
    QTest::keyClick(firstDescription, Qt::Key_Return);
    drainEvents();
    auto* modal = first->viewWidget()->findChild<adqt::widgets::AdModal*>(
        QStringLiteral("settingsVariableDescriptionModal"));
    require(modal && modal->isOpen(), "help must reopen after dismissal");
    owner.activateWindow();
    require(QTest::qWaitForWindowActive(&owner),
            "help owner must be active for keyboard shortcuts");
    modal->acceptButton()->setFocus(Qt::TabFocusReason);
    drainEvents();
    require(modal->acceptButton()->hasFocus(), "help accept button must receive keyboard focus");
    QTest::keyClick(modal->acceptButton(), Qt::Key_Escape);
    drainEvents();
    require(!first->viewWidget()->findChild<adqt::widgets::AdModal*>(
                QStringLiteral("settingsVariableDescriptionModal")),
            "Escape must dismiss help");
    firstDescription->setFocus(Qt::TabFocusReason);
    QTest::keyClick(firstDescription, Qt::Key_Return);
    drainEvents();
    modal = first->viewWidget()->findChild<adqt::widgets::AdModal*>(
        QStringLiteral("settingsVariableDescriptionModal"));
    require(modal && modal->isOpen(), "help must reopen after Escape");
    modal->closeButton()->click();
    drainEvents();
    require(!first->viewWidget()->findChild<adqt::widgets::AdModal*>(
                QStringLiteral("settingsVariableDescriptionModal")),
            "close button must dismiss help");
    owner.resize(560, 760);
    drainEvents();
    for (auto* field : fields) {
        auto* description =
            field->viewWidget()->findChild<QLabel*>(QStringLiteral("formFieldDescription"));
        require(description->height() >= description->heightForWidth(description->width()),
                "wrapped descriptions must receive their required height");
    }
}

void deferredStateAndKeyboard(const settings::SettingsRegistry& registry,
                              settings::SettingsRuntimeSession& session) {
    SettingsPageWidget page(registry, QStringLiteral("desktop-tools"), session);
    page.resize(880, 760);
    page.show();
    drainEvents();
    const QString trayId = QStringLiteral("floating-toolbar.enabled");
    const auto* tray = registry.field(trayId);
    require(tray != nullptr, "tray field is registered");
    const bool original = session.state(trayId).draftValue.toBool();
    require(session.submitDraft(trayId, !original), "update a deferred field");
    drainEvents();
    TestTranslator translator;
    QCoreApplication::installTranslator(&translator);
    drainEvents();
    auto* shell = page.findChild<QWidget*>(
        QStringLiteral("settings-section-list-desktop-tools-floating-toolbar"));
    require(shell != nullptr && shell->focusPolicy() == Qt::TabFocus,
            "deferred section participates in keyboard traversal");
    shell->setFocus(Qt::TabFocusReason);
    drainEvents();
    auto* toggle = page.findChild<adqt::widgets::AdSwitch*>(
        settings::generatedObjectName(QStringLiteral("settings-control"), trayId));
    require(toggle != nullptr && toggle->isChecked() == !original,
            "materialization reads the latest session state");
    require(toggle->accessibleName() == tray->definition->title.translated() &&
                toggle->accessibleName().startsWith(QStringLiteral("Translated: ")),
            "deferred controls use the current language");
    require(shell->isAncestorOf(QApplication::focusWidget()),
            "tabbing into a shell transfers focus to a real control");
    QCoreApplication::removeTranslator(&translator);
    drainEvents();
    require(toggle->accessibleName() == tray->definition->title.translated(),
            "loaded controls still retranslate after a language change");
    require(session.submitDraft(trayId, original), "restore the tray value");
}

void sectionJumpsAcrossDeferredToolbars(const settings::SettingsRegistry& registry,
                                        settings::SettingsRuntimeSession& session) {
    SettingsPageWidget page(registry, QStringLiteral("screenshots"), session);
    page.resize(880, 420);
    page.show();
    drainEvents();
    auto* scroll = page.findChild<adqt::widgets::AdScrollArea*>();
    require(scroll, "the settings page has a scroll area");
    auto* content = scroll->contentWidget();
    auto* bar = scroll->verticalScrollBar();
    const auto tools = QStringLiteral("drawing-settings");
    auto* header = page.findChild<SectionHeaderWidget*>(settings::generatedObjectName(
        QStringLiteral("settings-section"), page.pageId() + u'-' + tools));
    const auto preview = QStringLiteral("settings-screenshot-toolbar-surface");
    require(header && !page.findChild<QWidget*>(preview),
            "the action toolbar above Annotation tools starts unloaded");
    QStringList changes;
    QObject::connect(&page, &SettingsPageWidget::visibleSectionChanged, &page,
                     [&](const QString& sectionId) { changes.push_back(sectionId); });
    const auto aligned = [&] {
        return header->mapTo(scroll->viewport(), QPoint()).y() ==
               content->layout()->contentsMargins().top();
    };
    page.reveal({page.pageId(), tools, {}});
    require(aligned(), "the tab jump places the requested heading at the content inset");
    drainEvents();
    require(aligned() && changes.isEmpty(),
            "loading the preceding toolbar must not shift the heading or select a different tab");
    require(!page.findChild<QWidget*>(QStringLiteral("settings-drawing-toolbar-surface")),
            "a jump leaves distant toolbar previews deferred");

    page.reveal({page.pageId(), QStringLiteral("drawing"), {}});
    page.reveal({page.pageId(), tools, {}});
    drainEvents();
    require(aligned() && changes.isEmpty(), "the latest tab jump wins before layout settles");

    page.reveal({page.pageId(), QStringLiteral("drawing"), {}});
    bar->setValue(bar->minimum());
    drainEvents();
    require(bar->value() == bar->minimum() &&
                changes == QStringList{QStringLiteral("screenshot-settings")},
            "manual scrolling resumes section tracking after a jump");
}

void sectionJumpSurvivesLateLayout(const settings::SettingsRegistry& registry,
                                   settings::SettingsRuntimeSession& session) {
    SettingsPageWidget page(registry, QStringLiteral("desktop-tools"), session);
    page.resize(880, 760);
    page.show();
    drainEvents();
    auto* scroll = page.findChild<adqt::widgets::AdScrollArea*>();
    auto* header = page.findChild<SectionHeaderWidget*>(
        QStringLiteral("settings-section-desktop-tools-wheel-menu"));
    auto* toolbar = page.findChild<QWidget*>(
        QStringLiteral("settings-section-list-desktop-tools-floating-toolbar"));
    require(scroll && header && toolbar, "Wheel Menu follows the floating toolbar");
    auto* bar = scroll->verticalScrollBar();
    auto* content = scroll->contentWidget();
    const auto target = [&] {
        return header->mapTo(content, QPoint()).y() - content->layout()->contentsMargins().top();
    };
    page.reveal({page.pageId(), QStringLiteral("wheel-menu"), {}});
    drainEvents();
    // Model a later layout request without depending on font metrics or on how
    // many event-loop turns the platform needs to finish the toolbar preview.
    const int previousTarget = target();
    toolbar->setFixedHeight(toolbar->height() + 40);
    QCoreApplication::sendPostedEvents(content, QEvent::LayoutRequest);
    if (target() <= previousTarget || bar->value() != qMin(target(), bar->maximum())) {
        std::cerr << "Wheel Menu moved from " << previousTarget << " to " << target()
                  << ", scroll position " << bar->value() << "/" << bar->maximum() << '\n';
    }
    require(target() > previousTarget && bar->value() == qMin(target(), bar->maximum()),
            "the last tab follows a late toolbar layout before the next paint");
    drainEvents();
    require(bar->value() == qMin(target(), bar->maximum()),
            "queued viewport updates preserve the adjusted position");

    page.resize(880, 300);
    drainEvents();
    require(bar->value() == target() && bar->value() < bar->maximum(),
            "a previously clamped jump aligns the heading once there is room");
    page.resize(880, 900);
    drainEvents();
    require(bar->value() == bar->maximum() && target() > bar->maximum(),
            "an enlarged viewport clamps the requested heading to the end");
    page.resize(880, 300);
    drainEvents();
    require(bar->value() == target(), "range clamping does not cancel a tab jump");
}

void scrollingLoadsSections(const settings::SettingsRegistry& registry,
                            settings::SettingsRuntimeSession& session) {
    SettingsPageWidget page(registry, QStringLiteral("files-history"), session);
    page.resize(880, 420);
    page.show();
    drainEvents();
    auto* scroll = page.findChild<adqt::widgets::AdScrollArea*>();
    auto* bar = scroll->verticalScrollBar();
    bar->setValue(bar->maximum());
    drainEvents();
    const auto* definition = registry.catalog().page(page.pageId());
    require(definition != nullptr && !definition->sections.isEmpty() &&
                !definition->sections.constLast().items.isEmpty(),
            "the settings page has a final section with items");
    const QString lastItemId = definition->sections.constLast().items.constLast().id;
    auto* lastItem = page.findChild<QWidget*>(
        settings::generatedObjectName(QStringLiteral("settings-item"), lastItemId));
    require(lastItem != nullptr,
            "scrolling to the bottom loads the last section without navigation");
    require(bar->value() == bar->maximum(),
            "jumping to the bottom must stay at the bottom after deferred layout");
    page.resize(880, 1000);
    drainEvents();
    require(bar->value() <= bar->maximum(), "resize preserves a valid scroll position");
}

void cloudSettingsSyncControls(const settings::SettingsRegistry& registry,
                               settings::SettingsRuntimeSession& session) {
    SettingsPageWidget page(registry, QStringLiteral("files-history"), session);
    page.resize(880, 620);
    int settingsChecks = 0;
    int manualChecks = 0;
    settings::SettingsLocation destination;
    QObject::connect(&session, &settings::SettingsRuntimeSession::cloudSettingsSyncCheckRequested,
                     &page, [&] { ++settingsChecks; });
    QObject::connect(&session, &settings::SettingsRuntimeSession::cloudSettingsSyncRequested, &page,
                     [&] { ++manualChecks; });
    QObject::connect(&page, &SettingsPageWidget::commandRequested, &page,
                     [&](const settings::SettingsCommand& command) {
                         if (command.kind == settings::SettingsCommandKind::Navigate)
                             destination = command.location;
                     });
    page.show();
    page.reveal({page.pageId(), QStringLiteral("storage-status"),
                 QStringLiteral("storage.cloud-settings-sync")});
    drainEvents();
    require(settingsChecks == 1, "opening Settings requests a background check");
    auto* button =
        page.findChild<adqt::widgets::AdButton*>(QStringLiteral("settings-cloud-settings-sync"));
    require(button && button->text() == u"Sign in to sync settings",
            "the signed-out row asks the user to sign in");
    require(button->iconRef() == adqt::icons::antd::outlined::Login(),
            "the signed-out row shows the login icon");
    button->click();
    require(destination.pageId == u"account", "the signed-out row opens the account page");

    session.setCloudSettingsSyncState({true, true, {}});
    require(button->text() == u"Settings", "the signed-in row opens sync settings");
    require(button->iconRef() == adqt::icons::antd::outlined::Setting(),
            "signing in switches the row to the settings icon");
    button->click();
    drainEvents();
    auto* dialog = page.findChild<adqt::widgets::AdModal*>(
        QStringLiteral("settings-cloud-settings-sync-dialog"));
    require(dialog && dialog->isOpen() && !dialog->footerVisible(),
            "the sync dialog contains only its controls and the standard close button");
    auto* body = dialog->contentWidget();
    auto* enabled = body->findChild<adqt::widgets::AdSwitch*>(
        QStringLiteral("settings-cloud-settings-sync-enabled"));
    auto* manual = body->findChild<adqt::widgets::AdButton*>(
        QStringLiteral("settings-cloud-settings-sync-now"));
    auto* last =
        body->findChild<QLabel*>(QStringLiteral("settings-cloud-settings-sync-last-success"));
    require(enabled && enabled->isChecked() && manual && manual->isEnabled() && last &&
                last->text() == u"Last sync: Not synced yet",
            "the dialog reflects enabled sync before the first success");
    require(manual->iconRef() == adqt::icons::antd::outlined::CloudSync(),
            "the manual sync button shows the cloud sync icon");
    require(last->geometry().right() < manual->geometry().left() &&
                qAbs(last->geometry().center().y() - manual->geometry().center().y()) <= 1,
            "manual sync appears to the right of the last sync text on the same row");
    manual->click();
    require(manualChecks == 1 && dialog->isOpen(), "manual sync leaves the settings dialog open");

    const auto success = QDateTime::fromString(QStringLiteral("2026-09-03T08:30:00Z"), Qt::ISODate);
    auto& language = snow_shot::presentation::LanguageManager::instance();
    const auto localizedTime = [&] {
        return language.currentLocale().toString(success.toLocalTime(), QLocale::ShortFormat);
    };
    const QString expectedLastSync = QStringLiteral("Last sync: %1").arg(localizedTime());
    session.setCloudSettingsSyncState({true, true, success});
    require(last->text() == expectedLastSync, "the dialog displays the localized last sync time");
    QObject::connect(&session, &settings::SettingsRuntimeSession::cloudSettingsSyncEnabledRequested,
                     &page,
                     [&](bool next) { session.setCloudSettingsSyncState({true, next, success}); });
    enabled->click();
    require(!enabled->isChecked() && !manual->isEnabled() && last->text() == expectedLastSync,
            "pausing disables manual sync and preserves the last successful time");
    enabled->click();
    require(enabled->isChecked() && manual->isEnabled(), "resuming enables manual sync");
    require(language.setLanguage(QStringLiteral("zh_CN")), "switch the open dialog to Chinese");
    drainEvents();
    require(last->text() == QStringLiteral("上次同步：%1").arg(localizedTime()) &&
                manual->text() == u"立即同步",
            "the open dialog retranslates the last sync text and button");
    require(language.setLanguage(QStringLiteral("en_US")), "restore English settings labels");
    drainEvents();
    session.setCloudSettingsSyncState({});
    drainEvents();
    require(button->text() == u"Sign in to sync settings" &&
                !page.findChild<adqt::widgets::AdModal*>(
                    QStringLiteral("settings-cloud-settings-sync-dialog")),
            "sign-out closes the previous account's settings dialog");
    require(button->iconRef() == adqt::icons::antd::outlined::Login(),
            "signing out restores the login icon");
}

void deferredSections(const settings::SettingsRegistry& registry,
                      settings::SettingsRuntimeSession& session) {
    SettingsPageWidget page(registry, QStringLiteral("screenshots"), session);
    page.resize(880, 760);
    page.show();
    drainEvents();
    const QString drawing = QStringLiteral("interface.toolbar.drawing-toolbar-editor");
    const QString snapshot = qEnvironmentVariable("SNOW_SETTINGS_SNAPSHOT");
    if (!snapshot.isEmpty()) {
        require(page.grab().save(snapshot), "save settings layout snapshot");
    }
    const QString drawingObject =
        settings::generatedObjectName(QStringLiteral("settings-item"), drawing);
    require(page.findChild<QWidget*>(drawingObject) == nullptr,
            "offscreen toolbar editor should not be constructed at first display");
    const auto initialCount = page.findChildren<QWidget*>().size();
    for (auto* picker : page.findChildren<adqt::widgets::AdColorPicker*>()) {
        require(picker->findChild<QWidget*>(QStringLiteral("ad-color-picker-picker-panel")) ==
                    nullptr,
                "first display must not build unopened color popup editors");
    }
    page.reveal({page.pageId(), QStringLiteral("drawing"), drawing});
    drainEvents();
    QWidget* editor = page.findChild<QWidget*>(drawingObject);
    require(editor != nullptr && editor->isVisible(), "search navigation materializes its target");
    bool hasToolbar = false;
    for (QWidget* child : editor->findChildren<QWidget*>()) {
        hasToolbar = hasToolbar || dynamic_cast<ToolbarEditorSettingsWidget*>(child) != nullptr;
    }
    require(hasToolbar, "search navigation creates the actual toolbar editor, not just its shell");
    auto* scroll = page.findChild<adqt::widgets::AdScrollArea*>();
    require(scroll != nullptr && scroll->viewport()->rect().intersects(QRect(
                                     editor->mapTo(scroll->viewport(), QPoint()), editor->size())),
            "a newly materialized search target must be in the viewport");
    const auto* definition = registry.catalog().page(page.pageId());
    for (const auto& section : definition->sections) {
        page.reveal({page.pageId(), section.id, {}});
        drainEvents();
    }
    require(page.findChildren<QWidget*>().size() > initialCount,
            "visiting deferred sections creates additional controls");
    for (const auto& field : registry.fields()) {
        if (field.pageId == page.pageId()) {
            require(page.findChild<QWidget*>(settings::generatedObjectName(
                        QStringLiteral("settings-item"), field.id)) != nullptr,
                    "every interface setting remains reachable");
        }
    }
    const auto fullCount = page.findChildren<QWidget*>().size();
    page.reveal({page.pageId(), QStringLiteral("drawing"), drawing});
    drainEvents();
    require(page.findChild<QWidget*>(drawingObject) == editor &&
                page.findChildren<QWidget*>().size() == fullCount + 1,
            "revisiting a section must reuse its controls");
    page.reveal({page.pageId(), {}, {}});
    drainEvents();
    require(scroll->verticalScrollBar()->value() == 0, "page navigation still reveals the top");
}

bool hasSelectableOption(const QAbstractItemModel* model) {
    for (int row = 0; row < model->rowCount(); ++row) {
        if (model->flags(model->index(row, 0)).testFlag(Qt::ItemIsSelectable)) {
            return true;
        }
    }
    return false;
}

void pinnedTextColorsFollowApplicationPalette(const settings::SettingsRegistry& registry,
                                              settings::SettingsRuntimeSession& session) {
    namespace storage = snow_shot::storage;
    using snow_shot::presentation::styles::ThemeMode;
    auto& theme = snow_shot::presentation::styles::ThemeManager::instance();
    const auto originalMode = theme.themeMode();
    theme.setThemeMode(ThemeMode::FollowSystem);
    const QPalette originalPalette = QApplication::palette();
    require(session.reset(settings::SettingsSectionReset::PinTextStyle),
            "start with theme-derived pinned text colors");
    drainEvents();

    SettingsPageWidget page(registry, QStringLiteral("pinned-windows"), session);
    page.resize(880, 760);
    page.show();
    page.reveal({page.pageId(), QStringLiteral("pin-to-screen-text-style"),
                 QStringLiteral("pin-to-screen.text-background-color")});
    drainEvents();
    auto* foreground = page.findChild<adqt::widgets::AdColorPicker*>(
        QStringLiteral("settings-control-pin-to-screen-text-color"));
    auto* background = page.findChild<adqt::widgets::AdColorPicker*>(
        QStringLiteral("settings-control-pin-to-screen-text-background-color"));
    require(foreground && background, "both pinned text color controls are materialized");
    const auto verifyColors = [&](const QColor& text, const QColor& base) {
        require(session.colorValue(settings::SettingsColorBinding::PinTextColor) == text &&
                    session.colorValue(settings::SettingsColorBinding::PinTextBackgroundColor) ==
                        base &&
                    foreground->value().solidColor == text &&
                    background->value().solidColor == base,
                "session, swatches and pickers resolve the same current text colors");
        const auto captured = ScreenshotClipboardContentReader::capturePinnedTextStyle();
        require(captured.textColor == text && captured.backgroundColor == base,
                "new pin snapshots use the colors shown in settings");
        for (const auto binding : {settings::SettingsColorBinding::PinTextColor,
                                   settings::SettingsColorBinding::PinTextBackgroundColor}) {
            const auto state = session.state(registry.fieldForColor(binding)->id);
            require(!state.dirty && !state.busy && !state.conflicted && state.error.isEmpty() &&
                        state.phase == settings::SettingsWritePhase::Clean,
                    "palette changes refresh clean fields without creating pending edits");
        }
        require(theme.themeMode() == ThemeMode::FollowSystem &&
                    session.selectValue(settings::SettingsSelectBinding::Theme) ==
                        QStringLiteral("system"),
                "palette changes refresh colors without changing the selected theme mode");
    };
    const auto changePalette = [&](const QColor& text, const QColor& base) {
        QPalette palette = originalPalette;
        palette.setColor(QPalette::Text, text);
        palette.setColor(QPalette::Base, base);
        QApplication::setPalette(palette);
    };
    const storage::PinToScreenSettings stored;
    foreground->setPopupVisible(true);
    drainEvents();
    const QColor lightText(20, 30, 40), lightBase(240, 245, 250);
    changePalette(lightText, lightBase);
    drainEvents();
    verifyColors(lightText, lightBase);
    require(foreground->state()->editableColor() == lightText,
            "an already-open color editor follows the new palette");
    foreground->setPopupVisible(false);
    const auto existingPinStyle = ScreenshotClipboardContentReader::capturePinnedTextStyle();
    const QColor darkText(220, 225, 230), darkBase(10, 15, 20);
    changePalette(QColor(Qt::red), QColor(Qt::blue));
    changePalette(darkText, darkBase);
    drainEvents();
    verifyColors(darkText, darkBase);
    require(!stored.textColor().isValid() && !stored.textBackgroundColor().isValid() &&
                existingPinStyle.textColor == lightText &&
                existingPinStyle.backgroundColor == lightBase,
            "refresh keeps system defaults implicit and existing pin snapshots unchanged");

    const QColor explicitText(170, 20, 80, 128), explicitBase(10, 30, 60, 64);
    require(session.applyColorValue(settings::SettingsColorBinding::PinTextColor, explicitText),
            "customize only the pinned text foreground");
    drainEvents();
    changePalette(lightText, lightBase);
    drainEvents();
    verifyColors(explicitText, lightBase);
    require(session.applyColorValue(settings::SettingsColorBinding::PinTextBackgroundColor,
                                    explicitBase),
            "customize the pinned text background");
    drainEvents();
    changePalette(darkText, darkBase);
    drainEvents();
    verifyColors(explicitText, explicitBase);
    require(stored.textColor() == explicitText && stored.textBackgroundColor() == explicitBase,
            "palette changes retain both explicit RGBA preferences");
    require(session.reset(settings::SettingsSectionReset::PinTextStyle),
            "reset customized text colors to the current theme");
    drainEvents();
    verifyColors(darkText, darkBase);
    changePalette(lightText, lightBase);
    drainEvents();
    verifyColors(lightText, lightBase);

    theme.setThemeMode(originalMode);
    QApplication::setPalette(originalPalette);
    drainEvents();
}

void pinnedTextFontControl(const settings::SettingsRegistry& registry,
                           settings::SettingsRuntimeSession& session) {
    SettingsPageWidget page(registry, QStringLiteral("pinned-windows"), session);
    page.resize(880, 760);
    page.show();
    page.reveal({page.pageId(), QStringLiteral("pin-to-screen-text-style"),
                 QStringLiteral("pin-to-screen.text-font-family")});
    drainEvents();
    auto* font = page.findChild<adqt::widgets::AdSelect*>(
        QStringLiteral("settings-control-pin-to-screen-text-font-family"));
    require(font && font->model()->rowCount() == 1 && font->currentValue().toString().isEmpty(),
            "pinned font selector starts lazy at System default");
    font->showPopup();
    drainEvents();
    font->hidePopup();
    require(font->model()->rowCount() > 1, "pinned font popup loads installed families");
    const QString unavailable = QStringLiteral("Snow Shot Missing Pin Font");
    require(session.applySelectValue(settings::SettingsSelectBinding::PinTextFont, unavailable),
            "save unavailable pin font");
    drainEvents();
    require(font->currentValue().toString() == unavailable && font->currentText() == unavailable,
            "pinned font selector displays an unavailable saved family");
    require(session.applySelectValue(settings::SettingsSelectBinding::PinTextFont, QString()),
            "restore System default");
    TestTranslator translator;
    QCoreApplication::installTranslator(&translator);
    drainEvents();
    require(font->currentValue().toString().isEmpty() &&
                font->currentText().startsWith(QStringLiteral("Translated: ")),
            "language changes preserve and retranslate pinned System default");
    QCoreApplication::removeTranslator(&translator);
    drainEvents();
    const QString snapshots = qEnvironmentVariable("SNOW_PIN_TEXT_STYLE_SNAPSHOT");
    if (!snapshots.isEmpty()) {
        page.reveal({page.pageId(), QStringLiteral("pin-to-screen-text-style"),
                     QStringLiteral("pin-to-screen.text-background-color")});
        drainEvents();
        require(page.grab().save(snapshots), "save pinned Text Style preview");
    }
}

void fontPreviewAndFiltering(const settings::SettingsRegistry& registry,
                             settings::SettingsRuntimeSession& session) {
    SettingsPageWidget page(registry, QStringLiteral("general-appearance"), session);
    page.resize(880, 760);
    page.show();
    drainEvents();
    auto* font = page.findChild<adqt::widgets::AdSelect*>(
        QStringLiteral("settings-control-interface-app-font"));
    require(font != nullptr && font->searchEnabled(), "font selector supports input filtering");
    auto* model = font->model();
    require(model->rowCount() == 1, "unopened font selector contains only System default");
    session.refreshAll();
    TestTranslator initialTranslator;
    QCoreApplication::installTranslator(&initialTranslator);
    drainEvents();
    require(font->model()->rowCount() == 1, "refresh and translation do not load unopened fonts");
    QCoreApplication::removeTranslator(&initialTranslator);
    drainEvents();
    int selectionChanges = 0;
    QObject::connect(font, &adqt::widgets::AdSelect::currentValueChanged, font,
                     [&selectionChanges] { ++selectionChanges; });
    int liveFontInsertions = 0;
    QObject::connect(font->model(), &QAbstractItemModel::rowsInserted, &page,
                     [&liveFontInsertions] { ++liveFontInsertions; });
    QPointer<QAbstractItemModel> unloadedModel = font->model();
    font->showPopup();
    require(liveFontInsertions == 0,
            "opening must publish complete fonts without rebuilding the live selector per font");
    require(selectionChanges == 0, "loading fonts must not commit a selection");
    font->hidePopup();
    model = font->model();
    drainEvents();
    require(unloadedModel.isNull(), "loading releases the replaced font model");
    const int loadedRows = model->rowCount();
    font->showPopup();
    require(font->model() == model && model->rowCount() == loadedRows && selectionChanges == 0,
            "reopening reuses the font model without changing selection");
    font->hidePopup();

    require(
        model->rowCount() > 1 &&
            model->index(0, 0).data(adqt::widgets::AdSelect::DefaultValueRole).toString().isEmpty(),
        "System default is first");
    require(font->currentValue().isValid() && font->currentValue().toString().isEmpty() &&
                font->currentModelIndex().row() == 0 &&
                font->currentText() == model->index(0, 0).data(Qt::DisplayRole).toString() &&
                !font->currentText().isEmpty() && font->lineEdit()->text() == font->currentText(),
            "System default is visibly selected when the application font is unset");
    for (int row = 1; row < model->rowCount(); ++row) {
        const auto index = model->index(row, 0);
        require(index.data(Qt::FontRole).value<QFont>().family() ==
                    index.data(adqt::widgets::AdSelect::DefaultValueRole).toString(),
                "font options carry their corresponding preview family");
    }
    const QString family =
        model->index(1, 0).data(adqt::widgets::AdSelect::DefaultValueRole).toString();
    const QVariant saved = font->currentValue();
    font->showPopup();
    font->setSearchText(family.toUpper());
    drainEvents();
    require(font->view()->model()->rowCount() >= 1 && font->currentValue() == saved,
            "font filtering is case insensitive and does not commit a selection");
    for (int row = 0; row < font->view()->model()->rowCount(); ++row) {
        const auto index = font->view()->model()->index(row, 0);
        require(index.data(Qt::DisplayRole).toString().contains(family, Qt::CaseInsensitive) &&
                    index.data(Qt::FontRole).value<QFont>().family() ==
                        index.data(Qt::DisplayRole).toString(),
                "filtered popup retains labels and preview fonts");
    }
    font->setSearchText(QStringLiteral("no-font-matches-this-unique-query-019837"));
    require(font->currentValue() == saved, "no matches cannot clear the saved font");
    require(!hasSelectableOption(font->view()->model()), "unmatched query filters every font");
    font->setSearchText(QString());
    font->hidePopup();
    font->setCurrentValue(family);
    drainEvents();
    require(session.selectValue(settings::SettingsSelectBinding::AppFont).toString() == family,
            "choosing a font commits the setting");
    {
        SettingsPageWidget unopened(registry, QStringLiteral("general-appearance"), session);
        unopened.resize(880, 760);
        unopened.show();
        drainEvents();
        auto* unopenedFont = unopened.findChild<adqt::widgets::AdSelect*>(
            QStringLiteral("settings-control-interface-app-font"));
        session.refreshAll();
        require(unopenedFont != nullptr && unopenedFont->model()->rowCount() == 2 &&
                    unopenedFont->currentText() == family,
                "another selector loading fonts does not populate unopened selectors");
    }

    TestTranslator translator;
    QObject::connect(model, &QAbstractItemModel::rowsInserted, &page,
                     [&liveFontInsertions] { ++liveFontInsertions; });
    QPointer<QAbstractItemModel> untranslatedModel = model;
    const int changesBeforeTranslation = selectionChanges;
    QCoreApplication::installTranslator(&translator);
    drainEvents();
    model = font->model();
    require(liveFontInsertions == 0 && untranslatedModel.isNull() &&
                selectionChanges == changesBeforeTranslation,
            "translation publishes complete fonts, releases the old model and never commits");
    require(font->currentValue().toString() == family &&
                model->index(0, 0)
                    .data(Qt::DisplayRole)
                    .toString()
                    .startsWith(QStringLiteral("Translated: ")),
            "language changes retain the selected family and translate System default");
    require(model->index(1, 0).data(Qt::FontRole).value<QFont>().family() == family,
            "language changes preserve font preview roles");
    QCoreApplication::removeTranslator(&translator);
    drainEvents();
    const auto previous =
        snow_shot::storage::ApplicationStorage::instance().configuration().snapshot();
    auto imported = previous;
    const QString unavailable = QStringLiteral("SnowShot Missing UI Font Family");
    imported.insert(QStringLiteral("interface/app_font"), unavailable);
    require(session.importConfigurationSnapshot(imported, 3), "import a missing font family");
    drainEvents();
    require(font->currentValue().toString() == unavailable && font->currentText() == unavailable,
            "imported unavailable fonts remain visibly selected after options refresh");
    require(session.importConfigurationSnapshot(previous, 3), "restore the font snapshot");
    drainEvents();
    require(font->currentValue().toString() == family, "rollback refreshes the selected font");
    auto* theme = page.findChild<adqt::widgets::AdSelect*>(
        QStringLiteral("settings-control-interface-theme"));
    const QVariant originalTheme = theme->currentValue();
    require(theme->searchEnabled(), "ordinary settings selects support filtering");
    theme->showPopup();
    theme->setFocus();
    drainEvents();
    QKeyEvent input(QEvent::KeyPress, Qt::Key_D, Qt::NoModifier, QStringLiteral("dArK"));
    QApplication::sendEvent(theme->lineEdit(), &input);
    drainEvents();
    require(theme->view()->model()->rowCount() == 1 && theme->currentValue() == originalTheme,
            "typing filters settings options without committing");
    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(theme->lineEdit(), &enter);
    drainEvents();
    require(session.selectValue(settings::SettingsSelectBinding::Theme).toString() ==
                QStringLiteral("dark"),
            "Enter commits the filtered choice");
    theme->hidePopup();
    require(session.applySelectValue(settings::SettingsSelectBinding::Theme, originalTheme),
            "restore theme");
    require(session.applySelectValue(settings::SettingsSelectBinding::AppFont, saved),
            "restore font");
    drainEvents();
    require(font->currentModelIndex().row() == 0 && !font->currentText().isEmpty() &&
                font->lineEdit()->text() == font->currentText(),
            "returning to System default restores its visible label");
    QCoreApplication::installTranslator(&translator);
    drainEvents();
    model = font->model();
    require(font->currentModelIndex().row() == 0 &&
                font->currentText() == model->index(0, 0).data(Qt::DisplayRole).toString() &&
                font->currentText().startsWith(QStringLiteral("Translated: ")) &&
                font->lineEdit()->text() == font->currentText(),
            "language changes keep System default visibly selected");
    QCoreApplication::removeTranslator(&translator);
    drainEvents();
    font->setCurrentValue(family);
    drainEvents();
    require(session.reset(settings::SettingsSectionReset::GeneralSettings),
            "reset General settings with a custom font selected");
    drainEvents();
    require(font->currentModelIndex().row() == 0 && !font->currentText().isEmpty() &&
                font->lineEdit()->text() == font->currentText(),
            "resetting General settings visibly selects System default");
}

void verifyScreenshotScenarios(adqt::widgets::AdSelect& select, const QString& key, auto enabled) {
    namespace storage = snow_shot::storage;
    const storage::ScreenshotSettings preferences;
    const auto options = select.options();
    const QStringList labels{QStringLiteral("Normal screenshot"), QStringLiteral("Current monitor"),
                             QStringLiteral("Focused window"),
                             QStringLiteral("Last screenshot selection")};
    const QStringList ids{QStringLiteral("normal_screenshot"), QStringLiteral("current_monitor"),
                          QStringLiteral("focused_window"), QStringLiteral("repeat_last_capture")};
    const storage::ScreenshotType types[]{
        storage::ScreenshotType::Normal, storage::ScreenshotType::CurrentMonitor,
        storage::ScreenshotType::FocusedWindow, storage::ScreenshotType::RepeatLastCapture};
    require(options.size() == ids.size(), "the menu must offer every screenshot scenario");
    for (int i = 0; i < ids.size(); ++i)
        require(options[i].value == ids[i] && options[i].label == labels[i],
                "capture scenarios must match screenshot modes in order");
    for (int mask = 0; mask < (1 << ids.size()); ++mask) {
        QVariantList selected;
        for (int i = 0; i < ids.size(); ++i) {
            if (mask & (1 << i))
                selected.append(ids[i]);
        }
        select.setCurrentValues(selected);
        drainEvents();
        require(select.currentValues() == selected &&
                    storage::ApplicationStorage::instance().configuration().value(key) ==
                        QJsonArray::fromVariantList(selected),
                "capture scenarios must persist independently");
        for (int i = 0; i < ids.size(); ++i)
            require((preferences.*enabled)(types[i]) == bool(mask & (1 << i)),
                    "each screenshot type must use its own preference");
    }
}

void cursorScenarioSelection(const settings::SettingsRegistry& registry,
                             settings::SettingsRuntimeSession& session) {
    namespace storage = snow_shot::storage;
    const QString id = QStringLiteral("screenshot.capture-cursor");
    SettingsPageWidget page(registry, QStringLiteral("screenshots"), session);
    page.reveal({page.pageId(), QStringLiteral("screenshot-capture"), id});
    auto* select = page.findChild<adqt::widgets::AdSelect*>(
        settings::generatedObjectName(QStringLiteral("settings-control"), id));
    require(select && select->currentValues().isEmpty() &&
                select->placeholder() == QStringLiteral("Select scenarios"),
            "cursor default must show an empty scenario dropdown");
    verifyScreenshotScenarios(*select, QStringLiteral("screenshot/capture_cursor"),
                              &storage::ScreenshotSettings::showCursor);
    require(session.reset(settings::SettingsSectionReset::ScreenshotCaptureBehavior),
            "reset cursor preferences");
    drainEvents();
    require(select->currentValues().isEmpty() &&
                storage::ScreenshotSettings().cursorScenarios().isEmpty(),
            "capture content reset must clear all cursor defaults");
}

void shutterSoundSelection(const settings::SettingsRegistry& registry,
                           settings::SettingsRuntimeSession& session) {
    const QString id = QStringLiteral("screenshot.shutter-sound-notification");
    const QString key = QStringLiteral("screenshot/shutter_sound_notification");
    SettingsPageWidget page(registry, QStringLiteral("screenshots"), session);
    page.reveal({QStringLiteral("screenshots"), QStringLiteral("screenshot-settings"), id});
    auto* select = page.findChild<adqt::widgets::AdSelect*>(
        settings::generatedObjectName(QStringLiteral("settings-control"), id));
    const QString exportId = QStringLiteral("screenshot.play-shutter-sound-on-export");
    const QString exportKey = QStringLiteral("screenshot/play_shutter_sound_on_export");
    auto* exportToggle = page.findChild<adqt::widgets::AdSwitch*>(
        settings::generatedObjectName(QStringLiteral("settings-control"), exportId));
    require(exportToggle && !exportToggle->isChecked(), "export shutter sound defaults off");
    const QString monitor = QStringLiteral("current_monitor");
    const QVariantList defaults{monitor, QStringLiteral("focused_window"),
                                QStringLiteral("repeat_last_capture")};
    require(select && select->currentValues() == defaults,
            "only the three direct capture scenarios should default to audible");
    verifyScreenshotScenarios(*select, key,
                              &snow_shot::storage::ScreenshotSettings::shutterSoundEnabled);
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    select->setCurrentValues({monitor});
    exportToggle->click();
    drainEvents();
    require(!session.state(id).busy && exportToggle->isChecked() &&
                storage.configuration().value(exportKey) == true && storage.flushNow().success,
            "the export sound toggle persists independently of the enabled scenarios");
    const snow_shot::storage::ConfigurationStore reloaded(
        QDir(storage.configurationDirectory()).filePath(QStringLiteral("config.json")), true,
        false);
    require(reloaded.value(key) == QJsonArray{monitor} && reloaded.value(exportKey) == true,
            "the scenario selection and export toggle must survive reload");
    require(session.reset(settings::SettingsSectionReset::ScreenshotCapture) &&
                select->currentValues() == QVariantList{monitor} && exportToggle->isChecked(),
            "resetting capture compatibility preserves the shutter sound settings");
    require(session.reset(settings::SettingsSectionReset::ScreenshotSettings),
            "reset screenshot interaction preferences");
    drainEvents();
    require(select->currentValues() == defaults && !exportToggle->isChecked(),
            "resetting screenshot interaction restores the default shutter sound settings");
}

void multiSettingsSelectsSearch(const settings::SettingsRegistry& registry,
                                settings::SettingsRuntimeSession& session) {
    int count = 0;
    std::unique_ptr<SettingsPageWidget> page;
    for (const auto& field : registry.fields()) {
        if (field.kind != settings::SettingsFieldKind::MultiSelect) {
            continue;
        }
        // Several export actions share one page. Exercise them together as in the settings UI.
        if (!page || page->pageId() != field.pageId) {
            page = std::make_unique<SettingsPageWidget>(registry, field.pageId, session);
            page->resize(880, 760);
            page->show();
        }
        page->reveal({field.pageId, field.sectionId, field.id});
        drainEvents();
        auto* select = page->findChild<adqt::widgets::AdSelect*>(
            settings::generatedObjectName(QStringLiteral("settings-control"), field.id));
        ++count;
        require(select != nullptr && select->mode() == adqt::widgets::AdSelect::Mode::Multiple &&
                    select->searchEnabled(),
                "every settings multi-select supports input filtering");
        const auto selected = select->currentValues();
        if (field.id == QStringLiteral("screenshot.shutter-sound-notification")) {
            select->setCurrentValues({});
            require(select->currentValues().isEmpty() &&
                        select->placeholder() == QStringLiteral("Select scenarios"),
                    "empty shutter sound selection displays its scenario placeholder");
            auto& languages = snow_shot::presentation::LanguageManager::instance();
            const QMap<QString, QString> placeholders{
                {QStringLiteral("zh_CN"), QStringLiteral("选择场景")},
                {QStringLiteral("zh_TW"), QStringLiteral("選擇場景")},
            };
            for (auto it = placeholders.cbegin(); it != placeholders.cend(); ++it) {
                require(languages.setLanguage(it.key()), "load the scenario placeholder language");
                drainEvents();
                require(select->placeholder() == it.value() && select->currentValues().isEmpty(),
                        "language changes update the placeholder while preserving empty selection");
            }
            require(languages.setLanguage(QStringLiteral("en_US")),
                    "restore English scenario placeholder");
            drainEvents();
            require(select->placeholder() == QStringLiteral("Select scenarios"),
                    "restoring English updates the existing placeholder");
            select->setCurrentValues(selected);
        }
        select->setSearchText(QStringLiteral("no-matching-setting-option-1937"));
        require(!hasSelectableOption(select->view()->model()) &&
                    select->currentValues() == selected,
                "multi-select filtering cannot alter the selection");
        select->setSearchText(QString());
        require(hasSelectableOption(select->view()->model()),
                "clearing search restores multi-select options");
    }
    require(count > 0, "exercise the shared multi-select settings control");
}

void reorganizedSettingsPreserveIndependentState(const settings::SettingsRegistry& registry,
                                                 settings::SettingsRuntimeSession& session) {
    SettingsPageWidget general(registry, QStringLiteral("general"), session);
    general.resize(880, 760);
    general.show();
    drainEvents();
    auto* language = general.findChild<adqt::widgets::AdSelect*>(
        QStringLiteral("settings-control-interface-language"));
    require(language != nullptr, "General exposes the application language selector");
    language->setCurrentValue(QStringLiteral("zh_TW"));
    drainEvents();
    require(session.selectValue(settings::SettingsSelectBinding::Language).toString() ==
                QStringLiteral("zh_TW"),
            "General language edits persist");
    require(session.reset(settings::SettingsSectionReset::GeneralSettings) &&
                session.selectValue(settings::SettingsSelectBinding::Language).toString() ==
                    QStringLiteral("zh_TW"),
            "resetting appearance preserves the language chosen in General");
    require(
        session.applySelectValue(settings::SettingsSelectBinding::Theme, QStringLiteral("dark")) &&
            session.reset(settings::SettingsSectionReset::Language) &&
            session.selectValue(settings::SettingsSelectBinding::Theme).toString() ==
                QStringLiteral("dark") &&
            session.selectValue(settings::SettingsSelectBinding::Language).toString() ==
                snow_shot::storage::ConfigurationSchema::defaultValue(
                    QStringLiteral("interface/language"))
                    .toString(),
        "resetting language preserves appearance and restores the language default");
    require(session.applySelectValue(settings::SettingsSelectBinding::Language,
                                     QStringLiteral("en_US")) &&
                session.reset(settings::SettingsSectionReset::GeneralSettings),
            "restore language and appearance for subsequent checks");
}

#ifdef Q_OS_WIN
void windowsAppPickerSelectsOneExecutable(const QString& path) {
    const bool previous = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QWidget owner;
    owner.show();
    for (const bool accept : {false, true}) {
        QStringList results;
        snow_shot::platform::chooseApplicationPath(
            &owner, [&](const QString& selected) { results.append(selected); });
        QPointer<QFileDialog> picker = owner.findChild<QFileDialog*>();
        require(picker && picker->isVisible() && picker->fileMode() == QFileDialog::ExistingFile &&
                    picker->selectedNameFilter().contains(QStringLiteral("*.exe")) &&
                    results.isEmpty(),
                "the application picker waits for one existing executable");
        picker->selectFile(path);
        if (accept)
            require(QMetaObject::invokeMethod(picker, "accept", Qt::DirectConnection),
                    "accept the selected executable");
        else
            picker->reject();
        drainEvents();
        require(!picker && results == QStringList{accept ? path : QString()},
                "the picker completes once with the selected path or an empty cancellation");
    }
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, previous);
}
#endif

QString createTestApplication(const QTemporaryDir& directory, const QString& folder) {
    const QString root = directory.filePath(folder);
    require(QDir().mkpath(root), "create local app directory");
#ifdef Q_OS_MACOS
    const QString path = root + QStringLiteral("/Editor.app");
    require(QDir().mkpath(path + QStringLiteral("/Contents/MacOS")), "create test bundle");
    QFile plist(path + QStringLiteral("/Contents/Info.plist"));
    require(plist.open(QIODevice::WriteOnly) &&
                plist.write("<plist version=\"1.0\"><dict>"
                            "<key>CFBundlePackageType</key><string>APPL</string>"
                            "<key>CFBundleExecutable</key><string>Editor</string>"
                            "</dict></plist>") > 0,
            "write test bundle metadata");
    plist.close();
    QFile executable(path + QStringLiteral("/Contents/MacOS/Editor"));
#else
    const QString path = root + QStringLiteral("/Editor.exe");
    QFile executable(path);
#endif
    require(executable.open(QIODevice::WriteOnly), "create local app fixture");
#ifdef Q_OS_MACOS
    require(executable.setPermissions(executable.permissions() | QFileDevice::ExeOwner),
            "mark bundle executable");
#endif
    return path;
}

void specificAppsDialog(const settings::SettingsRegistry& registry,
                        settings::SettingsRuntimeSession& session) {
    using namespace adqt::widgets;
    const auto* field = registry.fieldForCustom(settings::SettingsCustomRenderer::SpecificApps);
    require(field && field->definition, "the app list is a registered setting");
    QTemporaryDir directory;
    require(directory.isValid(), "temporary apps directory");
    const auto first = createTestApplication(directory, QString(80, u'A'));
    const auto second = createTestApplication(directory, QStringLiteral("other"));
#ifdef Q_OS_WIN
    windowsAppPickerSelectsOneExecutable(second);
#endif
    auto& store = snow_shot::storage::ApplicationStorage::instance().configuration();
    const snow_shot::storage::GlobalShortcutSettings preferences;
    std::function<void(QString)> pickerResult;
    QWidget owner;
    auto* layout = new QVBoxLayout(&owner);
    auto* row = new SpecificAppsSettingsWidget(
        *field->definition, session, &owner,
        [&pickerResult](QWidget*, std::function<void(QString)> completion) {
            pickerResult = std::move(completion);
        });
    layout->addWidget(row);
    owner.resize(760, 620);
    owner.show();
    drainEvents();
    auto* manage = row->findChild<AdButton*>(QStringLiteral("specificAppsManage"));
    require(manage && manage->isEnabled() && row->focusProxy() == manage &&
                manage->text() == QStringLiteral("Manage apps (0)") && !row->findChild<AdModal*>(),
            "the empty app list exposes a keyboard accessible button and defers its dialog");
    const auto open = [&] {
        QTest::keyClick(manage, Qt::Key_Space);
        drainEvents();
        auto* modal = row->findChild<AdModal*>(QStringLiteral("specificAppsDialog"));
        require(modal && modal->isOpen() && modal->contentWidget() && modal->acceptButton() &&
                    modal->rejectButton(),
                "keyboard activation opens the app management dialog");
        return modal;
    };
    auto* modal = open();
    auto* body = modal->contentWidget();
    auto* add = body->findChild<AdButton*>(QStringLiteral("specificAppsAdd"));
    auto* alert = body->findChild<AdAlert*>();
    auto* empty = body->findChild<QLabel*>(QStringLiteral("specificAppsEmpty"));
    auto* scroll = body->findChild<AdScrollArea*>();
    const auto removes = [&] {
        return modal->contentWidget()->findChildren<AdButton*>(
            QStringLiteral("specificAppsRemove"));
    };
    require(add && add->isVisible() && empty && empty->isVisible() && alert && scroll &&
                scroll->isHidden() && removes().isEmpty(),
            "Add app is visible before any apps have been selected");
    require(body->findChildren<QLabel*>(Qt::FindDirectChildrenOnly) == QList<QLabel*>{empty},
            "the empty app list shows only the empty state without a path matching hint");
    const auto choose = [&](const QString& path) {
        add->click();
        require(!add->isEnabled() && pickerResult, "only one picker may be active");
        pickerResult(path);
        pickerResult = {};
        drainEvents();
        require(add->isEnabled(), "picker completion re-enables Add app");
    };
    choose({});
    require(alert->isHidden() && removes().isEmpty(), "picker cancellation is a no-op");
    choose(directory.filePath(QStringLiteral("invalid.txt")));
    require(alert->isVisible() && removes().isEmpty(), "an invalid app never joins the draft");
    choose(directory.filePath(QFileInfo(first).fileName()));
    require(alert->isVisible() && removes().isEmpty(), "a missing installation cannot be added");
    choose(first);
    choose(first);
    require(alert->isVisible() && alert->severity() == AdAlert::Severity::Info &&
                removes().size() == 1,
            "duplicate selections leave a single row");
    choose(second);
    require(alert->isHidden() && empty->isHidden() && scroll->isVisible() &&
                removes().size() == 2 && scroll->verticalScrollBar()->maximum() == 0 &&
                removes().first()->accessibleName().contains(QDir::toNativeSeparators(first)) &&
                removes().last()->accessibleName().contains(QDir::toNativeSeparators(second)) &&
                removes().first()->toolTip() == QDir::toNativeSeparators(first) &&
                preferences.specificApps().isEmpty(),
            "two installations with identical names have accessible full paths and remain drafts");

    auto& language = snow_shot::presentation::LanguageManager::instance();
    for (const auto& locale : {QStringLiteral("zh_CN"), QStringLiteral("zh_TW"),
                               QStringLiteral("ru"), QStringLiteral("en_US")}) {
        require(language.setLanguage(locale), "switch app dialog language");
        drainEvents();
        require(modal->windowTitle() == field->definition->title.translated() &&
                    modal->acceptText() == SpecificAppsSettingsWidget::tr("Save") &&
                    modal->rejectText() == SpecificAppsSettingsWidget::tr("Cancel") &&
                    add->text() == SpecificAppsSettingsWidget::tr("Add app") &&
                    removes().size() == 2 &&
                    removes().first()->text() == SpecificAppsSettingsWidget::tr("Remove"),
                "an open dialog retranslates without losing its draft");
    }

    store.suspendWrites(true);
    modal->acceptButton()->click();
    drainEvents();
    require(modal->isOpen() && alert->isVisible() && removes().size() == 2 &&
                preferences.specificApps().isEmpty(),
            "a rejected save keeps the draft visible with a retryable error");
    store.suspendWrites(false);
    modal->acceptButton()->click();
    drainEvents();
    const QStringList saved{first, second};
    require(preferences.specificApps() == saved &&
                manage->text() == QStringLiteral("Manage apps (2)") && !row->findChild<AdModal*>(),
            "retry saves both apps together and updates the count");
    modal = open();
    require(removes().size() == 2, "saved apps reappear on reopen");
    add = modal->contentWidget()->findChild<AdButton*>(QStringLiteral("specificAppsAdd"));
    scroll = modal->contentWidget()->findChild<AdScrollArea*>();
    for (int index = 0; index < 5; ++index)
        choose(createTestApplication(directory, QString::number(index)));
    require(scroll->verticalScrollBar()->maximum() > 0 &&
                scroll->horizontalScrollBar()->maximum() == 0 && add->isVisible() &&
                modal->acceptButton()->isVisible(),
            "long lists scroll vertically while Add app and Save remain available");
    owner.resize(512, 316);
    drainEvents();
    const auto insideOwner = [&](const QWidget* widget) {
        return owner.rect().contains(QRect(widget->mapTo(&owner, QPoint{}), widget->size()));
    };
    require(insideOwner(add) && insideOwner(modal->acceptButton()) &&
                insideOwner(modal->rejectButton()) && scroll->verticalScrollBar()->maximum() > 0,
            "the modal keeps both actions visible at the minimum settings window size");
    owner.resize(760, 620);
    drainEvents();
    QTest::keyClick(add, Qt::Key_Escape);
    drainEvents();
    require(!row->findChild<AdModal*>() && preferences.specificApps() == saved,
            "Escape discards additions");
    modal = open();
    QTest::keyClick(removes().first(), Qt::Key_Space);
    drainEvents();
    require(removes().size() == 1, "a keyboard user can remove one installation");
    modal->rejectButton()->click();
    drainEvents();
    require(preferences.specificApps() == saved, "Cancel discards removals");
    modal = open();
    removes().first()->click();
    drainEvents();
    modal->acceptButton()->click();
    drainEvents();
    require(preferences.specificApps() == QStringList{second}, "Save removes only the chosen app");
    modal = open();
    removes().first()->click();
    drainEvents();
    require(preferences.setSpecificApps(saved),
            "change stored apps before the queued session refresh");
    modal->acceptButton()->click();
    drainEvents();
    require(modal->isOpen() && modal->contentWidget()->findChild<AdAlert*>()->isVisible() &&
                preferences.specificApps() == saved,
            "a stale draft cannot overwrite an external change");
    modal->rejectButton()->click();
    drainEvents();
    require(session.submitDraft(field->id, QStringList{second}), "restore the saved app list");
    modal = open();
    modal->contentWidget()->findChild<AdButton*>(QStringLiteral("specificAppsAdd"))->click();
    require(bool(pickerResult), "pending picker result");
    modal->closeButton()->click();
    drainEvents();
    pickerResult(first);
    require(preferences.specificApps() == QStringList{second},
            "a picker response after closing the dialog cannot change saved apps");
}

void fullscreenDisablingSettings(const settings::SettingsRegistry& registry,
                                 settings::SettingsRuntimeSession& session) {
    specificAppsDialog(registry, session);
    SettingsPageWidget shortcuts(registry, QStringLiteral("global-hotkeys"), session);
    shortcuts.resize(880, 760);
    shortcuts.show();
    shortcuts.reveal({QStringLiteral("global-hotkeys"), QStringLiteral("global-hotkeys"),
                      QStringLiteral("global-hotkeys.disable-on-focused-fullscreen-window")});
    drainEvents();
    require(shortcuts.findChild<adqt::widgets::AdSwitch*>(QStringLiteral(
                "settings-control-global-hotkeys-disable-on-focused-fullscreen-window")) != nullptr,
            "Global Hotkeys materializes the relocated full-screen switch");
    auto* filter = shortcuts.findChild<adqt::widgets::AdSelect*>(
        QStringLiteral("settings-control-global-hotkeys-window-filter-type"));
    require(filter && filter->isEnabled() &&
                filter->currentValue() == QStringLiteral("game_windows") &&
                session.selectValue(settings::SettingsSelectBinding::FullscreenWindowFilter) ==
                    QStringLiteral("game_windows"),
            "the game filter selector materializes and remains editable while suppression is off");
    filter->setCurrentValue(QStringLiteral("none"));
    auto* manage =
        shortcuts.findChild<adqt::widgets::AdButton*>(QStringLiteral("specificAppsManage"));
    require(manage && manage->isEnabled() && manage->text() == QStringLiteral("Manage apps (1)") &&
                session.selectValue(settings::SettingsSelectBinding::FullscreenWindowFilter) ==
                    QStringLiteral("none") &&
                manage->mapTo(&shortcuts, QPoint()).y() > filter->mapTo(&shortcuts, QPoint()).y(),
            "None disables only the fullscreen rule and leaves saved apps editable");
    using MultiSelectBinding = settings::SettingsMultiSelectBinding;
    auto* scope = shortcuts.findChild<adqt::widgets::AdSelect*>(
        QStringLiteral("settings-control-global-hotkeys-disable-scope"));
    const QVariantList defaultScope{QStringLiteral("global_shortcuts")};
    const QVariantList bothScopes{QStringLiteral("global_shortcuts"),
                                  QStringLiteral("global_mouse")};
    require(scope && scope->isEnabled() && scope->currentValues() == defaultScope &&
                scope->mapTo(&shortcuts, QPoint()).y() > manage->mapTo(&shortcuts, QPoint()).y(),
            "the shared scope appears below both rules with shortcuts selected");
    scope->setCurrentValues(bothScopes);
    require(session.multiSelectValue(MultiSelectBinding::WindowDisableScope) == bothScopes,
            "choosing both scopes in the control saves both selections");
    scope->setCurrentValues({});
    require(session.multiSelectValue(MultiSelectBinding::WindowDisableScope).isEmpty() &&
                session.applyMultiSelectValue(MultiSelectBinding::WindowDisableScope, bothScopes),
            "the user can clear the scope and then select both options again");
    const auto& configuration = snow_shot::storage::ApplicationStorage::instance().configuration();
    const auto screenshotShortcut =
        configuration.value(QStringLiteral("global_shortcuts/screenshot"));
    require(session.applySwitchValue(settings::SettingsSwitchBinding::FocusedWindowRulesEnabled,
                                     true) &&
                session.applySelectValue(settings::SettingsSelectBinding::FullscreenWindowFilter,
                                         QStringLiteral("all_windows")) &&
                session.reset(settings::SettingsSectionReset::GlobalShortcuts) &&
                configuration.value(QStringLiteral("global_shortcuts/fullscreen_window_filter")) ==
                    QJsonValue(QStringLiteral("game_windows")) &&
                configuration.value(
                    QStringLiteral("global_shortcuts/disable_on_focused_fullscreen_window")) ==
                    snow_shot::storage::ConfigurationSchema::defaultValue(
                        QStringLiteral("global_shortcuts/disable_on_focused_fullscreen_window")) &&
                configuration.value(QStringLiteral("global_shortcuts/screenshot")) ==
                    screenshotShortcut,
            "full-screen reset preserves global shortcut bindings");
    drainEvents();
    require(filter->currentValue() == QStringLiteral("game_windows") && filter->isEnabled(),
            "reset refreshes the selected game filter while leaving it editable");
    require(scope->currentValues() == defaultScope &&
                manage->text() == QStringLiteral("Manage apps (0)") &&
                configuration.value(QStringLiteral("global_shortcuts/specific_apps")) ==
                    QJsonValue(QJsonArray{}),
            "reset restores the shortcut scope and clears the app list");
    auto& filterLanguage = snow_shot::presentation::LanguageManager::instance();
    for (const QString& locale : {QStringLiteral("en_US"), QStringLiteral("zh_CN"),
                                  QStringLiteral("zh_TW"), QStringLiteral("ru")}) {
        require(filterLanguage.setLanguage(locale), "switch fullscreen filter settings language");
        drainEvents();
        const auto options = filter->options();
        const auto scopeOptions = scope->options();
        const QString title =
            QCoreApplication::translate("SettingsCatalog", "Fullscreen window filter type");
        bool hasTitle = false;
        for (const auto* label : shortcuts.findChildren<QLabel*>())
            hasTitle = hasTitle || label->text() == title;
        require(
            hasTitle && options.size() == 3 &&
                options.at(0).label ==
                    QCoreApplication::translate("SettingsCatalog", "All windows") &&
                options.at(1).label ==
                    QCoreApplication::translate("SettingsCatalog", "Game windows") &&
                options.at(2).label == QCoreApplication::translate("SettingsCatalog", "None") &&
                filter->currentValue() == QStringLiteral("game_windows"),
            "language changes retranslate filter titles and options without changing its value");
        const QString scopeTitle = QCoreApplication::translate("SettingsCatalog", "Disable scope");
        bool hasScopeTitle = false;
        for (const auto* label : shortcuts.findChildren<QLabel*>())
            hasScopeTitle = hasScopeTitle || label->text() == scopeTitle;
        require(hasScopeTitle && scopeOptions.size() == 2 &&
                    scopeOptions.at(0).label ==
                        QCoreApplication::translate("SettingsCatalog", "Global shortcuts") &&
                    scopeOptions.at(1).label ==
                        QCoreApplication::translate("SettingsCatalog", "Global mouse") &&
                    scope->currentValues() == defaultScope,
                "language changes retranslate the scope without changing its selection");
    }
    require(filterLanguage.setLanguage(QStringLiteral("en_US")),
            "restore English fullscreen filter settings");
    drainEvents();
}

void silentExecutionSettings(const settings::SettingsRegistry& registry,
                             settings::SettingsRuntimeSession& session) {
    const snow_shot::storage::SilentExecutionSettings preferences;
    SettingsPageWidget page(registry, QStringLiteral("global-hotkeys"), session);
    page.resize(880, 760);
    page.show();
    page.reveal({page.pageId(), QStringLiteral("silent-execution"),
                 QStringLiteral("silent-execution.applies-to")});
    drainEvents();
    auto* scenarios = page.findChild<adqt::widgets::AdSelect*>(
        QStringLiteral("settings-control-silent-execution-applies-to"));
    auto* minimalMode = page.findChild<adqt::widgets::AdSwitch*>(
        QStringLiteral("settings-control-silent-execution-minimal-mode"));
    auto* exclusions = page.findChild<adqt::widgets::AdSelect*>(
        QStringLiteral("settings-control-silent-execution-excluded-actions"));
    require(scenarios && minimalMode && exclusions && scenarios->options().size() == 2 &&
                exclusions->options().size() == 4 && !scenarios->popupMatchSelectWidth() &&
                scenarios->popupWidth() == 0 &&
                scenarios->placeholder() == QStringLiteral("Select scenarios") &&
                scenarios->currentValues().isEmpty() && exclusions->currentValues().isEmpty() &&
                minimalMode->isChecked() && minimalMode->accessibleName() == u"Minimal mode",
            "silent execution starts with empty selectors and Minimal mode on");

    const QVariantList scenarioIds{QStringLiteral("global_shortcuts"),
                                   QStringLiteral("global_mouse")};
    const QVariantList actionIds{QStringLiteral("text_recognition_copy"),
                                 QStringLiteral("quick_save")};
    scenarios->setCurrentValues(scenarioIds);
    minimalMode->click();
    drainEvents();
    require(scenarios->isEnabled() && exclusions->isEnabled(),
            "both selectors stay editable with Minimal mode off");
    exclusions->setCurrentValues(actionIds);
    drainEvents();
    require(preferences.scenarios() == QVariant(scenarioIds).toStringList() &&
                preferences.excludedActions() == QVariant(actionIds).toStringList() &&
                !preferences.minimalMode(),
            "each control stores its own selection");
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    require(storage.flushNow().success, "flush silent execution preferences");
    const snow_shot::storage::ConfigurationStore reloaded(
        QDir(storage.configurationDirectory()).filePath(QStringLiteral("config.json")), true,
        false);
    require(reloaded.value(QStringLiteral("silent_execution/applies_to")).toArray() ==
                    QJsonArray::fromVariantList(scenarios->currentValues()) &&
                reloaded.value(QStringLiteral("silent_execution/excluded_actions")).toArray() ==
                    QJsonArray::fromVariantList(exclusions->currentValues()) &&
                reloaded.value(QStringLiteral("silent_execution/minimal_mode")) ==
                    QJsonValue(false),
            "all preferences survive reloading the configuration");

    auto& language = snow_shot::presentation::LanguageManager::instance();
    for (const auto& locale : {QStringLiteral("zh_CN"), QStringLiteral("zh_TW"),
                               QStringLiteral("ru"), QStringLiteral("en_US")}) {
        require(language.setLanguage(locale), "change language on the open settings page");
        drainEvents();
        for (const auto& id : {QStringLiteral("silent-execution.applies-to"),
                               QStringLiteral("silent-execution.minimal-mode"),
                               QStringLiteral("silent-execution.excluded-actions")}) {
            const auto* field = registry.field(id);
            require(field && field->definition && field->definition->description.isValid(),
                    "each silent execution setting has a description");
            const auto& text = field->definition->description;
            const auto description = text.translated();
            require(!description.isEmpty() &&
                        (locale == u"en_US" || description != QString::fromUtf8(text.source)),
                    "each silent execution description is localized");
            auto* row = page.findChild<QWidget*>(
                settings::generatedObjectName(QStringLiteral("settings-item"), id));
            require(row && std::ranges::any_of(row->findChildren<QLabel*>(),
                                               [&](const auto* label) {
                                                   return label->text() == description &&
                                                          !label->isHidden();
                                               }),
                    "the open page updates each silent execution description");
        }
        require(
            scenarios->placeholder() ==
                    QCoreApplication::translate("SettingsCatalog", "Select scenarios") &&
                scenarios->options().first().label ==
                    QCoreApplication::translate("SettingsCatalog", "Global shortcuts") &&
                scenarios->options().last().label ==
                    QCoreApplication::translate("SettingsCatalog", "Global mouse") &&
                exclusions->options().at(2).label ==
                    QCoreApplication::translate("SettingsCatalog", "Copy after text recognition") &&
                minimalMode->accessibleName() ==
                    QCoreApplication::translate("SettingsCatalog", "Minimal mode") &&
                !minimalMode->isChecked() && scenarios->currentValues() == scenarioIds &&
                exclusions->currentValues() == actionIds,
            "controls retranslate in place and preserve selected IDs");
    }
    minimalMode->click();
    drainEvents();
    require(preferences.minimalMode() && scenarios->currentValues() == scenarioIds &&
                exclusions->currentValues() == actionIds,
            "turning Minimal mode back on preserves input sources and excluded actions");
    require(session.reset(settings::SettingsSectionReset::SilentExecution),
            "reset the silent execution section");
    drainEvents();
    require(minimalMode->isChecked() && scenarios->currentValues().isEmpty() &&
                exclusions->currentValues().isEmpty() && preferences.minimalMode() &&
                preferences.scenarios().isEmpty() && preferences.excludedActions().isEmpty(),
            "section reset enables Minimal mode and clears the scenarios and exclusions");
}

void pinnedExportProcessingSettings(const settings::SettingsRegistry& registry,
                                    settings::SettingsRuntimeSession& session) {
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    const snow_shot::storage::PinToScreenSettings preferences;
    const auto key = QStringLiteral("pin_to_screen/ignore_image_processing_on_export");
    const auto id = QStringLiteral("pin-to-screen.ignore-image-processing-on-export");
    const auto* field = registry.fieldForMultiSelect(
        settings::SettingsMultiSelectBinding::PinIgnoredExportImageProcessing);
    require(field && field->configurationKey == key && field->defaultValue == QJsonArray{} &&
                field->definition->title.translated() ==
                    QStringLiteral("Ignore image processing on export"),
            "pinned export processing is registered with the requested label and empty default");

    SettingsPageWidget page(registry, QStringLiteral("pinned-windows"), session);
    page.resize(880, 760);
    page.show();
    page.reveal({page.pageId(), QStringLiteral("pin-to-screen-settings"), id});
    drainEvents();
    auto* select = page.findChild<adqt::widgets::AdSelect*>(
        settings::generatedObjectName(QStringLiteral("settings-control"), id));
    const auto* autoResize = page.findChild<adqt::widgets::AdSwitch*>(
        QStringLiteral("settings-control-pin-to-screen-auto-resize-window"));
    require(select && select->isVisible() && autoResize &&
                select->placeholder() == QStringLiteral("Image processing options") &&
                select->currentValues().isEmpty() &&
                select->mapTo(&page, QPoint()).y() > autoResize->mapTo(&page, QPoint()).y(),
            "the empty multi-select appears below Auto resize window with its placeholder");
    const QStringList labels{QStringLiteral("Opacity"), QStringLiteral("Scale"),
                             QStringLiteral("Transform")};
    const QStringList keys{QStringLiteral("opacity"), QStringLiteral("scale"),
                           QStringLiteral("transform")};
    const auto choices = select->options();
    require(choices.size() == labels.size(), "the dropdown has three choices");
    for (qsizetype i = 0; i < labels.size(); ++i) {
        require(choices.at(i).label == labels.at(i) && choices.at(i).value == keys.at(i),
                "each processing choice has the expected label and stable value");
    }
    select->setCurrentValues({keys.at(0), keys.at(2)});
    require(preferences.ignoredExportImageProcessing() == QStringList{keys.at(0), keys.at(2)} &&
                storage.flushNow().success,
            "choosing multiple options persists exactly those selections");
    const snow_shot::storage::ConfigurationStore reloaded(
        QDir(storage.configurationDirectory()).filePath(QStringLiteral("config.json")), true,
        false);
    require(reloaded.value(key).toArray() == QJsonArray{keys.at(0), keys.at(2)},
            "the selected options survive a settings reload");
    require(session.reset(settings::SettingsSectionReset::PinToScreenBehavior) &&
                select->currentValues().isEmpty() &&
                preferences.ignoredExportImageProcessing().isEmpty(),
            "Interaction reset clears every export processing selection");
}

void unchangedPresentation(const settings::SettingsRegistry& registry,
                           settings::SettingsRuntimeSession& session) {
    CountingStyle style;
    SettingsPageWidget page(registry, QStringLiteral("general-appearance"), session);
    page.resize(880, 760);
    page.show();
    drainEvents();
    auto* select = page.findChild<adqt::widgets::AdSelect*>(
        QStringLiteral("settings-control-interface-theme"));
    require(select != nullptr, "theme selector exists");
    select->setStyle(&style);
    drainEvents();
    style.polishes = 0;
    auto* model = select->model();
    page.retranslateUi();
    drainEvents();
    require(style.polishes == 0, "unchanged field state must not repolish its control");
    require(select->model() == model, "identical options must retain the selector model");
}

void focusChangesRefreshOnlyShortcutStatus(const settings::SettingsRegistry& registry) {
    using namespace snow_shot::presentation;
    using snow_shot::platform::WindowMatch;
    const snow_shot::storage::GlobalShortcutSettings prefs;
    require(prefs.setFocusedWindowRulesEnabled(true), "enable status-only suppression fixture");
    snow_shot::platform::FocusedWindowMonitor monitor(nullptr);
    bool matched = false;
    FocusedInputController focus(monitor, [&](const auto&) {
        return matched ? WindowMatch::Matched : WindowMatch::Unmatched;
    });
    GlobalShortcutManager shortcuts(
        std::make_unique<snow_shot::test::SettingsTestShortcutBackend>(), &focus);
    focus.initialize();
    shortcuts.initialize();
    // The asynchronous login item query can otherwise finish during a transition
    // and independently request a full session refresh.
    snow_shot::platform::macos::LoginItemService loginItems(
        {[] { return snow_shot::platform::macos::LoginItemSnapshot{}; }, {}, {}});
    settings::BuiltInSettingsBackend backend(shortcuts, nullptr, nullptr, nullptr, &loginItems);
    settings::SettingsRuntimeSession session(registry, backend);
    drainEvents();
    int fullRefreshes = 0;
    int updates = 0;
    QObject::connect(&session, &settings::SettingsRuntimeSession::refreshed,
                     [&] { ++fullRefreshes; });
    QObject::connect(&session, &settings::SettingsRuntimeSession::shortcutStateChanged,
                     [&] { ++updates; });
    for (const bool next : {true, false}) {
        const int before = updates;
        matched = next;
        focus.refresh();
        drainEvents();
        require(focus.shortcutsSuppressed() == next && updates > before && fullRefreshes == 0,
                "registration transitions update shortcut fields without refreshing all settings");
    }
    require(prefs.setFocusedWindowRulesEnabled(false), "reset status-only suppression fixture");
    drainEvents();
    require(fullRefreshes == 1, "a real settings change still refreshes the session");
}

void pinWindowShortcutSettings(const settings::SettingsRegistry& registry) {
    using namespace snow_shot::presentation;
    constexpr auto action = GlobalShortcutAction::ScreenshotPinWindowToScreen;
    GlobalShortcutManager shortcuts(
        std::make_unique<snow_shot::test::SettingsTestShortcutBackend>());
    settings::BuiltInSettingsBackend backend(shortcuts);
    settings::SettingsRuntimeSession session(registry, backend);
    SettingsPageWidget page(registry, QStringLiteral("global-hotkeys"), session);
    page.resize(880, 760);
    page.show();
    page.reveal({QStringLiteral("global-hotkeys"), QStringLiteral("screenshot"),
                 QStringLiteral("quick.screenshot-pin-window-to-screen")});
    drainEvents();
    auto* row = page.findChild<ShortcutKeyRow*>(
        QStringLiteral("settings-item-quick-screenshot-pin-window-to-screen"));
    require(row != nullptr, "Global shortcuts must show the Pin window to screen row");
    auto* button = row->findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutKeyButton"));
    require(button && button->text() == QStringLiteral("Not set"),
            "the window pin shortcut must show Not set with a fresh configuration");

    const snow_shot::shortcuts::ShortcutBindingList bindings{QStringLiteral("Ctrl+Alt+F12")};
    const snow_shot::storage::GlobalShortcutSettings stored;
    require(session.applyShortcuts(action, bindings) &&
                stored.bindings(GlobalShortcutAction::ScreenshotPinWindowToScreen) == bindings &&
                button->text() != QStringLiteral("Not set"),
            "the global window pin shortcut can be assigned, displayed, and persisted");
    require(session.reset(settings::SettingsSectionReset::ScreenshotShortcuts) &&
                stored.bindings(GlobalShortcutAction::ScreenshotPinWindowToScreen).isEmpty() &&
                button->text() == QStringLiteral("Not set"),
            "resetting Screenshot shortcuts restores the unset window pin shortcut");
}

void selectedImagesSettings(const settings::SettingsRegistry& registry) {
    using namespace snow_shot::presentation;
    constexpr auto action = GlobalShortcutAction::StitchSelectedImages;
    GlobalShortcutManager shortcuts(
        std::make_unique<snow_shot::test::SettingsTestShortcutBackend>());
    settings::BuiltInSettingsBackend backend(shortcuts);
    settings::SettingsRuntimeSession session(registry, backend);
    SettingsPageWidget page(registry, QStringLiteral("global-hotkeys"), session);
    page.resize(880, 760);
    page.show();
    page.reveal({QStringLiteral("global-hotkeys"), QStringLiteral("other"),
                 QStringLiteral("quick.stitch-selected-images")});
    drainEvents();
    auto* stitch = page.findChild<ShortcutKeyRow*>(
        QStringLiteral("settings-item-quick-stitch-selected-images"));
    auto* canvas =
        page.findChild<ShortcutKeyRow*>(QStringLiteral("settings-item-quick-global-canvas"));
    auto* split = page.findChild<ShortcutKeyRow*>(
        QStringLiteral("settings-item-quick-split-selected-images"));
    auto* edit =
        page.findChild<ShortcutKeyRow*>(QStringLiteral("settings-item-quick-edit-selected-images"));
    auto* compress = page.findChild<ShortcutKeyRow*>(
        QStringLiteral("settings-item-quick-compress-selected-images"));
    auto* mouseToggle =
        page.findChild<ShortcutKeyRow*>(QStringLiteral("settings-item-quick-toggle-global-mouse"));
    require(
        stitch && canvas && split && edit && compress &&
            compress->mapTo(&page, QPoint()).y() > edit->mapTo(&page, QPoint()).y() &&
            session.shortcutState(GlobalShortcutAction::CompressSelectedImages)
                .shortcuts.isEmpty() &&
            edit->mapTo(&page, QPoint()).y() > split->mapTo(&page, QPoint()).y() &&
            session.shortcutState(GlobalShortcutAction::EditSelectedImages).shortcuts.isEmpty() &&
            stitch->mapTo(&page, QPoint()).y() > canvas->mapTo(&page, QPoint()).y() &&
            split->mapTo(&page, QPoint()).y() > stitch->mapTo(&page, QPoint()).y() &&
            session.shortcutState(action).shortcuts.isEmpty() &&
            session.shortcutState(GlobalShortcutAction::SplitSelectedImages).shortcuts.isEmpty(),
        "unassigned stitching and splitting actions materialize in order below the canvas");
    int commands = 0;
    auto expectedAction = action;
    QObject::connect(&page, &SettingsPageWidget::commandRequested, &page,
                     [&](const settings::SettingsCommand& command) {
                         require(command.kind ==
                                         settings::SettingsCommandKind::ExecuteQuickAction &&
                                     command.shortcutAction == expectedAction,
                                 "the selected-image row dispatches its own action");
                         ++commands;
                     });
    require(QMetaObject::invokeMethod(stitch, "clicked", Qt::DirectConnection) && commands == 1,
            "the stitching row runs without an assigned key");
    expectedAction = GlobalShortcutAction::SplitSelectedImages;
    require(QMetaObject::invokeMethod(split, "clicked", Qt::DirectConnection) && commands == 2,
            "the splitting row runs without an assigned key");
    expectedAction = GlobalShortcutAction::EditSelectedImages;
    require(QMetaObject::invokeMethod(edit, "clicked", Qt::DirectConnection) && commands == 3,
            "the editing row runs without an assigned key");
    expectedAction = GlobalShortcutAction::CompressSelectedImages;
    require(QMetaObject::invokeMethod(compress, "clicked", Qt::DirectConnection) && commands == 4,
            "the compression row runs without an assigned key");
    expectedAction = GlobalShortcutAction::ToggleGlobalMouse;
    require(mouseToggle &&
                QMetaObject::invokeMethod(mouseToggle, "clicked", Qt::DirectConnection) &&
                commands == 5,
            "the mouse toggle row dispatches its action without an assigned key");
    const snow_shot::shortcuts::ShortcutBindingList bindings{QStringLiteral("Ctrl+Alt+F8"),
                                                             QStringLiteral("Ctrl+Alt+F9")};
    const snow_shot::storage::GlobalShortcutSettings stored;
    const auto screenshot = stored.bindings(GlobalShortcutAction::Screenshot);
    const snow_shot::shortcuts::ShortcutBindingList splitBindings{QStringLiteral("Ctrl+Alt+F10"),
                                                                  QStringLiteral("Ctrl+Alt+F11")};
    const snow_shot::shortcuts::ShortcutBindingList editBindings{QStringLiteral("Ctrl+Alt+F12")};
    const snow_shot::shortcuts::ShortcutBindingList mouseBindings{QStringLiteral("Ctrl+Alt+F7")};
    require(session.applyShortcuts(action, bindings) &&
                stored.bindings(GlobalShortcutAction::StitchSelectedImages) == bindings &&
                session.applyShortcuts(GlobalShortcutAction::SplitSelectedImages, splitBindings) &&
                stored.bindings(GlobalShortcutAction::SplitSelectedImages) == splitBindings &&
                session.applyShortcuts(GlobalShortcutAction::EditSelectedImages, editBindings) &&
                stored.bindings(GlobalShortcutAction::EditSelectedImages) == editBindings &&
                session.applyShortcuts(GlobalShortcutAction::CompressSelectedImages,
                                       {QStringLiteral("Ctrl+Alt+F6")}) &&
                !stored.bindings(GlobalShortcutAction::CompressSelectedImages).isEmpty() &&
                session.applyShortcuts(GlobalShortcutAction::ToggleGlobalMouse, mouseBindings) &&
                stored.bindings(GlobalShortcutAction::ToggleGlobalMouse) == mouseBindings &&
                session.reset(settings::SettingsSectionReset::OtherShortcuts) &&
                stored.bindings(GlobalShortcutAction::EditSelectedImages).isEmpty() &&
                stored.bindings(GlobalShortcutAction::CompressSelectedImages).isEmpty() &&
                stored.bindings(GlobalShortcutAction::StitchSelectedImages).isEmpty() &&
                stored.bindings(GlobalShortcutAction::SplitSelectedImages).isEmpty() &&
                stored.bindings(GlobalShortcutAction::ToggleGlobalMouse).isEmpty() &&
                stored.bindings(GlobalShortcutAction::Screenshot) == screenshot,
            "Other reset clears its own keys and preserves screenshot keys");
    auto& languages = LanguageManager::instance();
    for (const auto* locale : {"zh_CN", "zh_TW"}) {
        require(languages.setLanguage(QString::fromLatin1(locale)),
                "switch stitching row language");
        page.retranslateUi();
        drainEvents();
        require(
            stitch->accessibleName() ==
                    QCoreApplication::translate("SettingsCatalog", "Stitch selected images") &&
                stitch->accessibleName() != QStringLiteral("Stitch selected images") &&
                split->accessibleName() ==
                    QCoreApplication::translate("SettingsCatalog", "Split selected images") &&
                split->accessibleName() != QStringLiteral("Split selected images") &&
                compress->accessibleName() ==
                    QCoreApplication::translate("SettingsCatalog", "Compress selected images") &&
                compress->accessibleName() != QStringLiteral("Compress selected images") &&
                edit->accessibleName() ==
                    QCoreApplication::translate("SettingsCatalog", "Edit selected images") &&
                edit->accessibleName() != QStringLiteral("Edit selected images"),
            "both selected-image actions retranslate in both Chinese catalogs");
    }
    require(languages.setLanguage(QStringLiteral("en_US")), "restore settings test language");
}

void skinControlsCommitAndRetranslate(const settings::SettingsRegistry& registry,
                                      settings::SettingsRuntimeSession& session) {
    SettingsPageWidget page(registry, QStringLiteral("general-appearance"), session);
    page.resize(880, 520);
    page.show();
    page.reveal({page.pageId(), QStringLiteral("skin"), QStringLiteral("interface.skin.path")});
    drainEvents();
    auto* path =
        page.findChild<FilePathInput*>(QStringLiteral("settings-control-interface-skin-path"));
    auto* mode = page.findChild<adqt::widgets::AdSelect*>(
        QStringLiteral("settings-control-interface-skin-display-mode"));
    require(path != nullptr && mode != nullptr && path->isEnabled() && mode->isEnabled() &&
                path->allowClear() && path->browseButtonText() == QStringLiteral("Browse"),
            "revealing Skin must create an editable path with browse/clear and a display mode");
    path->setText(QStringLiteral("  /skins/settings-preview.webp  "));
    require(QMetaObject::invokeMethod(path, "editingFinished", Qt::DirectConnection),
            "commit the skin path through the settings widget");
    mode->setCurrentValue(QStringLiteral("contain"));
    drainEvents();
    require(session.filePathValue(settings::SettingsFilePathBinding::SkinPath) ==
                    QStringLiteral("/skins/settings-preview.webp") &&
                path->text() == QStringLiteral("/skins/settings-preview.webp") &&
                session.selectValue(settings::SettingsSelectBinding::SkinDisplayMode).toString() ==
                    QStringLiteral("contain"),
            "path editing must normalize the skin path and commit with mode selection");
    for (const auto& id : {QStringLiteral("toolbar-path"), QStringLiteral("tray-menu-path")}) {
        auto* surfacePath =
            page.findChild<FilePathInput*>(QStringLiteral("settings-control-interface-skin-") + id);
        const auto binding = id == QStringLiteral("toolbar-path")
                                 ? settings::SettingsFilePathBinding::ToolbarSkinPath
                                 : settings::SettingsFilePathBinding::TrayMenuSkinPath;
        const QString value = QStringLiteral("/skins/") + id + QStringLiteral(".png");
        require(surfacePath != nullptr && surfacePath->isEnabled() && surfacePath->allowClear(),
                "Skin must expose independent editable toolbar and tray image paths");
        surfacePath->setText(QStringLiteral("  ") + value + QStringLiteral("  "));
        require(QMetaObject::invokeMethod(surfacePath, "editingFinished", Qt::DirectConnection),
                "commit each surface image path through its settings widget");
        drainEvents();
        require(
            session.filePathValue(binding) == value && surfacePath->text() == value &&
                session.filePathValue(settings::SettingsFilePathBinding::SkinPath) ==
                    QStringLiteral("/skins/settings-preview.webp"),
            "toolbar and tray path editing must trim whitespace without replacing the main skin");
    }
    for (const auto& id : {QStringLiteral("position"), QStringLiteral("toolbar-position"),
                           QStringLiteral("tray-menu-position")}) {
        auto* position = page.findChild<adqt::widgets::AdSelect*>(
            QStringLiteral("settings-control-interface-skin-") + id);
        const auto binding = id == QStringLiteral("position")
                                 ? settings::SettingsSelectBinding::SkinPosition
                             : id == QStringLiteral("toolbar-position")
                                 ? settings::SettingsSelectBinding::ToolbarSkinPosition
                                 : settings::SettingsSelectBinding::TrayMenuSkinPosition;
        require(position != nullptr && position->isEnabled() && position->model()->rowCount() == 9,
                "each skin position selector must display nine editable alignment choices");
        position->setCurrentValue(QStringLiteral("bottom_right"));
        drainEvents();
        require(session.selectValue(binding).toString() == QStringLiteral("bottom_right"),
                "each surface position must commit through its own settings selector");
    }
    for (const auto& id : {QStringLiteral("opacity"), QStringLiteral("blur-level"),
                           QStringLiteral("mask-opacity")}) {
        auto* slider = page.findChild<adqt::widgets::AdSlider*>(
            QStringLiteral("settings-control-interface-skin-") + id);
        require(slider != nullptr && slider->isEnabled(),
                "Skin must expose three editable sliders");
        slider->setValue(37);
        require(QMetaObject::invokeMethod(slider, "editingFinished", Qt::DirectConnection),
                "complete the skin slider adjustment");
    }
    drainEvents();
    require(session.sliderValue(settings::SettingsSliderBinding::SkinOpacity) == 37 &&
                session.sliderValue(settings::SettingsSliderBinding::SkinBlurLevel) == 37 &&
                session.sliderValue(settings::SettingsSliderBinding::SkinMaskOpacity) == 37,
            "skin slider values must commit through the runtime session");
    TestTranslator translator;
    QCoreApplication::installTranslator(&translator);
    drainEvents();
    require(
        path->lineEdit()->accessibleName() ==
                QStringLiteral("Translated: Main interface skin path") &&
            mode->accessibleName() == QStringLiteral("Translated: Skin display mode") &&
            path->browseButtonText() == QStringLiteral("Translated: Browse") &&
            path->lineEdit()->accessibleDescription().startsWith(QStringLiteral("Translated: ")),
        "skin controls and descriptions must retranslate after LanguageChange");
    QCoreApplication::removeTranslator(&translator);
    drainEvents();
    require(path->lineEdit()->accessibleName() == QStringLiteral("Main interface skin path") &&
                session.reset(settings::SettingsSectionReset::Skin),
            "skin controls must restore English and the independent Skin defaults");
}

void globalShortcutInfoNavigates(const settings::SettingsRegistry& registry) {
    using namespace snow_shot::presentation;
    using adqt::widgets::AdAlert;
    GlobalShortcutManager shortcuts(
        std::make_unique<snow_shot::test::SettingsTestShortcutBackend>());
    settings::BuiltInSettingsBackend backend(shortcuts);
    settings::SettingsRuntimeSession session(registry, backend);
    SettingsPageWidget page(registry, QStringLiteral("global-hotkeys"), session);
    page.resize(880, 760);
    page.show();
    page.reveal({page.pageId(), QStringLiteral("screenshot"),
                 QStringLiteral("quick.screenshot-pin-window-to-screen")});
    drainEvents();
    auto* row = page.findChild<ShortcutKeyRow*>(
        QStringLiteral("settings-item-quick-screenshot-pin-window-to-screen"));
    auto* button =
        row ? row->findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutKeyButton"))
            : nullptr;
    require(button, "the global shortcut action must have a configuration button");
    button->click();
    drainEvents();
    auto* modal = row->findChild<adqt::widgets::AdModal*>();
    require(modal && modal->isOpen(), "the shortcut configuration dialog must open");
    auto* content =
        modal->contentWidget()->findChild<QWidget*>(QStringLiteral("shortcutConfigContent"));
    auto* alert =
        modal->contentWidget()->findChild<AdAlert*>(QStringLiteral("globalShortcutInfoAlert"));
    require(content && alert && alert->isVisible() &&
                content->layout()->itemAt(0)->widget() == alert &&
                alert->severity() == AdAlert::Severity::Info && alert->closable(),
            "global shortcut configuration must start with a dismissible info alert");
    require(!content->findChild<QWidget*>(QStringLiteral("shortcutDefaultAppLink")),
            "other global shortcut editors must not offer Windows capture setup");
    auto* message = qobject_cast<QLabel*>(alert->textWidget());
    const QString english =
        QStringLiteral("Global shortcuts work in any app. To use shortcuts only in Snow Shot, "
                       "configure Application shortcuts.");
    require(message && message->accessibleName() == english && message->wordWrap() &&
                message->textInteractionFlags().testFlag(Qt::LinksAccessibleByMouse) &&
                message->textInteractionFlags().testFlag(Qt::LinksAccessibleByKeyboard) &&
                !message->openExternalLinks(),
            "the complete message must include an accessible internal link");
    auto& language = LanguageManager::instance();
    for (const auto& locale : {QStringLiteral("zh_CN"), QStringLiteral("zh_TW"),
                               QStringLiteral("ru"), QStringLiteral("en_US")}) {
        require(language.setLanguage(locale), "change language with the shortcut editor open");
        drainEvents();
        const QString title =
            registry.catalog().page(QStringLiteral("shortcuts-mouse"))->title.translated();
        if (locale == QStringLiteral("zh_CN")) {
            require(
                message->accessibleName() ==
                    QStringLiteral(
                        "全局快捷键可在任意应用中使用。仅在 Snow Shot 内使用请设置「应用快捷键」"),
                "the short Chinese message must identify the linked settings page");
        }
        require(message->text().contains(title) && message->accessibleName().contains(title) &&
                    message->accessibleName().startsWith(QStringLiteral("Global shortcuts")) ==
                        (locale == QStringLiteral("en_US")) &&
                    message->height() >= message->heightForWidth(message->width()),
                "the alert must translate and fit the entire message and link");
    }

    PhysicalKeyEvent key(QEvent::KeyPress, Qt::Key_F12, Qt::ControlModifier | Qt::AltModifier);
    QCoreApplication::sendEvent(content, &key);
    drainEvents();
    require(modal->acceptButton()->isEnabled() && QWidget::keyboardGrabber() == content,
            "record a valid unsaved global shortcut while the editor owns the keyboard");
    int navigations = 0;
    QObject::connect(
        &page, &SettingsPageWidget::commandRequested, &page,
        [&](const settings::SettingsCommand& command) {
            require(!modal->isOpen() && QWidget::keyboardGrabber() != content &&
                        command.kind == settings::SettingsCommandKind::Navigate &&
                        command.location ==
                            settings::SettingsLocation{QStringLiteral("shortcuts-mouse"), {}, {}},
                    "release the recorder before navigating to Application shortcuts");
            ++navigations;
        });
    // Locate the wrapped link by hit testing so the click is independent of the platform font.
    QPoint linkPoint;
    for (int y = 4; y < message->height() && linkPoint.isNull(); y += 8) {
        for (int x = 4; x < message->width(); x += 8) {
            const QPoint point(x, y);
            QMouseEvent move(QEvent::MouseMove, point, message->mapToGlobal(point), Qt::NoButton,
                             Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(message, &move);
            if (message->cursor().shape() == Qt::PointingHandCursor) {
                linkPoint = point;
                break;
            }
        }
    }
    require(!linkPoint.isNull(), "the wrapped text must contain a clickable link");
    QTest::mouseClick(message, Qt::LeftButton, Qt::NoModifier, linkPoint);
    drainEvents();
    require(navigations == 1 && snow_shot::storage::GlobalShortcutSettings()
                                    .bindings(GlobalShortcutAction::ScreenshotPinWindowToScreen)
                                    .isEmpty(),
            "following the link must discard the draft without a confirmation prompt");
    button->click();
    drainEvents();
    modal = row->findChild<adqt::widgets::AdModal*>();
    require(modal && modal->contentWidget()->findChild<AdAlert*>(
                         QStringLiteral("globalShortcutInfoAlert")),
            "following the link must leave the alert available on the next visit");
    modal->reject();
    drainEvents();
}

#ifdef Q_OS_WIN
void screenshotShortcutNavigates(const settings::SettingsRegistry& registry) {
    using namespace snow_shot::presentation;
    using adqt::widgets::AdButton;
    const snow_shot::storage::GlobalShortcutSettings prefs;
    require(prefs.dismissInfoAlert(), "hide the optional global shortcut tip");
    const auto original = prefs.bindings(GlobalShortcutAction::Screenshot);
    GlobalShortcutManager manager(std::make_unique<snow_shot::test::SettingsTestShortcutBackend>());
    settings::BuiltInSettingsBackend backend(manager);
    settings::SettingsRuntimeSession session(registry, backend);
    SettingsPageWidget page(registry, QStringLiteral("global-hotkeys"), session);
    page.resize(900, 760);
    page.show();
    page.reveal({page.pageId(), QStringLiteral("screenshot"), QStringLiteral("quick.screenshot")});
    drainEvents();
    auto* row = page.findChild<ShortcutKeyRow*>(QStringLiteral("settings-item-quick-screenshot"));
    auto* button =
        row ? row->findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutKeyButton"))
            : nullptr;
    require(button, "Screenshot has a global shortcut dialog");
    button->click();
    drainEvents();
    auto* modal = row->findChild<adqt::widgets::AdModal*>();
    require(modal && modal->isOpen(), "open Screenshot shortcuts");
    auto* content =
        modal->contentWidget()->findChild<QWidget*>(QStringLiteral("shortcutConfigContent"));
    auto* link =
        modal->contentWidget()->findChild<AdButton*>(QStringLiteral("shortcutDefaultAppLink"));
    const auto title = QStringLiteral("Use Win+Shift+S or Print Screen to take a screenshot");
    require(content && link && link->isVisible() && link->text() == title &&
                link->accessibleName() == title &&
                link->buttonStyle() == AdButton::ButtonStyle::Link &&
                link->accentRole() == AdButton::AccentRole::Primary &&
                !link->contentPaddingEnabled() && (link->focusPolicy() & Qt::TabFocus) &&
                content->layout()->itemAt(content->layout()->count() - 1)->widget() == link &&
                !content->findChild<QWidget*>(QStringLiteral("globalShortcutInfoAlert")),
            "default app link stays below the editor even without the optional tip");
    auto& language = LanguageManager::instance();
    for (const auto& locale : {QStringLiteral("zh_CN"), QStringLiteral("zh_TW"),
                               QStringLiteral("ru"), QStringLiteral("en_US")}) {
        require(language.setLanguage(locale), "switch screenshot dialog language");
        drainEvents();
        require(
            (link->text() == title) == (locale == u"en_US") &&
                link->text().contains(u"Win+Shift+S") && link->text().contains(u"Print Screen") &&
                link->accessibleName() == link->text() && link->width() >= link->sizeHint().width(),
            "the full translated link must remain visible and accessible");
    }
    auto* keyButton = content->findChild<AdButton*>(QStringLiteral("shortcutConfigKeyButton"));
    require(keyButton, "the screenshot shortcut is editable");
    if (QWidget::keyboardGrabber() != content)
        keyButton->click();
    PhysicalKeyEvent key(QEvent::KeyPress, Qt::Key_F12, Qt::ControlModifier | Qt::AltModifier);
    QCoreApplication::sendEvent(content, &key);
    drainEvents();
    require(keyButton->property("shortcutValidationState").toString() == u"valid" &&
                QWidget::keyboardGrabber() == content,
            "record a valid draft before opening the default app setting");
    bool navigated = false;
    QObject::connect(&page, &SettingsPageWidget::commandRequested, &page,
                     [&](const settings::SettingsCommand& command) {
                         navigated = !modal->isOpen() && QWidget::keyboardGrabber() != content &&
                                     command.kind == settings::SettingsCommandKind::Navigate &&
                                     command.location == settings::SettingsLocation{
                                                             QStringLiteral("general"),
                                                             QStringLiteral("system-general"),
                                                             QStringLiteral("system.default-app")};
                     });
    link->click();
    drainEvents();
    require(navigated && prefs.bindings(GlobalShortcutAction::Screenshot) == original,
            "navigation discards an unfinished binding before revealing Default app");
}
#endif

void sharedShortcutEditorStaysCompact(SettingsPageWidget& page) {
    using adqt::widgets::AdButton;
    page.reveal({page.pageId(), QStringLiteral("pin-to-screen-shortcuts"),
                 QStringLiteral("pin-to-screen-shortcut.hide_to_top")});
    drainEvents();
    auto* row = page.findChild<ShortcutKeyRow*>(
        QStringLiteral("settings-item-pin-to-screen-shortcut-hide-to-top"));
    auto* open = row ? row->findChild<AdButton*>(QStringLiteral("shortcutKeyButton")) : nullptr;
    require(open, "Hide at top must expose its shortcut editor");
    open->click();
    drainEvents();
    auto* modal = row->findChild<adqt::widgets::AdModal*>();
    require(modal && modal->isOpen() &&
                modal->windowTitle() == QStringLiteral("Hide at top shortcut"),
            "the shortcut editor title must use the action name without its form label colon");
    auto* content =
        modal->contentWidget()->findChild<QWidget*>(QStringLiteral("shortcutConfigContent"));
    auto* key = content ? content->findChild<AdButton*>(QStringLiteral("shortcutConfigKeyButton"))
                        : nullptr;
    require(key, "the shortcut shared by Hide at top and Highlight is editable");
    const int savedHeight = content->sizeHint().height();
    key->click();
    PhysicalKeyEvent single(QEvent::KeyPress, Qt::Key_F11, Qt::NoModifier);
    QApplication::sendEvent(content, &single);
    drainEvents();
    const int singleHeight = content->sizeHint().height();
    PhysicalKeyEvent shared(QEvent::KeyPress, Qt::Key_H, Qt::NoModifier);
    QApplication::sendEvent(content, &shared);
    drainEvents();
    require(savedHeight == singleHeight && content->sizeHint().height() == singleHeight &&
                modal->acceptButton()->isEnabled(),
            "saved and pending shared keys take no extra space and remain assignable");
    modal->reject();
    drainEvents();
}

void inputSettingsPanelsNavigate(const settings::SettingsRegistry& registry,
                                 settings::SettingsRuntimeSession& session) {
    const QString shortcuts = QStringLiteral("shortcuts-mouse");
    const QString mouse = QStringLiteral("mouse-operations");
    for (const QString& pageId : {shortcuts, mouse}) {
        SettingsPageWidget page(registry, pageId, session);
        page.resize(880, 760);
        page.show();
        drainEvents();
        auto* panel = page.findChild<QWidget*>(QStringLiteral("settings-related-") + pageId);
        require(panel && panel->isVisible(), "both input settings pages show related settings");
        if (pageId == shortcuts) {
            page.reveal({pageId, QStringLiteral("general-shortcuts"), {}});
            drainEvents();
            auto* copy = page.findChild<ShortcutKeyRow*>(
                QStringLiteral("settings-item-general-shortcut-copy-to-clipboard"));
            auto* button =
                copy
                    ? copy->findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutKeyButton"))
                    : nullptr;
            require(button && copy->isVisible() &&
                        !button->text().contains(QStringLiteral("Enter")) &&
                        !copy->accessibleDescription().isEmpty() &&
                        !copy->accessibleDescription().contains(QStringLiteral("Enter")),
                    "the Copy row describes its scope without advertising implicit Enter");
            for (const auto* row : page.findChildren<ShortcutKeyRow*>()) {
                require(row->toolTip().isEmpty(),
                        "application shortcut rows must not show explanatory tooltips");
            }
            sharedShortcutEditorStaysCompact(page);
        }

        settings::SettingsLocation destination;
        QObject::connect(&page, &SettingsPageWidget::commandRequested, &page,
                         [&](const settings::SettingsCommand& command) {
                             require(command.kind == settings::SettingsCommandKind::Navigate,
                                     "input settings links issue navigation commands");
                             destination = command.location;
                         });
        for (const QString& target :
             {pageId == shortcuts ? mouse : shortcuts, QStringLiteral("global-hotkeys"),
              QStringLiteral("global-mouse")}) {
            auto* link = panel->findChild<adqt::widgets::AdButton*>(
                QStringLiteral("settings-link-%1-%2").arg(pageId, target));
            require(link && link->isVisible() && !link->text().isEmpty(),
                    "the panel links to the other input page and both global input pages");
            link->click();
            require(destination == settings::SettingsLocation{target, {}, {}},
                    "each input settings link opens the intended page");
        }
    }
}

void relatedSettingsLayoutAndKeyboard(const settings::SettingsRegistry& registry,
                                      settings::SettingsRuntimeSession& session) {
    using snow_shot::presentation::styles::ThemeMode;
    auto& theme = snow_shot::presentation::styles::ThemeManager::instance();
    const auto originalMode = theme.themeMode();
    auto& language = snow_shot::presentation::LanguageManager::instance();
    SettingsPageWidget page(registry, QStringLiteral("screenshots"), session);
    page.resize(880, 760);
    page.show();
    drainEvents();
    auto* panel = page.findChild<QWidget*>(QStringLiteral("settings-related-screenshots"));
    auto* heading = page.findChild<QLabel*>(QStringLiteral("settingsRelatedHeading"));
    require(panel != nullptr && heading != nullptr, "related settings have a named panel");
    const auto* definition = registry.catalog().page(page.pageId());
    QList<adqt::widgets::AdButton*> links;
    for (const auto& link : definition->relatedLinks) {
        auto* button = panel->findChild<adqt::widgets::AdButton*>(
            settings::generatedObjectName(QStringLiteral("settings-link"),
                                          page.pageId() + QLatin1Char('-') + link.location.pageId +
                                              QLatin1Char('-') + link.location.sectionId));
        require(button != nullptr, "every related destination is present");
        links.push_back(button);
    }
    for (const auto mode : {ThemeMode::Light, ThemeMode::Dark}) {
        theme.setThemeMode(mode);
        for (const QString& locale :
             {QStringLiteral("en_US"), QStringLiteral("zh_CN"), QStringLiteral("zh_TW")}) {
            require(language.setLanguage(locale), "translate the related settings panel");
            for (const int width : {440, 880}) {
                page.resize(width, 760);
                page.reveal({page.pageId(), {}, {}});
                drainEvents();
                require(panel->accessibleName() == heading->text(),
                        "the panel's accessible name follows its translated heading");
                const QRect headingRect(heading->mapTo(panel, QPoint()), heading->size());
                const auto metric = theme.themeColorScheme().metricAlias;
                QRect previous;
                for (int index = 0; index < links.size(); ++index) {
                    const auto* button = links.at(index);
                    const QRect buttonRect(button->mapTo(panel, QPoint()), button->size());
                    require(panel->rect().contains(buttonRect) &&
                                buttonRect.top() > headingRect.bottom() &&
                                !previous.intersects(buttonRect),
                            "translated links wrap below the heading without clipping or overlap");
                    require(button->accessibleName() ==
                                definition->relatedLinks.at(index).title.translated(),
                            "each navigation button retains its translated accessible name");
                    QFont font = button->font();
                    font.setPixelSize(metric.fontSize);
                    const QFontMetrics metrics(font);
                    // Glyph bearings can add a pixel or two beyond the text advance.
                    require(qAbs(buttonRect.width() -
                                 metrics.horizontalAdvance(button->accessibleName())) <= 2 &&
                                buttonRect.height() == metrics.height(),
                            "related buttons size to their text without built-in padding");
                    if (previous.isNull() || previous.top() != buttonRect.top()) {
                        require(buttonRect.left() == headingRect.left(),
                                "each row of related buttons aligns with the heading");
                    } else {
                        require(buttonRect.left() - previous.right() - 1 ==
                                    metric.paddingContentHorizontal,
                                "related buttons have half their former text spacing");
                    }
                    previous = buttonRect;
                }
                if (width == 440 && locale == QStringLiteral("en_US")) {
                    require(links.last()->y() > links.first()->y(),
                            "related destinations wrap onto another row at narrow widths");
                }
                const QString snapshots = qEnvironmentVariable("SNOW_RELATED_SETTINGS_SNAPSHOTS");
                if (!snapshots.isEmpty()) {
                    require(QDir().mkpath(snapshots),
                            "create the related settings snapshot folder");
                    const QString name = QStringLiteral("related-%1-%2-%3.png")
                                             .arg(mode == ThemeMode::Dark ? u"dark" : u"light")
                                             .arg(locale)
                                             .arg(width);
                    require(page.grab().save(QDir(snapshots).filePath(name)),
                            "save the related settings preview");
                }
            }
        }
    }
    settings::SettingsLocation destination;
    QObject::connect(&page, &SettingsPageWidget::commandRequested, &page,
                     [&](const settings::SettingsCommand& command) {
                         require(command.kind == settings::SettingsCommandKind::Navigate,
                                 "related buttons issue navigation commands");
                         destination = command.location;
                     });
    links.first()->setFocus(Qt::TabFocusReason);
    for (int index = 0; index < links.size(); ++index) {
        auto* button = links.at(index);
        require(QApplication::focusWidget() == button,
                "related links follow their visual order when tabbing");
        QKeyEvent press(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier);
        QKeyEvent release(QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier);
        QApplication::sendEvent(button, &press);
        QApplication::sendEvent(button, &release);
        require(destination == definition->relatedLinks.at(index).location,
                "keyboard activation preserves the exact related destination");
        QKeyEvent tab(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier);
        QApplication::sendEvent(button, &tab);
    }
    theme.setThemeMode(originalMode);
    require(language.setLanguage(QStringLiteral("en_US")), "restore English after panel checks");
    drainEvents();
}

void screenshotActionToolbarSettings(const settings::SettingsRegistry& registry,
                                     settings::SettingsRuntimeSession& session) {
    SettingsPageWidget page(registry, QStringLiteral("screenshots"), session);
    page.resize(880, 760);
    page.show();
    const QString sectionId = QStringLiteral("screenshot-action-toolbar");
    const QString editorId = QStringLiteral("interface.screenshot.screenshot-toolbar-editor");
    page.reveal({page.pageId(), sectionId, editorId});
    drainEvents();
    auto* editor = page.findChild<QWidget*>(
        settings::generatedObjectName(QStringLiteral("settings-item"), editorId));
    require(editor != nullptr && editor->isVisible(),
            "screenshot toolbar navigation reveals its editor in Action Toolbar");
    auto* header = page.findChild<SectionHeaderWidget*>(settings::generatedObjectName(
        QStringLiteral("settings-section"), QStringLiteral("%1-%2").arg(page.pageId(), sectionId)));
    require(header != nullptr, "screenshot action toolbar has a separate category header");
    auto& language = snow_shot::presentation::LanguageManager::instance();
    for (const QString& locale :
         {QStringLiteral("en_US"), QStringLiteral("zh_CN"), QStringLiteral("zh_TW")}) {
        require(language.setLanguage(locale), "switch screenshot toolbar settings language");
        drainEvents();
        const QString title = locale == u"en_US"   ? QStringLiteral("Action toolbar")
                              : locale == u"zh_CN" ? QString::fromUtf8("操作工具栏")
                                                   : QString::fromUtf8("操作工具列");
        bool hasTitle = false;
        for (auto* label : header->findChildren<QLabel*>())
            hasTitle = hasTitle || label->text() == title;
        require(hasTitle, "screenshot Action Toolbar retranslates in every supported language");
    }
    require(language.setLanguage(QStringLiteral("en_US")), "restore English screenshot settings");
    drainEvents();
}

void imageEditingActionToolbarSettings(const settings::SettingsRegistry& registry,
                                       settings::SettingsRuntimeSession& session) {
    SettingsPageWidget page(registry, QStringLiteral("desktop-tools"), session);
    page.resize(880, 360);
    page.show();
    drainEvents();
    const auto surfaceName = QStringLiteral("settings-image-editing-toolbar-surface");
    require(!page.findChild<QWidget*>(surfaceName),
            "the image editing preview is deferred while below the viewport");
    const auto* field =
        registry.fieldForCustom(settings::SettingsCustomRenderer::ImageEditingToolbarEditor);
    require(field, "image editing toolbar field is registered");
    page.reveal({page.pageId(), field->sectionId, field->id});
    drainEvents();
    auto* surface = page.findChild<QWidget*>(surfaceName);
    auto* crop = page.findChild<QAbstractButton*>(
        QStringLiteral("settings-image-editing-toolbar-item-crop-rows"));
    auto* header = page.findChild<SectionHeaderWidget*>(settings::generatedObjectName(
        QStringLiteral("settings-section"),
        QStringLiteral("desktop-tools-image-editing-action-toolbar")));
    require(surface && surface->isVisible() && crop && header,
            "navigation reveals the image editing preview");
    auto& language = snow_shot::presentation::LanguageManager::instance();
    for (const auto& locale : {QStringLiteral("zh_CN"), QStringLiteral("zh_TW"),
                               QStringLiteral("ru"), QStringLiteral("en_US")}) {
        require(language.setLanguage(locale), "switch image editing toolbar settings language");
        drainEvents();
        const auto title =
            QCoreApplication::translate("SettingsCatalog", "Image editing action toolbar");
        const auto preview = QCoreApplication::translate("ImageEditingToolbarEditorSettingsWidget",
                                                         "Image editing toolbar preview");
        const auto labels = header->findChildren<QLabel*>();
        require(std::any_of(labels.cbegin(), labels.cend(),
                            [&title](const QLabel* label) { return label->text() == title; }) &&
                    surface->accessibleName() == preview &&
                    crop->accessibleName() ==
                        QCoreApplication::translate("ScreenshotToolPalette", "Vertical crop") &&
                    (locale == u"en_US" || title != QStringLiteral("Image editing action toolbar")),
                "the section and editor labels retranslate in place");
    }

    using Kind = snow_shot::storage::ScreenshotToolbarLayoutKind;
    namespace layout = snow_shot::presentation::toolbar_layout;
    constexpr auto kind = Kind::ImageEditingActionTools;
    const auto original = session.toolbarLayout(kind);
    const auto pinned = session.toolbarLayout(Kind::PinnedActionTools);
    const auto actions = session.toolbarLayout(Kind::ActionTools);
    const auto drawing = session.toolbarLayout(Kind::DrawingTools);
    auto* hidden =
        page.findChild<QWidget*>(QStringLiteral("settings-image-editing-toolbar-hidden-zone"));
    const auto button = [&page](const QString& id) {
        return page.findChild<QAbstractButton*>(
            QStringLiteral("settings-image-editing-toolbar-item-") + id);
    };
    require(hidden && original == layout::normalizedLayout({}, kind) &&
                !button(QStringLiteral("confirm")) && !button(QStringLiteral("image-editing")) &&
                !button(QStringLiteral("pin-window-to-screen")) &&
                !button(QStringLiteral("shape")) && !button(QStringLiteral("cancel")) &&
                !button(QStringLiteral("record-screen")),
            "the image editing preview contains only its own actions");
    const auto drop = [](QWidget* target, const QString& id, const QPoint& point) {
        QMimeData mime;
        mime.setData("application/x-snow-shot-toolbar-item", id.toUtf8());
        QDragEnterEvent enter(QPointF(point), Qt::MoveAction, &mime, Qt::LeftButton,
                              Qt::NoModifier);
        QCoreApplication::sendEvent(target, &enter);
        QDropEvent event(QPointF(point), Qt::MoveAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(target, &event);
        require(event.isAccepted(), "image editing toolbar accepts a drop");
        drainEvents();
    };
    for (const auto& id : layout::defaultOrder(kind)) {
        require(button(id) && !button(id)->accessibleName().isEmpty(),
                "every available image editing action has an accessible button");
        drop(surface, id, QPoint(1, surface->height() - 1));
        require(session.toolbarLayout(kind).positions.constFirst() == QStringList{id},
                "move any image editing tool to the first position");
        drop(hidden, id, QPoint(1, 1));
        require(session.toolbarLayout(kind).hidden.contains(id), "hide any image editing tool");
        const auto targetId =
            id == QStringLiteral("copy") ? QStringLiteral("crop-rows") : QStringLiteral("copy");
        auto* target = button(targetId);
        require(target, "a stacking target is available");
        drop(surface, id, target->mapTo(surface, QPoint(target->width() / 2, 1)));
        const auto updated = session.toolbarLayout(kind);
        require(!updated.hidden.contains(id) &&
                    std::any_of(updated.positions.cbegin(), updated.positions.cend(),
                                [&](const QStringList& position) {
                                    return layout::isSeparator(id)
                                               ? position == QStringList{id}
                                               : position.contains(id) &&
                                                     position.contains(targetId);
                                }),
                "restore from Hidden tools and stack all actions except separators");
    }
    require(session.reset(settings::SettingsSectionReset::ImageEditingActionToolbar),
            "reset the image editing action toolbar");
    drainEvents();
    require(session.toolbarLayout(kind) == original &&
                session.toolbarLayout(Kind::PinnedActionTools) == pinned &&
                session.toolbarLayout(Kind::ActionTools) == actions &&
                session.toolbarLayout(Kind::DrawingTools) == drawing &&
                crop->property("screenshotToolbarMainButton").toBool(),
            "section reset refreshes the preview and leaves other toolbars unchanged");
}

void recordingActionToolbarSettings(const settings::SettingsRegistry& registry,
                                    settings::SettingsRuntimeSession& session) {
    SettingsPageWidget page(registry, QStringLiteral("screen-recording"), session);
    page.resize(880, 360);
    page.show();
    drainEvents();
    require(page.findChild<QWidget*>(QStringLiteral("settings-recording-toolbar-editor")) ==
                nullptr,
            "recording toolbar drag surfaces must stay lazy below the viewport");
    const QString sectionId = QStringLiteral("screen-recording-action-toolbar");
    const QString editorId = QStringLiteral("interface.screen-recording.recording-toolbar-editor");
    page.reveal({page.pageId(), sectionId, editorId});
    drainEvents();
    auto* editor = page.findChild<QWidget*>(
        settings::generatedObjectName(QStringLiteral("settings-item"), editorId));
    require(editor != nullptr && editor->isVisible() &&
                editor->findChild<QWidget*>(QStringLiteral("settings-recording-toolbar-surface")) !=
                    nullptr,
            "recording Action Toolbar navigation materializes and reveals the editor");
    auto* header = page.findChild<SectionHeaderWidget*>(settings::generatedObjectName(
        QStringLiteral("settings-section"), QStringLiteral("%1-%2").arg(page.pageId(), sectionId)));
    require(header != nullptr, "recording action toolbar has a separate category header");
    auto& language = snow_shot::presentation::LanguageManager::instance();
    for (const QString& locale :
         {QStringLiteral("en_US"), QStringLiteral("zh_CN"), QStringLiteral("zh_TW")}) {
        require(language.setLanguage(locale), "switch recording toolbar settings language");
        drainEvents();
        const QString title = locale == u"en_US"   ? QStringLiteral("Action toolbar")
                              : locale == u"zh_CN" ? QString::fromUtf8("操作工具栏")
                                                   : QString::fromUtf8("操作工具列");
        bool hasTitle = false;
        for (auto* label : header->findChildren<QLabel*>())
            hasTitle = hasTitle || label->text() == title;
        require(hasTitle, "recording Action Toolbar retranslates in every supported language");
    }
    require(language.setLanguage(QStringLiteral("en_US")), "restore English recording settings");
    drainEvents();
}

void pinnedSettingsGroups(const settings::SettingsRegistry& registry,
                          settings::SettingsRuntimeSession& session) {
    SettingsPageWidget page(registry, QStringLiteral("pinned-windows"), session);
    page.resize(880, 760);
    page.show();
    const QString toolbarSection = QStringLiteral("pin-to-screen-toolbar");
    const QString toolbarId = QStringLiteral("interface.pin-to-screen.pinned-toolbar-editor");
    page.reveal({page.pageId(), toolbarSection, toolbarId});
    drainEvents();
    auto* editor = page.findChild<QWidget*>(
        settings::generatedObjectName(QStringLiteral("settings-item"), toolbarId));
    require(editor != nullptr && editor->isVisible(),
            "pinned toolbar navigation reveals its editor in the new section");

    const auto renderingSection = QStringLiteral("pin-to-screen-image-rendering");
    const auto scalingId = QStringLiteral("pin-to-screen.image-scaling-effect");
    page.reveal({page.pageId(), renderingSection, scalingId});
    drainEvents();
    const auto scalingControl = [&] {
        return page.findChild<adqt::widgets::AdSelect*>(
            settings::generatedObjectName(QStringLiteral("settings-control"), scalingId));
    };
    auto& language = snow_shot::presentation::LanguageManager::instance();
    for (const QString& locale :
         {QStringLiteral("en_US"), QStringLiteral("zh_CN"), QStringLiteral("zh_TW")}) {
        require(language.setLanguage(locale), "switch pinned settings language");
        drainEvents();
        const auto translate = [](const char* source) {
            return QCoreApplication::translate("SettingsCatalog", source);
        };
        const QString imageRendering = translate("Image rendering");
        require(locale == u"en_US" || imageRendering != QStringLiteral("Image rendering"),
                "the new pinned section has a localized title");
        const QStringList titles =
            locale == u"en_US"
                ? QStringList{QStringLiteral("Interaction"), QStringLiteral("Window interface"),
                              QStringLiteral("Text style"), imageRendering,
                              QStringLiteral("Action toolbar")}
            : locale == u"zh_CN"
                ? QStringList{QString::fromUtf8("操作方式"), QString::fromUtf8("窗口界面"),
                              QString::fromUtf8("文本样式"), imageRendering,
                              QString::fromUtf8("操作工具栏")}
                : QStringList{QString::fromUtf8("操作方式"), QString::fromUtf8("視窗介面"),
                              QString::fromUtf8("文字樣式"), imageRendering,
                              QString::fromUtf8("操作工具列")};
        const auto& sections = registry.catalog().page(page.pageId())->sections;
        for (qsizetype index = 0; index < sections.size(); ++index) {
            auto* header = page.findChild<SectionHeaderWidget*>(settings::generatedObjectName(
                QStringLiteral("settings-section"),
                QStringLiteral("%1-%2").arg(page.pageId(), sections.at(index).id)));
            require(header != nullptr, "pinned settings section header exists");
            bool hasTitle = false;
            for (auto* label : header->findChildren<QLabel*>())
                hasTitle = hasTitle || label->text() == titles.at(index);
            require(hasTitle, "pinned section titles retranslate in every supported language");
        }
        auto* scaling = scalingControl();
        require(scaling && scaling->accessibleName() == translate("Image scaling effect") &&
                    scaling->model()->rowCount() == 2 &&
                    scaling->model()->index(0, 0).data() == translate("Smooth") &&
                    scaling->model()->index(1, 0).data() == translate("Sharp"),
                "image scaling label and options retranslate on the open page");
    }
    require(language.setLanguage(QStringLiteral("en_US")), "restore English pinned settings");
    drainEvents();

    auto& configuration = snow_shot::storage::ApplicationStorage::instance().configuration();
    const QString border = QStringLiteral("pin_to_screen/border_color");
    const QString activeBorder = QStringLiteral("pin_to_screen/border_active_color");
    const QString toolbar = QStringLiteral("pin_to_screen/action_tools_layout");
    const QString action = QStringLiteral("pin_to_screen/double_click_action");
    const QString scaling = QStringLiteral("pin_to_screen/image_scaling_effect");
    const QString smooth = QStringLiteral("smooth");
    const QString sharp = QStringLiteral("sharp");
    const QMap<QString, QJsonValue> previous{{border, configuration.value(border)},
                                             {activeBorder, configuration.value(activeBorder)},
                                             {toolbar, configuration.value(toolbar)},
                                             {action, configuration.value(action)},
                                             {scaling, configuration.value(scaling)}};
    auto customToolbar = snow_shot::storage::ConfigurationSchema::defaultValue(toolbar).toObject();
    auto positions = customToolbar.value(QStringLiteral("positions")).toArray();
    positions.prepend(positions.takeAt(positions.size() - 1));
    customToolbar.insert(QStringLiteral("positions"), positions);
    const QJsonValue color(QStringLiteral("#123456FF"));
    require(configuration.setValues({{border, color},
                                     {activeBorder, color},
                                     {toolbar, customToolbar},
                                     {action, QStringLiteral("close")}}),
            "prepare custom pinned appearance, toolbar and interaction preferences");
    const auto savedToolbar = configuration.value(toolbar);
    require(savedToolbar != snow_shot::storage::ConfigurationSchema::defaultValue(toolbar),
            "pinned toolbar fixture differs from the default layout");
    auto* scalingSelect = scalingControl();
    require(scalingSelect && configuration.defaultValue(scaling) == smooth &&
                scalingSelect->currentValue() == smooth,
            "the image scaling selector starts on Smooth");
    scalingSelect->setCurrentValue(sharp);
    drainEvents();
    require(configuration.value(scaling) == sharp && configuration.flushNow().success,
            "changing the image scaling selector persists Sharp");
    const auto& storage = snow_shot::storage::ApplicationStorage::instance();
    const snow_shot::storage::ConfigurationStore reloaded(
        QDir(storage.configurationDirectory()).filePath(QStringLiteral("config.json")), true,
        false);
    require(reloaded.value(scaling) == sharp &&
                !configuration.setValue(scaling, QStringLiteral("unsupported")) &&
                configuration.value(scaling) == sharp,
            "Sharp survives reload and invalid values are rejected");
    require(session.reset(settings::SettingsSectionReset::PinToScreen) &&
                configuration.value(border) ==
                    snow_shot::storage::ConfigurationSchema::defaultValue(border) &&
                configuration.value(activeBorder) ==
                    snow_shot::storage::ConfigurationSchema::defaultValue(activeBorder) &&
                configuration.value(toolbar) == savedToolbar &&
                configuration.value(scaling) == sharp &&
                configuration.value(action).toString() == u"close",
            "window interface reset restores both borders and preserves toolbar and interaction");
    require(configuration.setValues({{border, color}, {activeBorder, color}}) &&
                session.reset(settings::SettingsSectionReset::PinImageRendering),
            "reset the image rendering section");
    drainEvents();
    require(scalingSelect->currentValue() == smooth && configuration.value(scaling) == smooth &&
                configuration.value(toolbar) == savedToolbar &&
                configuration.value(border) == color,
            "Image rendering reset restores Smooth and preserves adjacent settings");
    require(session.reset(settings::SettingsSectionReset::PinToScreenToolbar) &&
                configuration.value(toolbar) ==
                    snow_shot::storage::ConfigurationSchema::defaultValue(toolbar) &&
                configuration.value(border) == color &&
                configuration.value(activeBorder) == color &&
                configuration.value(action).toString() == u"close",
            "action toolbar reset restores its layout and preserves borders and interaction");
    require(configuration.setValues(previous), "restore pinned preferences after reset checks");
    session.refreshAll();
}

void recordingMicrophoneSettings(const settings::SettingsRegistry& registry,
                                 settings::SettingsRuntimeSession& session,
                                 settings::BuiltInSettingsBackend& backend) {
    using namespace snow_shot::presentation;
    enum class Scan { Connected, Failed, Empty };
    static std::atomic<Scan> scan{Scan::Connected};
    backend.setMicrophoneProvider([]() -> RecordingMicrophoneList {
        if (scan == Scan::Failed)
            return std::nullopt;
        if (scan == Scan::Empty)
            return QVector<RecordingMicrophone>{};
        return QVector<RecordingMicrophone>{
            {QStringLiteral(" USB \u03a9 "), QStringLiteral("USB headset")},
            {QStringLiteral("USB \u03a9"), QStringLiteral("Built-in audio")}};
    });
    SettingsPageWidget page(registry, QStringLiteral("screen-recording"), session);
    page.resize(880, 760);
    page.show();
    drainEvents();
    auto* microphone = page.findChild<adqt::widgets::AdSelect*>(
        QStringLiteral("settings-control-screen-recording-microphone-device"));
    auto* reduction = page.findChild<adqt::widgets::AdSelect*>(
        QStringLiteral("settings-control-screen-recording-microphone-noise-reduction"));
    auto* audioQuality = page.findChild<adqt::widgets::AdSelect*>(
        QStringLiteral("settings-control-screen-recording-audio-quality"));
    require(microphone && reduction && audioQuality &&
                QTest::qWaitFor([&] { return microphone->options().size() == 3; }) &&
                microphone->mapTo(&page, microphone->rect().bottomLeft()).y() <
                    reduction->mapTo(&page, QPoint()).y() &&
                reduction->mapTo(&page, reduction->rect().bottomLeft()).y() <
                    audioQuality->mapTo(&page, QPoint()).y(),
            "noise reduction sits between device and audio quality in the main settings");
    require(microphone->currentIndex() == 0,
            "an empty saved preference selects the explicit default");
    const QString preferred = QStringLiteral(" USB \u03a9 ");
    const QString id = QStringLiteral("screen-recording.microphone-device");
    const snow_shot::storage::RecordingSettings settings;
    require(reduction->currentValue().toString() == u"low", "noise reduction starts at Low");
    reduction->setCurrentValue(QStringLiteral("disabled"));
    require(settings.microphoneNoiseReduction() == u"disabled",
            "noise reduction can be disabled independently of microphone selection");
    for (const auto* locale : {"zh_CN", "zh_TW", "ru", "en_US"}) {
        require(LanguageManager::instance().setLanguage(QString::fromLatin1(locale)),
                "change language on the microphone settings page");
        drainEvents();
        require(reduction->currentValue().toString() == u"disabled" &&
                    reduction->options().first().label ==
                        QCoreApplication::translate("MicrophoneNoiseReduction", "Disabled"),
                "microphone settings retranslate in place and preserve the selected level");
    }
    const auto showsDefaultPlaceholder = [&] {
        const auto* input = microphone->lineEdit();
        return microphone->currentIndex() == -1 && !microphone->currentValue().isValid() &&
               input->text().isEmpty() && !input->placeholderText().isEmpty() &&
               input->placeholderText() == microphone->options().first().label;
    };
    const auto refresh = [&](Scan result) {
        scan = result;
        microphone->popupOpening();
        require(QTest::qWaitFor([&] { return !microphone->loading(); }),
                "the microphone scan completes");
    };
    microphone->popupOpening();
    microphone->setCurrentIndex(1);
    require(QTest::qWaitFor([&] { return !microphone->loading(); }) &&
                microphone->currentIndex() == 1 &&
                microphone->currentValue().toByteArray() == preferred.toUtf8() &&
                settings.microphoneDeviceId() == preferred,
            "refresh preserves the newer selection including whitespace and non-ASCII bytes");
    refresh(Scan::Failed);
    require(!session.options(id).error.isEmpty() && microphone->options().size() == 3 &&
                microphone->currentIndex() == 1 && settings.microphoneDeviceId() == preferred,
            "a failed query reports the error and keeps the last successful list");
    refresh(Scan::Empty);
    require(session.options(id).error.isEmpty() && microphone->options().size() == 1 &&
                showsDefaultPlaceholder() && session.state(id).draftValue == preferred &&
                settings.microphoneDeviceId() == preferred,
            "a missing input shows the default label and keeps the saved preference");
    refresh(Scan::Connected);
    require(microphone->currentIndex() == 1 &&
                microphone->lineEdit()->text() == QStringLiteral("USB headset"),
            "reconnection restores the exact input and its display name");
    const QString unknown = QStringLiteral("never-connected-id");
    require(settings.setMicrophoneDeviceId(unknown), "save an unknown input outside the page");
    session.refreshAll();
    require(showsDefaultPlaceholder() && session.state(id).draftValue == unknown &&
                settings.microphoneDeviceId() == unknown,
            "an external preference change never displays a raw device ID");
    microphone->setCurrentIndex(0);
    require(settings.microphoneDeviceId().isEmpty() && microphone->currentIndex() == 0,
            "selecting the explicit default clears an unavailable preference");
    microphone->setCurrentIndex(2);
    require(settings.microphoneDeviceId() == preferred.trimmed(),
            "device IDs differing only in whitespace remain independently selectable");
    require(reduction->currentValue().toString() == u"disabled" &&
                session.reset(settings::SettingsSectionReset::ScreenRecordingVideo) &&
                settings.microphoneDeviceId().isEmpty() && microphone->currentIndex() == 0 &&
                settings.microphoneNoiseReduction() == u"low" &&
                reduction->currentValue().toString() == u"low",
            "device refresh keeps the level and reset restores both microphone defaults");
}

void featureLinksAdvancedControlsAndResets(const settings::SettingsRegistry& registry,
                                           settings::SettingsRuntimeSession& session) {
    SettingsPageWidget page(registry, QStringLiteral("screen-recording"), session);
    page.resize(880, 760);
    page.show();
    drainEvents();
    auto* encoding =
        page.findChild<QWidget*>(QStringLiteral("settings-section-list-screen-recording-encoding"));
    require(encoding != nullptr && !encoding->isHidden(), "encoding controls start expanded");
    page.reveal(
        {page.pageId(), QStringLiteral("encoding"), QStringLiteral("screen-recording.encoder")});
    drainEvents();
    auto* encoder =
        page.findChild<QWidget*>(QStringLiteral("settings-control-screen-recording-encoder"));
    require(encoding->isVisible() && encoder != nullptr && encoder->isVisible() &&
                page.findChild<QFrame*>(QStringLiteral("settingsSearchHighlight")) != nullptr,
            "search reveals encoding controls and highlights its exact destination");
    auto* header = page.findChild<SectionHeaderWidget*>(
        QStringLiteral("settings-section-screen-recording-encoding"));
    require(header != nullptr, "encoding section header exists");
    auto* expand =
        header->findChild<adqt::widgets::AdButton*>(QStringLiteral("sectionExpandButton"));
    require(expand == nullptr || expand->isHidden(),
            "encoding uses the same expanded presentation as the other settings sections");

    settings::SettingsLocation destination;
    QObject::connect(
        &page, &SettingsPageWidget::commandRequested, &page,
        [&](const settings::SettingsCommand& command) { destination = command.location; });
    auto* link = page.findChild<adqt::widgets::AdButton*>(
        QStringLiteral("settings-link-screen-recording-files-history-screen-recording-output"));
    require(link != nullptr, "recording preferences link to the shared output settings");
    TestTranslator translator;
    QCoreApplication::installTranslator(&translator);
    drainEvents();
    require(link->text() == QStringLiteral("Translated: Video export") &&
                link->accessibleName() == QStringLiteral("Translated: Video export"),
            "related links retranslate accessibly");
    link->click();
    require(destination == settings::SettingsLocation{QStringLiteral("files-history"),
                                                      QStringLiteral("screen-recording-output"),
                                                      {}},
            "related links navigate to the canonical section without duplicating controls");
    QCoreApplication::removeTranslator(&translator);
    drainEvents();

    auto& configuration = snow_shot::storage::ApplicationStorage::instance().configuration();
    const QString video = QStringLiteral("screen_recording/video_quality");
    const QString mouseRate = QStringLiteral("screen_recording/mouse_effects_frame_rate");
    const QString animation = QStringLiteral("screen_recording/animated_image_frame_rate");
    const QString codec = QStringLiteral("screen_recording/encoder");
    const QString overlay = QStringLiteral("screen_recording/show_keyboard");
    require(configuration.setValues({{video, 37},
                                     {mouseRate, 101},
                                     {animation, 5},
                                     {codec, QStringLiteral("h265")},
                                     {overlay, true}}),
            "prepare distinct recording preferences");
    require(session.reset(settings::SettingsSectionReset::ScreenRecordingVideo) &&
                configuration.value(video) ==
                    snow_shot::storage::ConfigurationSchema::defaultValue(video) &&
                configuration.value(mouseRate).toInt() == 101 &&
                configuration.value(animation).toInt() == 5 &&
                configuration.value(codec).toString() == QStringLiteral("h265") &&
                configuration.value(overlay).toBool(),
            "video reset preserves animation, advanced encoding and recording overlay preferences");
    require(session.reset(settings::SettingsSectionReset::ScreenRecordingAnimation) &&
                configuration.value(animation) ==
                    snow_shot::storage::ConfigurationSchema::defaultValue(animation) &&
                configuration.value(codec).toString() == QStringLiteral("h265"),
            "animation reset preserves the selected video encoder");
    require(session.reset(settings::SettingsSectionReset::ScreenRecordingEncoding) &&
                configuration.value(codec) ==
                    snow_shot::storage::ConfigurationSchema::defaultValue(codec),
            "encoding reset restores its own defaults");
#ifndef Q_OS_MACOS
    const QString cursor = QStringLiteral("screenshot/capture_cursor");
    const QJsonArray scenarios{QStringLiteral("current_monitor")};
    const QString captureApi = QStringLiteral("screenshot/api_mode");
    const QString alternateApi =
        snow_shot::storage::ConfigurationSchema::defaultValue(captureApi).toString() == u"gdi"
            ? QStringLiteral("dxgi")
            : QStringLiteral("gdi");
    require(configuration.setValues({{cursor, scenarios}, {captureApi, alternateApi}}) &&
                session.reset(settings::SettingsSectionReset::ScreenshotCaptureBehavior) &&
                configuration.value(cursor) == QJsonArray{} &&
                configuration.value(captureApi).toString() == alternateApi,
            "ordinary capture reset leaves the compatibility backend unchanged");
    require(configuration.setValue(cursor, scenarios) &&
                session.reset(settings::SettingsSectionReset::ScreenshotCaptureCompatibility) &&
                configuration.value(cursor) == scenarios &&
                configuration.value(captureApi) ==
                    snow_shot::storage::ConfigurationSchema::defaultValue(captureApi),
            "advanced capture reset preserves cursor visibility");
#endif
}
void toolbarTooltipDelaySetting(const settings::SettingsRegistry& registry,
                                settings::SettingsRuntimeSession& session) {
    const auto id = QStringLiteral("interface.screenshot.toolbar-tooltip-delay");
    const auto key = QStringLiteral("screenshot_ui/toolbar_tooltip_delay");
    const auto normal = QStringLiteral("normal");
    const auto immediate = QStringLiteral("immediate");
    SettingsPageWidget page(registry, QStringLiteral("general-appearance"), session);
    page.resize(880, 760);
    page.show();
    page.reveal({QStringLiteral("general-appearance"), QStringLiteral("toolbar"), id});
    drainEvents();
    auto* select = page.findChild<adqt::widgets::AdSelect*>(
        settings::generatedObjectName(QStringLiteral("settings-control"), id));
    require(select && select->currentValue() == normal &&
                select->accessibleName() == QStringLiteral("Tooltip delay"),
            "the appearance page starts with Normal tooltip delay");
    select->setCurrentValue(immediate);
    drainEvents();
    auto& configuration = snow_shot::storage::ApplicationStorage::instance().configuration();
    require(configuration.value(key) == immediate, "the dropdown commits Immediate");
    require(session.reset(settings::SettingsSectionReset::Toolbar), "reset the toolbar section");
    drainEvents();
    require(select->currentValue() == normal && configuration.value(key) == normal,
            "reset restores Normal in both the dropdown and storage");
}

void floatingToolbarDropSetting(const settings::SettingsRegistry& registry,
                                settings::SettingsRuntimeSession& session) {
    const auto id = QStringLiteral("floating-toolbar.drop-behavior");
    const auto key = QStringLiteral("floating_toolbar/drop_behavior");
    const auto pin = QStringLiteral("pin_to_screen");
    const auto edit = QStringLiteral("image_editing");
    SettingsPageWidget page(registry, QStringLiteral("desktop-tools"), session);
    page.resize(880, 760);
    page.show();
    page.reveal({QStringLiteral("desktop-tools"), QStringLiteral("floating-toolbar"), id});
    drainEvents();
    auto* select = page.findChild<adqt::widgets::AdSelect*>(
        settings::generatedObjectName(QStringLiteral("settings-control"), id));
    require(select && select->currentValue() == pin &&
                select->accessibleName() == QStringLiteral("Toolbar drop behavior"),
            "floating toolbar shows the drop behavior selector with pinning selected");
    const QStringList labels{QStringLiteral("Pin to screen"), QStringLiteral("Image stitching"),
                             QStringLiteral("Image splitting"), QStringLiteral("Image editing")};
    const auto* model = select->model();
    require(model->rowCount() == labels.size(), "the dropdown offers four options");
    for (int row = 0; row < model->rowCount(); ++row) {
        require(model->index(row, 0).data().toString() == labels[row],
                "the dropdown shows the requested labels in order");
    }
    select->setCurrentValue(edit);
    drainEvents();
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    require(storage.configuration().value(key) == edit && storage.flushNow().success,
            "changing the dropdown commits the setting");
    const snow_shot::storage::ConfigurationStore reloaded(
        QDir(storage.configurationDirectory()).filePath(QStringLiteral("config.json")), true,
        false);
    require(reloaded.value(key) == edit, "the stored drop behavior survives a reload");
    require(session.reset(settings::SettingsSectionReset::FloatingToolbar),
            "floating toolbar section reset succeeds");
    drainEvents();
    require(select->currentValue() == pin && storage.configuration().value(key) == pin,
            "reset restores Pin to screen in storage and the dropdown");
}

void customizeWheelMenu(const settings::SettingsRegistry& registry,
                        settings::SettingsRuntimeSession& session) {
    namespace radial = snow_shot::presentation::radial;
    namespace storage = snow_shot::storage;
    const auto field = QStringLiteral("wheel-menu.layout");
    const auto key = storage::radialMenuLayoutKey();
    const auto sizeField = QStringLiteral("wheel-menu.button-size");
    const auto sizeKey = storage::radialMenuButtonSizeKey();
    const auto medium = QStringLiteral("medium");
    const auto large = QStringLiteral("large");
    const auto addedTool = QStringLiteral("global_shortcuts/screenshot_ocr_copy");
    const auto replacement = QStringLiteral("global_shortcuts/screenshot_focused_window");
    const storage::RadialMenuSettings preferences;
    const auto defaults = storage::defaultRadialMenuLayout();
    auto& applicationStorage = storage::ApplicationStorage::instance();
    auto& store = applicationStorage.configuration();
    const auto floatingKey = QStringLiteral("floating_toolbar/layout");
    const auto initialToolbar = store.value(floatingKey);

    SettingsPageWidget page(registry, QStringLiteral("desktop-tools"), session);
    page.resize(880, 760);
    page.show();
    page.reveal({page.pageId(), QStringLiteral("floating-toolbar"),
                 QStringLiteral("interface.floating-toolbar.editor")});
    drainEvents();
    auto* zone = page.findChild<QWidget*>(QStringLiteral("settings-floating-toolbar-hidden-zone"));
    auto* toolbarPreview =
        page.findChild<QScrollArea*>(QStringLiteral("settings-floating-toolbar-preview-scroll"));
    require(zone && toolbarPreview && toolbarPreview->widget() &&
                toolbarPreview->widget()->graphicsEffect(),
            "the expanded floating-toolbar preview keeps its shadow");
    QSet<int> rows;
    for (const auto* button :
         zone->findChildren<adqt::widgets::AdButton*>(QString(), Qt::FindDirectChildrenOnly)) {
        require(zone->rect().contains(button->geometry()), "each hidden action fits its row");
        rows.insert(button->y());
    }
    require(rows.size() > 1, "the expanded hidden tools wrap across rows");
    constexpr auto floatingKind = storage::ScreenshotToolbarLayoutKind::FloatingTools;
    const auto oldToolbar = session.toolbarLayout(floatingKind);
    storage::ScreenshotToolbarLayout expandedToolbar;
    for (const auto& id : storage::floatingToolbarItemIds())
        expandedToolbar.positions.push_back({id});
    require(session.applyToolbarLayout(floatingKind, expandedToolbar),
            "place every available action on the toolbar");
    drainEvents();
    require(toolbarPreview->horizontalScrollBar()->maximum() > 0 &&
                session.applyToolbarLayout(floatingKind, oldToolbar),
            "the preview scrolls to positions beyond its viewport");

    page.reveal({page.pageId(), QStringLiteral("wheel-menu"), field});
    drainEvents();
    auto* preview = page.findChild<QWidget*>(QStringLiteral("settings-wheel-menu-preview"));
    auto* hidden = page.findChild<QWidget*>(QStringLiteral("settings-wheel-menu-hidden-zone"));
    auto* previewStage =
        page.findChild<QWidget*>(QStringLiteral("settings-wheel-menu-preview-stage"));
    auto* toolbarStage =
        page.findChild<QWidget*>(QStringLiteral("settings-floating-toolbar-preview-stage"));
    auto* instruction = page.findChild<QLabel*>(QStringLiteral("settings-wheel-menu-instruction"));
    auto* title = page.findChild<QLabel*>(QStringLiteral("settings-wheel-menu-hidden-title"));
    auto* toolbarTitle =
        page.findChild<QLabel*>(QStringLiteral("settings-floating-toolbar-hidden-title"));
    auto* hiddenSection =
        page.findChild<QWidget*>(QStringLiteral("settings-wheel-menu-hidden-section"));
    require(preview && hidden && preview->isVisible() &&
                hidden->accessibleName() == QStringLiteral("Hidden wheel menu tools"),
            "the wheel editor is reachable from its section");
    require(!preview->graphicsEffect(), "the preview has no shadow, like the runtime wheel");
    require(previewStage && toolbarStage && instruction && title && toolbarTitle && hiddenSection &&
                previewStage->isAncestorOf(preview) &&
                previewStage->layout()->contentsMargins() ==
                    toolbarStage->layout()->contentsMargins() &&
                previewStage->geometry().bottom() < instruction->y() &&
                instruction->geometry().bottom() < hiddenSection->y() &&
                instruction->alignment() == Qt::AlignHCenter &&
                title->text() == toolbarTitle->text() && title->font() == toolbarTitle->font(),
            "the wheel editor shares the toolbar preview spacing, visual order and heading style");
    const auto hiddenButton = [](QWidget* parent, const QString& prefix, const QString& id) {
        return parent->findChild<adqt::widgets::AdButton*>(
            QStringLiteral("%1-item-%2").arg(prefix, id));
    };
    const auto* wheelButton =
        hiddenButton(hidden, QStringLiteral("settings-wheel-menu"), addedTool);
    const auto* toolbarButton =
        hiddenButton(zone, QStringLiteral("settings-floating-toolbar"), addedTool);
    require(wheelButton && toolbarButton && wheelButton->size() == toolbarButton->size() &&
                wheelButton->iconSize() == toolbarButton->iconSize() &&
                wheelButton->buttonStyle() == toolbarButton->buttonStyle() &&
                wheelButton->accessibleName() == wheelButton->toolTip(),
            "the wheel uses the same accessible icon buttons as the floating toolbar");
    rows.clear();
    for (const auto* button :
         hidden->findChildren<adqt::widgets::AdButton*>(QString(), Qt::FindDirectChildrenOnly)) {
        if (!button->isHidden()) {
            require(hidden->rect().contains(button->geometry()), "each hidden wheel tool fits");
            rows.insert(button->y());
        }
    }
    require(rows.size() > 1, "hidden wheel tools wrap beneath the preview");

    auto* sizeSelect = page.findChild<adqt::widgets::AdSelect*>(
        settings::generatedObjectName(QStringLiteral("settings-control"), sizeField));
    require(sizeSelect && sizeSelect->accessibleName() == QStringLiteral("Button size") &&
                sizeSelect->currentValue() == medium && preferences.buttonSize() == medium &&
                preview->size() == QSize(290, 290) &&
                sizeSelect->mapTo(&page, sizeSelect->rect().bottomLeft()).y() <
                    previewStage->mapTo(&page, QPoint()).y(),
            "the button size selector sits above the editor and defaults to Medium");
    const auto* options = sizeSelect->model();
    require(options->rowCount() == 3 && options->index(0, 0).data() == QStringLiteral("Small") &&
                options->index(1, 0).data() == QStringLiteral("Medium") &&
                options->index(2, 0).data() == QStringLiteral("Large"),
            "the selector offers Small, Medium and Large in order");
    sizeSelect->setCurrentValue(QStringLiteral("small"));
    drainEvents();
    require(preview->size() == QSize(218, 218) &&
                preferences.buttonSize() == QStringLiteral("small") &&
                wheelButton->size() == toolbarButton->size() && preferences.layout() == defaults,
            "changing size updates the preview without resizing hidden buttons or moving tools");
    sizeSelect->setCurrentValue(large);
    drainEvents();
    require(preview->size() == QSize(362, 362) && preferences.buttonSize() == large,
            "large buttons resize the mounted editor");
    const auto geometry = radial::Layout::preferred(large);
    radial::Renderer renderer;
    renderer.prepare(
        geometry, defaults,
        snow_shot::presentation::styles::ThemeManager::instance().themeColorScheme(),
        preview->font(), preview->devicePixelRatioF(),
        session.integerValue(settings::SettingsIntegerBinding::ScreenshotDelaySeconds));
    const auto checkAppearance = [&](radial::Highlight highlight, const char* message) {
        const auto actual = preview->grab().toImage();
        QImage expected(actual.size(), QImage::Format_ARGB32_Premultiplied);
        expected.setDevicePixelRatio(actual.devicePixelRatio());
        expected.fill(Qt::transparent);
        QPainter painter(&expected);
        renderer.paint(painter, highlight);
        painter.end();
        int opaque = 0;
        int matching = 0;
        for (int y = 0; y < expected.height(); ++y) {
            for (int x = 0; x < expected.width(); ++x) {
                const auto pixel = expected.pixel(x, y);
                // The preview is composited onto its settings card.
                if (qAlpha(pixel) == 255) {
                    ++opaque;
                    matching += pixel == actual.pixel(x, y);
                }
            }
        }
        require(opaque > 0 && matching >= opaque * 99 / 100, message);
    };
    QEvent leave(QEvent::Leave);
    QCoreApplication::sendEvent(preview, &leave);
    checkAppearance({}, "the idle wheel preview uses the same faces, icons and cancel caption");
    const auto hovered = geometry.itemCenter(0);
    QMouseEvent hover(QEvent::MouseMove, hovered, preview->mapToGlobal(hovered), Qt::NoButton,
                      Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(preview, &hover);
    checkAppearance({.hovered = 0}, "pointer hover reuses the popup sector highlight and caption");
    const auto global = preview->mapToGlobal(hovered);
    QMouseEvent press(QEvent::MouseButtonPress, hovered, global, Qt::LeftButton, Qt::LeftButton,
                      Qt::NoModifier);
    QCoreApplication::sendEvent(preview, &press);
    checkAppearance({.hovered = 0, .pressed = true}, "the preview uses the popup's pressed style");
    QMouseEvent release(QEvent::MouseButtonRelease, hovered, global, Qt::LeftButton, Qt::NoButton,
                        Qt::NoModifier);
    QCoreApplication::sendEvent(preview, &release);
    {
        QMimeData mime;
        mime.setData(QStringLiteral("application/x-snow-shot-wheel-tool"),
                     QByteArray("-1\n") + addedTool.toUtf8());
        const auto target = geometry.itemCenter(15);
        QDragEnterEvent enter(target, Qt::MoveAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(preview, &enter);
        require(enter.isAccepted(), "an empty outer sector accepts drag tracking");
        checkAppearance({.hovered = 15, .allowEmpty = true},
                        "empty drop targets use the normal wheel highlight and ring fade");
        QDragLeaveEvent dragLeave;
        QCoreApplication::sendEvent(preview, &dragLeave);
        checkAppearance({}, "drag leave restores the idle preview");
    }

    const auto isHidden = [hidden, hiddenButton](const QString& id) {
        const auto* button = hiddenButton(hidden, QStringLiteral("settings-wheel-menu"), id);
        return button && !button->isHidden();
    };
    const auto drop = [](QWidget* target, QPointF position, int source, const QString& id) {
        QMimeData mime;
        mime.setData(QStringLiteral("application/x-snow-shot-wheel-tool"),
                     QByteArray::number(source) + '\n' + id.toUtf8());
        QDragEnterEvent enter(position, Qt::MoveAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(target, &enter);
        QDropEvent event(position, Qt::MoveAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(target, &event);
        return event.isAccepted();
    };
    require(isHidden(addedTool) && !isHidden(defaults[2]) && preferences.layout() == defaults,
            "unassigned actions appear alongside the default wheel assignments");
    require(!drop(preview, geometry.center(), -1, addedTool) && preferences.layout() == defaults,
            "the center cannot accept a tool");
    require(drop(preview, geometry.itemCenter(15), -1, addedTool) &&
                preferences.layout()[15] == addedTool && !isHidden(addedTool),
            "assign a hidden tool to an exact outer sector");
    require(drop(preview, geometry.itemCenter(13), 15, addedTool) &&
                preferences.layout()[13] == addedTool && preferences.layout()[15].isEmpty(),
            "moving to an empty sector clears the original sector");
    require(drop(preview, geometry.itemCenter(2), 13, addedTool) &&
                preferences.layout()[13] == defaults[2] && preferences.layout()[2] == addedTool,
            "two assigned tools swap sectors");
    require(drop(preview, geometry.itemCenter(2), -1, replacement) && isHidden(addedTool) &&
                !isHidden(replacement) && preferences.layout()[2] == replacement &&
                preferences.layout()[13] == defaults[2],
            "a hidden tool replaces the destination and returns the displaced tool to the list");
    require(!drop(preview, geometry.itemCenter(10), 2, addedTool),
            "a stale drag cannot move a tool from its previous position");
    require(drop(hidden, QPointF(10, 10), 2, replacement) && isHidden(replacement),
            "a wheel tool can be dropped back into the hidden list");
    const auto saved = preferences.layout();
    auto expected = defaults;
    expected[13] = defaults[2];
    expected[2].clear();
    require(saved == expected && store.value(floatingKey) == initialToolbar,
            "hiding leaves a gap and changes only the wheel layout");

    store.suspendWrites(true);
    require(!drop(preview, geometry.itemCenter(9), -1, addedTool) &&
                session.state(field).phase == settings::SettingsWritePhase::Rejected &&
                preferences.layout() == saved && isHidden(addedTool),
            "rejected writes restore the accepted layout in the editor");
    store.suspendWrites(false);
    require(applicationStorage.flushNow().success, "persist the edited wheel layout");
    const storage::ConfigurationStore reloaded(
        QDir(applicationStorage.configurationDirectory()).filePath(QStringLiteral("config.json")),
        true, false);
    const auto persisted = storage::radialMenuLayoutToJson(saved);
    require(reloaded.value(key) == persisted && reloaded.value(sizeKey) == large,
            "a reload preserves the exact sector positions and size");

    QTemporaryDir backup;
    const auto archive = backup.filePath(QStringLiteral("settings.zip"));
    require(storage::ConfigurationArchive::write(archive, store.snapshot(),
                                                 storage::ConfigurationSchema::currentVersion())
                .isEmpty(),
            "write a backup with the customized wheel");
    const auto imported = storage::ConfigurationArchive::read(archive);
    require(imported.isValid() && imported.values.value(key) == persisted &&
                imported.values.value(sizeKey) == large,
            "the layout and button size round-trip through a configuration archive");
    require(session.reset(settings::SettingsSectionReset::RadialMenu) &&
                preferences.layout() == defaults && !isHidden(defaults[2]) &&
                preferences.buttonSize() == medium && sizeSelect->currentValue() == medium &&
                preview->size() == QSize(290, 290) && store.value(floatingKey) == initialToolbar,
            "wheel section reset restores its exact defaults");

    constexpr auto delayBinding = settings::SettingsIntegerBinding::ScreenshotDelaySeconds;
    const int oldDelay = session.integerValue(delayBinding);
    const int newDelay = oldDelay == 7 ? 8 : 7;
    const auto delayPosition = radial::Layout::preferred(medium).itemCenter(1);
    QMouseEvent hoverDelay(QEvent::MouseMove, delayPosition, preview->mapToGlobal(delayPosition),
                           Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(preview, &hoverDelay);
    const auto beforeDelayChange = preview->grab().toImage();
    require(session.applyIntegerValue(delayBinding, newDelay), "change the mounted preview delay");
    require(preview->grab().toImage() != beforeDelayChange,
            "the visible delay caption changes in the mounted preview");

    require(drop(hidden, QPointF(10, 10), 1, defaults[1]), "hide the delayed screenshot tool");
    const auto* hiddenDelay =
        hiddenButton(hidden, QStringLiteral("settings-wheel-menu"), defaults[1]);
    const auto* delayTool = settings::builtInShortcutTool(
        snow_shot::presentation::GlobalShortcutAction::ScreenshotDelay);
    require(hiddenDelay && delayTool && hiddenDelay->toolTip() == delayTool->title(newDelay),
            "the hidden tool shows the updated delay");
    require(session.applyIntegerValue(delayBinding, oldDelay) &&
                hiddenDelay->toolTip() == delayTool->title(oldDelay) &&
                hiddenDelay->accessibleName() == hiddenDelay->toolTip(),
            "a subsequent delay change updates the hidden tooltip and accessible name");
    require(session.reset(settings::SettingsSectionReset::RadialMenu),
            "restore the delayed screenshot sector");
}

void drawingCursorModeSetting(const settings::SettingsRegistry& registry,
                              settings::SettingsRuntimeSession& session) {
    namespace storage = snow_shot::storage;
    const auto id = QStringLiteral("drawing.crosshair-cursor-type");
    const auto preview = QStringLiteral("stroke_preview");
    const auto tip = QStringLiteral("brush_tip_preview");
    SettingsPageWidget page(registry, QStringLiteral("screenshots"), session);
    page.reveal({page.pageId(), QStringLiteral("drawing-settings"), id});
    auto* select = page.findChild<adqt::widgets::AdSelect*>(
        settings::generatedObjectName(QStringLiteral("settings-control"), id));
    const storage::DrawingSettings drawing;
    auto& appStorage = storage::ApplicationStorage::instance();
    const auto key = QStringLiteral("drawing/crosshair_cursor_type");
    const auto current = [&] { return appStorage.configuration().value(key).toString(); };
    require(select && select->currentValue() == preview && current() == preview &&
                select->accessibleName() == QStringLiteral("Crosshair cursor type"),
            "the labeled crosshair dropdown must start with stroke preview");
    select->setCurrentValue(QStringLiteral("plain"));
    drainEvents();
    require(current() == QStringLiteral("plain") && drawing.deleteTextAfterCursor(),
            "choosing plain must leave forward Delete enabled");
    select->setCurrentValue(tip);
    drainEvents();
    require(current() == tip && appStorage.flushNow().success, "save the brush tip preview");
    const storage::ConfigurationStore reloaded(
        QDir(appStorage.configurationDirectory()).filePath(QStringLiteral("config.json")), true,
        false);
    require(reloaded.value(key) == tip, "the brush tip preference must survive reload");
    require(session.reset(settings::SettingsSectionReset::AnnotationTools),
            "reset annotation tools");
    drainEvents();
    require(select->currentValue() == preview && current() == preview,
            "resetting annotation tools must restore the stroke preview");
}

void catalogResetsPreserveOtherSections(settings::SettingsRuntimeSession& session) {
    using Reset = settings::SettingsSectionReset;
    using Schema = snow_shot::storage::ConfigurationSchema;
    auto& configuration = snow_shot::storage::ApplicationStorage::instance().configuration();
    const QVector<QPair<Reset, QString>> cases{
        {Reset::ScreenshotOutput, QStringLiteral("screenshot/image_quality")},
        {Reset::Tray, QStringLiteral("tray/enabled")},
        {Reset::ScreenRecordingInteraction,
         QStringLiteral("screen_recording/notify_after_export_completes")},
        {Reset::ScreenRecordingOutput, QStringLiteral("screen_recording/video_filename_format")},
        {Reset::Translation, QStringLiteral("screenshot_translation/original_image_translation")},
    };
    const QMap<QString, QJsonValue> customized{
        {cases[0].second, 37},
        {cases[1].second, !Schema::defaultValue(cases[1].second).toBool()},
        {cases[2].second, !Schema::defaultValue(cases[2].second).toBool()},
        {cases[3].second, QStringLiteral("CustomVideo_{YYYY}")},
        {cases[4].second, !Schema::defaultValue(cases[4].second).toBool()},
    };
    for (const auto& [reset, key] : cases) {
        require(configuration.setValues(customized), "customize independent settings sections");
        require(configuration.value(key) != Schema::defaultValue(key),
                "reset fixture must start with a nondefault setting");
        require(session.reset(reset), "catalog-backed section reset must succeed");
        for (const auto& [otherReset, otherKey] : cases)
            require(configuration.value(otherKey) == (otherReset == reset
                                                          ? Schema::defaultValue(otherKey)
                                                          : customized.value(otherKey)),
                    "a section reset restores its defaults and preserves neighboring sections");
    }
}

void unavailableLanguageImport(settings::BuiltInSettingsBackend& backend,
                               const QString& archivePath) {
    namespace storage = snow_shot::storage;
    auto& configuration = storage::ApplicationStorage::instance().configuration();
    const QString languageKey = QStringLiteral("interface/language");
    const QString delayKey = QStringLiteral("screenshot/delay_seconds");
    const auto previous = configuration.snapshot();
    auto values = previous;
    values.insert(languageKey, QStringLiteral("fr_FR"));
    values.insert(delayKey, 7);
    require(storage::ConfigurationArchive::write(
                archivePath, values, storage::ConfigurationStore::currentSchemaVersion())
                .isEmpty(),
            "write an archive requesting an unavailable language");

    bool finished = false;
    bool succeeded = false;
    bool languageImported = false;
    QString error;
    const auto result = QObject::connect(
        &backend, &settings::SettingsBackend::actionFinished, &backend,
        [&](settings::SettingsActionBinding binding, bool success, const QString& message) {
            if (binding == settings::SettingsActionBinding::ImportConfiguration) {
                finished = true;
                succeeded = success;
                error = message;
            }
        });
    const auto committed = QObject::connect(
        &configuration, &storage::ConfigurationStore::valuesCommitted, &backend,
        [&](storage::ConfigurationWriteOrigin origin, const auto&, const auto& changes) {
            if (origin == storage::ConfigurationWriteOrigin::Import &&
                changes.contains(languageKey))
                languageImported = true;
        });
    require(
        backend.triggerAction(settings::SettingsActionBinding::ImportConfiguration, archivePath),
        "open the archive through the settings backend");
    drainEvents();
    QObject::disconnect(result);
    QObject::disconnect(committed);
    require(finished && !succeeded && error.contains(QStringLiteral("fr_FR")) &&
                !languageImported &&
                configuration.value(languageKey) == previous.value(languageKey) &&
                snow_shot::presentation::LanguageManager::instance().languagePreference() ==
                    previous.value(languageKey).toString(),
            "reject the unavailable language and keep the stored and active preference");
    require(configuration.value(delayKey).toInt() == 7 &&
                configuration.setValue(delayKey, previous.value(delayKey)),
            "the import still applies an unrelated preference");
}
} // namespace

int main(int argc, char** argv) {
    QApplication application(argc, argv);
#ifdef Q_OS_WIN
    const QDir fonts(qEnvironmentVariable("WINDIR") + QStringLiteral("/Fonts"));
    require(QFontDatabase::addApplicationFont(fonts.filePath(QStringLiteral("segoeui.ttf"))) >= 0 &&
                QFontDatabase::addApplicationFont(fonts.filePath(QStringLiteral("msyh.ttc"))) >= 0,
            "load Windows UI fonts for offscreen layout checks");
#endif
    QTemporaryDir temporary;
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    require(temporary.isValid() &&
                storage.initialize({temporary.path(), temporary.path(), 60000}).success,
            "initialize isolated storage");
    auto& languageManager = snow_shot::presentation::LanguageManager::instance();
    languageManager.initialize();
    require(languageManager.setLanguage(QStringLiteral("en_US")),
            "use English settings labels for deterministic filtering checks");
    snow_shot::presentation::styles::ThemeManager::instance().initialize(application);
    snow_shot::presentation::GlobalShortcutManager shortcuts;
    settings::BuiltInSettingsBackend backend(shortcuts);
    const auto registry = settings::buildBuiltInSettingsRegistry();
    settings::SettingsRuntimeSession session(registry, backend);
    if (application.arguments().contains(QStringLiteral("--cloud-settings-sync-only"))) {
        cloudSettingsSyncControls(registry, session);
        storage.shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--cursor-scenarios-only"))) {
        cursorScenarioSelection(registry, session);
        storage.shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--shutter-sound-only"))) {
        shutterSoundSelection(registry, session);
        storage.shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--pinned-shake-only"))) {
        using Binding = settings::SettingsSwitchBinding;
        using Reset = settings::SettingsSectionReset;
        const snow_shot::storage::PinToScreenSettings preferences;
        require(preferences.shakeWindowToHideOthers() &&
                    backend.switchValue(Binding::PinShakeWindowToHideOthers),
                "shake-to-hide must default on in the typed adapter and backend");
        require(backend.applySwitchValue(Binding::PinShakeWindowToHideOthers, false) &&
                    !preferences.shakeWindowToHideOthers() &&
                    !backend.switchValue(Binding::PinShakeWindowToHideOthers),
                "shake switch must update the stored preference immediately");
        require(storage.flushNow().success, "persist disabled shake preference");
        const snow_shot::storage::ConfigurationStore reloaded(
            QDir(storage.configurationDirectory()).filePath(QStringLiteral("config.json")), true,
            false);
        require(!reloaded.value(QStringLiteral("pin_to_screen/shake_window_to_hide_others"))
                     .toBool(true),
                "disabled shake preference must survive a configuration reload");
        require(backend.resetSection(Reset::PinToScreen) && !preferences.shakeWindowToHideOthers(),
                "appearance reset must preserve the shake preference");
        require(session.reset(Reset::PinToScreenBehavior) && preferences.shakeWindowToHideOthers(),
                "interaction reset must enable shaking again");
        storage.shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--variable-help-only"))) {
        variableDescriptionLinks(registry, session);
        storage.shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--catalog-resets-only"))) {
        drawingCursorModeSetting(registry, session);
        toolbarTooltipDelaySetting(registry, session);
        floatingToolbarDropSetting(registry, session);
        catalogResetsPreserveOtherSections(session);
        storage.shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--wheel-menu-only"))) {
        customizeWheelMenu(registry, session);
        storage.shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--pinned-text-colors-only"))) {
        pinnedTextColorsFollowApplicationPalette(registry, session);
        storage.shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--silent-execution-only"))) {
        silentExecutionSettings(registry, session);
        return EXIT_SUCCESS;
    }
    if (application.arguments().contains(QStringLiteral("--pinned-export-options-only"))) {
        pinnedExportProcessingSettings(registry, session);
        storage.shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--stitch-selected-images-only"))) {
        selectedImagesSettings(registry);
        storage.shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--pin-window-shortcut-only"))) {
        pinWindowShortcutSettings(registry);
        storage.shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--tray-selection-only"))) {
        everyTrayOptionRemainsSelected(registry, session);
        storage.shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--layout-stability-only"))) {
        const bool diagnosticOnly =
            application.arguments().contains(QStringLiteral("--layout-stability-diagnostic"));
        lazyTraySelectionKeepsPageStable(registry, session, diagnosticOnly);
        traySelectionKeepsPageStable(registry, session, diagnosticOnly);
        toolbarReorderingKeepsPageStable(registry, session, diagnosticOnly);
        storage.shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--image-editing-toolbar-settings-only"))) {
        imageEditingActionToolbarSettings(registry, session);
        storage.shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--action-toolbar-settings-only"))) {
        screenshotActionToolbarSettings(registry, session);
        recordingActionToolbarSettings(registry, session);
        pinnedSettingsGroups(registry, session);
        storage.shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--microphone-only"))) {
        recordingMicrophoneSettings(registry, session, backend);
        storage.shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--navigation-only"))) {
        globalShortcutInfoNavigates(registry);
#ifdef Q_OS_WIN
        screenshotShortcutNavigates(registry);
#endif
        sectionJumpsAcrossDeferredToolbars(registry, session);
        sectionJumpSurvivesLateLayout(registry, session);
        inputSettingsPanelsNavigate(registry, session);
        relatedSettingsLayoutAndKeyboard(registry, session);
        reorganizedSettingsPreserveIndependentState(registry, session);
        pinnedSettingsGroups(registry, session);
        featureLinksAdvancedControlsAndResets(registry, session);
        storage.shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--fullscreen-settings-only"))) {
        fullscreenDisablingSettings(registry, session);
        focusChangesRefreshOnlyShortcutStatus(registry);
        storage.shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--selects-only"))) {
        fontPreviewAndFiltering(registry, session);
        multiSettingsSelectsSearch(registry, session);
        pinnedTextFontControl(registry, session);
        storage.shutdown();
        return 0;
    }
    unavailableLanguageImport(backend,
                              QDir(temporary.path()).filePath(QStringLiteral("language.zip")));
    deferredSections(registry, session);
    settingsRowsHaveOnlySectionSpacing(registry, session);
    deferredStateAndKeyboard(registry, session);
    scrollingLoadsSections(registry, session);
    unchangedPresentation(registry, session);
    skinControlsCommitAndRetranslate(registry, session);
    selectedImagesSettings(registry);
    pinWindowShortcutSettings(registry);
    storage.shutdown();
    return 0;
}
