#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/storage/applicationstorage.h"
#include "physical_key_test_support.h"
#include "shortcut_layout_test_support.h"
#include "snow_shot/presentation/components/shortcutkeyrow.h"
#include "snow_shot/presentation/components/formfields.h"
#include "snow_shot/presentation/windowcloseshortcut.h"
#include "snow_shot/presentation/windowshortcutmanager.h"
#include "snow_shot/presentation/wheeladjustmentcursor.h"
#include "snow_shot/shortcuts/shortcutdisplayservice.h"
#include "snow_shot/shortcuts/menuaccesskey.h"
#include "snow_shot/shortcuts/localshortcutcontext.h"

#include "snow_shot/presentation/components/infotooltipicon.h"
#include "snow_shot/presentation/styles/mainwindowcomponenttoken.h"
#include "snow_shot/presentation/styles/thememanager.h"
#include "snow_shot/presentation/styles/actionrowstyle.h"

#include "widgets/alert.h"
#include "widgets/button.h"
#include "widgets/modal.h"
#include "widgets/popover.h"
#include "widgets/tooltip.h"

#include <QApplication>
#include <QAbstractEventDispatcher>
#include <QAbstractNativeEventFilter>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QEnterEvent>
#include <QFontMetricsF>
#include <QFocusEvent>
#include <QHideEvent>
#include <QKeyEvent>
#include <QKeySequence>
#include <QImage>
#include <QLabel>
#include <QLayout>
#include <QString>
#include <QTemporaryDir>
#include <QTranslator>
#include <QVector>
#include <QWheelEvent>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <utility>
#include <tuple>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace shortcuts = snow_shot::presentation;
namespace shortcut_domain = snow_shot::shortcuts;
using Category = shortcut_domain::LocalShortcutCategory;
namespace styles = snow_shot::presentation::styles;
namespace form_fields = snow_shot::presentation::components::form_fields;

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

shortcut_domain::ShortcutBinding binding(const QString& portableText) {
    return shortcut_domain::bindingFromPortableText(portableText, true);
}

shortcut_domain::ShortcutBindingList bindings(const QStringList& portableText) {
    return shortcut_domain::bindingsFromPortableText(portableText, true);
}

QStringList portableText(const shortcut_domain::ShortcutBindingList& values) {
    QStringList result;
    result.reserve(values.size());
    for (const auto& value : values) {
        result.push_back(value.portableText);
    }
    return result;
}

QString displayText(const QString& portable) {
    return shortcut_domain::formatShortcutDisplayText(binding(portable));
}

void shortcutPopupLayoutRemainsStable() {
    class LayoutObserver final : public QObject {
      public:
        QVector<int> visiblePanelHeights;

      protected:
        bool eventFilter(QObject* watched, QEvent* event) override {
            auto* widget = qobject_cast<QWidget*>(watched);
            if (widget != nullptr && widget->objectName() == QStringLiteral("ad-modal-panel") &&
                widget->isVisible() &&
                (event->type() == QEvent::Show || event->type() == QEvent::Resize)) {
                visiblePanelHeights.push_back(widget->height());
            }
            return false;
        }
    };
    const auto scheme = styles::ThemeManager::instance().themeColorScheme();
    constexpr std::array scenarios = {std::pair{1, 0}, std::pair{1, 1}, std::pair{2, 0},
                                      std::pair{2, 1}, std::pair{2, 2}};
    for (const auto& [maxShortcutCount, count] : scenarios) {
        QWidget host;
        host.resize(900, 700);
        ShortcutKeyRowConfig config;
        config.title = QStringLiteral("Screenshot");
        config.maxShortcutCount = maxShortcutCount;
        config.showRegistrationStatus = false;
        config.localCategory = Category::Screenshot;
        if (count >= 1) {
            config.shortcuts.push_back(binding(QStringLiteral("Ctrl+F1")));
        }
        if (count >= 2) {
            config.shortcuts.push_back(binding(QStringLiteral("Ctrl+F2")));
        }
        ShortcutKeyRow row(config, scheme.metricAlias,
                           styles::buildMainWindowComponentMetricToken(scheme), &host);
        row.resize(720, row.sizeHint().height());
        host.show();
        QApplication::processEvents();
        auto* openButton =
            row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutKeyButton"));
        require(openButton != nullptr, "the shortcut settings row must expose its editor");
        LayoutObserver observer;
        qApp->installEventFilter(&observer);
        openButton->click();
        auto* modal = row.findChild<adqt::widgets::AdModal*>();
        auto* content = modal ? modal->contentWidget()->findChild<QWidget*>(
                                    QStringLiteral("shortcutConfigContent"))
                              : nullptr;
        QWidget* panel = content;
        while (panel != nullptr && panel->objectName() != QStringLiteral("ad-modal-panel")) {
            panel = panel->parentWidget();
        }
        require(modal != nullptr && content != nullptr && panel != nullptr,
                "the shortcut editor must expose its content and panel");
        require(content->height() == content->sizeHint().height(),
                "the shortcut controls must have their full height when the popup opens");
        require(!content->findChild<adqt::widgets::AdAlert*>(),
                "application shortcut dialogs must not show the global shortcut alert");
        const int openingHeight = panel->height();
        for (int stage = 0; stage < 6; ++stage) {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            QApplication::processEvents();
        }
        require(panel->height() == openingHeight,
                "opening the shortcut editor must use its settled layout height immediately");
        require(!observer.visiblePanelHeights.isEmpty() &&
                    std::all_of(observer.visiblePanelHeights.cbegin(),
                                observer.visiblePanelHeights.cend(),
                                [openingHeight](int height) { return height == openingHeight; }),
                "the shortcut popup height must stay stable from its first visible frame");
        modal->reject();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QApplication::processEvents();
    }
}

class ShortcutTranslator final : public QTranslator {
  public:
    bool isEmpty() const override {
        return false;
    }
    QString translate(const char* context, const char* source, const char*, int) const override {
        if (QByteArray(context) == QByteArrayLiteral("SettingsCatalog") &&
            QByteArray(source) == QByteArrayLiteral("Text recognition")) {
            return QStringLiteral("Translated recognition");
        }
        if (QByteArray(context) == QByteArrayLiteral("ShortcutKeyRow")) {
            if (QByteArray(source) == QByteArrayLiteral("%1 shortcut")) {
                return QStringLiteral("Translated shortcut configuration: %1");
            }
            if (QByteArray(source) == QByteArrayLiteral("OK")) {
                return QStringLiteral("Translated OK");
            }
            if (QByteArray(source) == QByteArrayLiteral("Cancel")) {
                return QStringLiteral("Translated Cancel");
            }
        }
        if (QByteArray(context) != QByteArrayLiteral("QObject")) {
            return {};
        }
        if (QByteArray(source) == QByteArrayLiteral("Add shortcut")) {
            return QStringLiteral("Translated add key");
        }
        if (QByteArray(source) == QByteArrayLiteral("Delete shortcut")) {
            return QStringLiteral("Translated delete key");
        }
        if (QByteArray(source) ==
            QByteArrayLiteral("%1 cannot be used as a recording shortcut, try another key")) {
            return QStringLiteral("Translated rejection: %1");
        }
        return {};
    }
};

void sharedShortcutFieldTracksDraftAndCommitsOnAcceptance() {
    const auto scheme = styles::ThemeManager::instance().themeColorScheme();
    ShortcutKeyRowConfig config;
    config.title = QStringLiteral("Recording");
    config.presentation = ShortcutKeyRowConfig::Presentation::CompactFormField;
    config.shortcuts = bindings({QStringLiteral("Ctrl+F1"), QStringLiteral("Ctrl+F4")});
    config.maxShortcutCount = 2;
    config.showRegistrationStatus = false;
    config.localCategory = Category::ScreenRecording;
    int validationCalls = 0;
    config.shortcutValidator =
        [&validationCalls](const shortcut_domain::ShortcutBinding& shortcut) {
            ++validationCalls;
            const bool supported = shortcut.portableText != QStringLiteral("Ctrl+F9");
            return shortcuts::GlobalShortcutValidationResult{
                shortcut.portableText, supported,
                supported ? shortcuts::GlobalShortcutFailureReason::None
                          : shortcuts::GlobalShortcutFailureReason::InvalidShortcut,
                shortcut};
        };
    ShortcutKeyRow row(config, scheme.metricAlias,
                       styles::buildMainWindowComponentMetricToken(scheme));
    int saves = 0;
    shortcut_domain::ShortcutBindingList saved;
    QObject::connect(&row, &ShortcutKeyRow::shortcutsChanged, &row,
                     [&saves, &saved](const shortcut_domain::ShortcutBindingList& value) {
                         ++saves;
                         saved = value;
                     });
    row.show();
    QApplication::processEvents();
    auto* openButton = row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutKeyButton"));
    require(openButton != nullptr, "the shortcut settings row must expose its editor");
    const auto flush = [] {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QApplication::processEvents();
    };
    const auto sendKey = [](QWidget* content, int key) {
        PhysicalKeyEvent event(QEvent::KeyPress, key, Qt::ControlModifier);
        QCoreApplication::sendEvent(content, &event);
    };

    for (const bool accept : {false, true}) {
        openButton->click();
        flush();
        auto* modal = row.findChild<adqt::widgets::AdModal*>();
        auto* content = row.findChild<QWidget*>(QStringLiteral("shortcutConfigContent"));
        auto* field =
            modal ? modal->contentWidget()->findChild<form_fields::FormField*>() : nullptr;
        auto* form = modal ? qobject_cast<adqt::widgets::AdForm*>(modal->contentWidget()) : nullptr;
        require(modal != nullptr && content != nullptr && field != nullptr && form != nullptr,
                "the shortcut editor must register its custom shared field in an AdForm");
        require(field->value().value<shortcut_domain::ShortcutBindingList>() == config.shortcuts &&
                    !field->item()->isTouched() && !field->item()->isDirty(),
                "opening the shortcut dialog must retain typed bindings and establish a clean "
                "baseline");
        int edits = 0;
        int commits = 0;
        shortcut_domain::ShortcutBindingList lastEdit;
        shortcut_domain::ShortcutBindingList committed;
        QObject::connect(field, &form_fields::FormField::valueEdited, modal,
                         [&edits, &lastEdit](const QVariant& value) {
                             ++edits;
                             lastEdit = value.value<shortcut_domain::ShortcutBindingList>();
                         });
        QObject::connect(field, &form_fields::FormField::valueCommitted, modal,
                         [&commits, &committed](const QVariant& value) {
                             ++commits;
                             committed = value.value<shortcut_domain::ShortcutBindingList>();
                         });
        auto* keyButton =
            content->findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutConfigKeyButton"));
        require(keyButton != nullptr, "the recorded shortcut row must be editable");
        keyButton->click();
        flush();
        require(modal->windowTitle() == QStringLiteral("Recording shortcut"),
                "the action name in a compact row must not add a colon to the dialog title");
        require(edits == 0 &&
                    field->value().value<shortcut_domain::ShortcutBindingList>() ==
                        config.shortcuts &&
                    commits == 0 && saves == 0 && !modal->acceptButton()->isEnabled(),
                "waiting for a replacement must leave the existing binding intact");
        sendKey(content, Qt::Key_F2);
        flush();
        const QStringList firstEdit{QStringLiteral("Ctrl+F2"), QStringLiteral("Ctrl+F4")};
        require(edits == 1 && portableText(lastEdit) == firstEdit &&
                    field->value().value<shortcut_domain::ShortcutBindingList>() == lastEdit &&
                    field->item()->isTouched() && field->item()->isDirty() && commits == 0,
                "the shared draft must include the new recording and the other binding");
        sendKey(content, Qt::Key_F2);
        shortcut_domain::ShortcutDisplayService::instance().refresh();
        QFocusEvent focusOut(QEvent::FocusOut);
        QCoreApplication::sendEvent(content, &focusOut);
        flush();
        require(
            edits == 1 && commits == 0 && saves == 0,
            "repeated keys, display refresh, and focus changes must not duplicate edits or commit");

        if (!accept) {
            sendKey(content, Qt::Key_F9);
            flush();
            require(edits == 1 && portableText(lastEdit) == firstEdit &&
                        field->value().value<shortcut_domain::ShortcutBindingList>() == lastEdit &&
                        !field->item()->errorMessages().isEmpty() && commits == 0 &&
                        !modal->acceptButton()->isEnabled(),
                    "rejected input must keep the last valid draft and show inline feedback");
            const int validationsBeforeLanguageChange = validationCalls;
            ShortcutTranslator translator;
            QCoreApplication::installTranslator(&translator);
            QEvent languageChange(QEvent::LanguageChange);
            QCoreApplication::sendEvent(field->viewWidget(), &languageChange);
            flush();
            auto* addButton = content->findChild<adqt::widgets::AdButton*>(
                QStringLiteral("shortcutConfigAddButton"));
            const auto deleteButtons = content->findChildren<adqt::widgets::AdButton*>(
                QStringLiteral("shortcutConfigDeleteButton"));
            require(addButton != nullptr &&
                        addButton->text() == QStringLiteral("Translated add key") &&
                        deleteButtons.size() == 2 &&
                        std::ranges::all_of(deleteButtons,
                                            [](const auto* button) {
                                                return button->accessibleName() ==
                                                       QStringLiteral("Translated delete key");
                                            }) &&
                        field->item()
                            ->errorMessages()
                            .join(QLatin1Char(' '))
                            .contains(QStringLiteral("Translated rejection")) &&
                        modal->windowTitle() ==
                            QStringLiteral("Translated shortcut configuration: Recording") &&
                        modal->acceptButton()->text() == QStringLiteral("Translated OK") &&
                        modal->rejectButton()->text() == QStringLiteral("Translated Cancel") &&
                        validationCalls == validationsBeforeLanguageChange && edits == 1 &&
                        commits == 0,
                    "language changes must refresh cached custom feedback without validating or "
                    "editing");
            QCoreApplication::removeTranslator(&translator);
            flush();
            sendKey(content, Qt::Key_F2);
            flush();
            require(edits == 1 && portableText(lastEdit) == firstEdit && commits == 0 &&
                        saves == 0 && modal->acceptButton()->isEnabled(),
                    "recording the previous shortcut again must clear the error without saving");
            using adqt::widgets::AdButton;
            auto* remove =
                content->findChild<AdButton*>(QStringLiteral("shortcutConfigDeleteButton"));
            const auto secondary = adqt::icons::IconColors::primary(scheme.map.colorTextSecondary);
            require(remove && remove->buttonStyle() == AdButton::ButtonStyle::Text &&
                        remove->accentRole() == AdButton::AccentRole::Neutral &&
                        remove->iconRef().colors() == secondary &&
                        remove->accessibleName() == QStringLiteral("Delete shortcut"),
                    "the accessible delete button must use the secondary text color at rest");
            QEnterEvent enter(QPointF(1, 1), QPointF(1, 1), QPointF(1, 1));
            QApplication::sendEvent(remove, &enter);
            require(remove->accentRole() == AdButton::AccentRole::Danger &&
                        remove->iconRef().colors().isEmpty(),
                    "the hovered delete icon must inherit the danger accent");
            QEvent leave(QEvent::Leave);
            QApplication::sendEvent(remove, &leave);
            require(remove->accentRole() == AdButton::AccentRole::Neutral &&
                        remove->iconRef().colors() == secondary,
                    "leaving the delete button must restore the secondary text color");
            remove->click();
            flush();
            require(edits == 2 &&
                        portableText(lastEdit) == QStringList{QStringLiteral("Ctrl+F4")} &&
                        commits == 0,
                    "deleting a local recorder row must emit one shared edit");
            form->resetFields();
            flush();
            require(
                edits == 2 && commits == 0 &&
                    field->value().value<shortcut_domain::ShortcutBindingList>() ==
                        config.shortcuts &&
                    !field->item()->isTouched() && !field->item()->isDirty(),
                "reset must restore typed initial bindings without shared edit or commit events");
            keyButton = content->findChild<adqt::widgets::AdButton*>(
                QStringLiteral("shortcutConfigKeyButton"));
            keyButton->click();
            sendKey(content, Qt::Key_F2);
            flush();
            modal->reject();
            require(commits == 0 && saves == 0,
                    "cancelling with a valid shortcut must not commit or save the draft");
        } else {
            const auto keys = content->findChildren<adqt::widgets::AdButton*>(
                QStringLiteral("shortcutConfigKeyButton"));
            require(keys.size() == 2, "both shortcut rows must remain available");
            keys.last()->click();
            sendKey(content, Qt::Key_F3);
            flush();
            const QStringList bothEdits{QStringLiteral("Ctrl+F2"), QStringLiteral("Ctrl+F3")};
            require(edits == 2 && portableText(lastEdit) == bothEdits && !commits && !saves,
                    "switching rows must keep both edits in the draft without saving");
            modal->acceptButton()->click();
            require(commits == 1 && saves == 1 && portableText(committed) == bothEdits &&
                        committed == saved,
                    "accepting the dialog must commit exactly the same typed draft that it saves");
        }
        flush();
    }
}

