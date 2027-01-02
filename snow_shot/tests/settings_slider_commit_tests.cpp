#include "snow_shot/presentation/components/settingspagewidget.h"
#include "snow_shot/presentation/components/formfields.h"
#include "snow_shot/presentation/globalshortcutmanager.h"
#include "snow_shot/presentation/languagemanager.h"
#include "snow_shot/presentation/settings/settingsbackend.h"
#include "snow_shot/presentation/settings/settingsruntimesession.h"
#include "snow_shot/presentation/styles/thememanager.h"
#include "snow_shot/storage/applicationstorage.h"

#include "widgets/button.h"
#include "widgets/popover.h"

#include <QAccessible>
#include <QApplication>
#include <QFocusEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QTemporaryDir>
#include <QTranslator>

#include <cstdlib>
#include <iostream>
#include <memory>

namespace settings = snow_shot::presentation::settings;
namespace fields = snow_shot::presentation::components::form_fields;
namespace storage = snow_shot::storage;

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

void sendMouse(QWidget* widget, QEvent::Type type, const QPoint& position) {
    const auto button = type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton;
    const auto buttons = type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton;
    QMouseEvent event(type, position, widget->mapToGlobal(position), button, buttons,
                      Qt::NoModifier);
    QCoreApplication::sendEvent(widget, &event);
    QCoreApplication::processEvents();
}

void sendKey(QWidget* widget, QEvent::Type type, int key, bool repeat = false) {
    QKeyEvent event(type, key, Qt::NoModifier, {}, repeat);
    QCoreApplication::sendEvent(widget, &event);
    QCoreApplication::processEvents();
}

