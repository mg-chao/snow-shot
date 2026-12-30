// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/components/specificappssettingswidget.h"
#include "snow_shot/platform/applicationpath.h"
#include "snow_shot/platform/applicationpicker.h"
#include "snow_shot/presentation/components/settingspageutils.h"
#include "snow_shot/presentation/settings/settingsruntimesession.h"
#include "snow_shot/presentation/styles/thememanager.h"
#include "antd_icons.h"
#include "widgets/alert.h"
#include "widgets/button.h"
#include "widgets/modal.h"
#include "widgets/scroll_area.h"

#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QLabel>
#include <QPainter>
#include <QVBoxLayout>
#include <algorithm>
#include <utility>

using namespace adqt::widgets;
namespace platform = snow_shot::platform;
namespace settings = snow_shot::presentation::settings;
namespace settings_ui = snow_shot::presentation::components;
namespace styles = snow_shot::presentation::styles;

namespace {
// QScrollArea caches its initial size hint. Prefer the current list height while
// still letting the layout shrink it to make room for the modal's actions.
class AppListItem final : public QWidgetItem {
  public:
    using QWidgetItem::QWidgetItem;

    QSize sizeHint() const override {
        auto hint = QWidgetItem::sizeHint();
        hint.setHeight(maximumSize().height());
        return hint;
    }
};

// Keep the original text for accessibility and tooltips, regardless of available width.
class AppLabel final : public QLabel {
  public:
    AppLabel(const QString& value, QWidget* parent) : QLabel(value, parent) {
        setTextFormat(Qt::PlainText);
        setToolTip(value);
        setAccessibleName(value);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    }

  protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.setPen(palette().color(QPalette::WindowText));
        painter.drawText(contentsRect(), Qt::AlignVCenter | Qt::AlignLeft,
                         fontMetrics().elidedText(text(), Qt::ElideMiddle, contentsRect().width()));
    }
};

class AppRow final : public QWidget {
  public:
    AppRow(const QString& applicationPath, QWidget* parent)
        : QWidget(parent), path(applicationPath), key(platform::applicationPathKey(path)),
          name(new AppLabel(QFileInfo(path).fileName(), this)),
          location(new AppLabel(QDir::toNativeSeparators(path), this)), remove(new AdButton(this)) {
        auto* row = new QHBoxLayout(this);
        auto* labels = new QVBoxLayout;
        labels->setSpacing(0);
        labels->addWidget(name);
        labels->addWidget(location);
        row->addLayout(labels, 1);
        remove->setObjectName(QStringLiteral("specificAppsRemove"));
        remove->setButtonStyle(AdButton::ButtonStyle::Text);
        remove->setAccentRole(AdButton::AccentRole::Danger);
        remove->setToolTip(location->text());
        row->addWidget(remove);
        retranslateUi();
    }

    void retranslateUi() {
        remove->setText(SpecificAppsSettingsWidget::tr("Remove"));
        remove->setAccessibleName(
            SpecificAppsSettingsWidget::tr("Remove %1").arg(location->text()));
    }

    void applyTheme(const styles::ThemeColorScheme& scheme) {
        const auto& metric = scheme.metricAlias;
        layout()->setContentsMargins(0, metric.paddingXS,
                                     metric.scrollbarThickness + metric.marginXS, metric.paddingXS);
        settings_ui::applySettingItemTheme(name, location, scheme);
    }

    const QString path;
    const QString key;
    QLabel* name;
    QLabel* location;
    AdButton* remove;
};
} // namespace

class SpecificAppsSettingsWidget::Editor final : public QWidget {
  public:
    enum class Notice { Clear, Duplicate, Invalid, SaveFailed, Changed };

    Editor(AdModal& modal, const QStringList& paths, Picker picker)
        : m_modal(modal), m_picker(std::move(picker)) {
        auto* body = new QVBoxLayout(this);
        body->setContentsMargins(0, 0, 0, 0);
        m_add = new AdButton(this);
        m_add->setIconRef(adqt::icons::antd::outlined::Plus());
        m_add->setObjectName(QStringLiteral("specificAppsAdd"));
        body->addWidget(m_add, 0, Qt::AlignRight);

        m_alert = new AdAlert(this);
        m_alert->hide();
        body->addWidget(m_alert);
        m_empty = new QLabel(this);
        m_empty->setAlignment(Qt::AlignCenter);
        m_empty->setWordWrap(true);
        m_empty->setObjectName(QStringLiteral("specificAppsEmpty"));
        body->addWidget(m_empty);

        m_scroll = new AdScrollArea(this);
        auto* list = new QWidget;
        m_list = new QVBoxLayout(list);
        m_list->setContentsMargins(0, 0, 0, 0);
        m_list->setSpacing(0);
        m_scroll->setContentWidget(list);
        list->setAutoFillBackground(false);
        body->addItem(new AppListItem(m_scroll));
        for (const auto& path : paths)
            appendRow(path);
        applyTheme(styles::ThemeManager::instance().themeColorScheme());
        retranslateUi(modal.windowTitle());
        connect(m_add, &AdButton::clicked, this, [this] { chooseApp(); });
        modal.setInitialFocusWidget(m_add);
        modal.ownerWindow()->installEventFilter(this);
        fitOwnerWidth();
    }