void actionRowBordersRetainEqualThicknessAtFractionalScale() {
    styles::ThemeMapColorToken map;
    map.colorBgContainer = Qt::transparent;
    map.colorBorder = Qt::black;
    for (const qreal dpr : {1.0, 1.25, 1.5, 1.75, 2.0, 2.25, 2.5, 3.0}) {
        for (const QSize size : {QSize(600, 44), QSize(601, 45), QSize(602, 46), QSize(603, 47)}) {
            for (const QPoint origin : {QPoint(0, 0), QPoint(1, 3), QPoint(3, 1)}) {
                for (const int width : {1, 2}) {
                    const QRect deviceBounds(
                        QPoint(qRound(origin.x() * dpr), qRound(origin.y() * dpr)),
                        QPoint(qRound((origin.x() + size.width()) * dpr) - 1,
                               qRound((origin.y() + size.height()) * dpr) - 1));
                    QImage image(deviceBounds.right() + 5, deviceBounds.bottom() + 5,
                                 QImage::Format_ARGB32_Premultiplied);
                    image.setDevicePixelRatio(dpr);
                    image.fill(Qt::transparent);
                    QPainter painter(&image);
                    // Match the backing store's rounded clip at fractional child origins.
                    painter.setClipRect(QRectF(deviceBounds.x() / dpr, deviceBounds.y() / dpr,
                                               deviceBounds.width() / dpr,
                                               deviceBounds.height() / dpr));
                    painter.translate(origin);
                    styles::paintActionRow(painter, size, map, {}, false, false, 8, width, true);
                    painter.end();

                    const int depth = qCeil((width + 2) * dpr);
                    const auto coverage = [&](QPoint start, QPoint direction) {
                        int alpha = 0;
                        for (int i = 0; i < depth; ++i) {
                            alpha += qAlpha(image.pixel(start + direction * i));
                        }
                        return alpha;
                    };
                    const int x = deviceBounds.center().x();
                    const int y = deviceBounds.center().y();
                    const std::array edges{
                        coverage(QPoint(x, deviceBounds.top()), QPoint(0, 1)),
                        coverage(QPoint(x, deviceBounds.bottom()), QPoint(0, -1)),
                        coverage(QPoint(deviceBounds.left(), y), QPoint(1, 0)),
                        coverage(QPoint(deviceBounds.right(), y), QPoint(-1, 0))};
                    // Sum antialiased coverage, allowing only 8-bit rasterizer rounding;
                    // counting nontransparent pixels alone misses partially clipped strokes.
                    const int expectedCoverage = qRound(width * dpr * 255);
                    for (const int edge : edges) {
                        if (std::abs(edge - expectedCoverage) > 4) {
                            std::cerr << "DPR=" << dpr << " size=" << size.width() << 'x'
                                      << size.height() << " origin=" << origin.x() << ','
                                      << origin.y() << " width=" << width << " coverage=" << edge
                                      << " expected=" << expectedCoverage << '\n';
                        }
                        require(std::abs(edge - expectedCoverage) <= 4,
                                "every action-row edge must retain the full border thickness, "
                                "including fractional scales and child origins");
                    }
                }
            }
        }
    }
}

shortcuts::GlobalShortcutRegistrationState
stateFor(shortcuts::GlobalShortcutStatus status,
         const QVector<shortcuts::GlobalShortcutBindingResult>& bindings) {
    shortcuts::GlobalShortcutRegistrationState state;
    state.action = shortcuts::GlobalShortcutAction::Screenshot;
    state.status = status;
    state.bindings = bindings;
    for (const shortcuts::GlobalShortcutBindingResult& result : bindings) {
        state.shortcuts.push_back(result.binding.portableText.isEmpty() ? binding(result.shortcut)
                                                                        : result.binding);
    }
    return state;
}

void keyDisplayUsesCanonicalLabels() {
    const auto scheme = styles::ThemeManager::instance().themeColorScheme();
    const auto metrics = styles::buildMainWindowComponentMetricToken(scheme);
    const QStringList cases{
        QStringLiteral("+"),     QStringLiteral("Ctrl++"),       QStringLiteral("Num+1"),
        QStringLiteral("Num++"), QStringLiteral("Shift+Shift"),  QStringLiteral("Period"),
        QStringLiteral("Comma"), QStringLiteral("Meta+Shift+S"),
    };
    for (const QString& portable : cases) {
        ShortcutKeyRowConfig config;
        config.title = QStringLiteral("Screenshot");
        config.shortcuts = {binding(portable), binding(QStringLiteral("F3"))};
        ShortcutKeyRow row(config, scheme.metricAlias, metrics);
        auto* button = row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutKeyButton"));
        // The legend renders through the same list formatting as the widget,
        // which drops bindings that do not parse (a bare "+" is not a valid
        // portable key on its own) instead of showing an empty alternative.
        require(button != nullptr &&
                    button->text() ==
                        shortcut_domain::formatShortcutListDisplayText(config.shortcuts),
                "settings key names and alternatives must retain their canonical display");
    }
}

void displayRefreshUpdatesTheSettingsRowAndOpenEditor() {
    const auto scheme = styles::ThemeManager::instance().themeColorScheme();
    ShortcutKeyRowConfig config;
    config.title = QStringLiteral("Screenshot");
    config.localCategory = Category::Screenshot;
    config.shortcuts = {binding(QStringLiteral("W"))};
    config.showRegistrationStatus = false;

    ShortcutKeyRow row(config, scheme.metricAlias,
                       styles::buildMainWindowComponentMetricToken(scheme));
    row.show();
    QApplication::processEvents();

    auto* shortcutButton =
        row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutKeyButton"));
    require(shortcutButton != nullptr, "the settings shortcut button must exist");
    shortcutButton->click();
    QApplication::processEvents();
    auto* modal = row.findChild<adqt::widgets::AdModal*>();
    require(modal != nullptr, "the shortcut editor must open");
    shortcut_domain::ShortcutDisplayServiceTestAccess::switchLayouts(
        Qt::Key_W, QStringLiteral("Z"), [&](const QString& legend) {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            auto* editorButton =
                row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutConfigKeyButton"));
            require(shortcutButton->text() == legend && editorButton &&
                        editorButton->text() == legend,
                    "the settings row and open editor must both follow the active layout");
        });
    modal->reject();
    QApplication::processEvents();
}

void unavailableShortcutsRemainVisibleInSettings() {
    const auto scheme = styles::ThemeManager::instance().themeColorScheme();
    ShortcutKeyRowConfig config;
    config.localCategory = Category::Screenshot;
    config.shortcuts = {shortcut_domain::unavailableForeignShortcut()};
    config.showRegistrationStatus = false;
    ShortcutKeyRow row(config, scheme.metricAlias,
                       styles::buildMainWindowComponentMetricToken(scheme));
    row.show();
    QApplication::processEvents();
    auto* button = row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutKeyButton"));
    require(button && button->text() == QStringLiteral("W (unavailable)"),
            "settings distinguish an unavailable saved shortcut from an unassigned one");
    button->click();
    QApplication::processEvents();
    auto* editor =
        row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutConfigKeyButton"));
    require(editor && editor->isEnabled() && editor->text() == button->text(),
            "an unavailable binding remains identifiable and editable");
    row.findChild<adqt::widgets::AdModal*>()->reject();
    QApplication::processEvents();
}

void statusPresentationUsesSemanticTokens() {
    const styles::ThemeColorScheme scheme = styles::ThemeManager::instance().themeColorScheme();
    const auto mainWindowMetric = styles::buildMainWindowComponentMetricToken(scheme);

    const shortcuts::GlobalShortcutBindingResult firstSuccess{
        QStringLiteral("Ctrl+Shift+1"),
        true,
        shortcuts::GlobalShortcutFailureReason::None,
        0,
        binding(QStringLiteral("Ctrl+Shift+1")),
    };
    const shortcuts::GlobalShortcutBindingResult secondSuccess{
        QStringLiteral("Ctrl+Shift+2"),
        true,
        shortcuts::GlobalShortcutFailureReason::None,
        0,
        binding(QStringLiteral("Ctrl+Shift+2")),
    };
    const auto registeredState =
        stateFor(shortcuts::GlobalShortcutStatus::Registered, {firstSuccess, secondSuccess});
    ShortcutKeyRowConfig config;
    config.title = QStringLiteral("Screenshot");
    config.shortcuts = registeredState.shortcuts;
    config.registrationState = registeredState;
    config.rowState = QStringLiteral("normal");
    config.useStableBorder = true;
    config.maxShortcutCount = 2;

    ShortcutKeyRow row(config, scheme.metricAlias, mainWindowMetric);
    row.resize(720, row.height());
    row.show();
    QApplication::processEvents();

    auto* const statusTrigger =
        row.findChild<InfoTooltipIcon*>(QStringLiteral("shortcutRegistrationStatusTooltipTrigger"));
    auto* const shortcutButton =
        row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutKeyButton"));
    require(statusTrigger != nullptr,
            "shortcut row should expose an inline status tooltip trigger");
    require(shortcutButton != nullptr, "shortcut row should expose its shortcut control");
    auto* const statusTooltip = statusTrigger->tooltipHost();
    require(statusTooltip != nullptr && statusTooltip->targetWidget() == statusTrigger &&
                statusTooltip->placement() == adqt::widgets::AdTooltip::Placement::Top &&
                statusTooltip->hoverOpenDelayMs() == 0,
            "the shared info tooltip should open above its icon without delay");
    require(statusTrigger->parentWidget() == shortcutButton,
            "the status trigger should be placed inside the shortcut button");
    require(!statusTrigger->isVisible(),
            "registered shortcuts should not display a tooltip trigger");
    require(shortcutButton->height() == scheme.metricAlias.controlHeight &&
                shortcutButton->minimumWidth() == 0,
            "the shortcut button should use the reference 32px control height without a fixed "
            "minimum width");
    require(shortcutButton->accentRole() == adqt::widgets::AdButton::AccentRole::Green,
            "registered shortcuts should use the reference green dashed-button role");
    require(statusTrigger->tooltipText().isEmpty(),
            "registered shortcuts should not display a tooltip");
    const int stableHeight = row.height();

    const shortcuts::GlobalShortcutBindingResult failed{
        QStringLiteral("Ctrl+Shift+2"),
        false,
        shortcuts::GlobalShortcutFailureReason::AlreadyInUse,
        1409,
        binding(QStringLiteral("Ctrl+Shift+2")),
    };
    row.setRegistrationState(
        stateFor(shortcuts::GlobalShortcutStatus::PartiallyRegistered, {firstSuccess, failed}));
    QApplication::processEvents();
    require(statusTrigger->isVisible() &&
                statusTrigger->property("statusColor").value<QColor>() ==
                    scheme.map.presetColorHover.value(QStringLiteral("orange"),
                                                      scheme.map.colorWarning),
            "partial state should use the reference orange dashed-button color");
    require(shortcutButton->accentRole() == adqt::widgets::AdButton::AccentRole::Orange,
            "partial registrations should use the reference orange dashed-button role");
    require(statusTrigger->tooltipText().contains(QStringLiteral("Some shortcuts")) &&
                statusTrigger->tooltipText().contains(QStringLiteral("Already used")),
            "partial state should display an explanatory tooltip");
    require(statusTrigger->geometry().left() > 0 &&
                statusTrigger->geometry().right() < shortcutButton->width(),
            "the tooltip trigger should sit inside the shortcut button after its text");
    require(statusTrigger->size() ==
                    QSize(scheme.metricAlias.fontSize, scheme.metricAlias.fontSize) &&
                statusTrigger->property("inlineGap").toInt() == scheme.metricAlias.marginXS,
            "the tooltip trigger should match the reference 14px icon and 8px Button gap");
    row.setRegistrationState(stateFor(shortcuts::GlobalShortcutStatus::Failed, {failed}));
    QApplication::processEvents();
    require(statusTrigger->property("statusColor").value<QColor>() == scheme.map.colorError,
            "failed state should use the antd danger color");
    require(shortcutButton->property("registrationStatus").toInt() ==
                static_cast<int>(shortcuts::GlobalShortcutStatus::Failed),
            "semantic state should also reach the shortcut control");
    require(shortcutButton->accentRole() == adqt::widgets::AdButton::AccentRole::Danger,
            "failed registrations should use the reference danger dashed-button role");
    require(row.height() == stableHeight, "status changes must not resize the shortcut row");

    const auto requireFullShortcutTextCapacity = [shortcutButton](const char* message) {
        const QString shortcutText = shortcutButton->text();
        const int requiredTextWidth = static_cast<int>(
            std::ceil(QFontMetricsF(shortcutButton->font()).horizontalAdvance(shortcutText)));

        shortcutButton->setText(QString(QChar(0x200B)));
        const int nonTextWidth = shortcutButton->sizeHint().width();
        shortcutButton->setText(QString(256, QLatin1Char('W')));
        const int maximumTextCapacity = shortcutButton->sizeHint().width() - nonTextWidth;
        shortcutButton->setText(shortcutText);

        const int expectedTextCapacity = std::min(requiredTextWidth, maximumTextCapacity);
        const int actualTextCapacity = shortcutButton->sizeHint().width() - nonTextWidth;

        if (actualTextCapacity < expectedTextCapacity) {
            std::cerr << "shortcut text capacity: required=" << requiredTextWidth
                      << ", expected=" << expectedTextCapacity << ", actual=" << actualTextCapacity
                      << '\n';
        }

        require(actualTextCapacity >= expectedTextCapacity, message);
    };

    const shortcuts::GlobalShortcutBindingResult ctrlF1{
        QStringLiteral("Ctrl+F1"),          true, shortcuts::GlobalShortcutFailureReason::None, 0,
        binding(QStringLiteral("Ctrl+F1")),
    };
    const shortcuts::GlobalShortcutBindingResult shortSecond{
        QStringLiteral("Ctrl+4"),          true, shortcuts::GlobalShortcutFailureReason::None, 0,
        binding(QStringLiteral("Ctrl+4")),
    };
    row.setRegistrationState(
        stateFor(shortcuts::GlobalShortcutStatus::Registered, {ctrlF1, shortSecond}));
    QApplication::processEvents();
    requireFullShortcutTextCapacity(
        "Ctrl+F1 / Ctrl+4 should receive enough width to avoid rounding-induced elision");

    const shortcuts::GlobalShortcutBindingResult numLockSecond{
        QStringLiteral("Num+NumLock"),
        true,
        shortcuts::GlobalShortcutFailureReason::None,
        0,
        binding(QStringLiteral("Num+NumLock")),
    };
    row.setRegistrationState(
        stateFor(shortcuts::GlobalShortcutStatus::Registered, {ctrlF1, numLockSecond}));
    QApplication::processEvents();
    requireFullShortcutTextCapacity(
        "Ctrl+F1 / Num NumLock should use the same precise width calculation");

    const shortcuts::GlobalShortcutBindingResult longFirst{
        QStringLiteral("Ctrl+Alt+Shift+Print"),          true,
        shortcuts::GlobalShortcutFailureReason::None,    0,
        binding(QStringLiteral("Ctrl+Alt+Shift+Print")),
    };
    const shortcuts::GlobalShortcutBindingResult longSecond{
        QStringLiteral("Ctrl+Alt+Shift+PageDown"),          true,
        shortcuts::GlobalShortcutFailureReason::None,       0,
        binding(QStringLiteral("Ctrl+Alt+Shift+PageDown")),
    };
    row.setRegistrationState(
        stateFor(shortcuts::GlobalShortcutStatus::Registered, {longFirst, longSecond}));
    row.resize(440, stableHeight);
    QApplication::processEvents();
    require(shortcutButton->geometry().right() < row.width(),
            "long shortcut labels should shrink and elide inside the row");

    shortcuts::GlobalShortcutRegistrationState unsetState;
    unsetState.action = shortcuts::GlobalShortcutAction::Screenshot;
    row.setRegistrationState(unsetState);
    QApplication::processEvents();
    require(!statusTrigger->isVisible() && statusTrigger->tooltipText().isEmpty(),
            "unset shortcuts should not display a registration tooltip trigger");
    require(shortcutButton->text() == QStringLiteral("Not set") &&
                shortcutButton->accentRole() == adqt::widgets::AdButton::AccentRole::Neutral,
            "unset global shortcuts must show Not set with neutral styling");
}