void settingsSliderCommitPolicies() {
    snow_shot::presentation::GlobalShortcutManager shortcuts;
    settings::BuiltInSettingsBackend backend(shortcuts);
    const auto registry = settings::buildBuiltInSettingsRegistry();
    settings::SettingsRuntimeSession session(registry, backend);
    std::unique_ptr<SettingsPageWidget> page;
    int tested = 0;
    for (const auto& descriptor : registry.fields()) {
        if (descriptor.kind != settings::SettingsFieldKind::Slider) {
            continue;
        }
        std::cout << "Checking " << descriptor.id.toStdString() << '\n';
        if (!page || page->pageId() != descriptor.pageId) {
            page = std::make_unique<SettingsPageWidget>(registry, descriptor.pageId, session);
            page->resize(880, 760);
            page->show();
            QCoreApplication::processEvents();
        }
        page->reveal({descriptor.pageId, descriptor.sectionId, descriptor.id});
        QCoreApplication::processEvents();
        auto* row = page->findChild<QWidget*>(
            settings::generatedObjectName(QStringLiteral("settings-item"), descriptor.id));
        auto* slider = row ? row->findChild<adqt::widgets::AdSlider*>() : nullptr;
        auto* label = row ? row->findChild<QLabel*>(QStringLiteral("form-field-value")) : nullptr;
        auto* field = row ? row->findChild<fields::FormField*>() : nullptr;
        require(slider && label && field && slider->isEnabled(),
                "every settings slider has an enabled editor and value preview");
        const auto& definition =
            std::get<settings::SettingsSliderDefinition>(descriptor.definition->payload);
        const int minimum = static_cast<int>(slider->minimum());
        const int maximum = static_cast<int>(slider->maximum());
        if (definition.binding == settings::SettingsSliderBinding::PinBorderWidth) {
            require(minimum == 1 && maximum == 6 && slider->singleStep() == 1 &&
                        label->text() == QStringLiteral("1px"),
                    "border width displays its one-pixel default and full integer range");
            const QPoint start(0, slider->height() / 2);
            const QPoint end(slider->width() - 1, start.y());
            sendMouse(slider, QEvent::MouseButtonPress, start);
            for (const auto& point : {slider->rect().center(), end}) {
                sendMouse(slider, QEvent::MouseMove, point);
                const int value = static_cast<int>(slider->value());
                require(slider->sliderDown() && value > minimum &&
                            backend.sliderValue(definition.binding) == value &&
                            label->text() == QStringLiteral("%1px").arg(value),
                        "dragging applies and displays each new border width immediately");
            }
            sendMouse(slider, QEvent::MouseButtonRelease, end);
            sendKey(slider, QEvent::KeyPress, Qt::Key_Left);
            require(backend.sliderValue(definition.binding) == 5 &&
                        label->text() == QStringLiteral("5px"),
                    "an arrow key immediately changes border width by one pixel");
            sendKey(slider, QEvent::KeyRelease, Qt::Key_Left);
            ++tested;
            continue;
        }
        if (descriptor.pageId == QStringLiteral("pinned-windows")) {
            require(minimum == 1 && maximum == 20 && slider->singleStep() == 1,
                    "pinned wheel step sliders range from one to twenty in integer steps");
            require(label->text() ==
                        QStringLiteral("%1%").arg(backend.sliderValue(definition.binding)),
                    "pinned wheel step sliders display a percentage");
        }
        require(session.applySliderValue(definition.binding, minimum),
                "initialize the slider through the runtime session");
        QCoreApplication::processEvents();
        require(slider->value() == minimum, "external settings changes synchronize the slider");
        int writes = 0;
        int commits = 0;
        const auto writeConnection = QObject::connect(
            &storage::ApplicationStorage::instance().configuration(),
            &storage::ConfigurationStore::valueChanged, page.get(),
            [&writes, key = descriptor.configurationKey](const QString& changedKey) {
                if (changedKey == key) {
                    ++writes;
                }
            });
        const auto commitConnection = QObject::connect(field, &fields::FormField::valueCommitted,
                                                       page.get(), [&commits] { ++commits; });
        const quint64 revision = session.state(descriptor.id).revision;
        const QPoint start(0, slider->height() / 2);
        const QPoint maximumPoint(slider->width() - 1, slider->height() / 2);
        const QPoint end(slider->width() + 20, slider->height() / 2);
        sendMouse(slider, QEvent::MouseButtonPress, start);
        require(slider->sliderDown(), "mouse press starts a slider interaction");
        for (const int percentage : {25, 50, 75, 110}) {
            sendMouse(slider, QEvent::MouseMove,
                      QPoint(slider->width() * percentage / 100, slider->height() / 2));
            require(label->text() ==
                        QString::number(slider->value()) + definition.suffix.translated(),
                    "dragging updates the local numeric preview");
            require(backend.sliderValue(definition.binding) == minimum && writes == 0 &&
                        commits == 0 && session.state(descriptor.id).revision == revision,
                    "dragging must not persist values or update the runtime session");
        }
        require(slider->value() == maximum, "dragging previews the final endpoint");
        sendMouse(slider, QEvent::MouseButtonRelease, end);
        require(!slider->sliderDown() && backend.sliderValue(definition.binding) == maximum &&
                    writes == 1 && commits == 1,
                "releasing outside the slider commits its final value exactly once");

        sendMouse(slider, QEvent::MouseButtonPress, maximumPoint);
        sendMouse(slider, QEvent::MouseButtonRelease, maximumPoint);
        require(writes == 1 && commits == 1, "clicking the current endpoint makes no change");
        sendMouse(slider, QEvent::MouseButtonPress, maximumPoint);
        sendMouse(slider, QEvent::MouseMove, slider->rect().center());
        sendMouse(slider, QEvent::MouseMove, end);
        require(writes == 1, "dragging away and back must not apply intermediate values");
        sendMouse(slider, QEvent::MouseButtonRelease, end);
        require(writes == 1, "returning to the original value does not write settings");

        const QPoint track(slider->width() / 3, slider->height() / 2);
        sendMouse(slider, QEvent::MouseButtonPress, track);
        const int clickedValue = static_cast<int>(slider->value());
        require(clickedValue != maximum && writes == 1,
                "a track click previews its value until release");
        sendMouse(slider, QEvent::MouseButtonRelease, track);
        require(backend.sliderValue(definition.binding) == clickedValue && writes == 2,
                "a completed track click commits once");

        sendKey(slider, QEvent::KeyPress, Qt::Key_Right);
        sendKey(slider, QEvent::KeyPress, Qt::Key_Right, true);
        sendKey(slider, QEvent::KeyRelease, Qt::Key_Right, true);
        require(slider->value() > clickedValue && writes == 2,
                "keyboard repeats preview values without applying intermediate settings");
        sendKey(slider, QEvent::KeyRelease, Qt::Key_Right);
        require(backend.sliderValue(definition.binding) == slider->value() && writes == 3,
                "keyboard release commits the final value once");

        sendKey(slider, QEvent::KeyPress, Qt::Key_Right);
        QFocusEvent focusOut(QEvent::FocusOut, Qt::TabFocusReason);
        QCoreApplication::sendEvent(slider, &focusOut);
        QCoreApplication::processEvents();
        require(backend.sliderValue(definition.binding) == slider->value() && writes == 4,
                "losing focus completes an unfinished keyboard adjustment");
        sendKey(slider, QEvent::KeyRelease, Qt::Key_Right);
        require(writes == 4, "a late key release cannot duplicate the focus completion");
        const int completedCommits = commits;
        require(session.applySliderValue(definition.binding, minimum),
                "apply a later external settings change");
        QCoreApplication::processEvents();
        require(slider->value() == minimum && writes == 5 && commits == completedCommits,
                "external synchronization updates the editor without submitting a user edit");
        QObject::disconnect(writeConnection);
        QObject::disconnect(commitConnection);
        ++tested;
    }
    require(tested == 11, "cover all eleven settings sliders");
}