    QStringList paths() const {
        QStringList result;
        result.reserve(m_rows.size());
        for (const auto* row : m_rows)
            result.append(row->path);
        return result;
    }

    void applyTheme(const styles::ThemeColorScheme& scheme) {
        const auto& metric = scheme.metricAlias;
        layout()->setSpacing(metric.marginSM);
        settings_ui::configureSettingsScrollArea(m_scroll, metric);
        m_empty->setMargin(metric.paddingLG);
        QPalette colors = m_empty->palette();
        colors.setColor(QPalette::WindowText, scheme.map.colorTextSecondary);
        m_empty->setPalette(colors);
        for (auto* row : std::as_const(m_rows))
            row->applyTheme(scheme);
        updateList();
    }

    void retranslateUi(const QString& title) {
        m_modal.setWindowTitle(title);
        m_modal.setAcceptText(SpecificAppsSettingsWidget::tr("Save"));
        m_modal.setRejectText(SpecificAppsSettingsWidget::tr("Cancel"));
        m_add->setText(SpecificAppsSettingsWidget::tr("Add app"));
        m_empty->setText(SpecificAppsSettingsWidget::tr("No apps added"));
        for (auto* row : std::as_const(m_rows))
            row->retranslateUi();
        showNotice(m_notice);
    }

    void showNotice(Notice notice) {
        m_notice = notice;
        QString text;
        switch (notice) {
        case Notice::Clear:
            m_alert->hide();
            return;
        case Notice::Duplicate:
            text = SpecificAppsSettingsWidget::tr("This app is already in the list");
            break;
        case Notice::Invalid:
#ifdef Q_OS_MACOS
            text = SpecificAppsSettingsWidget::tr("Select a local application bundle (.app)");
#else
            text = SpecificAppsSettingsWidget::tr("Select a local executable file (.exe)");
#endif
            break;
        case Notice::SaveFailed:
            text = SpecificAppsSettingsWidget::tr("Could not save the app list. Try again");
            break;
        case Notice::Changed:
            text = SpecificAppsSettingsWidget::tr(
                "The app list changed. Reopen the dialog to review it");
            break;
        }
        m_alert->setSeverity(notice == Notice::Duplicate ? AdAlert::Severity::Info
                                                         : AdAlert::Severity::Error);
        m_alert->setText(text);
        m_alert->show();
    }

  private:
    void fitOwnerWidth() {
        if (const auto* owner = m_modal.ownerWindow())
            m_modal.setPreferredWidth(std::min(560, owner->width() - 32));
    }

    bool eventFilter(QObject* watched, QEvent* event) override {
        // Wait for AdModal to resize the overlay before measuring its available width.
        if (event->type() == QEvent::Resize && watched == m_modal.ownerWindow())
            QMetaObject::invokeMethod(this, &Editor::fitOwnerWidth, Qt::QueuedConnection);
        return QWidget::eventFilter(watched, event);
    }

    void updateList() {
        m_empty->setVisible(m_rows.isEmpty());
        m_scroll->setVisible(!m_rows.isEmpty());
        if (!m_rows.isEmpty()) {
            const int rowHeight = m_rows.first()->sizeHint().height();
            m_scroll->setMinimumHeight(rowHeight);
            m_scroll->setMaximumHeight(rowHeight * std::min(m_list->count(), 5));
        }
    }

    void appendRow(const QString& path) {
        auto* row = new AppRow(path, m_scroll->contentWidget());
        m_rows.append(row);
        m_list->addWidget(row);
        connect(row->remove, &AdButton::clicked, this, [this, row] {
            const auto index = m_rows.indexOf(row);
            if (index < 0)
                return;
            m_rows.removeAt(index);
            m_list->removeWidget(row);
            row->hide();
            row->deleteLater();
            showNotice(Notice::Clear);
            updateList();
            auto* next =
                m_rows.isEmpty() ? m_add : m_rows.at(std::min(index, m_rows.size() - 1))->remove;
            next->setFocus(Qt::OtherFocusReason);
        });
    }

    void chooseApp() {
        m_add->setEnabled(false);
        m_picker(this, [guard = QPointer<Editor>(this)](const QString& selected) {
            if (!guard || !guard->m_modal.isOpen())
                return;
            guard->m_add->setEnabled(true);
            guard->m_add->setFocus(Qt::OtherFocusReason);
            if (!selected.isEmpty())
                guard->addApp(selected);
        });
    }

    void addApp(const QString& selected) {
        const auto path = platform::normalizedApplicationPath(selected);
        if (path.isEmpty() || !platform::isSelectableApplication(path)) {
            showNotice(Notice::Invalid);
            return;
        }
        const auto key = platform::applicationPathKey(path);
        for (auto* row : std::as_const(m_rows)) {
            if (row->key == key) {
                showNotice(Notice::Duplicate);
                m_scroll->ensureWidgetVisible(row);
                return;
            }
        }
        showNotice(Notice::Clear);
        appendRow(path);
        m_rows.last()->applyTheme(styles::ThemeManager::instance().themeColorScheme());
        updateList();
        QMetaObject::invokeMethod(
            this,
            [this] {
                if (!m_rows.isEmpty())
                    m_scroll->ensureWidgetVisible(m_rows.last());
            },
            Qt::QueuedConnection);
    }