void disabledStatusPreservesKeysAndRetranslates() {
    const auto scheme = styles::ThemeManager::instance().themeColorScheme();
    const shortcuts::GlobalShortcutBindingResult released{
        QStringLiteral("Ctrl+Shift+1"),
        false,
        shortcuts::GlobalShortcutFailureReason::None,
        0,
        binding(QStringLiteral("Ctrl+Shift+1")),
    };
    ShortcutKeyRowConfig config;
    config.title = QStringLiteral("Screenshot");
    config.registrationState = stateFor(shortcuts::GlobalShortcutStatus::Disabled, {released});
    ShortcutKeyRow row(config, scheme.metricAlias,
                       styles::buildMainWindowComponentMetricToken(scheme));
    row.resize(720, row.height());
    row.show();
    QApplication::processEvents();

    auto* const shortcutButton =
        row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutKeyButton"));
    auto* const statusTrigger =
        row.findChild<InfoTooltipIcon*>(QStringLiteral("shortcutRegistrationStatusTooltipTrigger"));
    require(shortcutButton != nullptr && statusTrigger != nullptr,
            "disabled shortcuts must retain their settings control and status trigger");
    require(
        shortcutButton->text() == displayText(released.shortcut) && shortcutButton->isEnabled() &&
            shortcutButton->accentRole() == adqt::widgets::AdButton::AccentRole::Neutral &&
            shortcutButton->property("registrationStatus").toInt() ==
                static_cast<int>(shortcuts::GlobalShortcutStatus::Disabled) &&
            statusTrigger->property("statusColor").value<QColor>() == scheme.map.colorTextTertiary,
        "disabled shortcuts must preserve editable configured keys with neutral styling");
    require(
        statusTrigger->isVisible() &&
            statusTrigger->accessibleName() ==
                QStringLiteral("Global shortcut status: Temporarily disabled") &&
            statusTrigger->tooltipText().contains(QStringLiteral("released for use")) &&
            statusTrigger->tooltipText().contains(QStringLiteral("will be restored")) &&
            !statusTrigger->tooltipText().contains(QStringLiteral("Registration did not")) &&
            statusTrigger->accessibleDescription() == statusTrigger->tooltipText() &&
            shortcutButton->accessibleDescription() == statusTrigger->tooltipText(),
        "disabled status must explain released registrations through tooltip and accessibility");
    const QString sourceTooltip = statusTrigger->tooltipText();

    class DisabledTranslator final : public QTranslator {
      public:
        bool isEmpty() const override {
            return false;
        }

        QString translate(const char* context, const char* source, const char*,
                          int) const override {
            if (QByteArray(context) != QByteArrayLiteral("ShortcutKeyRow")) {
                return {};
            }
            if (QByteArray(source) == QByteArrayLiteral("Temporarily disabled")) {
                return QStringLiteral("Localized disabled status");
            }
            if (QByteArray(source) ==
                QByteArrayLiteral(
                    "This shortcut is temporarily disabled and released for use by "
                    "other applications. It will be restored when global shortcuts are "
                    "enabled and the focused window allows them")) {
                return QStringLiteral("Localized disabled explanation");
            }
            return {};
        }
    } translator;
    QCoreApplication::installTranslator(&translator);
    QApplication::processEvents();
    require(statusTrigger->accessibleName() ==
                    QStringLiteral("Global shortcut status: Localized disabled status") &&
                statusTrigger->tooltipText() == QStringLiteral("Localized disabled explanation") &&
                statusTrigger->accessibleDescription() == statusTrigger->tooltipText() &&
                shortcutButton->accessibleDescription() == statusTrigger->tooltipText() &&
                shortcutButton->text() == displayText(released.shortcut),
            "disabled status and explanation must retranslate without changing configured keys");
    QCoreApplication::removeTranslator(&translator);
    QApplication::processEvents();
    require(statusTrigger->accessibleName() ==
                    QStringLiteral("Global shortcut status: Temporarily disabled") &&
                statusTrigger->tooltipText() == sourceTooltip &&
                shortcutButton->accessibleDescription() == sourceTooltip,
            "disabled shortcut status must restore the source language after translator removal");

    auto registered = released;
    registered.registered = true;
    row.setRegistrationState(stateFor(shortcuts::GlobalShortcutStatus::Registered, {registered}));
    QApplication::processEvents();
    require(
        shortcutButton->accentRole() == adqt::widgets::AdButton::AccentRole::Green &&
            !statusTrigger->isVisible() && statusTrigger->tooltipText().isEmpty() &&
            statusTrigger->accessibleDescription().isEmpty() &&
            shortcutButton->accessibleDescription().isEmpty(),
        "restored shortcuts must clear their disabled explanation and restore registered styling");
}

void recorderAcceptsOnlyBackendSupportedShortcuts() {
    const styles::ThemeColorScheme scheme = styles::ThemeManager::instance().themeColorScheme();
    const auto mainWindowMetric = styles::buildMainWindowComponentMetricToken(scheme);

    QString lastValidatedShortcut;
    ShortcutKeyRowConfig config;
    config.allowModifierOnlyShift = true;
    config.localCategory = Category::Screenshot;
    config.title = QStringLiteral("Screenshot");
    config.maxShortcutCount = 2;
    config.shortcutValidator =
        [&lastValidatedShortcut](const shortcut_domain::ShortcutBinding& shortcut) {
            lastValidatedShortcut = shortcut.portableText;
            const bool supported = !shortcut.portableText.contains(QStringLiteral("F25")) &&
                                   !shortcut.portableText.contains(QStringLiteral("F9"));
            return shortcuts::GlobalShortcutValidationResult{
                shortcut.portableText,
                supported,
                supported ? shortcuts::GlobalShortcutFailureReason::None
                          : shortcuts::GlobalShortcutFailureReason::InvalidShortcut,
                shortcut,
            };
        };

    ShortcutKeyRow row(config, scheme.metricAlias, mainWindowMetric);
    QObject::connect(&row, &ShortcutKeyRow::shortcutsChanged, &row,
                     [&row](const shortcut_domain::ShortcutBindingList& selectedShortcuts) {
                         shortcuts::GlobalShortcutRegistrationState state;
                         state.action = shortcuts::GlobalShortcutAction::Screenshot;
                         state.shortcuts = selectedShortcuts;
                         row.setRegistrationState(state);
                     });
    row.resize(720, row.height());
    row.show();
    QApplication::processEvents();

    auto* shortcutButton =
        row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutKeyButton"));
    require(shortcutButton != nullptr, "shortcut control should open the recorder");
    shortcutButton->click();
    QApplication::processEvents();

    auto* configContent = row.findChild<QWidget*>(QStringLiteral("shortcutConfigContent"));
    auto* modal = row.findChild<adqt::widgets::AdModal*>();
    require(configContent != nullptr, "the shortcut recorder should be created");
    require(modal != nullptr && modal->acceptButton() != nullptr,
            "the recorder modal should exist");

    PhysicalKeyEvent unsupportedEvent(QEvent::KeyPress, Qt::Key_F25, Qt::ControlModifier);
    QCoreApplication::sendEvent(configContent, &unsupportedEvent);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QApplication::processEvents();

    auto* keyButton =
        row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutConfigKeyButton"));
    const auto* field = modal->contentWidget()->findChild<form_fields::FormField*>();
    require(keyButton && field &&
                keyButton->property("shortcutValidationState").toString() ==
                    QStringLiteral("invalid") &&
                keyButton->accentRole() == adqt::widgets::AdButton::AccentRole::Danger &&
                keyButton->busy() && !configContent->findChild<InfoTooltipIcon*>(),
            "a rejected key must keep recording with an error style and no info icon");
    require(
        keyButton->toolTip().isEmpty() &&
            keyButton->accessibleDescription().contains(QStringLiteral("screenshot shortcut")) &&
            field->item()->errorMessages() == QStringList{keyButton->accessibleDescription()},
        "a rejected key must expose the same reason inline and to screen readers");
    require(!modal->acceptButton()->isEnabled(),
            "the modal must not commit while the active recording is invalid");

    PhysicalKeyEvent supportedNumpadEvent(QEvent::KeyPress, Qt::Key_1, Qt::KeypadModifier);
    QCoreApplication::sendEvent(configContent, &supportedNumpadEvent);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QApplication::processEvents();

    keyButton = row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutConfigKeyButton"));
    require(keyButton != nullptr, "recorder controls should rebuild");
    require(lastValidatedShortcut == QStringLiteral("Num+1"),
            "the recorder should preserve the keypad modifier sent to backend validation");
    require(keyButton->text() == displayText(QStringLiteral("Num+1")),
            "a keypad digit should not be displayed as a modifier combination");
    require(keyButton->property("shortcutValidationState").toString() == QStringLiteral("valid") &&
                keyButton->accentRole() == adqt::widgets::AdButton::AccentRole::Success &&
                keyButton->busy() && field->item()->errorMessages().isEmpty() &&
                keyButton->accessibleDescription().isEmpty() && modal->acceptButton()->isEnabled(),
            "a valid replacement must show success, clear the error and enable saving");

    PhysicalKeyEvent numpadPlusEvent(QEvent::KeyPress, Qt::Key_Plus, Qt::KeypadModifier);
    QCoreApplication::sendEvent(configContent, &numpadPlusEvent);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QApplication::processEvents();

    keyButton = row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutConfigKeyButton"));
    require(keyButton != nullptr, "numpad plus should rebuild recorder controls");
    require(lastValidatedShortcut == QStringLiteral("Num++"),
            "the recorder should preserve a keypad plus for backend validation");
    require(keyButton->text() == displayText(QStringLiteral("Num++")),
            "a keypad plus should not be displayed as two shortcut separators");

    PhysicalKeyEvent shiftEvent(QEvent::KeyPress, Qt::Key_Shift, Qt::ShiftModifier);
    QCoreApplication::sendEvent(configContent, &shiftEvent);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QApplication::processEvents();

    keyButton = row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutConfigKeyButton"));
    require(keyButton != nullptr && lastValidatedShortcut == QStringLiteral("Shift") &&
                keyButton->text() == displayText(QStringLiteral("Shift")) &&
                modal->acceptButton()->isEnabled(),
            "a bare Shift key must validate and display as Shift without a duplicated modifier");

    modal->acceptButton()->click();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QApplication::processEvents();
    require(
        shortcutButton->text() == displayText(QStringLiteral("Shift")),
        "the outer shortcut control must display a committed bare Shift key without duplication");
}

void guideShortcutRecorderAcceptsStandaloneAlt() {
    const auto scheme = styles::ThemeManager::instance().themeColorScheme();
    ShortcutKeyRowConfig config;
    config.title = QStringLiteral("Toggle guides");
    config.localCategory = Category::Screenshot;
    config.allowModifierOnlyAlt = true;
    config.shortcutValidator = [](const auto& candidate) {
        return shortcuts::GlobalShortcutValidationResult{
            candidate.portableText, true, shortcuts::GlobalShortcutFailureReason::None, candidate};
    };
    ShortcutKeyRow row(config, scheme.metricAlias,
                       styles::buildMainWindowComponentMetricToken(scheme));
    shortcut_domain::ShortcutBindingList saved;
    QObject::connect(&row, &ShortcutKeyRow::shortcutsChanged, &row,
                     [&saved](const auto& bindings) { saved = bindings; });
    row.show();
    QApplication::processEvents();
    auto* shortcutButton =
        row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutKeyButton"));
    require(shortcutButton != nullptr, "guide shortcut editor must be available");
    shortcutButton->click();
    QApplication::processEvents();
    auto* content = row.findChild<QWidget*>(QStringLiteral("shortcutConfigContent"));
    auto* modal = row.findChild<adqt::widgets::AdModal*>();
    require(content != nullptr && modal != nullptr, "guide recorder must open");

    PhysicalKeyEvent altPress(QEvent::KeyPress, Qt::Key_Alt, Qt::AltModifier);
    QCoreApplication::sendEvent(content, &altPress);
    require(!modal->acceptButton()->isEnabled(),
            "Alt press must wait for a standalone release before recording");
    PhysicalKeyEvent altRelease(QEvent::KeyRelease, Qt::Key_Alt, Qt::NoModifier);
    QCoreApplication::sendEvent(content, &altRelease);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QApplication::processEvents();
    require(modal->acceptButton()->isEnabled(),
            "standalone Alt release must become a valid guide shortcut");
    modal->acceptButton()->click();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QApplication::processEvents();
    require(portableText(saved) == QStringList{QStringLiteral("Alt")},
            "guide shortcut recorder must save standalone Alt");
}

void recorderCapturesPhysicalKeysAndRejectsPhysicalDuplicates() {
#ifdef Q_OS_WIN
    constexpr auto platform = shortcut_domain::ShortcutPlatform::Windows;
    constexpr quint32 c = 0x2e;
    constexpr quint32 q = 0x10;
#else
    constexpr auto platform = shortcut_domain::ShortcutPlatform::MacOS;
    constexpr quint32 c = 8;
    constexpr quint32 q = 12;
#endif
    const styles::ThemeColorScheme scheme = styles::ThemeManager::instance().themeColorScheme();
    ShortcutKeyRowConfig config;
    config.title = QStringLiteral("Screenshot");
    config.maxShortcutCount = 2;
    config.localCategory = Category::Screenshot;
    shortcut_domain::ShortcutBinding existing{QStringLiteral("Ctrl+C")};
    existing.physicalKeys.insert(platform, c);
    auto reserved = existing;
    reserved.portableText = QStringLiteral("Ctrl+Q");
    const auto allowed = [](QStringView key, const auto& binding) {
        return shortcut_domain::canvasShortcutAllowed(key,
                                                      shortcut_domain::resolveShortcut(binding));
    };
    require(!allowed(u"screenshot_shortcuts/print", reserved) &&
                allowed(u"screenshot_shortcuts/copy_to_clipboard", reserved),
            "physical C must remain reserved for copy regardless of its recorded legend");
    reserved.portableText = QStringLiteral("Ctrl+C");
    reserved.physicalKeys[platform] = q;
    require(allowed(u"screenshot_shortcuts/print", reserved),
            "a C legend at physical Q must not reserve the copy position");
    require(allowed(u"screenshot_shortcuts/print",
                    shortcut_domain::ShortcutBinding{QStringLiteral("Num+.")}),
            "the keypad decimal key must remain distinct from the reserved period key");

    config.shortcuts = {existing};
    int validations = 0;
    shortcut_domain::ShortcutBinding captured;
    config.shortcutValidator = [&](const shortcut_domain::ShortcutBinding& shortcut) {
        ++validations;
        captured = shortcut;
        return shortcuts::GlobalShortcutValidationResult{
            shortcut.portableText, true, shortcuts::GlobalShortcutFailureReason::None, shortcut};
    };
    ShortcutKeyRow row(config, scheme.metricAlias,
                       styles::buildMainWindowComponentMetricToken(scheme));
    row.show();
    row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutKeyButton"))->click();
    QApplication::processEvents();
    auto* content = row.findChild<QWidget*>(QStringLiteral("shortcutConfigContent"));
    auto* add = row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutConfigAddButton"));
    require(content != nullptr && add != nullptr, "physical shortcut recorder must open");
    add->click();
    QApplication::processEvents();

    PhysicalKeyEvent duplicate(QEvent::KeyPress, Qt::Key_Q, Qt::ControlModifier, c, c, 0);
    QCoreApplication::sendEvent(content, &duplicate);
    QApplication::processEvents();
    const auto keyButtons =
        row.findChildren<adqt::widgets::AdButton*>(QStringLiteral("shortcutConfigKeyButton"));
    const auto recording = std::find_if(keyButtons.cbegin(), keyButtons.cend(),
                                        [](const auto* button) { return button->busy(); });
    auto* keyButton = recording == keyButtons.cend() ? nullptr : *recording;
    require(validations == 0 && keyButton != nullptr && keyButton->busy() &&
                keyButton->property("shortcutValidationState").toString() ==
                    QStringLiteral("invalid"),
            "runtime-identical physical positions must be rejected before backend validation");

    PhysicalKeyEvent replacement(QEvent::KeyPress, Qt::Key_Q, Qt::ControlModifier, q, q, 0);
    QCoreApplication::sendEvent(content, &replacement);
    QApplication::processEvents();
    require(validations == 1 && captured.physicalKeys.value(platform) == q,
            "recording must replace the binding and attach the current physical key");
}