class PresetTranslator final : public QTranslator {
  public:
    QString translate(const char* context, const char* source, const char*, int) const override {
        if (QLatin1StringView(context) == "SettingsCatalog" &&
            QLatin1StringView(source) == "Stroke width preset %1")
            return QStringLiteral("Localized width %1");
        return {};
    }
};

void retryRejectedStrokePreset(settings::SettingsRuntimeSession& session,
                               settings::BuiltInSettingsBackend& backend, const QString& fieldId,
                               adqt::widgets::AdSlider* slider) {
    using storage::drawing_presets::Group;
    auto& configuration = storage::ApplicationStorage::instance().configuration();
    const auto rejectEdit = [&] {
        const auto original = backend.numericPresets(Group::StrokeWidth);
        configuration.suspendWrites(true);
        sendKey(slider, QEvent::KeyPress, Qt::Key_Left);
        sendKey(slider, QEvent::KeyRelease, Qt::Key_Left);
        configuration.suspendWrites(false);
        const auto rejected = session.state(fieldId);
        require(rejected.phase == settings::SettingsWritePhase::Rejected && rejected.dirty &&
                    !rejected.error.isEmpty() && slider->value() == original.first() - 1 &&
                    backend.numericPresets(Group::StrokeWidth) == original,
                "a rejected slider edit stays visible without changing the stored preset");
        return original;
    };

    auto expected = rejectEdit();
    sendKey(slider, QEvent::KeyPress, Qt::Key_Left);
    sendKey(slider, QEvent::KeyRelease, Qt::Key_Left);
    expected.first() -= 2;
    const auto accepted = session.state(fieldId);
    require(accepted.phase == settings::SettingsWritePhase::Clean && !accepted.dirty &&
                accepted.error.isEmpty() && slider->value() == expected.first() &&
                backend.numericPresets(Group::StrokeWidth) == expected,
            "the next edit continues from the rejected draft and persists the new value");

    const auto original = rejectEdit();
    sendKey(slider, QEvent::KeyPress, Qt::Key_Left);
    const QVector<int> external{23, 7, 12};
    require(backend.applyNumericPresets(Group::StrokeWidth, external),
            "change the same slot externally during a retry");
    QCoreApplication::processEvents();
    sendKey(slider, QEvent::KeyRelease, Qt::Key_Left);
    require(backend.numericPresets(Group::StrokeWidth) == external &&
                slider->value() == original.first() - 1 && session.state(fieldId).conflicted,
            "a stale retry preserves the external change and the original rejected draft");
    require(session.discard(fieldId) && slider->value() == external.first(),
            "discarding the conflicted draft shows the external value");
}