    AdModal& m_modal;
    Picker m_picker;
    Notice m_notice = Notice::Clear;
    QList<AppRow*> m_rows;
    QLabel* m_empty = nullptr;
    AdAlert* m_alert = nullptr;
    AdButton* m_add = nullptr;
    AdScrollArea* m_scroll = nullptr;
    QVBoxLayout* m_list = nullptr;
};

SpecificAppsSettingsWidget::SpecificAppsSettingsWidget(
    const settings::SettingsItemDefinition& definition, settings::SettingsRuntimeSession& session,
    QWidget* parent, Picker picker)
    : SettingsCustomWidget(parent), m_definition(definition), m_session(session),
      m_picker(picker ? std::move(picker) : platform::chooseApplicationPath) {
    auto* body = new QVBoxLayout(this);
    body->setContentsMargins(0, 0, 0, 0);
    m_manage = new AdButton(this);
    m_manage->setObjectName(QStringLiteral("specificAppsManage"));
    m_manage->setButtonStyle(AdButton::ButtonStyle::Outline);
    const auto scheme = styles::ThemeManager::instance().themeColorScheme();
    body->addWidget(settings_ui::createSettingItemRow(this, scheme.metricAlias, &m_title,
                                                      &m_description, m_manage, {}));
    setFocusProxy(m_manage);
    connect(m_manage, &AdButton::clicked, this, &SpecificAppsSettingsWidget::openEditor);
    connect(&session, &settings::SettingsRuntimeSession::fieldChanged, this,
            [this](const QString& id) {
                if (id == m_definition.id)
                    updateButton();
            });
    applyTheme(scheme);
    retranslateUi();
}

void SpecificAppsSettingsWidget::applyTheme(const styles::ThemeColorScheme& scheme) {
    settings_ui::applySettingItemTheme(m_title, m_description, scheme);
    if (m_editor)
        m_editor->applyTheme(scheme);
}

void SpecificAppsSettingsWidget::updateButton() {
    const auto& state = m_session.state(m_definition.id);
    m_manage->setEnabled(state.enabled);
    const auto count = state.acceptedValue.toStringList().size();
    m_manage->setText(tr("Manage apps (%1)").arg(count));
    m_manage->setAccessibleDescription(m_title->text());
}

void SpecificAppsSettingsWidget::retranslateUi() {
    m_title->setText(m_definition.title.translated());
    m_description->setText(m_definition.description.translated());
    updateButton();
    if (m_editor)
        m_editor->retranslateUi(m_title->text());
}

void SpecificAppsSettingsWidget::changeEvent(QEvent* event) {
    SettingsCustomWidget::changeEvent(event);
    if (event->type() == QEvent::LanguageChange)
        retranslateUi();
}

void SpecificAppsSettingsWidget::openEditor() {
    if (m_editor)
        return;
    auto* modal = new AdModal(this);
    modal->setObjectName(QStringLiteral("specificAppsDialog"));
    modal->setOwnerWindow(window());
    modal->setMode(AdModal::Mode::Overlay);
    modal->setCentered(true);
    modal->setWindowTitle(m_title->text());
    modal->setCloseOnMaskClick(false);
    modal->setClosePolicy(AdModal::ClosePolicy::Manual);
    modal->setStandardButtons(AdModal::StandardButton::Ok | AdModal::StandardButton::Cancel);
    const auto initial = m_session.state(m_definition.id).acceptedValue.toStringList();
    m_editor = new Editor(*modal, initial, m_picker);
    modal->setContentWidget(m_editor);
    connect(modal, &AdModal::closeRequested, this,
            [this, modal, initial](AdModal::CloseReason reason) {
                if (reason != AdModal::CloseReason::OkAction) {
                    modal->reject();
                    return;
                }
                const auto paths = m_editor->paths();
                // Store notifications are coalesced until the next event loop turn.
                // Read this field now so a newer local edit cannot be overwritten.
                m_session.refreshField(m_definition.id);
                const auto current = m_session.state(m_definition.id).acceptedValue.toStringList();
                if (paths == initial || paths == current) {
                    modal->accept();
                    return;
                }
                if (current != initial) {
                    m_editor->showNotice(Editor::Notice::Changed);
                    return;
                }
                if (!m_session.submitDraft(m_definition.id, paths) ||
                    m_session.state(m_definition.id).phase != settings::SettingsWritePhase::Clean) {
                    // The dialog owns the draft until Save succeeds, including retries and
                    // cancellation.
                    m_session.discard(m_definition.id);
                    m_editor->showNotice(Editor::Notice::SaveFailed);
                    return;
                }
                modal->accept();
            });
    connect(modal, &AdModal::finished, this, [this, modal] {
        m_editor = nullptr;
        modal->deleteLater();
    });
    modal->open();
}