void globalShortcutInfoDismissalPersists(const QString& devicePath) {
    using namespace adqt::widgets;
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    const auto scheme = styles::ThemeManager::instance().themeColorScheme();
    const auto metric = styles::buildMainWindowComponentMetricToken(scheme);
    for (const bool restarted : {false, true}) {
        if (restarted) {
            storage.shutdown();
            require(storage.initialize({devicePath, devicePath, 60000}).success,
                    "reopen storage on the same device");
        }
        ShortcutKeyRowConfig config;
        config.title = restarted ? QStringLiteral("Pin window") : QStringLiteral("Screenshot");
        ShortcutKeyRow row(config, scheme.metricAlias, metric);
        row.show();
        row.findChild<AdButton*>(QStringLiteral("shortcutKeyButton"))->click();
        QApplication::processEvents();
        auto* modal = row.findChild<AdModal*>();
        auto* alert = row.findChild<AdAlert*>(QStringLiteral("globalShortcutInfoAlert"));
        require(modal && modal->isOpen() && (alert != nullptr) == !restarted,
                "one dismissal must hide the alert for other global actions after restart");
        if (alert) {
            auto* close = alert->findChild<QAbstractButton*>(QStringLiteral("ad-alert-close"));
            require(close && close->isVisible(), "the alert must have a visible close button");
            close->click();
            require(alert->isHidden() && modal->isOpen() &&
                        !snow_shot::storage::ScreenshotSettings()
                             .scrollingInterfacePromptAcknowledged(),
                    "closing the alert must leave the editor open and unrelated prompts unchanged");
        }
        modal->reject();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
}

void globalRecorderRestoresRegistrationOnEveryExitPath() {
    enum class Exit { Accept, Cancel, Navigate, Hide, Close, Destroy };
    for (const Exit exit :
         {Exit::Accept, Exit::Cancel, Exit::Navigate, Exit::Hide, Exit::Close, Exit::Destroy}) {
        const styles::ThemeColorScheme scheme = styles::ThemeManager::instance().themeColorScheme();
        int suspensions = 0;
        int resumptions = 0;
        quint64 resumedToken = 0;
        ShortcutKeyRowConfig config;
        config.title = QStringLiteral("Screenshot");
        config.shortcuts = {binding(QStringLiteral("F3"))};
        config.suspendGlobalShortcuts = [&] {
            ++suspensions;
            return quint64{71};
        };
        config.resumeGlobalShortcuts = [&](quint64 token) {
            ++resumptions;
            resumedToken = token;
        };
        auto row = std::make_unique<ShortcutKeyRow>(
            config, scheme.metricAlias, styles::buildMainWindowComponentMetricToken(scheme));
        row->show();
        row->findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutKeyButton"))->click();
        QApplication::processEvents();
        auto* modal = row->findChild<adqt::widgets::AdModal*>();
        require(modal != nullptr && suspensions == 1 && resumptions == 0,
                "opening a global recorder must suspend native registrations once");
        switch (exit) {
        case Exit::Accept:
            modal->acceptButton()->click();
            break;
        case Exit::Cancel:
            modal->rejectButton()->click();
            break;
        case Exit::Navigate: {
            auto* alert = row->findChild<adqt::widgets::AdAlert*>();
            auto* message = alert ? qobject_cast<QLabel*>(alert->textWidget()) : nullptr;
            require(message, "global shortcuts must offer a link to application shortcuts");
            int navigations = 0;
            QObject::connect(row.get(), &ShortcutKeyRow::applicationShortcutsRequested, modal,
                             [&] { ++navigations; });
            message->setFocus(Qt::TabFocusReason);
            QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
            QCoreApplication::sendEvent(message, &enter);
            require(navigations == 1 && resumptions == 1 && !modal->isOpen(),
                    "keyboard navigation must close the editor and resume registrations");
            break;
        }
        case Exit::Hide:
            modal->setOpen(false);
            break;
        case Exit::Close:
            modal->close();
            break;
        case Exit::Destroy:
            row.reset();
            break;
        }
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QApplication::processEvents();
        require(resumptions == 1 && resumedToken == 71,
                "every recorder exit path must restore the exact suspension token once");
        row.reset();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QApplication::processEvents();
        require(resumptions == 1,
                "deferred modal cleanup must not resume registrations a second time");
    }
}

void globalRecorderSuspensionSurvivesTransientModalHide() {
    const styles::ThemeColorScheme scheme = styles::ThemeManager::instance().themeColorScheme();
    int resumptions = 0;
    ShortcutKeyRowConfig config;
    config.title = QStringLiteral("Screenshot");
    config.shortcuts = {binding(QStringLiteral("F3"))};
    config.suspendGlobalShortcuts = [] { return quint64{71}; };
    config.resumeGlobalShortcuts = [&](quint64) { ++resumptions; };
    auto row = std::make_unique<ShortcutKeyRow>(
        config, scheme.metricAlias, styles::buildMainWindowComponentMetricToken(scheme));
    row->show();
    row->findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutKeyButton"))->click();
    QApplication::processEvents();
    auto* modal = row->findChild<adqt::widgets::AdModal*>();
    auto* content = row->findChild<QWidget*>(QStringLiteral("shortcutConfigContent"));
    require(modal != nullptr && content != nullptr && modal->isOpen() && resumptions == 0,
            "the global recorder must hold its suspension while the modal is open");

    // The modal and its content can receive Hide events while the dialog is
    // still opening; the queued resume must re-check the recorder and keep
    // the native registrations suspended.
    QHideEvent transientHide;
    QCoreApplication::sendEvent(modal, &transientHide);
    QCoreApplication::sendEvent(content, &transientHide);
    QApplication::processEvents();
    require(resumptions == 0,
            "a transient recorder hide must not restore native registrations early");

    modal->rejectButton()->click();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QApplication::processEvents();
    require(resumptions == 1,
            "closing the transiently hidden recorder must restore the suspension exactly once");
    row.reset();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QApplication::processEvents();
    require(resumptions == 1,
            "deferred cleanup after a transient hide must not resume a second time");
}

void printScreenReleaseFollowsPlatformPolicy() {
    const styles::ThemeColorScheme scheme = styles::ThemeManager::instance().themeColorScheme();
    const auto mainWindowMetric = styles::buildMainWindowComponentMetricToken(scheme);
    QString lastValidatedShortcut;
    shortcut_domain::ShortcutBindingList savedShortcuts;
    ShortcutKeyRowConfig config;
    config.title = QStringLiteral("Screenshot");
    config.shortcutValidator = [&](const shortcut_domain::ShortcutBinding& shortcut) {
        lastValidatedShortcut = shortcut.portableText;
        return shortcuts::GlobalShortcutValidationResult{
            shortcut.portableText, true, shortcuts::GlobalShortcutFailureReason::None, shortcut};
    };
    ShortcutKeyRow row(config, scheme.metricAlias, mainWindowMetric);
    QObject::connect(
        &row, &ShortcutKeyRow::shortcutsChanged, &row,
        [&](const shortcut_domain::ShortcutBindingList& selected) { savedShortcuts = selected; });
    row.show();
    row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutKeyButton"))->click();
    QApplication::processEvents();

    auto* content = row.findChild<QWidget*>(QStringLiteral("shortcutConfigContent"));
    auto* modal = row.findChild<adqt::widgets::AdModal*>();
    require(content != nullptr && modal != nullptr, "the shortcut recorder must open");
    PhysicalKeyEvent release(QEvent::KeyRelease, Qt::Key_Print, Qt::ControlModifier);
    QCoreApplication::sendEvent(content, &release);
    QApplication::processEvents();
#ifdef Q_OS_WIN
    require(lastValidatedShortcut == QStringLiteral("Ctrl+Print") &&
                modal->acceptButton()->isEnabled() && savedShortcuts.isEmpty(),
            "a Print Screen release without a press must record its modifiers through validation");
    modal->acceptButton()->click();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QApplication::processEvents();
    require(portableText(savedShortcuts) == QStringList{QStringLiteral("Ctrl+Print")},
            "OK must persist the recorded Print Screen combination as portable text");
#else
    // Release-only Print Screen synthesis belongs to the Windows native
    // recorder. macOS must not manufacture a binding from this release.
    require(lastValidatedShortcut.isEmpty() && !modal->acceptButton()->isEnabled() &&
                savedShortcuts.isEmpty(),
            "non-Windows recorders must ignore a Print Screen release without a press");
    modal->reject();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QApplication::processEvents();
    require(savedShortcuts.isEmpty(), "canceling an empty recording must not save a shortcut");
#endif
}

class PrintScreenRecordingSession {
  public:
    explicit PrintScreenRecordingSession(
        std::optional<Category> scope = std::nullopt, const QStringList& initialShortcuts = {},
        ShortcutKeyRowConfig::RemovalValidator removalValidator = {}) {
        const auto scheme = styles::ThemeManager::instance().themeColorScheme();
        ShortcutKeyRowConfig config;
        config.title = QStringLiteral("Screenshot");
        config.localCategory = scope;
        config.removalValidator = std::move(removalValidator);
        globalShortcut = !scope;
        config.allowModifierOnlyShift =
            scope == Category::Screenshot || scope == Category::General ||
            scope == Category::ImageRecognition || scope == Category::ScreenRecording;
        config.shortcuts = bindings(initialShortcuts);
        config.shortcutValidator = [this](const shortcut_domain::ShortcutBinding& shortcut) {
            validated.push_back(shortcut.portableText);
            return shortcuts::GlobalShortcutValidationResult{
                shortcut.portableText, supported,
                supported ? shortcuts::GlobalShortcutFailureReason::None
                          : shortcuts::GlobalShortcutFailureReason::AlreadyInUse,
                shortcut};
        };
        row = std::make_unique<ShortcutKeyRow>(config, scheme.metricAlias,
                                               styles::buildMainWindowComponentMetricToken(scheme));
        QObject::connect(
            row.get(), &ShortcutKeyRow::shortcutsChanged, row.get(),
            [this](const shortcut_domain::ShortcutBindingList& selected) { saved = selected; });
        row->show();
        open();
    }

    void open() {
        row->findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutKeyButton"))->click();
        flush();
        content = row->findChild<QWidget*>(QStringLiteral("shortcutConfigContent"));
        modal = row->findChild<adqt::widgets::AdModal*>();
        require(content != nullptr && modal != nullptr, "the Print Screen recorder must open");
        const int listIndex = globalShortcut ? 1 : 0;
        require(content->layout() && content->layout()->count() == listIndex + 2 &&
                    (!globalShortcut || qobject_cast<adqt::widgets::AdAlert*>(
                                            content->layout()->itemAt(0)->widget())) &&
                    content->layout()->itemAt(listIndex)->layout() != nullptr &&
                    content->layout()->itemAt(listIndex + 1)->widget() ==
                        row->findChild<adqt::widgets::AdButton*>(
                            QStringLiteral("shortcutConfigAddButton")),
                "only global recorders show an alert before the binding list and add button");
    }

    static void flush() {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QApplication::processEvents();
    }

    void key(QEvent::Type type, int key, Qt::KeyboardModifiers modifiers, bool repeat = false) {
        PhysicalKeyEvent event(type, key, modifiers, {}, repeat);
        QCoreApplication::sendEvent(content, &event);
    }

    QStringList validated;
    shortcut_domain::ShortcutBindingList saved;
    bool supported = true;
    bool globalShortcut = false;
    std::unique_ptr<ShortcutKeyRow> row;
    QWidget* content = nullptr;
    adqt::widgets::AdModal* modal = nullptr;
};

void deletingShortcutsWhileRecordingKeepsTheCorrectDraftRow() {
    using adqt::widgets::AdButton;
    PrintScreenRecordingSession session(Category::Screenshot, {QStringLiteral("F3")});
    auto* add = session.content->findChild<AdButton*>(QStringLiteral("shortcutConfigAddButton"));
    add->click();
    session.flush();
    const auto removeButtons = [&] {
        return session.content->findChildren<AdButton*>(
            QStringLiteral("shortcutConfigDeleteButton"));
    };
    const auto checkAccents = [&](AdButton::AccentRole recordingAccent) {
        const auto keys =
            session.content->findChildren<AdButton*>(QStringLiteral("shortcutConfigKeyButton"));
        require(keys.size() == 2 && keys.first()->accentRole() == AdButton::AccentRole::Neutral &&
                    keys.last()->accentRole() == recordingAccent,
                "only the active shortcut should reflect the recording state");
    };
    checkAccents(AdButton::AccentRole::Primary);
    require(removeButtons().size() == 2 && !session.modal->acceptButton()->isEnabled(),
            "an empty second recording can be discarded without saving");
    removeButtons().last()->click();
    session.flush();
    require(session.modal->acceptButton()->isEnabled() && QWidget::keyboardGrabber() == nullptr &&
                session.saved.isEmpty(),
            "discarding the empty row restores the previous draft and releases input");
    add->click();
    session.key(QEvent::KeyPress, Qt::Key_F4, Qt::NoModifier);
    session.flush();
    checkAccents(AdButton::AccentRole::Success);
    const auto rows = session.content->findChildren<QWidget*>(QStringLiteral("shortcutConfigRow"));
    require(rows.size() == 2 && removeButtons().size() == 2 &&
                rows.last()->findChildren<AdButton*>().size() == 2,
            "a valid recording has only the key and delete controls");
    removeButtons().first()->click();
    session.flush();
    session.key(QEvent::KeyPress, Qt::Key_F5, Qt::NoModifier);
    session.flush();
    require(session.saved.isEmpty() && session.modal->acceptButton()->isEnabled(),
            "deleting the first row must leave the other recording editable");
    session.modal->acceptButton()->click();
    session.flush();
    require(portableText(session.saved) == QStringList{QStringLiteral("F5")},
            "the updated second shortcut must now be the only saved binding");
}

void rejectedRemovalKeepsTheShortcutDraftOpen() {
    const shortcuts::ShortcutRemovalConflict conflict{{"SettingsCatalog", "Text recognition"},
                                                      {"SettingsCatalog", "Text translation"},
                                                      binding(QStringLiteral("W"))};
    int validations = 0;
    PrintScreenRecordingSession session(
        Category::Screenshot, {QStringLiteral("W")}, [&](const auto& next) {
            ++validations;
            return next.isEmpty() ? std::optional{conflict} : std::nullopt;
        });
    auto* remove = session.content->findChild<adqt::widgets::AdButton*>(
        QStringLiteral("shortcutConfigDeleteButton"));
    require(remove, "an existing shortcut can be removed");
    remove->click();
    session.flush();
    session.modal->acceptButton()->click();
    QApplication::processEvents();
    const auto* field = session.modal->contentWidget()->findChild<form_fields::FormField*>();
    require(session.modal->isOpen() && field && field->feedbackLabel() &&
                field->feedbackLabel()->text().contains(conflict.message()),
            "a conflict on the released shortcut leaves the draft and explanation visible");
    shortcut_domain::ShortcutDisplayServiceTestAccess::switchLayouts(
        Qt::Key_W, QStringLiteral("Z"), [&](const QString& legend) {
            session.flush();
            require(field->feedbackLabel()->isVisible() &&
                        field->feedbackLabel()->text().endsWith(legend) && validations == 1,
                    "the removal error follows the keyboard layout without revalidating");
        });

    ShortcutTranslator translator;
    QCoreApplication::installTranslator(&translator);
    QEvent languageChange(QEvent::LanguageChange);
    QCoreApplication::sendEvent(field->viewWidget(), &languageChange);
    session.flush();
    require(field->feedbackLabel()->isVisible() &&
                field->feedbackLabel()->text().contains(QStringLiteral("Translated recognition")) &&
                validations == 1 && session.saved.isEmpty() &&
                field->value().value<shortcut_domain::ShortcutBindingList>().isEmpty(),
            "language changes retranslate the removal error without touching the draft");
    QCoreApplication::removeTranslator(&translator);
    session.flush();

    auto* add = session.content->findChild<adqt::widgets::AdButton*>(
        QStringLiteral("shortcutConfigAddButton"));
    require(add && add->isEnabled(), "a rejected removal must leave the draft editable");
    add->click();
    session.key(QEvent::KeyPress, Qt::Key_W, Qt::NoModifier);
    session.flush();
    require(field->item()->errorMessages().isEmpty() && session.modal->acceptButton()->isEnabled(),
            "restoring the released key clears the removal error");
    session.modal->acceptButton()->click();
    session.flush();
    require(validations == 2 && portableText(session.saved) == QStringList{QStringLiteral("W")},
            "confirmation validates and saves the corrected draft");
}

void printScreenRecordingPreservesEventOrderAndLifecycle() {
    PrintScreenRecordingSession session;
#ifdef Q_OS_WIN
    session.key(QEvent::KeyPress, Qt::Key_Print, Qt::ControlModifier);
    session.key(QEvent::KeyPress, Qt::Key_Print, Qt::ControlModifier, true);
    session.key(QEvent::KeyRelease, Qt::Key_Print, Qt::NoModifier);
    session.flush();
    require(session.validated == QStringList{QStringLiteral("Ctrl+Print")},
            "Print Screen repeats and releases must not overwrite the original modifier snapshot");

    session.key(QEvent::KeyRelease, Qt::Key_Print, Qt::AltModifier);
    session.key(QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier);
    session.flush();
    require(session.validated.last() == QStringLiteral("Ctrl+A") && session.validated.size() == 2,
            "a queued Print Screen capture must not overwrite a later ordinary key");

    session.key(QEvent::KeyRelease, Qt::Key_Print, Qt::AltModifier);
    session.key(QEvent::KeyRelease, Qt::Key_Print, Qt::ControlModifier | Qt::ShiftModifier);
    session.flush();
    require(session.validated.last() == QStringLiteral("Ctrl+Shift+Print") &&
                session.validated.size() == 3,
            "the latest Print Screen combination must win when captures are queued together");

    const qsizetype beforeDeactivation = session.validated.size();
    session.key(QEvent::KeyRelease, Qt::Key_Print, Qt::NoModifier);
    QEvent deactivate(QEvent::WindowDeactivate);
    QCoreApplication::sendEvent(session.content->window(), &deactivate);
    session.flush();
    require(session.validated.size() == beforeDeactivation,
            "losing window activation must invalidate pending captures");
    QEvent activate(QEvent::WindowActivate);
    QCoreApplication::sendEvent(session.content->window(), &activate);

    session.supported = false;
    session.key(QEvent::KeyRelease, Qt::Key_SysReq, Qt::AltModifier);
    session.flush();
    require(session.validated.last() == QStringLiteral("Alt+Print") &&
                !session.modal->acceptButton()->isEnabled() && session.saved.isEmpty(),
            "Alt+SysReq must normalize to Print Screen and respect validator rejection");
    session.supported = true;
    session.key(QEvent::KeyRelease, Qt::Key_Print, Qt::ControlModifier);
    session.flush();
    require(session.modal->acceptButton()->isEnabled(),
            "recording must recover after a rejected combination");

    const qsizetype beforeCancel = session.validated.size();
    session.key(QEvent::KeyRelease, Qt::Key_Print, Qt::MetaModifier);
    session.modal->reject();
    session.flush();
    require(session.saved.isEmpty() && session.validated.size() == beforeCancel,
            "Cancel must discard saved and queued Print Screen captures");
    session.open();
    session.key(QEvent::KeyRelease, Qt::Key_Print, Qt::MetaModifier | Qt::ShiftModifier);
    session.flush();
    session.modal->acceptButton()->click();
    session.flush();
    require(portableText(session.saved) == QStringList{QStringLiteral("Meta+Shift+Print")},
            "a new recording session must preserve Windows-key combinations independently");
#else
    session.key(QEvent::KeyRelease, Qt::Key_Print, Qt::AltModifier);
    session.flush();
    require(session.validated.isEmpty(), "a release cannot start a native macOS recording");
    session.key(QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier);
    session.key(QEvent::KeyRelease, Qt::Key_Print, Qt::AltModifier);
    session.flush();
    require(session.validated == QStringList{QStringLiteral("Ctrl+A")},
            "an unrelated release must not replace the physical key being recorded");
    session.modal->reject();
    session.flush();
    require(session.saved.isEmpty(), "Cancel must discard the physical binding");
    session.open();
    session.key(QEvent::KeyPress, Qt::Key_C, Qt::ControlModifier);
    session.flush();
    session.modal->acceptButton()->click();
    session.flush();
    require(portableText(session.saved) == QStringList{QStringLiteral("Ctrl+C")} &&
                session.saved.first().physicalKeys.value(shortcut_domain::ShortcutPlatform::MacOS,
                                                         128) == 8,
            "a new recording session must save the new physical position");
#endif
}

void applicationEnterRecorderUnifiesBothKeys() {
#ifdef Q_OS_WIN
    using Policy = shortcut_domain::ShortcutPolicy;
    const auto all = QStringLiteral("Meta+Ctrl+Alt+Shift+");
    require(
        displayText(all + QStringLiteral("F8")) == QStringLiteral("Win+Ctrl+Alt+Shift+F8") &&
            displayText(all + QStringLiteral("Return")) ==
                QStringLiteral("Win+Ctrl+Alt+Shift+Enter") &&
            shortcut_domain::formatShortcutDisplayText({all + QStringLiteral("Num+Enter")},
                                                       Policy::Application) ==
                QStringLiteral("Win+Ctrl+Alt+Shift+Enter") &&
            displayText(QStringLiteral("Num+Enter")) == QStringLiteral("Num+Enter") &&
            displayText(QStringLiteral("Meta++")) == QStringLiteral("Win++") &&
            displayText(QStringLiteral("Num++")) == QStringLiteral("Num++"),
        "Windows shortcut legends keep the main key, native keypad and platform modifier order");
#endif
    for (const auto scope :
         {Category::General, Category::Screenshot, Category::ImageRecognition, Category::Annotation,
          Category::PinToScreen, Category::ScreenRecording}) {
        for (const bool keypad : {false, true}) {
            PrintScreenRecordingSession session(scope);
            session.key(QEvent::KeyPress, keypad ? Qt::Key_Enter : Qt::Key_Return,
                        keypad ? Qt::KeypadModifier : Qt::NoModifier);
            session.flush();
            auto* recorded = session.row->findChild<adqt::widgets::AdButton*>(
                QStringLiteral("shortcutConfigKeyButton"));
            require(session.validated == QStringList{QStringLiteral("Enter")} && recorded &&
                        recorded->text() == QStringLiteral("Enter"),
                    "every application recorder must capture and show both keys as Enter");
            session.modal->acceptButton()->click();
            session.flush();
            require(portableText(session.saved) == QStringList{QStringLiteral("Enter")},
                    "application recording must persist the canonical Enter binding");
        }
    }

    PrintScreenRecordingSession duplicate(Category::Screenshot, {QStringLiteral("Return")});
    auto* saved = duplicate.row->findChild<adqt::widgets::AdButton*>(
        QStringLiteral("shortcutConfigKeyButton"));
    require(saved && saved->text() == QStringLiteral("Enter"),
            "legacy Return bindings must display as Enter in the editor");
    duplicate.row->findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutConfigAddButton"))
        ->click();
    duplicate.key(QEvent::KeyPress, Qt::Key_Enter, Qt::KeypadModifier);
    duplicate.flush();
    const auto* field = duplicate.modal->contentWidget()->findChild<form_fields::FormField*>();
    const auto feedback = field->item()->errorMessages().join(QLatin1Char(' '));
    require(!duplicate.modal->acceptButton()->isEnabled() &&
                feedback.contains(QStringLiteral("Enter")) &&
                !feedback.contains(QStringLiteral("Num")),
            "keypad Enter must conflict with an existing Return and use the unified label");
    duplicate.modal->reject();
    duplicate.flush();

    for (const auto combination :
         {QKeyCombination(Qt::Key_Return), QKeyCombination(Qt::KeypadModifier, Qt::Key_Enter)}) {
        PrintScreenRecordingSession global;
        global.key(QEvent::KeyPress, combination.key(), combination.keyboardModifiers());
        global.flush();
        require(global.validated ==
                    QStringList{QKeySequence(combination).toString(QKeySequence::PortableText)},
                "global hotkey recording must preserve Enter key distinctions");
        global.modal->reject();
        global.flush();
    }
}

#ifdef Q_OS_WIN
bool sendNativeRecorderMessage(QWidget* window, UINT message, Qt::KeyboardModifiers modifiers,
                               WPARAM key = VK_SNAPSHOT, LPARAM flags = 0, DWORD timestamp = 0) {
    std::array<BYTE, 256> savedState{};
    require(GetKeyboardState(savedState.data()) != FALSE, "keyboard state must be readable");
    std::array<BYTE, 256> state{};
    state[VK_CONTROL] = modifiers.testFlag(Qt::ControlModifier) ? 0x80 : 0;
    state[VK_SHIFT] = modifiers.testFlag(Qt::ShiftModifier) ? 0x80 : 0;
    state[VK_MENU] = modifiers.testFlag(Qt::AltModifier) ? 0x80 : 0;
    state[VK_RWIN] = modifiers.testFlag(Qt::MetaModifier) ? 0x80 : 0;
    require(SetKeyboardState(state.data()) != FALSE, "test keyboard state must be applied");
    MSG native{};
    native.hwnd = reinterpret_cast<HWND>(window->winId());
    native.message = message;
    native.wParam = key;
    native.lParam = flags;
    native.time = timestamp;
    qintptr result = -1;
    const bool consumed = QAbstractEventDispatcher::instance()->filterNativeEvent(
        QByteArrayLiteral("windows_generic_MSG"), &native, &result);
    require(SetKeyboardState(savedState.data()) != FALSE, "keyboard state must be restored");
    require(!consumed || result == 0, "handled native keys must return a defined Windows result");
    return consumed;
}
#endif

void localShortcutRecordersUseOnlyNormalKeyEvents() {
    for (const Category scope :
         {Category::General, Category::Screenshot, Category::ImageRecognition, Category::Annotation,
          Category::PinToScreen, Category::ScreenRecording}) {
        PrintScreenRecordingSession session(scope);
        for (int recording = 0; recording < 2; ++recording) {
            session.validated.clear();
            session.key(QEvent::KeyRelease, Qt::Key_Print, Qt::ControlModifier);
            session.key(QEvent::KeyRelease, Qt::Key_SysReq, Qt::AltModifier);
            session.flush();
            require(session.validated.isEmpty() && !session.modal->acceptButton()->isEnabled(),
                    "local recorders must not synthesize shortcuts from Print Screen releases");
#ifdef Q_OS_WIN
            QWidget* const window = session.content->window();
            require(!sendNativeRecorderMessage(window, WM_KEYDOWN, Qt::ControlModifier) &&
                        !sendNativeRecorderMessage(window, WM_KEYUP, Qt::ControlModifier) &&
                        !sendNativeRecorderMessage(window, WM_SYSKEYDOWN, Qt::AltModifier) &&
                        !sendNativeRecorderMessage(window, WM_SYSKEYUP, Qt::AltModifier),
                    "local recorders must not intercept native Print Screen messages");
            session.flush();
            require(session.validated.isEmpty(),
                    "native Print Screen input must not enter local shortcut validation");
#endif
            session.key(QEvent::KeyPress, recording == 0 ? Qt::Key_A : Qt::Key_B,
                        Qt::ControlModifier);
            const auto expected =
                recording == 0 ? QStringLiteral("Ctrl+A") : QStringLiteral("Ctrl+B");
            require(session.validated == QStringList{expected} &&
                        session.modal->acceptButton()->isEnabled() && session.saved.isEmpty(),
                    "local recorders must validate Qt keys without saving the draft");
            if (recording == 0) {
                session.flush();
                auto* add = session.content->findChild<adqt::widgets::AdButton*>(
                    QStringLiteral("shortcutConfigAddButton"));
                require(add && add->isEnabled(), "a valid first key immediately allows a second");
                add->click();
                session.flush();
            }
        }
        session.modal->acceptButton()->click();
        session.flush();
        require(portableText(session.saved) ==
                    QStringList{QStringLiteral("Ctrl+A"), QStringLiteral("Ctrl+B")},
                "local shortcut recording must retain its existing save behavior");
    }
}

void sharedRecorderForwardsBareShiftToValidation() {
    PrintScreenRecordingSession session(Category::General);
    session.key(QEvent::KeyPress, Qt::Key_Shift, Qt::ShiftModifier);
    session.flush();
    require(session.validated == QStringList{QStringLiteral("Shift")},
            "shared actions must validate the same bare Shift binding as screenshot actions");
}

void recordingShortcutRecorderAcceptsControlKeysAndEscape() {
    for (const auto combination :
         {QKeyCombination(Qt::ControlModifier, Qt::Key_E),
          QKeyCombination(Qt::ControlModifier, Qt::Key_S),
          QKeyCombination(Qt::ControlModifier, Qt::Key_C), QKeyCombination(Qt::Key_Escape),
          QKeyCombination(Qt::Key_R), QKeyCombination(Qt::ShiftModifier, Qt::Key_R),
          QKeyCombination(Qt::ShiftModifier, Qt::Key_Shift)}) {
        PrintScreenRecordingSession session(Category::ScreenRecording);
        const auto key = combination.key();
        const auto modifiers = combination.keyboardModifiers();
        const QString expected =
            key == Qt::Key_Shift ? QStringLiteral("Shift")
                                 : QKeySequence(combination).toString(QKeySequence::PortableText);
        session.key(QEvent::KeyPress, key, modifiers);
        session.flush();
        require(session.validated == QStringList{expected} &&
                    session.modal->acceptButton()->isEnabled(),
                "recording shortcut editor captures R, Shift+R and custom bare Shift bindings");
        session.modal->acceptButton()->click();
        session.flush();
        require(portableText(session.saved) == QStringList{expected},
                "recording shortcut editor must save each captured default");
    }
}

void contextMenuRecorderAcceptsOnlyOneLogicalCharacter() {
    const auto scheme = styles::ThemeManager::instance().themeColorScheme();
    ShortcutKeyRowConfig config;
    config.title = QStringLiteral("Edit with Snow Shot");
    config.maxShortcutCount = 1;
    config.showRegistrationStatus = false;
    config.localCategory = Category::WindowsContextMenu;
    config.shortcutValidator = [](const shortcut_domain::ShortcutBinding& attempted) {
        const shortcut_domain::ShortcutBinding canonical{
            shortcut_domain::canonicalMenuAccessKey(attempted.portableText)};
        const bool supported = !canonical.portableText.isEmpty();
        return shortcuts::GlobalShortcutValidationResult{
            attempted.portableText, supported,
            supported ? shortcuts::GlobalShortcutFailureReason::None
                      : shortcuts::GlobalShortcutFailureReason::InvalidShortcut,
            canonical};
    };
    ShortcutKeyRow row(config, scheme.metricAlias,
                       styles::buildMainWindowComponentMetricToken(scheme));
    shortcut_domain::ShortcutBindingList saved;
    int commits = 0;
    QObject::connect(&row, &ShortcutKeyRow::shortcutsChanged, &row, [&](const auto& selected) {
        saved = selected;
        ++commits;
        shortcuts::GlobalShortcutRegistrationState state;
        state.shortcuts = saved;
        row.setRegistrationState(state);
    });
    row.show();
    const auto open = [&] {
        row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutKeyButton"))->click();
        PrintScreenRecordingSession::flush();
        require(!row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutConfigAddButton"))
                     ->isVisible(),
                "single-key menu recorders hide the add-binding control");
    };
    const auto key = [&](Qt::Key code, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
        auto* content = row.findChild<QWidget*>(QStringLiteral("shortcutConfigContent"));
        PhysicalKeyEvent press(QEvent::KeyPress, code, modifiers);
        QCoreApplication::sendEvent(content, &press);
        PhysicalKeyEvent release(QEvent::KeyRelease, code, Qt::NoModifier);
        QCoreApplication::sendEvent(content, &release);
        PrintScreenRecordingSession::flush();
    };
    open();
    auto* modal = row.findChild<adqt::widgets::AdModal*>();
    auto* prompt =
        row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutConfigKeyButton"));
    require(modal &&
                modal->windowTitle() ==
                    QStringLiteral("Set access key for \"Edit with Snow Shot\"") &&
                prompt && prompt->text() == QStringLiteral("Press a letter or digit"),
            "menu access keys have a distinct title and input prompt");
    const std::array invalidKeys{
        QKeyCombination(Qt::ControlModifier, Qt::Key_E),
        QKeyCombination(Qt::ShiftModifier, Qt::Key_E),
        QKeyCombination(Qt::AltModifier, Qt::Key_E),
        QKeyCombination(Qt::MetaModifier, Qt::Key_E),
        QKeyCombination(Qt::NoModifier, Qt::Key_Semicolon),
        QKeyCombination(Qt::NoModifier, Qt::Key_F1),
        QKeyCombination(Qt::NoModifier, Qt::Key_Escape),
    };
    for (const auto combination : invalidKeys) {
        key(combination.key(), combination.keyboardModifiers());
        const auto* keyButton =
            row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutConfigKeyButton"));
        require(!modal->acceptButton()->isEnabled() && keyButton &&
                    keyButton->accessibleDescription().contains(
                        QStringLiteral("without modifier keys")),
                "invalid menu keys keep the dialog open with specific accessible feedback");
    }
    key(Qt::Key_E);
    require(modal->acceptButton()->isEnabled(), "a bare letter is accepted after invalid input");
    modal->rejectButton()->click();
    PrintScreenRecordingSession::flush();
    require(commits == 0 && saved.isEmpty() && QWidget::keyboardGrabber() == nullptr,
            "cancelling the recorder discards the letter and releases the keyboard");
    for (const auto code : {Qt::Key_E, Qt::Key_7}) {
        open();
        modal = row.findChild<adqt::widgets::AdModal*>();
        if (!saved.isEmpty())
            row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutConfigKeyButton"))
                ->click();
        key(code);
        require(modal->acceptButton()->isEnabled(), "a bare letter or digit can be confirmed");
        modal->acceptButton()->click();
        PrintScreenRecordingSession::flush();
        require(saved.size() == 1 && saved.first().physicalKeys.isEmpty() &&
                    saved.first().portableText ==
                        QKeySequence(code).toString(QKeySequence::PortableText),
                "the recorder saves exactly one logical character without physical metadata");
    }
    open();
    modal = row.findChild<adqt::widgets::AdModal*>();
    row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutConfigDeleteButton"))->click();
    PrintScreenRecordingSession::flush();
    require(modal->acceptButton()->isEnabled(), "a cleared access key can be confirmed");
    modal->acceptButton()->click();
    PrintScreenRecordingSession::flush();
    require(saved.isEmpty(), "clearing the recorder commits an empty assignment");
}

void shortcutRecorderCapturesStandardClose() {
#ifdef Q_OS_MACOS
    PrintScreenRecordingSession session(Category::Annotation);
    int closes = 0;
    shortcuts::installWindowCloseShortcut(session.row.get(), [&] { ++closes; });
    session.key(QEvent::KeyPress, Qt::Key_F4, Qt::ControlModifier);
    session.key(QEvent::KeyRelease, Qt::Key_F4, Qt::ControlModifier);
    require(closes == 0 && session.validated == QStringList{QStringLiteral("Ctrl+F4")},
            "recording Command+F4 must not close Settings");
    session.modal->acceptButton()->click();
    session.flush();
    require(portableText(session.saved) == QStringList{QStringLiteral("Ctrl+F4")},
            "the recorded close shortcut must be saved as a drawing shortcut");
    PhysicalKeyEvent press(QEvent::KeyPress, Qt::Key_W, Qt::ControlModifier);
    QApplication::sendEvent(session.row.get(), &press);
    require(closes == 1, "Settings must resume standard Close after recording");
#endif
}

void shortcutRecordersOwnFocusNavigationKeysWhileRecording() {
    enum class Entry { Empty, Existing, Added };
    struct KeyCase {
        Qt::Key key;
        Qt::KeyboardModifiers modifiers;
        QString expected;
    };
    const std::array cases{
        KeyCase{Qt::Key_Tab, Qt::NoModifier, QStringLiteral("Tab")},
        KeyCase{Qt::Key_Tab, Qt::ShiftModifier, QStringLiteral("Shift+Tab")},
        KeyCase{Qt::Key_Tab, Qt::ControlModifier, QStringLiteral("Ctrl+Tab")},
        KeyCase{Qt::Key_Backtab, Qt::ShiftModifier, QStringLiteral("Shift+Backtab")},
    };
    for (const auto scope : std::array<std::optional<Category>, 7>{
             std::nullopt, Category::General, Category::Screenshot, Category::ImageRecognition,
             Category::Annotation, Category::PinToScreen, Category::ScreenRecording}) {
        for (const Entry entry : {Entry::Empty, Entry::Existing, Entry::Added}) {
            PrintScreenRecordingSession session(
                scope, entry == Entry::Empty ? QStringList() : QStringList{QStringLiteral("F3")});
            if (entry != Entry::Empty) {
                const QString control = entry == Entry::Existing
                                            ? QStringLiteral("shortcutConfigKeyButton")
                                            : QStringLiteral("shortcutConfigAddButton");
                session.content->findChild<adqt::widgets::AdButton*>(control)->click();
                session.flush();
            }
            session.content->window()->activateWindow();
            session.content->setFocus(Qt::OtherFocusReason);
            session.flush();
            require(session.content->hasFocus() && QWidget::keyboardGrabber() == session.content,
                    "each recording entry point must own keyboard input and focus");

            session.supported = false;
            session.key(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier);
            session.key(QEvent::KeyRelease, Qt::Key_Tab, Qt::NoModifier);
            session.flush();
            require(session.validated == QStringList{QStringLiteral("Tab")} &&
                        !session.modal->acceptButton()->isEnabled() && session.content->hasFocus(),
                    "a rejected Tab must reach validation and keep recording without moving focus");
            session.supported = true;

            for (const auto& test : cases) {
                PhysicalKeyEvent overrideEvent(QEvent::ShortcutOverride, test.key, test.modifiers);
                overrideEvent.ignore();
                QCoreApplication::sendEvent(session.content, &overrideEvent);
                require(overrideEvent.isAccepted(),
                        "recording must claim focus navigation shortcut overrides");
                const auto validationsBeforePress = session.validated.size();
                session.key(QEvent::KeyPress, test.key, test.modifiers);
                session.key(QEvent::KeyRelease, test.key, test.modifiers);
                session.flush();
                require(session.validated.size() == validationsBeforePress + 1 &&
                            session.validated.last() == test.expected &&
                            session.modal->acceptButton()->isEnabled() &&
                            session.content->hasFocus() &&
                            QWidget::keyboardGrabber() == session.content,
                        "Tab and Backtab must record once with their modifiers and retain focus");
            }

            require(session.saved.isEmpty(),
                    "recording navigation keys must only update the draft");
            session.modal->acceptButton()->click();
            session.flush();
            const QStringList expected =
                entry == Entry::Added ? QStringList{QStringLiteral("F3"), cases.back().expected}
                                      : QStringList{cases.back().expected};
            require(portableText(session.saved) == expected &&
                        QWidget::keyboardGrabber() == nullptr,
                    "saving captured navigation keys must release keyboard input");
        }
    }
}

void nativePrintScreenRecordingPreservesModifiers() {
#ifdef Q_OS_WIN
    PrintScreenRecordingSession session;
    QWidget* const window = session.content->window();
    for (int mask = 0; mask < 16; ++mask) {
        Qt::KeyboardModifiers modifiers;
        QString expected;
        if ((mask & 1) != 0) {
            modifiers |= Qt::MetaModifier;
            expected += QStringLiteral("Meta+");
        }
        if ((mask & 2) != 0) {
            modifiers |= Qt::ControlModifier;
            expected += QStringLiteral("Ctrl+");
        }
        if ((mask & 4) != 0) {
            modifiers |= Qt::AltModifier;
            expected += QStringLiteral("Alt+");
        }
        if ((mask & 8) != 0) {
            modifiers |= Qt::ShiftModifier;
            expected += QStringLiteral("Shift+");
        }
        expected += QStringLiteral("Print");
        require(sendNativeRecorderMessage(window, WM_KEYUP, modifiers),
                "native Print Screen releases must be handled before Qt can discard them");
        session.flush();
        require(session.validated.last() == expected && session.modal->acceptButton()->isEnabled(),
                "every native Print Screen modifier combination must reach validation unchanged");
    }

    session.validated.clear();
    require(sendNativeRecorderMessage(window, WM_SYSKEYDOWN, Qt::ControlModifier, VK_SNAPSHOT,
                                      LPARAM{1} << 29),
            "native system-key messages must support Alt+Print Screen");
    sendNativeRecorderMessage(window, WM_SYSKEYDOWN, Qt::NoModifier, VK_SNAPSHOT, LPARAM{1} << 30);
    sendNativeRecorderMessage(window, WM_SYSKEYUP, Qt::NoModifier);
    session.flush();
    require(session.validated == QStringList{QStringLiteral("Ctrl+Alt+Print")},
            "native repeats and releases must preserve the first press and its Alt context");

    sendNativeRecorderMessage(window, WM_KEYUP, Qt::ControlModifier | Qt::ShiftModifier,
                              VK_SNAPSHOT, 0, 100);
    PhysicalKeyEvent queuedControl(QEvent::KeyPress, Qt::Key_Control, Qt::ControlModifier);
    queuedControl.setTimestamp(99);
    QCoreApplication::sendEvent(session.content, &queuedControl);
    session.flush();
    PhysicalKeyEvent queuedShift(QEvent::KeyPress, Qt::Key_Shift, Qt::ShiftModifier);
    queuedShift.setTimestamp(100);
    QCoreApplication::sendEvent(session.content, &queuedShift);
    session.flush();
    require(session.validated.last() == QStringLiteral("Ctrl+Shift+Print") &&
                session.modal->acceptButton()->isEnabled(),
            "older Qt modifier presses must not cancel or overwrite a native captured chord");
    PhysicalKeyEvent newerKey(QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier);
    newerKey.setTimestamp(101);
    QCoreApplication::sendEvent(session.content, &newerKey);
    session.flush();
    require(session.validated.last() == QStringLiteral("Ctrl+A"),
            "a newer Qt key must still replace a native captured chord");
    sendNativeRecorderMessage(window, WM_KEYUP, Qt::ControlModifier | Qt::AltModifier);
    session.flush();

    QWidget unrelated;
    require(!sendNativeRecorderMessage(&unrelated, WM_KEYUP, Qt::NoModifier) &&
                !sendNativeRecorderMessage(window, WM_KEYDOWN, Qt::NoModifier, 'A') &&
                !sendNativeRecorderMessage(window, WM_CHAR, Qt::NoModifier),
            "the native recorder must pass unrelated windows, keys, and message types through");
    session.modal->acceptButton()->click();
    require(!sendNativeRecorderMessage(window, WM_KEYUP, Qt::NoModifier),
            "saving the dialog must immediately remove its native capture");
    session.flush();
    require(portableText(session.saved) == QStringList{QStringLiteral("Ctrl+Alt+Print")},
            "native combinations must persist through the standard dialog transaction");
#endif
}

void printScreenHookRecordsBeforeRegisteredShortcuts() {
#ifdef Q_OS_WIN
    require(QGuiApplication::platformName() == QStringLiteral("windows"),
            "the native input test requires the Windows platform");
    class RegisteredShortcut final : public QAbstractNativeEventFilter {
      public:
        RegisteredShortcut() {
            require(RegisterHotKey(nullptr, id, MOD_CONTROL | MOD_NOREPEAT, VK_SNAPSHOT) != FALSE,
                    "Ctrl+Print Screen must be available for the native registration test");
            QCoreApplication::instance()->installNativeEventFilter(this);
        }
        ~RegisteredShortcut() override {
            UnregisterHotKey(nullptr, id);
            QCoreApplication::instance()->removeNativeEventFilter(this);
        }
        bool nativeEventFilter(const QByteArray&, void* message, qintptr*) override {
            const auto& native = *static_cast<const MSG*>(message);
            if (native.message == WM_HOTKEY && native.wParam == id) {
                ++activations;
            }
            return false;
        }
        enum { id = 0x5A71 };
        int activations = 0;
    } registeredShortcut;

    const auto waitUntil = [](auto condition) {
        QElapsedTimer timer;
        timer.start();
        while (!condition() && timer.elapsed() < 3000) {
            QApplication::processEvents(QEventLoop::AllEvents, 10);
        }
        return condition();
    };
    const auto foreground = [&waitUntil](QWidget* window) {
        window->show();
        window->raise();
        window->activateWindow();
        const HWND hwnd = reinterpret_cast<HWND>(window->winId());
        require(waitUntil([&]() {
                    if (GetForegroundWindow() != hwnd) {
                        const DWORD foregroundThread =
                            GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
                        const DWORD currentThread = GetCurrentThreadId();
                        const bool attached =
                            foregroundThread != 0 && foregroundThread != currentThread &&
                            AttachThreadInput(currentThread, foregroundThread, TRUE) != FALSE;
                        BringWindowToTop(hwnd);
                        SetForegroundWindow(hwnd);
                        if (attached) {
                            AttachThreadInput(currentThread, foregroundThread, FALSE);
                        }
                    }
                    return GetForegroundWindow() == hwnd && window->isActiveWindow();
                }),
                "the native test window must become foreground");
    };
    const auto sendChord = [](WORD controlKey, bool releaseModifierFirst, bool repeat) {
        std::array<INPUT, 5> inputs{};
        UINT count = 0;
        const auto append = [&](WORD key, bool release) {
            INPUT& input = inputs[count++];
            input.type = INPUT_KEYBOARD;
            input.ki.wVk = key;
            input.ki.dwFlags = (release ? KEYEVENTF_KEYUP : 0U) |
                               (key == VK_SNAPSHOT ? KEYEVENTF_EXTENDEDKEY : 0U);
        };
        append(controlKey, false);
        append(VK_SNAPSHOT, false);
        if (repeat) {
            append(VK_SNAPSHOT, false);
        }
        append(releaseModifierFirst ? controlKey : VK_SNAPSHOT, true);
        append(releaseModifierFirst ? VK_SNAPSHOT : controlKey, true);
        require(SendInput(count, inputs.data(), sizeof(INPUT)) == count,
                "the native Print Screen chord must be delivered");
    };

    PrintScreenRecordingSession session;
    QWidget* const window = session.content->window();
    foreground(window);
    sendChord(VK_LCONTROL, true, true);
    require(waitUntil([&]() { return !session.validated.isEmpty(); }),
            "the keyboard hook must capture Print Screen even when RegisterHotKey owns it");
    require(session.validated == QStringList{QStringLiteral("Ctrl+Print")} &&
                registeredShortcut.activations == 0,
            "the hook must snapshot modifiers once and suppress the existing global action");
    sendChord(VK_RCONTROL, false, false);
    require(waitUntil([&]() { return session.validated.size() == 2; }) &&
                session.validated.last() == QStringLiteral("Ctrl+Print") &&
                registeredShortcut.activations == 0,
            "right-hand modifiers must be captured without activating existing shortcuts");

    QWidget otherWindow;
    foreground(&otherWindow);
    sendChord(VK_LCONTROL, false, false);
    require(waitUntil([&]() { return registeredShortcut.activations == 1; }) &&
                session.validated.size() == 2,
            "a background recorder must not intercept Print Screen from another window");
    foreground(window);
    sendChord(VK_LCONTROL, false, false);
    require(waitUntil([&]() { return session.validated.size() == 3; }) &&
                registeredShortcut.activations == 1,
            "returning to the recorder must restore scoped Print Screen capture");

    session.flush();
    require(session.modal->acceptButton()->isEnabled(), "the current recording must be saveable");
    session.modal->acceptButton()->click();
    session.flush();
    sendChord(VK_LCONTROL, false, false);
    require(waitUntil([&]() { return registeredShortcut.activations == 2; }) &&
                session.validated.size() == 3,
            "saving must restore normal global hotkey delivery immediately");
    require(portableText(session.saved) == QStringList{QStringLiteral("Ctrl+Print")},
            "the physical input recording must save through the existing dialog transaction");
#endif
}

void cancellingDuplicateScreenshotShortcutReleasesKeyboard() {
    PrintScreenRecordingSession session(Category::Screenshot, {QStringLiteral("F3")});
    session.row->findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutConfigKeyButton"))
        ->click();
    session.supported = false;
    session.key(QEvent::KeyPress, Qt::Key_A, Qt::NoModifier);
    session.key(QEvent::KeyRelease, Qt::Key_A, Qt::NoModifier);
    session.flush();
    require(!session.modal->acceptButton()->isEnabled(),
            "a duplicate screenshot shortcut must not be accepted");
    require(QWidget::keyboardGrabber() == session.content,
            "the shortcut editor must own keyboard input while recording");
    session.modal->rejectButton()->click();
    require(session.saved.isEmpty(), "cancelling a duplicate must not save the attempted shortcut");
    require(QWidget::keyboardGrabber() == nullptr,
            "Cancel must release keyboard input before another screenshot can start");
    QWidget screenshotWindow;
    shortcuts::WindowShortcutManager manager;
    manager.addScopeWindow(&screenshotWindow);
    int activations = 0;
    for (const Qt::Key key : {Qt::Key_F3, Qt::Key_A, Qt::Key_Escape}) {
        shortcuts::WindowShortcutManager::Binding binding;
        binding.shortcuts = {
            snow_shot::shortcuts::resolveShortcut(QKeyCombination(Qt::NoModifier, key))};
        binding.activate = [&activations](const auto&) {
            ++activations;
            return true;
        };
        require(manager.addBinding(&screenshotWindow, std::move(binding)) != 0,
                "screenshot shortcut bindings must register");
        PhysicalKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
        QCoreApplication::sendEvent(&screenshotWindow, &press);
        PhysicalKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier);
        QCoreApplication::sendEvent(&screenshotWindow, &release);
    }
    require(activations == 3,
            "pin, drawing and Escape shortcuts must dispatch after cancelling the duplicate");
    session.flush();
    require(QWidget::keyboardGrabber() == nullptr,
            "deferred editor cleanup must leave screenshot keyboard input available");
    session.open();
    require(
        session.row->findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutConfigKeyButton"))
                ->text() == QStringLiteral("F3"),
        "cancelling a duplicate must preserve the original pin shortcut");
}