void accessibleStrokePresetEdit(settings::BuiltInSettingsBackend& backend,
                                adqt::widgets::AdButton* button, adqt::widgets::AdPopover* popup,
                                adqt::widgets::AdSlider* slider) {
    using storage::drawing_presets::Group;
    auto expected = backend.numericPresets(Group::StrokeWidth);
    auto* accessible = QAccessible::queryAccessibleInterface(slider);
    require(accessible && accessible->valueInterface(), "expose the preset slider value");
    accessible->valueInterface()->setCurrentValue(17);
    QCoreApplication::processEvents();
    require(slider->value() == 17 && button->accessibleDescription() == QStringLiteral("17 px"),
            "assistive technology updates the slider and its accessible description");
    sendKey(slider, QEvent::KeyPress, Qt::Key_Escape);
    sendKey(slider, QEvent::KeyRelease, Qt::Key_Escape);
    expected.first() = 17;
    require(!popup->isVisible() && backend.numericPresets(Group::StrokeWidth) == expected,
            "dismissing the popup saves an accessible edit without a pointer or key release");
    button->click();
    QCoreApplication::processEvents();
    require(popup->isVisible() && slider->value() == 17,
            "reopening the preset shows the saved accessible value");
}

void resetStrokePresetPreviews(settings::SettingsRuntimeSession& session,
                               settings::BuiltInSettingsBackend& backend,
                               const settings::SettingsFieldDescriptor& stroke,
                               adqt::widgets::AdSlider* slider) {
    using storage::drawing_presets::Group;
    const QVector<int> defaults{2, 4, 8};
    for (const auto& initial : {defaults, QVector<int>{2, 21, 46}}) {
        require(session.submitExplicitDraft(stroke.id, QVariant::fromValue(initial)),
                "start with the first slot already at its default");
        const auto point = slider->rect().center();
        sendMouse(slider, QEvent::MouseButtonPress, point);
        require(slider->sliderDown() && slider->value() != defaults.first(),
                "preview a new width without committing it");
        require(session.reset(stroke.reset), "reset drawing settings during the drag");
        QCoreApplication::processEvents();
        require(!slider->sliderDown() && slider->value() == defaults.first(),
                "reset cancels a preview even when the stored slot value did not change");
        const auto revision = storage::ApplicationStorage::instance().configuration().revision();
        sendMouse(slider, QEvent::MouseButtonRelease, point);
        require(storage::ApplicationStorage::instance().configuration().revision() == revision &&
                    backend.numericPresets(Group::StrokeWidth) == defaults,
                "a late release cannot undo the section reset");
    }
}