void closedShortcutEditorCannotReacquireKeyboard() {
    const auto scheme = styles::ThemeManager::instance().themeColorScheme();
    ShortcutKeyRowConfig config;
    config.localCategory = Category::Screenshot;
    ShortcutKeyRow row(config, scheme.metricAlias,
                       styles::buildMainWindowComponentMetricToken(scheme));
    row.show();
    QApplication::processEvents();
    row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutKeyButton"))->click();
    auto* content = row.findChild<QWidget*>(QStringLiteral("shortcutConfigContent"));
    auto* modal = row.findChild<adqt::widgets::AdModal*>();
    require(content != nullptr && modal != nullptr, "the shortcut editor must open");
    modal->rejectButton()->click();
    // Run the queued initial-focus callback while the closed content still exists.
    QCoreApplication::sendPostedEvents(content, QEvent::MetaCall);
    require(QWidget::keyboardGrabber() == nullptr,
            "queued initial focus must not grab input for a closed shortcut editor");
    PrintScreenRecordingSession::flush();
}

void drawingRecorderUsesLocalValidationLanguage() {
    const styles::ThemeColorScheme scheme = styles::ThemeManager::instance().themeColorScheme();
    const auto mainWindowMetric = styles::buildMainWindowComponentMetricToken(scheme);

    ShortcutKeyRowConfig config;
    config.title = QStringLiteral("Shape tool");
    config.maxShortcutCount = 2;
    config.showRegistrationStatus = false;
    config.localCategory = Category::Annotation;
    config.shortcutValidator = [](const shortcut_domain::ShortcutBinding& shortcut) {
        return shortcuts::GlobalShortcutValidationResult{
            shortcut.portableText,
            false,
            shortcuts::GlobalShortcutFailureReason::AlreadyInUse,
            shortcut,
        };
    };

    ShortcutKeyRow row(config, scheme.metricAlias, mainWindowMetric);
    row.resize(720, row.height());
    row.show();
    QApplication::processEvents();

    auto* shortcutButton =
        row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutKeyButton"));
    require(shortcutButton != nullptr, "drawing shortcut control should open the recorder");
    shortcutButton->click();
    QApplication::processEvents();

    auto* configContent = row.findChild<QWidget*>(QStringLiteral("shortcutConfigContent"));
    require(configContent != nullptr, "drawing shortcut recorder should be created");
    auto* prompt =
        row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutConfigKeyButton"));
    require(prompt && prompt->text() == QStringLiteral("Press a shortcut"),
            "the normal recorder accepts complete shortcuts");
    PhysicalKeyEvent duplicateEvent(QEvent::KeyPress, Qt::Key_S, Qt::NoModifier);
    QCoreApplication::sendEvent(configContent, &duplicateEvent);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QApplication::processEvents();

    auto* keyButton =
        row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutConfigKeyButton"));
    require(
        keyButton && !keyButton->findChild<InfoTooltipIcon*>() &&
            keyButton->property("shortcutValidationState").toString() ==
                QStringLiteral("invalid") &&
            keyButton->accessibleDescription().contains(QStringLiteral("S is already assigned")) &&
            !keyButton->accessibleDescription().contains(QStringLiteral("Windows global shortcut")),
        "drawing shortcut conflicts must use local validation and accessibility wording");
    require(keyButton->busy(),
            "a conflicting drawing shortcut must keep the busy recording indicator while editing");
}

void shortcutReassignmentCommitsOnlyOnAcceptance() {
    using shortcuts::GlobalShortcutFailureReason;
    using shortcuts::ShortcutConflictOwner;
    using shortcuts::ShortcutConflictOwners;
    const ShortcutConflictOwner owner{QStringLiteral("drawing_shortcuts/line")};
    const ShortcutConflictOwner secondOwner{QStringLiteral("drawing_shortcuts/arrow")};
    ShortcutConflictOwners currentOwners{owner};
    const auto occupied = shortcut_domain::recordApplicationShortcut(
        PhysicalKeyEvent(QEvent::KeyPress, Qt::Key_S, Qt::NoModifier));
    QString validated;
    int validations = 0;
    bool rejectWrite = false;
    int clearAttempts = 0;
    ShortcutKeyRowConfig config;
    config.localCategory = Category::Screenshot;
    config.allowModifierOnlyShift = true;
    config.shortcutValidator = [&](const shortcut_domain::ShortcutBinding& shortcut) {
        ++validations;
        validated = shortcut.portableText;
        const bool available = shortcut != occupied || currentOwners.isEmpty();
        return shortcuts::GlobalShortcutValidationResult{
            shortcut.portableText, available,
            available ? GlobalShortcutFailureReason::None
                      : GlobalShortcutFailureReason::AlreadyInUse,
            shortcut, available ? ShortcutConflictOwners{} : currentOwners};
    };
    config.conflictTitle = [&](const ShortcutConflictOwner& conflict) {
        return conflict == owner ? QStringLiteral("Line <tool>") : QStringLiteral("Arrow");
    };
    config.commitEdit = [&](const shortcuts::ShortcutEdit& edit) {
        require(edit.original.isEmpty() &&
                    edit.bindings == shortcut_domain::ShortcutBindingList{occupied} &&
                    edit.reassignments.size() == 2 && edit.reassignments.first().owner == owner &&
                    edit.reassignments.last().owner == secondOwner &&
                    edit.reassignments.first().binding == occupied &&
                    edit.reassignments.last().binding == occupied &&
                    currentOwners == ShortcutConflictOwners{owner, secondOwner},
                "commit exactly the approved owners and recorded binding");
        ++clearAttempts;
        if (rejectWrite) {
            return false;
        }
        currentOwners.clear();
        return true;
    };
    const auto scheme = styles::ThemeManager::instance().themeColorScheme();
    ShortcutKeyRow row(config, scheme.metricAlias,
                       styles::buildMainWindowComponentMetricToken(scheme));
    row.show();
    int commits = 0;
    QObject::connect(&row, &ShortcutKeyRow::shortcutsChanged, &row,
                     [&](const auto&) { ++commits; });
    row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutKeyButton"))->click();
    PrintScreenRecordingSession::flush();
    auto* content = row.findChild<QWidget*>(QStringLiteral("shortcutConfigContent"));
    auto* modal = row.findChild<adqt::widgets::AdModal*>();
    require(content && modal, "open the conflict fixture");
    shortcuts::installWindowCloseShortcut(
        &row, [] { require(false, "a replacement shortcut must not close the settings window"); });
    content->window()->activateWindow();
    content->setFocus();
    PrintScreenRecordingSession::flush();
    PhysicalKeyEvent press(QEvent::KeyPress, Qt::Key_S, Qt::NoModifier);
    QApplication::sendEvent(content, &press);
    auto* feedback =
        modal->contentWidget()->findChild<QLabel*>(QStringLiteral("ad-form-item-explain"));
    require(
        feedback &&
            feedback->text().startsWith(QStringLiteral("S is assigned to Line &lt;tool&gt; <a ")) &&
            feedback->text().endsWith(QStringLiteral("Reassign</a>")) &&
            !modal->acceptButton()->isEnabled() && QWidget::keyboardGrabber() != content,
        "a named conflict uses accessible link feedback while keeping the recording invalid");
    shortcut_domain::ShortcutDisplayServiceTestAccess::switchLayouts(
        Qt::Key_S, QStringLiteral("D"), [&](const QString& legend) {
            PrintScreenRecordingSession::flush();
            auto* button = content->findChild<adqt::widgets::AdButton*>(
                QStringLiteral("shortcutConfigKeyButton"));
            const auto message = legend + QStringLiteral(" is assigned to Line");
            require(button && button->text() == legend &&
                        button->accessibleDescription().startsWith(message) &&
                        feedback->text().startsWith(message) && validations == 1,
                    "the rejected key, its accessible description and feedback follow the layout");
        });

    for (const auto& [key, modifiers, expected] :
         {std::tuple{Qt::Key_Tab, Qt::NoModifier, "Tab"},
          std::tuple{Qt::Key_Tab, Qt::ShiftModifier, "Shift+Tab"},
          std::tuple{Qt::Key_F4, Qt::ControlModifier, "Ctrl+F4"},
          std::tuple{Qt::Key_Shift, Qt::ShiftModifier, "Shift"}}) {
        PhysicalKeyEvent replacement(QEvent::KeyPress, key, modifiers);
        QApplication::sendEvent(content, &replacement);
        require(validated == QString::fromLatin1(expected) && content->hasFocus() &&
                    modal->acceptButton()->isEnabled(),
                "a named conflict must keep supported replacement keys recordable");
        QApplication::sendEvent(content, &press);
    }

#ifdef Q_OS_MACOS
    constexpr auto controlKey = Qt::Key_Meta;
    constexpr auto controlModifier = Qt::MetaModifier;
#else
    constexpr auto controlKey = Qt::Key_Control;
    constexpr auto controlModifier = Qt::ControlModifier;
#endif
    PhysicalKeyEvent controlPress(QEvent::KeyPress, controlKey, controlModifier);
    PhysicalKeyEvent controlRelease(QEvent::KeyRelease, controlKey, Qt::NoModifier);
    QApplication::sendEvent(content, &controlPress);
    require(content->hasFocus(), "starting a Control chord must leave input with the recorder");
    PhysicalKeyEvent chord(QEvent::KeyPress, Qt::Key_F8, controlModifier);
    QApplication::sendEvent(content, &chord);
    QApplication::sendEvent(content, &controlRelease);
    require(content->hasFocus() && modal->acceptButton()->isEnabled(),
            "a Control chord must record without moving focus to the action");
    QApplication::sendEvent(content, &press);
    const QString conflictText = feedback->text();
    QApplication::sendEvent(content, &controlPress);
    QApplication::sendEvent(content, &controlRelease);
    require(content->hasFocus() && feedback->text() == conflictText &&
                !modal->acceptButton()->isEnabled() && clearAttempts == 0,
            "tapping Control must leave focus and the conflict with the recorder");

    feedback->setFocus();
    QKeyEvent unregister(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    currentOwners = {secondOwner};
    QApplication::sendEvent(feedback, &unregister);
    require(clearAttempts == 0 && feedback->text().contains(QStringLiteral("Arrow")),
            "a stale link must revalidate before clearing another action");

    currentOwners = {owner};
    QApplication::sendEvent(content, &press);
    const QPointer<adqt::widgets::AdButton> originalButton =
        content->findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutConfigKeyButton"));
    QApplication::sendEvent(feedback, &unregister);
    PrintScreenRecordingSession::flush();
    require(clearAttempts == 0 && modal->acceptButton()->isEnabled() && commits == 0 &&
                !feedback->isVisible() && originalButton && originalButton->busy(),
            "reassignment updates the existing row without modifying the owner");
    modal->rejectButton()->click();
    PrintScreenRecordingSession::flush();
    require(commits == 0 && clearAttempts == 0 && currentOwners == ShortcutConflictOwners{owner},
            "cancelling leaves the owner unchanged");

    row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutKeyButton"))->click();
    PrintScreenRecordingSession::flush();
    content = row.findChild<QWidget*>(QStringLiteral("shortcutConfigContent"));
    modal = row.findChild<adqt::widgets::AdModal*>();
    require(content && modal, "reopen the cancelled editor");
    QApplication::sendEvent(content, &press);
    feedback = modal->contentWidget()->findChild<QLabel*>(QStringLiteral("ad-form-item-explain"));
    require(feedback && feedback->text().contains(QStringLiteral("Reassign")),
            "the same key still requires approval");
    QApplication::sendEvent(feedback, &unregister);
    QApplication::sendEvent(content, &press);
    require(modal->acceptButton()->isEnabled(),
            "repeating the approved alias keeps a single pending release");
    currentOwners = {secondOwner};
    QApplication::sendEvent(content, &press);
    require(!modal->acceptButton()->isEnabled() &&
                feedback->text().contains(QStringLiteral("Arrow")),
            "a new owner of the same key needs fresh approval");
    QApplication::sendEvent(feedback, &unregister);
    currentOwners = {owner};
    QApplication::sendEvent(content, &press);
    require(!modal->acceptButton()->isEnabled() &&
                feedback->text().contains(QStringLiteral("Line")),
            "replacing the owner also withdraws the original approval");
    currentOwners.append(secondOwner);
    QApplication::sendEvent(feedback, &unregister);
    require(!modal->acceptButton()->isEnabled() && clearAttempts == 0 &&
                feedback->text().contains(QStringLiteral("Line")) &&
                feedback->text().contains(QStringLiteral("Arrow")),
            "a newly added second owner must be named and approved before saving");
    QApplication::sendEvent(feedback, &unregister);
    QApplication::sendEvent(content, &press);
    require(modal->acceptButton()->isEnabled(),
            "recording the same key preserves the complete approval exactly once");
    rejectWrite = true;
    modal->acceptButton()->click();
    PrintScreenRecordingSession::flush();
    require(clearAttempts == 1 && commits == 0 &&
                currentOwners == ShortcutConflictOwners{owner, secondOwner} &&
                modal->acceptButton()->isEnabled() &&
                feedback->text().contains(QStringLiteral("Could not save shortcuts")),
            "a failed transfer retains the complete draft for retry");
    rejectWrite = false;
    modal->acceptButton()->click();
    PrintScreenRecordingSession::flush();
    require(clearAttempts == 2 && commits == 1 && currentOwners.isEmpty(),
            "OK commits the new binding and releases the old owner together");
}

void savedGlobalConflictExposesActionInStatusPopup() {
    using shortcuts::GlobalShortcutAction;
    using shortcuts::GlobalShortcutFailureReason;
    using shortcuts::ShortcutConflictOwner;
    const auto owner = GlobalShortcutAction::ScreenshotCopy;
    const auto key = binding(QStringLiteral("Ctrl+F9"));
    ShortcutKeyRowConfig config;
    config.registrationState.shortcuts = {key};
    config.registrationState.status = shortcuts::GlobalShortcutStatus::Failed;
    config.registrationState.bindings = {
        {key.portableText, false, GlobalShortcutFailureReason::AlreadyInUse, 0, key, owner}};
    shortcuts::ShortcutConflictOwners owners{owner};
    config.shortcutValidator = [&](const shortcut_domain::ShortcutBinding& shortcut) {
        return shortcuts::GlobalShortcutValidationResult{shortcut.portableText, false,
                                                         GlobalShortcutFailureReason::AlreadyInUse,
                                                         shortcut, owners};
    };
    config.conflictTitle = [owner](const ShortcutConflictOwner& conflict) {
        return conflict == ShortcutConflictOwner{owner} ? QStringLiteral("Copy to clipboard")
                                                        : QString();
    };
    bool cleared = false;
    config.clearConflict = [&](const ShortcutConflictOwner& conflict, const auto& shortcut) {
        cleared = conflict == ShortcutConflictOwner{owner} && shortcut == key;
        return cleared;
    };
    const auto scheme = styles::ThemeManager::instance().themeColorScheme();
    ShortcutKeyRow row(config, scheme.metricAlias,
                       styles::buildMainWindowComponentMetricToken(scheme));
    row.resize(720, row.height());
    row.show();
    PrintScreenRecordingSession::flush();
    auto* trigger =
        row.findChild<InfoTooltipIcon*>(QStringLiteral("shortcutRegistrationStatusTooltipTrigger"));
    require(trigger &&
                trigger->tooltipText().contains(QStringLiteral("is assigned to Copy to clipboard")),
            "the status tooltip names the occupying action");
    QKeyEvent open(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(trigger, &open);
    auto* popover = trigger->findChild<adqt::widgets::AdPopover*>();
    require(popover && popover->isVisible(),
            "the registration status icon opens its interactive popup");
    auto* message = popover->contentWidget()->findChild<QLabel*>(
        QStringLiteral("shortcutRegistrationConflictMessage"));
    owners.prepend(GlobalShortcutAction::ScreenshotSave);
    require(message &&
                QMetaObject::invokeMethod(message, "linkActivated",
                                          Q_ARG(QString, QStringLiteral("0"))) &&
                !cleared,
            "a stale popup cannot clear a contender after the native owner changes");
    owners.removeFirst();
    require(message && message->text().contains(QStringLiteral("Unbind</a>")) &&
                QMetaObject::invokeMethod(message, "linkActivated",
                                          Q_ARG(QString, QStringLiteral("0"))) &&
                cleared && !row.findChild<adqt::widgets::AdModal*>(),
            "the status popup can clear the owner without opening the configuration modal");
}

void compactTitleAndKeyButtonStylesMatchReference() {
    const styles::ThemeColorScheme scheme = styles::ThemeManager::instance().themeColorScheme();
    const auto mainWindowMetric = styles::buildMainWindowComponentMetricToken(scheme);

    ShortcutKeyRowConfig config;
    config.title = QStringLiteral("Shape tool");
    config.shortcuts = {binding(QStringLiteral("Ctrl+Shift+S"))};
    config.showRegistrationStatus = false;
    config.localCategory = Category::Annotation;
    config.presentation = ShortcutKeyRowConfig::Presentation::CompactFormField;

    ShortcutKeyRow row(config, scheme.metricAlias, mainWindowMetric);
    row.resize(360, row.height());
    row.show();
    QApplication::processEvents();

    auto* titleLabel = row.findChild<QLabel*>(QStringLiteral("shortcutTitleLabel"));
    auto* shortcutButton =
        row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutKeyButton"));
    const auto expectedShortcut = shortcut_domain::formatShortcutDisplayText(
        config.shortcuts.front(), shortcut_domain::ShortcutPolicy::Application);
    require(titleLabel != nullptr && titleLabel->text() == QStringLiteral("Shape tool:") &&
                titleLabel->font().pixelSize() == scheme.metricAlias.fontSize &&
                titleLabel->font().weight() == QFont::Normal && shortcutButton != nullptr &&
                row.height() == scheme.metricAlias.controlHeight &&
                row.cursor().shape() == Qt::ArrowCursor && row.layout() != nullptr &&
                row.layout()->contentsMargins() == QMargins() &&
                row.layout()->spacing() == scheme.metricAlias.marginXS &&
                shortcutButton->buttonStyle() == adqt::widgets::AdButton::ButtonStyle::Outline &&
                shortcutButton->accentRole() == adqt::widgets::AdButton::AccentRole::Neutral &&
                shortcutButton->height() == scheme.metricAlias.controlHeight &&
                shortcutButton->text() == expectedShortcut,
            "compact shortcut titles and key buttons must match the reference presentation");

    const QString originalText = shortcutButton->text();
    shortcutButton->setText(QString(256, QLatin1Char('W')));
    const int longWidth = shortcutButton->sizeHint().width();
    shortcutButton->setText(QString(100, QLatin1Char('W')));
    const int cappedWidth = shortcutButton->sizeHint().width();
    shortcutButton->setText(originalText);
    require(longWidth == cappedWidth,
            "compact shortcut values must use the reference 100px text cap");

    row.setRegistrationState({});
    QApplication::processEvents();
    require(shortcutButton->text() == QStringLiteral("Not set") &&
                shortcutButton->accentRole() == adqt::widgets::AdButton::AccentRole::Neutral &&
                shortcutButton->property("registrationStatus").toInt() ==
                    static_cast<int>(shortcuts::GlobalShortcutStatus::Unset),
            "unset compact shortcuts must show Not set with neutral styling");

    class UnsetTranslator final : public QTranslator {
      public:
        bool isEmpty() const override {
            return false;
        }
        QString translate(const char* context, const char* source, const char*,
                          int) const override {
            return QByteArray(context) == QByteArrayLiteral("ShortcutKeyRow") &&
                           QByteArray(source) == QByteArrayLiteral("Not set")
                       ? QStringLiteral("Localized unset shortcut")
                       : QString();
        }
    } translator;
    QCoreApplication::installTranslator(&translator);
    QApplication::processEvents();
    require(shortcutButton->text() == QStringLiteral("Localized unset shortcut"),
            "empty shortcut labels must retranslate when the language changes");
    QCoreApplication::removeTranslator(&translator);
    QApplication::processEvents();
    require(shortcutButton->text() == QStringLiteral("Not set"),
            "empty shortcut labels must return to the source language");
}

void adjustableDelayUsesWheelAndClampsRange() {
    const styles::ThemeColorScheme scheme = styles::ThemeManager::instance().themeColorScheme();
    const auto mainWindowMetric = styles::buildMainWindowComponentMetricToken(scheme);

    int persistedDelay = 3;
    int setterCalls = 0;
    int changeSignals = 0;
    bool acceptWrites = true;
    ShortcutKeyRowConfig config;
    config.title = QStringLiteral("Run after %1 seconds");
    config.adjustableDelay = true;
    config.delaySeconds = 3;
    config.delaySetter = [&persistedDelay, &setterCalls, &acceptWrites](int seconds) {
        ++setterCalls;
        if (!acceptWrites) {
            return false;
        }
        persistedDelay = seconds;
        return true;
    };

    ShortcutKeyRow row(config, scheme.metricAlias, mainWindowMetric);
    row.resize(720, row.height());
    row.show();
    QObject::connect(&row, &ShortcutKeyRow::delaySecondsChanged, &row,
                     [&changeSignals](int) { ++changeSignals; });
    QApplication::processEvents();

    auto* shortcutButton =
        row.findChild<adqt::widgets::AdButton*>(QStringLiteral("shortcutKeyButton"));
    auto* delayTitleLabel = row.findChild<QLabel*>(QStringLiteral("delayTitleLabel"));
    auto* delayUnderline = row.findChild<QWidget*>(QStringLiteral("delaySecondsHoverUnderline"));
    auto* delayTitleWrap = delayTitleLabel != nullptr ? delayTitleLabel->parentWidget() : nullptr;
    bool titleShowsDefaultDelay = false;
    for (const QLabel* label : row.findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("Run after 3 seconds")) {
            titleShowsDefaultDelay = true;
            break;
        }
    }
    require(shortcutButton != nullptr && delayTitleLabel != nullptr && delayTitleWrap != nullptr &&
                delayUnderline != nullptr && row.delaySeconds() == 3 && titleShowsDefaultDelay &&
                row.toolTip() == QStringLiteral("Delay: 3 seconds") &&
                row.cursor().shape() == Qt::PointingHandCursor &&
                delayTitleLabel->cursor() ==
                    snow_shot::presentation::wheelAdjustmentCursor(row.devicePixelRatioF()) &&
                shortcutButton->cursor() != delayTitleLabel->cursor() &&
                !delayUnderline->isVisible(),
            "only the delay title must advertise vertical scrolling before hover");

    const auto sendWheel = [](QWidget* target, int angleDelta) {
        const QPoint localPoint = target->rect().center();
        QWheelEvent event(QPointF(localPoint), QPointF(target->mapToGlobal(localPoint)), QPoint(),
                          QPoint(0, angleDelta), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase,
                          false);
        QCoreApplication::sendEvent(target, &event);
        return event.isAccepted();
    };

    sendWheel(&row, 120);
    require(row.delaySeconds() == 3 && persistedDelay == 3 && setterCalls == 0 &&
                changeSignals == 0,
            "scrolling outside the delay title must not change the configured delay");

    sendWheel(delayTitleWrap, 120);
    require(
        row.delaySeconds() == 3 && persistedDelay == 3 && setterCalls == 0 && changeSignals == 0,
        "scrolling over the title container outside its text must not change the configured delay");

    sendWheel(shortcutButton, 120);
    require(row.delaySeconds() == 3 && persistedDelay == 3 && setterCalls == 0 &&
                changeSignals == 0,
            "scrolling over the shortcut button must not change the configured delay");

    const auto wheelCursor = delayTitleLabel->cursor();
    row.setEnabled(false);
    sendWheel(delayTitleLabel, 120);
    require(delayTitleLabel->cursor() != wheelCursor && row.delaySeconds() == 3 &&
                persistedDelay == 3 && setterCalls == 0 && changeSignals == 0,
            "a disabled delay title must neither advertise nor process wheel adjustments");
    row.setEnabled(true);
    require(delayTitleLabel->cursor() == wheelCursor,
            "enabling the row must restore the delay title's wheel cursor");
    require(sendWheel(delayTitleLabel, 120), "the delay title must consume handled wheel events");
    require(row.delaySeconds() == 4 && persistedDelay == 4 && setterCalls == 1 &&
                changeSignals == 1,
            "scrolling over the delay title must persist and publish a one-second increment");

    const QPoint titlePoint = delayTitleLabel->rect().center();
    QEnterEvent enterEvent(QPointF(titlePoint), QPointF(delayTitleLabel->mapTo(&row, titlePoint)),
                           QPointF(delayTitleLabel->mapToGlobal(titlePoint)));
    QCoreApplication::sendEvent(delayTitleLabel, &enterEvent);
    require(delayUnderline->isVisible() && delayUnderline->height() == 2 &&
                delayUnderline->property("highlightColor").value<QColor>() ==
                    scheme.map.presetColorHover.value(QStringLiteral("blue"),
                                                      scheme.map.colorPrimaryHover),
            "hovering the delay title must show a blue underline below the seconds value");
    QEvent leaveEvent(QEvent::Leave);
    QCoreApplication::sendEvent(delayTitleLabel, &leaveEvent);
    require(!delayUnderline->isVisible(),
            "leaving the delay title must hide the seconds underline");

    acceptWrites = false;
    sendWheel(delayTitleLabel, -120);
    require(row.delaySeconds() == 4 && persistedDelay == 4 && setterCalls == 2 &&
                changeSignals == 1,
            "a rejected delay write must leave the displayed and persisted values unchanged");
    acceptWrites = true;

    row.setDelaySeconds(100);
    const int callsAtUpperBound = setterCalls;
    sendWheel(delayTitleLabel, 120);
    require(row.delaySeconds() == 10 && setterCalls == callsAtUpperBound,
            "delay values and upward wheel input must clamp at ten seconds");

    row.setDelaySeconds(-100);
    const int callsAtLowerBound = setterCalls;
    sendWheel(delayTitleLabel, -120);
    require(row.delaySeconds() == 1 && setterCalls == callsAtLowerBound,
            "delay values and downward wheel input must clamp at one second");
}
} // namespace