void concurrentStrokePresetEdits(settings::SettingsRuntimeSession& session,
                                 settings::BuiltInSettingsBackend& backend, const QString& fieldId,
                                 adqt::widgets::AdSlider* slider, adqt::widgets::AdButton* second) {
    using storage::drawing_presets::Group;
    const auto startDrag = [&](int x) {
        sendMouse(slider, QEvent::MouseButtonPress, QPoint(x, slider->height() / 2));
        require(slider->sliderDown(), "start a pending change to the first slot");
        return qRound(slider->value());
    };
    const auto release = [&](int x) {
        sendMouse(slider, QEvent::MouseButtonRelease, QPoint(x, slider->height() / 2));
    };
    const int middle = slider->width() / 2;
    const int right = slider->width() - 1;
    const int preview = startDrag(middle);
    require(preview != 2 &&
                session.submitExplicitDraft(fieldId, QVariant::fromValue(QVector<int>{2, 20, 30})),
            "update sibling slots through the same session during a drag");
    QCoreApplication::processEvents();
    require(slider->sliderDown() && slider->value() == preview &&
                second->accessibleDescription() == QStringLiteral("20 px") &&
                backend.numericPresets(Group::StrokeWidth) == QVector<int>{2, 20, 30},
            "a synchronized sibling edit preserves the local preview without saving it");
    release(middle);
    require(backend.numericPresets(Group::StrokeWidth) == QVector<int>{preview, 20, 30},
            "releasing the slider preserves edits to sibling slots");

    const int next = startDrag(right);
    require(next != preview && backend.applyNumericPresets(Group::StrokeWidth, {preview, 10, 11}),
            "queue an external change without processing its synchronization event");
    release(right);
    require(backend.numericPresets(Group::StrokeWidth) == QVector<int>{next, 10, 11} &&
                second->accessibleDescription() == QStringLiteral("10 px"),
            "release before a queued refresh still merges only the edited slot");

    for (bool synchronizeFirst : {false, true}) {
        const int external = synchronizeFirst ? 9 : 7;
        startDrag(middle);
        require(backend.applyNumericPresets(Group::StrokeWidth, {external, 10, 11}),
                "the backend changes the slot being dragged");
        const auto revision = storage::ApplicationStorage::instance().configuration().revision();
        if (synchronizeFirst)
            QCoreApplication::processEvents();
        release(middle);
        require(storage::ApplicationStorage::instance().configuration().revision() == revision &&
                    !slider->sliderDown() && slider->value() == external &&
                    backend.numericPresets(Group::StrokeWidth) == QVector<int>{external, 10, 11},
                "an external edit of the same slot wins regardless of event ordering");
    }
}