int main(int argc, char** argv) {
    bool titleAndKeyButtonOnly = false;
    bool nativePrintScreenOnly = false;
    bool shortcutCancelOnly = false;
    for (int argumentIndex = 1; argumentIndex < argc; ++argumentIndex) {
        if (QString::fromLocal8Bit(argv[argumentIndex]) ==
            QStringLiteral("--title-and-key-button-only")) {
            titleAndKeyButtonOnly = true;
        }
        if (QString::fromLocal8Bit(argv[argumentIndex]) ==
            QStringLiteral("--native-print-screen-only")) {
            nativePrintScreenOnly = true;
        }
        if (QString::fromLocal8Bit(argv[argumentIndex]) ==
            QStringLiteral("--shortcut-cancel-only")) {
            shortcutCancelOnly = true;
        }
    }

    QApplication application(argc, argv);
    if (application.arguments().contains(QStringLiteral("--recording-area-only"))) {
        recordingShortcutRecorderAcceptsControlKeysAndEscape();
        return 0;
    }
    if (shortcutCancelOnly) {
        sharedShortcutFieldTracksDraftAndCommitsOnAcceptance();
        cancellingDuplicateScreenshotShortcutReleasesKeyboard();
        closedShortcutEditorCannotReacquireKeyboard();
        return 0;
    }
    if (nativePrintScreenOnly) {
        printScreenHookRecordsBeforeRegisteredShortcuts();
        return 0;
    }
    if (titleAndKeyButtonOnly) {
        compactTitleAndKeyButtonStylesMatchReference();
        return 0;
    }

    QTemporaryDir device;
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    require(device.isValid() && storage.initialize({device.path(), device.path(), 60000}).success,
            "use isolated storage for shortcut dialogs");
    shortcutPopupLayoutRemainsStable();
    keyDisplayUsesCanonicalLabels();
    sharedShortcutFieldTracksDraftAndCommitsOnAcceptance();
    displayRefreshUpdatesTheSettingsRowAndOpenEditor();
    unavailableShortcutsRemainVisibleInSettings();
    actionRowBordersRetainEqualThicknessAtFractionalScale();
    statusPresentationUsesSemanticTokens();
    disabledStatusPreservesKeysAndRetranslates();
    recorderAcceptsOnlyBackendSupportedShortcuts();
    guideShortcutRecorderAcceptsStandaloneAlt();
    recorderCapturesPhysicalKeysAndRejectsPhysicalDuplicates();
    globalRecorderRestoresRegistrationOnEveryExitPath();
    globalRecorderSuspensionSurvivesTransientModalHide();
    printScreenReleaseFollowsPlatformPolicy();
    deletingShortcutsWhileRecordingKeepsTheCorrectDraftRow();
    rejectedRemovalKeepsTheShortcutDraftOpen();
    printScreenRecordingPreservesEventOrderAndLifecycle();
    localShortcutRecordersUseOnlyNormalKeyEvents();
    applicationEnterRecorderUnifiesBothKeys();
    sharedRecorderForwardsBareShiftToValidation();
    recordingShortcutRecorderAcceptsControlKeysAndEscape();
    contextMenuRecorderAcceptsOnlyOneLogicalCharacter();
    shortcutRecorderCapturesStandardClose();
    shortcutRecordersOwnFocusNavigationKeysWhileRecording();
    nativePrintScreenRecordingPreservesModifiers();
    drawingRecorderUsesLocalValidationLanguage();
    shortcutReassignmentCommitsOnlyOnAcceptance();
    savedGlobalConflictExposesActionInStatusPopup();
    cancellingDuplicateScreenshotShortcutReleasesKeyboard();
    closedShortcutEditorCannotReacquireKeyboard();
    compactTitleAndKeyButtonStylesMatchReference();
    adjustableDelayUsesWheelAndClampsRange();
    globalShortcutInfoDismissalPersists(device.path());
    storage.shutdown();
    return 0;
}