void numericPresetSliders() {
    using adqt::widgets::AdButton;
    using adqt::widgets::AdPopover;
    using adqt::widgets::AdSlider;
    using storage::drawing_presets::Group;
    snow_shot::presentation::GlobalShortcutManager shortcuts;
    settings::BuiltInSettingsBackend backend(shortcuts);
    const auto registry = settings::buildBuiltInSettingsRegistry();
    settings::SettingsRuntimeSession session(registry, backend);
    const auto* stroke = registry.fieldForNumericPresets(Group::StrokeWidth);
    require(stroke != nullptr, "register stroke presets");
    SettingsPageWidget page(registry, stroke->pageId, session);
    page.resize(880, 760);
    page.show();
    page.activateWindow();
    for (const auto& spec : storage::drawing_presets::definitions) {
        const auto group = spec.group;
        const auto* descriptor = registry.fieldForNumericPresets(group);
        require(descriptor && descriptor->pageId == page.pageId(), "keep presets on one page");
        page.reveal({descriptor->pageId, descriptor->sectionId, descriptor->id});
        QCoreApplication::processEvents();
        auto expected = backend.numericPresets(group);
        int writes = 0;
        const auto connection = QObject::connect(
            &storage::ApplicationStorage::instance().configuration(),
            &storage::ConfigurationStore::valueChanged, &page, [&](const QString& key) {
                if (key == spec.key)
                    ++writes;
            });
        int right = -1;
        int top = -1;
        for (int index = 0; index < expected.size(); ++index) {
            auto* button = page.findChild<AdButton*>(settings::generatedObjectName(
                QStringLiteral("settings-numeric-preset"),
                descriptor->id + QLatin1Char('.') + QString::number(index + 1)));
            require(button && button->isVisible() && !button->accessibleName().isEmpty(),
                    "every slot has an accessible preset button");
            const auto position = button->mapTo(&page, QPoint());
            require(index == 0 || (position.x() > right && position.y() == top),
                    "presets appear side by side in slot order");
            right = position.x() + button->width();
            top = position.y();
            auto* popup = button->findChild<AdPopover*>();
            require(popup && !popup->contentWidget(), "allocate preset sliders on first use");
            if (index == 1) {
                button->setFocus();
                sendKey(button, QEvent::KeyPress, Qt::Key_Space);
                sendKey(button, QEvent::KeyRelease, Qt::Key_Space);
            } else {
                sendMouse(button, QEvent::MouseButtonPress, button->rect().center());
                sendMouse(button, QEvent::MouseButtonRelease, button->rect().center());
            }
            require(popup->isVisible() && popup->contentWidget(),
                    "clicking a preset or pressing Space opens its popover");
            auto* slider = popup->contentWidget()->findChild<AdSlider*>();
            auto* readout =
                popup->contentWidget()->findChild<QLabel*>(QStringLiteral("form-field-value"));
            require(slider && readout && slider->minimum() == spec.minimum &&
                        slider->maximum() == spec.maximum && slider->singleStep() == 1 &&
                        slider->value() == expected.at(index) &&
                        slider->accessibleName() == button->accessibleName(),
                    "the slider opens at the slot value with the group's exact range");
            require(slider->hasFocus(), "the slider takes keyboard focus when opened");
            const int target = index % 2 == 0 ? spec.maximum : spec.minimum;
            const QPoint end(index % 2 == 0 ? slider->width() - 1 : 0, slider->height() / 2);
            sendMouse(slider, QEvent::MouseButtonPress, slider->rect().center());
            sendMouse(slider, QEvent::MouseMove, end);
            const auto pixels = QStringLiteral("%1 px").arg(target);
            require(slider->value() == target && readout->text() == pixels &&
                        button->toolTip().contains(pixels) &&
                        button->accessibleDescription() == pixels && writes == index &&
                        backend.numericPresets(group) == expected,
                    "dragging only previews the value and the accessible button description");
            sendMouse(slider, QEvent::MouseButtonRelease, end);
            expected[index] = target;
            require(writes == index + 1 && backend.numericPresets(group) == expected,
                    "release commits the edited slot once, preserving order and duplicates");
            sendKey(slider, QEvent::KeyPress, Qt::Key_Escape);
            sendKey(slider, QEvent::KeyRelease, Qt::Key_Escape);
            require(!popup->isVisible() && button->hasFocus(),
                    "Escape dismisses the editor and returns focus to the same preset");
        }
        QObject::disconnect(connection);
    }
    require(backend.numericPresets(Group::StrokeWidth) == QVector<int>{72, 1, 72} &&
                backend.numericPresets(Group::Size) == QVector<int>{72, 6, 72, 6} &&
                backend.numericPresets(Group::WatermarkFontSize) == QVector<int>{83, 6, 83, 6},
            "the three settings are independent");
    auto* first = page.findChild<AdButton*>(settings::generatedObjectName(
        QStringLiteral("settings-numeric-preset"), stroke->id + QStringLiteral(".1")));
    first->click();
    QCoreApplication::processEvents();
    auto* popup = first->findChild<AdPopover*>();
    require(popup && popup->isVisible(), "button activation reopens its editor");
    auto* slider = popup->contentWidget()->findChild<AdSlider*>();
    sendKey(slider, QEvent::KeyPress, Qt::Key_Left);
    sendKey(slider, QEvent::KeyRelease, Qt::Key_Left);
    require(backend.numericPresets(Group::StrokeWidth) == QVector<int>{71, 1, 72},
            "an arrow key commits a one-pixel change");
    retryRejectedStrokePreset(session, backend, stroke->id, slider);
    accessibleStrokePresetEdit(backend, first, popup, slider);
    require(backend.applyNumericPresets(Group::StrokeWidth, {11, 11, 11}),
            "externally update the stroke preset array");
    QCoreApplication::processEvents();
    require(slider->value() == 11 && first->toolTip().contains(QStringLiteral("11 px")),
            "external edits synchronize the open slider and its button");
    PresetTranslator translator;
    QCoreApplication::installTranslator(&translator);
    QEvent languageChange(QEvent::LanguageChange);
    QCoreApplication::sendEvent(&page, &languageChange);
    QCoreApplication::processEvents();
    require(first->accessibleName() == QStringLiteral("Localized width 1") &&
                slider->accessibleName() == first->accessibleName() &&
                first->toolTip().contains(first->accessibleName()) && slider->value() == 11,
            "changing language refreshes open popovers and buttons without changing values");
    QCoreApplication::removeTranslator(&translator);
    QCoreApplication::sendEvent(&page, &languageChange);
    require(session.reset(stroke->reset), "reset the drawing settings");
    QCoreApplication::processEvents();
    require(slider->value() == 2 && first->accessibleDescription() == QStringLiteral("2 px"),
            "reset synchronizes the open slider and its accessible value");
    require(backend.numericPresets(Group::StrokeWidth) == QVector<int>{2, 4, 8} &&
                backend.numericPresets(Group::Size) == QVector<int>{24, 30, 42, 54} &&
                backend.numericPresets(Group::WatermarkFontSize) == QVector<int>{12, 16, 24, 30},
            "section reset restores all numeric presets");
    auto* second = page.findChild<AdButton*>(settings::generatedObjectName(
        QStringLiteral("settings-numeric-preset"), stroke->id + QStringLiteral(".2")));
    require(second != nullptr, "find the second stroke preset");
    sendKey(slider, QEvent::KeyPress, Qt::Key_Tab);
    sendKey(slider, QEvent::KeyRelease, Qt::Key_Tab);
    require(!popup->isVisible() && second->hasFocus(),
            "Tab leaves the popup and advances from its trigger");
    sendKey(second, QEvent::KeyPress, Qt::Key_Space);
    sendKey(second, QEvent::KeyRelease, Qt::Key_Space);
    auto* secondPopup = second->findChild<AdPopover*>();
    require(secondPopup && secondPopup->isVisible() && secondPopup->contentWidget(),
            "Space opens the second preset after tabbing from the first");
    auto* secondSlider = secondPopup->contentWidget()->findChild<AdSlider*>();
    require(secondSlider && secondSlider->hasFocus(), "the second slider takes focus");
    sendKey(secondSlider, QEvent::KeyPress, Qt::Key_Backtab);
    sendKey(secondSlider, QEvent::KeyRelease, Qt::Key_Backtab);
    require(!secondPopup->isVisible() && first->hasFocus(),
            "Backtab leaves the popup and returns to the previous preset");
    first->click();
    QCoreApplication::processEvents();

    first->click();
    QCoreApplication::processEvents();
    require(!popup->isVisible() && first->hasFocus(),
            "toggling an open preset returns focus to its trigger");
    first->click();
    QCoreApplication::processEvents();
    resetStrokePresetPreviews(session, backend, *stroke, slider);
    concurrentStrokePresetEdits(session, backend, stroke->id, slider, second);

    sendMouse(second, QEvent::MouseButtonPress, second->rect().center());
    sendMouse(second, QEvent::MouseButtonRelease, second->rect().center());
    require(!popup->isVisible() && secondPopup->isVisible(),
            "clicking another preset switches directly to its slider");
    sendMouse(secondSlider, QEvent::MouseButtonPress, secondSlider->rect().center());
    const int finalWidth = qRound(secondSlider->value());
    sendKey(secondSlider, QEvent::KeyPress, Qt::Key_Escape);
    sendKey(secondSlider, QEvent::KeyRelease, Qt::Key_Escape);
    require(!secondPopup->isVisible() && !secondSlider->sliderDown() &&
                backend.numericPresets(Group::StrokeWidth).at(1) == finalWidth,
            "closing mid-drag ends the interaction without leaving an unsaved draft");
}
} // namespace

int main(int argc, char** argv) {
    QApplication application(argc, argv);
    QTemporaryDir temporary;
    require(temporary.isValid(), "create isolated settings storage");
    auto& appStorage = storage::ApplicationStorage::instance();
    require(appStorage.initialize({temporary.path(), temporary.path(), 60000}).success,
            "initialize settings storage");
    snow_shot::presentation::LanguageManager::instance().initialize();
    snow_shot::presentation::styles::ThemeManager::instance().initialize(application);
    if (application.arguments().contains(QStringLiteral("--numeric-presets-only")))
        numericPresetSliders();
    else
        settingsSliderCommitPolicies();
    appStorage.shutdown();
    return 0;
}
