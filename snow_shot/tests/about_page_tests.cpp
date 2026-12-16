#include "snow_shot/presentation/components/aboutpagewidget.h"
#include "snow_shot/presentation/components/contentcardwidget.h"
#include "snow_shot/presentation/components/maincontentheaderwidget.h"
#include "snow_shot/presentation/components/sidebarwidget.h"
#include "snow_shot/presentation/globalshortcutmanager.h"
#include "snow_shot/presentation/languagemanager.h"
#include "snow_shot/presentation/mainwindow.h"
#include "snow_shot/presentation/settings/settingsbackend.h"
#include "snow_shot/presentation/settings/settingsruntimesession.h"
#include "snow_shot/presentation/settings/settingssearchindex.h"
#include "snow_shot/presentation/styles/thememanager.h"
#include "snow_shot/presentation/websiteurl.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/configurationschema.h"
#include "snow_shot/update/updateservice.h"
#include "../src/update/macosupdatedriver_p.h"
#include "snow_shot/app/distribution.h"

#include "widgets/button.h"
#include "widgets/divider.h"
#include "widgets/progress.h"
#include "widgets/spin.h"
#include "theme/theme.h"
#include "widgets/navigation_menu.h"
#include "widgets/scroll_area.h"
#include "widgets/select.h"
#include "widgets/tabs.h"

#include <QApplication>
#include <QAbstractButton>
#include <QClipboard>
#include <QDir>
#include <QEnterEvent>
#include <QEvent>
#include <QEventLoop>
#include <QFileInfo>
#include <QFontDatabase>
#include <QGraphicsDropShadowEffect>
#include <QJsonObject>
#include <QJsonArray>
#include <QLabel>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPointer>
#include <QScreen>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStringList>
#include <QTemporaryDir>
#include <QTimer>
#include <QTranslator>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>

namespace settings = snow_shot::presentation::settings;
namespace styles = snow_shot::presentation::styles;

namespace {
using adqt::widgets::AdProgress;
using adqt::widgets::AdSpin;
#ifdef Q_OS_MACOS
class AboutUpdateDriver final : public snow_shot::update::detail::MacOSUpdateDriver {
  public:
    void start(const QString&) override {
        changed({snow_shot::update::UpdateState::Idle, {}, {}, 0, 0}, true, true, true);
    }
    void setMode(const QString&) override {}
    void check(bool) override {
        finished(QStringLiteral("check"), QStringLiteral("failed"));
    }
    void download() override {}
    void cancel() override {}
    void install() override {}
    void retranslate() override {}
};
#endif
snow_shot::update::UpdateService::Options aboutUpdateOptions() {
    snow_shot::update::UpdateService::Options options;
#ifdef Q_OS_MACOS
    options.macOSDriverFactory = [] { return std::make_unique<AboutUpdateDriver>(); };
#endif
    return options;
}
void startAboutUpdates(snow_shot::update::UpdateService& service) {
#ifdef Q_OS_MACOS
    service.start();
#else
    Q_UNUSED(service);
#endif
}

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

QString expectedTranslation(const QTranslator& catalog, const QString& locale, const char* context,
                            const char* source) {
    // English identity entries are intentionally omitted from the compact source catalog.
    // Keep requiring real localized entries while exercising Qt's normal source fallback.
    require(locale == QStringLiteral("en_US") || !catalog.translate(context, source).isEmpty(),
            "localized About UI text must exist in the compiled catalog");
    return QCoreApplication::translate(context, source);
}

void flushEvents() {
    // A resize can enqueue a second layout pass after the responsive grid has changed columns.
    for (int pass = 0; pass < 4; ++pass) {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
    }
}

template <typename T> T* child(QObject& parent, const char* name) {
    auto* result = parent.findChild<T*>(QString::fromLatin1(name));
    require(result != nullptr, name);
    return result;
}

void snapshot(QWidget& widget, const QString& name) {
    const QString directory = qEnvironmentVariable("SNOW_SHOT_ABOUT_SNAPSHOT_DIR");
    if (!directory.isEmpty()) {
        require(QDir().mkpath(directory), "create About preview directory");
        require(widget.grab().save(QDir(directory).filePath(name + QStringLiteral(".png"))),
                "save About preview");
    }
}

class StyleChangeRecorder final : public QObject {
  public:
    QStringList styles;

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() == QEvent::StyleChange) {
            styles.push_back(static_cast<QWidget*>(watched)->styleSheet());
        }
        return false;
    }
};

void themeAndSkinChangesUpdateOnlyAffectedBackgrounds() {
    auto& themeManager = styles::ThemeManager::instance();
    themeManager.setThemeAppearance(styles::ThemeAppearance::Light);
    snow_shot::update::UpdateService updates(aboutUpdateOptions());
    AboutPageWidget page(nullptr, {}, &updates);
    page.resize(920, 680);
    page.show();
    flushEvents();
    auto* panel = child<QWidget>(page, "aboutVersionPanel");
    auto* name = child<QLabel>(page, "aboutProductName");
    StyleChangeRecorder recorder;
    panel->installEventFilter(&recorder);
    for (const auto appearance : {styles::ThemeAppearance::Dark, styles::ThemeAppearance::Light}) {
        const QString previous = panel->styleSheet();
        recorder.styles.clear();
        themeManager.setThemeAppearance(appearance);
        require(recorder.styles.size() == 1 && recorder.styles.first() != previous,
                "an unskinned About theme change must apply its new background exactly once");
    }
    auto& controlTheme = adqt::theme::ThemeManager::instance();
    QWidget unrelated;
    adqt::theme::ThemeOverride unrelatedOverride;
    unrelatedOverride.backgroundOpacity = 0.4;
    recorder.styles.clear();
    controlTheme.setScopeOverride(&unrelated, unrelatedOverride);
    require(recorder.styles.isEmpty(),
            "an unrelated skin must not restyle the unskinned About backgrounds");
    controlTheme.clearScopeOverride(&unrelated);
    const auto wordmark = name->pixmap().toImage();
    const QString opaque = panel->styleSheet();
    for (const qreal opacity : {0.4, 0.0, 1.0}) {
        adqt::theme::ThemeOverride overrideValue;
        overrideValue.backgroundOpacity = opacity;
        recorder.styles.clear();
        controlTheme.setScopeOverride(&page, overrideValue);
        require(!recorder.styles.isEmpty() && name->pixmap().toImage() == wordmark,
                "About skin opacity edits must update backgrounds without changing the wordmark");
        if (opacity == 1.0) {
            require(panel->styleSheet() == opaque,
                    "full About mask opacity must restore its original background style");
        } else {
            require(panel->styleSheet() != opaque,
                    "About backgrounds must reflect a translucent skin mask");
        }
    }
    recorder.styles.clear();
    controlTheme.clearScopeOverride(&page);
    require(recorder.styles.isEmpty(),
            "removing an already opaque skin scope must not restyle About backgrounds");
}

void brandImagesFollowTheScreenWithoutResizing() {
    const auto screens = QGuiApplication::screens();
    require(screens.size() == 2 && screens.first()->devicePixelRatio() == 1 &&
                screens.last()->devicePixelRatio() == 2,
            "the About fixture needs a 1x and a 2x screen");
    QWidget window;
    window.resize(700, 540);
    AboutPageWidget page(&window);
    page.resize(window.size());
    auto* viewport = child<adqt::widgets::AdScrollArea>(page, "pageScrollArea")->viewport();
    window.show();
    flushEvents();
    const auto initialSize = viewport->size();
    for (auto* screen : {screens.first(), screens.last(), screens.first()}) {
        window.move(screen->geometry().topLeft() + QPoint(100, 100));
        flushEvents();
        require(window.screen() == screen && viewport->size() == initialSize,
                "moving screens leaves the logical About viewport unchanged");
        for (const auto* name : {"aboutProductName", "aboutLogo"}) {
            auto* label = child<QLabel>(page, name);
            require(!label->pixmap().isNull() &&
                        label->pixmap().devicePixelRatio() == screen->devicePixelRatio(),
                    "About artwork uses the destination screen's pixel ratio without a resize");
        }
    }
}

void versionIsExactSelectableAndCopyable() {
    const QString version = QStringLiteral("12.34.56-beta.7+build.89");
    QCoreApplication::setApplicationVersion(version);
    AboutPageWidget page;
    auto* value = child<QLabel>(page, "aboutVersionValue");
    auto* copy = child<adqt::widgets::AdButton>(page, "aboutCopyVersion");
    require(value->text() == version, "display the complete version including prerelease metadata");
    require(value->accessibleName().contains(version), "screen readers can identify the version");
    require(value->textFormat() == Qt::PlainText &&
                value->textInteractionFlags().testFlag(Qt::TextSelectableByKeyboard) &&
                value->textInteractionFlags().testFlag(Qt::TextSelectableByMouse),
            "version is plain text and selectable with mouse and keyboard");
    require(copy->isEnabled() && copy->focusPolicy() == Qt::StrongFocus,
            "copy action is keyboard accessible");
    require(!child<QLabel>(page, "aboutPreviewBadge")->isHidden(),
            "prerelease versions carry a preview badge");
    const auto* copyIcon = copy->iconRef().descriptor();
    require(copyIcon && copy->text().isEmpty(), "the version row uses an icon-only copy action");
    copy->click();
    require(QApplication::clipboard()->text() == version, "copy the exact displayed version");
    require(copy->accessibleName() == QStringLiteral("Copied") && copy->iconRef().isValid() &&
                copy->iconRef().descriptor() != copyIcon,
            "show accessible copy feedback");
    auto* timer = child<QTimer>(page, "aboutCopyFeedbackTimer");
    require(timer != nullptr && timer->isActive(), "copy feedback expires");
    timer->stop();
    require(QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection),
            "simulate feedback timeout without waiting");
    require(copy->accessibleName() == QStringLiteral("Copy version number") &&
                copy->iconRef().descriptor() == copyIcon,
            "restore the copy action after feedback");
}

void absentVersionDoesNotInventARelease() {
    for (const QString& version : {QString(), QStringLiteral("   ")}) {
        QCoreApplication::setApplicationVersion(version);
        AboutPageWidget page;
        require(child<QLabel>(page, "aboutVersionValue")->text() == QStringLiteral("Unavailable"),
                "missing version uses a translated fallback");
        require(!child<adqt::widgets::AdButton>(page, "aboutCopyVersion")->isEnabled(),
                "missing version cannot be copied");
        require(child<QLabel>(page, "aboutPreviewBadge")->isHidden(),
                "missing versions do not claim to be preview releases");
    }
}

void stableVersionsDoNotClaimToBePreviews() {
    for (const QString& version :
         {QStringLiteral("1.0.0"), QStringLiteral("1.0.0+build-beta.89")}) {
        QCoreApplication::setApplicationVersion(version);
        AboutPageWidget page;
        require(child<QLabel>(page, "aboutPreviewBadge")->isHidden(),
                "stable releases remain stable even with hyphens in build metadata");
        require(child<QLabel>(page, "aboutVersionValue")->text() == version,
                "stable releases preserve build metadata");
    }
}

void wrappedVersionAndPreviewBadgeFit() {
    QCoreApplication::setApplicationVersion(QStringLiteral("12.34.56-beta.7+build.89"));
    auto& manager = styles::ThemeManager::instance();
    const int initialFontSize = manager.appFontSize();
    AboutPageWidget page;
    page.resize(360, 540);
    page.show();
    auto* value = child<QLabel>(page, "aboutVersionValue");
    auto* badge = child<QLabel>(page, "aboutPreviewBadge");
    auto* notes = child<QAbstractButton>(page, "aboutReleaseNotes");
    QTranslator translator;
    require(translator.load(QStringLiteral(SNOW_SHOT_TEST_TRANSLATIONS_DIR "/snow_shot_ru.qm")),
            "load the long Russian preview label");
    QCoreApplication::installTranslator(&translator);
    flushEvents();
    require(badge->isVisible() && badge->height() >= badge->heightForWidth(badge->width()) &&
                badge->geometry().top() > value->geometry().bottom() &&
                badge->geometry().bottom() < notes->geometry().top(),
            "the entire translated preview badge fits between the version and changelog");
    page.resize(260, 540);
    for (const int size : {24, 32}) {
        require(manager.setAppFontSize(size), "enable large version text");
        flushEvents();
        for (auto* label : {value, badge}) {
            require(label->width() >= label->minimumSizeHint().width() &&
                        label->height() >= label->heightForWidth(label->width()),
                    "each wrapped label fits its longest word and all its lines");
        }
        require(value->wordWrap() && value->geometry().bottom() < badge->geometry().top() &&
                    badge->geometry().bottom() < notes->geometry().top(),
                "the prerelease suffix and translated badge stay visible when both wrap");
    }
    page.resize(900, 540);
    flushEvents();
    const auto& metric = manager.themeColorScheme().metricAlias;
    require(value->font().pixelSize() == metric.fontSize &&
                badge->font().pixelSize() == metric.fontSizeSM,
            "widening the page restores the requested font sizes");
    QCoreApplication::removeTranslator(&translator);
    require(manager.setAppFontSize(initialFontSize), "restore the About font size");
    page.resize(700, 540);
    flushEvents();
    require(!value->wordWrap() && value->height() < 2 * value->fontMetrics().height() &&
                value->geometry().right() < badge->geometry().left(),
            "returning to a wide page restores the single version row");
}

void projectLinksFitWithoutCards() {
    using adqt::widgets::AdButton;
    AboutPageWidget page;
    page.show();
    auto* scroll = child<adqt::widgets::AdScrollArea>(page, "pageScrollArea");
    for (const int width : {700, 360, 700}) {
        page.resize(width, 540);
        flushEvents();
        QList<QRect> links;
        for (const char* name :
             {"aboutWebsite", "aboutSourceCode", "aboutFeedback", "aboutQqGroup4"}) {
            auto* button = child<AdButton>(page, name);
            require(button->buttonStyle() == AdButton::ButtonStyle::Link &&
                        button->accentRole() == AdButton::AccentRole::Neutral &&
                        button->iconRef().isValid() && button->text() == button->accessibleName() &&
                        button->findChildren<QLabel*>().isEmpty(),
                    "resource links use standard icon and text buttons without descriptions");
            const QRect bounds(button->mapTo(scroll->widget(), QPoint()), button->size());
            require(scroll->widget()->rect().contains(bounds) &&
                        bounds.width() >= button->sizeHint().width(),
                    "the entire link label fits inside the page");
            for (const auto& other : links) {
                require(!bounds.intersects(other), "resource links never overlap");
            }
            links.append(bounds);
        }
        require((links.first().top() == links.last().top()) == (width == 700),
                "resource links wrap at narrow widths and return to a single row");
    }
    for (const char* name : {"aboutWebsite", "aboutPrivacyPolicy"}) {
        auto* button = child<AdButton>(page, name);
        const auto geometry = button->geometry();
        QEnterEvent enter(QPointF(1, 1), QPointF(1, 1), QPointF(1, 1));
        QCoreApplication::sendEvent(button, &enter);
        require(button->accentRole() == AdButton::AccentRole::Primary,
                "hover highlights resource and policy links");
        QEvent leave(QEvent::Leave);
        QCoreApplication::sendEvent(button, &leave);
        flushEvents();
        require(button->accentRole() == AdButton::AccentRole::Neutral &&
                    button->geometry() == geometry,
                "links return to their neutral style without affecting layout");
    }
}

void storeUpdatesOpenMicrosoftStore() {
#ifdef Q_OS_WIN
    snow_shot::update::UpdateService::Options options;
    options.storeManaged = true;
    snow_shot::update::UpdateService updates(std::move(options));
    QList<QUrl> opened;
    bool nativeOperation = false;
    QObject::connect(&updates, &snow_shot::update::UpdateService::operationFinished, &updates,
                     [&](const QString&, const QString&) { nativeOperation = true; });
    AboutPageWidget page(
        nullptr,
        [&](const QUrl& url) {
            opened.append(url);
            return true;
        },
        &updates);
    page.resize(700, 540);
    page.show();
    flushEvents();
    auto* action = child<adqt::widgets::AdButton>(page, "aboutUpdateAction");
    require(action->isEnabled() && action->text() == QStringLiteral("Open Microsoft Store") &&
                child<QLabel>(page, "aboutUpdateStatus")->text() ==
                    QStringLiteral("Updates are managed by Microsoft Store") &&
                !child<AdProgress>(page, "aboutUpdateProgress")->isVisible() &&
                !child<adqt::widgets::AdButton>(page, "aboutUpdateCheck")->isVisible() &&
                !child<adqt::widgets::AdButton>(page, "aboutUpdateCancel")->isVisible(),
            "Store About exposes only the external update manager");
    action->click();
    require(opened == QList<QUrl>{QUrl(QStringLiteral("ms-windows-store://downloadsandupdates"))} &&
                !nativeOperation && !updates.busy(),
            "Store update action opens its documented URI without native updater work");
#endif
}

void projectLinksAreExplicitAccessibleAndRecoverable() {
    QList<QUrl> opened;
    bool canOpen = true;
    AboutPageWidget page(nullptr, [&](const QUrl& url) {
        opened.append(url);
        return canOpen;
    });
    page.resize(700, 540);
    page.show();
    flushEvents();
    require(opened.isEmpty(), "About does not open links or check for updates on construction");
    require(page.findChild<QAbstractButton*>(QStringLiteral("aboutQqGroup2")) == nullptr,
            "About no longer offers QQ Group 2");
    require(page.findChild<QAbstractButton*>(QStringLiteral("aboutQqGroup3")) == nullptr,
            "About no longer offers QQ Group 3");
    snapshot(page, QStringLiteral("about-actions"));
    const QUrl websiteUrl(QStringLiteral(SNOW_SHOT_TEST_WEBSITE_URL));
    const QString project = QStringLiteral(SNOW_SHOT_TEST_PROJECT_URL);
    const std::array<std::pair<const char*, QUrl>, 7> links{{
        {"aboutWebsite", websiteUrl},
        {"aboutSourceCode", QUrl(project)},
        {"aboutFeedback", QUrl(project + QStringLiteral("/issues"))},
        {"aboutReleaseNotes", websiteUrl.resolved(QUrl(QStringLiteral("/changelog.html")))},
        {"aboutQqGroup4", QUrl(QStringLiteral(SNOW_SHOT_TEST_QQ_GROUP_4_URL))},
        {"aboutPrivacyPolicy", QUrl(snow_shot::app::distribution::privacyPolicyUrl())},
        {"aboutUserAgreement", QUrl(QStringLiteral("https://snowshot.top/terms.html"))},
    }};
    for (const auto& [name, url] : links) {
        auto* button = child<QAbstractButton>(page, name);
        require(button->focusPolicy() == Qt::StrongFocus && !button->accessibleName().isEmpty(),
                "every project action is named and keyboard accessible");
        require(button->toolTip().section(u'\n', -1) == url.toDisplayString(),
                "project actions expose their exact destinations");
        button->setFocus();
        for (const auto key : {Qt::Key_Space, Qt::Key_Return}) {
            const auto previousCount = opened.size();
            QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
            QKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier);
            QCoreApplication::sendEvent(button, &press);
            QCoreApplication::sendEvent(button, &release);
            require(opened.size() == previousCount + 1 && opened.back() == url,
                    "Space and Enter open exactly the requested project destination");
        }
    }
    page.resize(360, 240);
    flushEvents();
    canOpen = false;
    child<QAbstractButton>(page, "aboutWebsite")->click();
    flushEvents();
    auto* error = child<QLabel>(page, "aboutLinkError");
    require(!error->isHidden() && error->text().contains(links.front().second.toDisplayString()) &&
                error->textInteractionFlags().testFlag(Qt::TextSelectableByKeyboard),
            "failed browser launches show the selectable destination without a modal dialog");
    auto* scroll = child<adqt::widgets::AdScrollArea>(page, "pageScrollArea");
    require(scroll->viewport()->rect().contains(
                QRect(error->mapTo(scroll->viewport(), QPoint()), error->size())),
            "link failures are scrolled into view after the narrow layout has settled");
    for (const QString& locale : {QStringLiteral("en_US"), QStringLiteral("zh_CN"),
                                  QStringLiteral("zh_TW"), QStringLiteral("ru")}) {
        QTranslator translator;
        require(translator.load(QStringLiteral(SNOW_SHOT_TEST_TRANSLATIONS_DIR) +
                                QStringLiteral("/snow_shot_%1.qm").arg(locale)),
                "load link failure translation");
        QCoreApplication::installTranslator(&translator);
        flushEvents();
        require(error->text() ==
                    expectedTranslation(translator, locale, "AboutPageWidget",
                                        "Could not open the link. Open %1 in your browser")
                        .arg(links.front().second.toDisplayString()),
                "an existing link error retranslates and preserves its destination");
        QCoreApplication::removeTranslator(&translator);
        flushEvents();
    }
    canOpen = true;
    child<QAbstractButton>(page, "aboutWebsite")->click();
    require(error->isHidden() && error->text().isEmpty(), "successful retries clear link errors");
    page.hide();
}

void websiteLinksFollowApplicationLanguage() {
    using snow_shot::presentation::localizedWebsiteUrl;
    QList<QUrl> opened;
    AboutPageWidget page(nullptr, [&](const QUrl& url) {
        opened.append(url);
        return true;
    });
    page.resize(700, 540);
    page.show();
    auto& languages = snow_shot::presentation::LanguageManager::instance();
    const QString previousLanguage = languages.languagePreference();
    const QUrl website(QStringLiteral(SNOW_SHOT_TEST_WEBSITE_URL));
    const QUrl privacy(snow_shot::app::distribution::privacyPolicyUrl());
    const QUrl terms(snow_shot::app::distribution::userAgreementUrl());
    const std::pair<const char*, bool> locales[] = {
        {"en_US", false},
        {"zh_CN", true},
        {"zh_TW", true},
        {"ru", false},
    };
    for (const auto& [locale, chinese] : locales) {
        require(languages.setLanguage(QString::fromLatin1(locale)), "select the About language");
        flushEvents();
        const QString prefix = chinese ? QStringLiteral("/zh") : QString();
        const std::pair<const char*, QUrl> links[] = {
            {"aboutWebsite", chinese ? website.resolved(QUrl(QStringLiteral("/zh/"))) : website},
            {"aboutReleaseNotes",
             website.resolved(QUrl(prefix + QStringLiteral("/changelog.html")))},
            {"aboutPrivacyPolicy",
             privacy.path() == QStringLiteral("/privacy.html") && privacy.host() == terms.host()
                 ? privacy.resolved(QUrl(prefix + QStringLiteral("/privacy.html")))
                 : localizedWebsiteUrl(privacy)},
            {"aboutUserAgreement", terms.resolved(QUrl(prefix + QStringLiteral("/terms.html")))},
        };
        for (const auto& [name, url] : links) {
            auto* button = child<QAbstractButton>(page, name);
            require(button->toolTip() == url.toDisplayString(),
                    "the website tooltip follows the current application language");
            const auto previousCount = opened.size();
            button->click();
            require(opened.size() == previousCount + 1 && opened.back() == url,
                    "the About link opens the website page for the current application language");
        }

        const QUrl relative(QStringLiteral("/zh/guide%2Fintro.html?tab=1%262#heading"));
        const QUrl expected = website.resolved(
            QUrl(prefix + QStringLiteral("/guide%2Fintro.html?tab=1%262#heading")));
        require(
            localizedWebsiteUrl(relative) == expected && localizedWebsiteUrl(expected) == expected,
            "website paths safely switch languages and preserve URL encoding, query and fragment");
        const QUrl external(QStringLiteral("https://example.org/zh/privacy.html?tab=1#heading"));
        require(localizedWebsiteUrl(external) == external,
                "external URLs keep their original destinations");
    }
    require(languages.setLanguage(previousLanguage), "restore the About language");
    flushEvents();
    page.hide();
}

void largerTypeKeepsEveryActionReachable() {
    auto& manager = styles::ThemeManager::instance();
    styles::ThemeStyleConfig config;
    config.fontSize = 20;
    manager.setThemeStyleConfig(config);
    QCoreApplication::setApplicationVersion(QStringLiteral("12.34.56-beta.7+build.89"));
    snow_shot::update::UpdateService updates(aboutUpdateOptions());
    startAboutUpdates(updates);
    const_cast<snow_shot::update::UpdateStatus&>(updates.status()) = {
        snow_shot::update::UpdateState::Available,
        QStringLiteral("12.34.56-beta.8+build.90"),
        {},
        0,
        0};
    AboutPageWidget page(nullptr, [](const QUrl&) { return true; }, &updates);
    page.resize(360, 360);
    page.show();
    flushEvents();
    auto* scroll = child<adqt::widgets::AdScrollArea>(page, "pageScrollArea");
    require(scroll->horizontalScrollBar()->maximum() == 0,
            "larger fonts and a narrow page never require horizontal scrolling");
    const auto agreementRect = child<QAbstractButton>(page, "aboutUserAgreement")->geometry();
    const auto privacyRect = child<QAbstractButton>(page, "aboutPrivacyPolicy")->geometry();
    require(agreementRect.top() == privacyRect.top() && agreementRect.right() < privacyRect.left(),
            "legal links share one row without overlap even with larger fonts");
    snapshot(page, QStringLiteral("about-large-type"));
    auto* value = child<QLabel>(page, "aboutVersionValue");
    require(value->width() >= value->fontMetrics().horizontalAdvance(value->text()) &&
                value->geometry().right() <
                    child<QAbstractButton>(page, "aboutCopyVersion")->geometry().left(),
            "a long prerelease version fits beside the copy icon at a larger font size");
    for (const char* name :
         {"aboutCopyVersion", "aboutReleaseNotes", "aboutUpdateCheck", "aboutUpdateAction",
          "aboutWebsite", "aboutSourceCode", "aboutFeedback", "aboutQqGroup4", "aboutPrivacyPolicy",
          "aboutUserAgreement"}) {
        auto* button = child<QAbstractButton>(page, name);
        scroll->ensureWidgetVisible(button);
        flushEvents();
        const QRect visibleButton(button->mapTo(scroll->viewport(), QPoint()), button->size());
        require(scroll->viewport()->rect().contains(visibleButton),
                "each action can be scrolled fully into view with larger fonts");
    }
    snapshot(page, QStringLiteral("about-large-type-bottom"));
    page.hide();
    manager.setThemeStyleConfig(styles::ThemeStyleConfig{});
    flushEvents();
}

void updatePolicyAndUnavailableCopy() {
    snow_shot::presentation::GlobalShortcutManager shortcuts;
    settings::BuiltInSettingsBackend backend(shortcuts);
    const auto binding = settings::SettingsSelectBinding::UpdateMode;
#ifdef Q_OS_MACOS
    require(backend.selectValue(binding).toString() == QStringLiteral("next_launch"),
            "macOS defaults to next-launch updates");
    for (const QString& value :
         {QStringLiteral("manual"), QStringLiteral("check"), QStringLiteral("next_launch")}) {
        require(backend.applySelectValue(binding, value) &&
                    backend.selectValue(binding).toString() == value,
                "macOS check policies round-trip");
    }
    require(backend.applySelectValue(binding, QStringLiteral("download")) &&
                backend.selectValue(binding).toString() == QStringLiteral("check"),
            "legacy policy maps to check");
    snow_shot::update::UpdateService updates(aboutUpdateOptions());
    startAboutUpdates(updates);
    QList<QUrl> opened;
    AboutPageWidget page(
        nullptr,
        [&](const QUrl& url) {
            opened.append(url);
            return true;
        },
        &updates);
    page.resize(660, 540);
    page.show();
    flushEvents();
    require(child<adqt::widgets::AdButton>(page, "aboutUpdateAction")->isEnabled(),
            "macOS can check without installation metadata");
    auto& status = const_cast<snow_shot::update::UpdateStatus&>(updates.status());
    status = {
        snow_shot::update::UpdateState::Available,
        QStringLiteral("2.0.0"),
        {},
        0,
        0,
        QUrl(QStringLiteral("https://github.com/mg-chao/snow-shot/releases/tag/v2.0.0_snow-shot"))};
    updates.statusChanged();
    auto* action = child<adqt::widgets::AdButton>(page, "aboutUpdateAction");
    require(action->text() == QStringLiteral("View update details"),
            "About explains external download");
    action->click();
    require(opened == QList<QUrl>{status.downloadUrl}, "About opens the exact GitHub release");
    status.downloadUrl =
        QUrl(QStringLiteral("https://gitee.com/mg-chao/snow-apps/releases/tag/v2.0.0_snow-shot"));
    emit updates.statusChanged();
    flushEvents();
    require(action->text() == QStringLiteral("View update details"),
            "About identifies Gitee release");
    action->click();
    require(opened.last() == status.downloadUrl, "About opens the exact Gitee release");
#else
    require(backend.selectValue(binding).toString() == QStringLiteral("next_launch"),
            "next-launch updates are the default update policy");
    for (const QString& value :
         {QStringLiteral("manual"), QStringLiteral("check"), QStringLiteral("download")}) {
        require(backend.applySelectValue(binding, value) &&
                    backend.selectValue(binding).toString() == value,
                "update policy round-trips through the settings backend");
    }
    require(!backend.applySelectValue(binding, QStringLiteral("invalid")) &&
                backend.selectValue(binding).toString() == QStringLiteral("download"),
            "invalid update policy preserves the previous value");
    snow_shot::update::UpdateService updates(aboutUpdateOptions());
    startAboutUpdates(updates);
    AboutPageWidget page(nullptr, {}, &updates);
    require(!child<adqt::widgets::AdButton>(page, "aboutUpdateAction")->isEnabled(),
            "development copies cannot overwrite themselves");
    require(child<QLabel>(page, "aboutUpdateStatus")->text() ==
                QStringLiteral("Automatic updates are unavailable for this copy"),
            "unavailable update status explains the disabled action");
#endif
    require(backend.applySelectValue(binding, QStringLiteral("next_launch")),
            "restore the update default for subsequent settings tests");
}

void updateStatesFitTheVersionPanel() {
    using namespace snow_shot::update;
    using adqt::widgets::AdButton;
    UpdateService updates(aboutUpdateOptions());
    startAboutUpdates(updates);
    // Inject presentation snapshots without networking, downloads, or restart side effects.
    auto& status = const_cast<UpdateStatus&>(updates.status());
    QCoreApplication::setApplicationVersion(QStringLiteral(SNOW_SHOT_TEST_VERSION));
    AboutPageWidget page(nullptr, [](const QUrl&) { return true; }, &updates);
    auto* panel = child<QFrame>(page, "aboutVersionPanel");
    auto* label = child<QLabel>(page, "aboutUpdateStatus");
    auto* percent = child<QLabel>(page, "aboutUpdatePercent");
    auto* reason = child<QLabel>(page, "aboutUpdateReason");
    auto* check = child<AdButton>(page, "aboutUpdateCheck");
    auto* action = child<AdButton>(page, "aboutUpdateAction");
    auto* cancel = child<AdButton>(page, "aboutUpdateCancel");
    auto* progress = child<AdProgress>(page, "aboutUpdateProgress");
    auto* spin = child<AdSpin>(page, "aboutUpdateSpin");
    auto* icon = child<QLabel>(page, "aboutUpdateIcon");
    require(progress->type() == AdProgress::Type::Line &&
                progress->sizeClass() == AdProgress::Size::Small &&
                progress->status() == AdProgress::Status::Active && !progress->showInfo() &&
                spin->sizeClass() == AdSpin::SizeClass::Small,
            "the update strip uses small Ant Design line and loading indicators");
    auto* scroll = child<adqt::widgets::AdScrollArea>(page, "pageScrollArea");
    require(panel->isAncestorOf(label) && panel->isAncestorOf(check) &&
                panel->isAncestorOf(action) && panel->isAncestorOf(cancel) &&
                panel->isAncestorOf(progress),
            "update feedback and actions belong to the current version surface");
    require(check->buttonStyle() == AdButton::ButtonStyle::Text && check->text().isEmpty() &&
                check->iconRef().isValid() && check->sizeClass() == AdButton::SizeClass::Medium &&
                check->focusPolicy() == Qt::StrongFocus &&
                action->sizeClass() == AdButton::SizeClass::Medium &&
                cancel->sizeClass() == AdButton::SizeClass::Medium &&
                action->focusPolicy() == Qt::StrongFocus &&
                cancel->focusPolicy() == Qt::StrongFocus,
            "update actions match the compact, keyboard accessible version controls");
    page.show();
    for (const auto appearance : {styles::ThemeAppearance::Light, styles::ThemeAppearance::Dark}) {
        styles::ThemeManager::instance().setThemeAppearance(appearance);
        const auto colors = styles::ThemeManager::instance().themeColorScheme().map;
        for (const QString& locale : {QStringLiteral("en_US"), QStringLiteral("zh_CN"),
                                      QStringLiteral("zh_TW"), QStringLiteral("ru")}) {
            QTranslator translator;
            require(translator.load(QStringLiteral(SNOW_SHOT_TEST_TRANSLATIONS_DIR) +
                                    QStringLiteral("/snow_shot_%1.qm").arg(locale)),
                    "load update UI translations");
            QCoreApplication::installTranslator(&translator);
            for (const int width : {660, 360, 260}) {
                page.resize(width, 460);
                flushEvents();
                const auto panelArea = panel->geometry();
                const auto linkArea = child<QAbstractButton>(page, "aboutWebsite")->geometry();
                for (const auto state :
                     {UpdateState::Unavailable, UpdateState::Idle, UpdateState::Checking,
                      UpdateState::Available, UpdateState::Downloading, UpdateState::Verifying,
                      UpdateState::Ready, UpdateState::Applying, UpdateState::Failed}) {
                    status = {state,
                              QStringLiteral("12.34.56-beta.7+build.89"),
                              {},
                              5 * 1048576,
                              20 * 1048576};
                    if (state == UpdateState::Failed) {
                        status.error = QStringLiteral("The download could not be completed. "
                                                      "Check your connection and try again.");
                    }
                    updates.statusChanged();
                    flushEvents();
                    const bool stable =
                        qAbs(panel->geometry().center().y() - panelArea.center().y()) <= 1 &&
                        child<QAbstractButton>(page, "aboutWebsite")->geometry() == linkArea;
                    if (!stable) {
                        std::cerr << "Panel moved at " << width << ' ' << locale.toStdString()
                                  << " in state " << static_cast<int>(state) << ": "
                                  << panelArea.height() << " -> " << panel->height() << '\n';
                    }
                    require(stable,
                            "a prerelease version or a wrapped error fits the stable update area");
                    const bool actionable =
                        state == UpdateState::Idle || state == UpdateState::Available ||
                        state == UpdateState::Ready || state == UpdateState::Failed;
                    if (action->isVisible() != actionable || action->isEnabled() != actionable) {
                        std::cerr << "Unexpected update action in state " << static_cast<int>(state)
                                  << ": visible=" << action->isVisible()
                                  << " enabled=" << action->isEnabled()
                                  << " canCheck=" << updates.canCheck() << '\n';
                    }
                    require(action->isVisible() == actionable && action->isEnabled() == actionable,
                            "only actionable update states display a primary control");
                    require(check->isVisible() == (state == UpdateState::Available),
                            "the recheck button appears with the download action");
                    if (check->isVisible()) {
                        require(check->isEnabled() &&
                                    check->toolTip() == expectedTranslation(translator, locale,
                                                                            "AboutPageWidget",
                                                                            "Check for updates") &&
                                    check->accessibleName() == check->toolTip(),
                                "the recheck button uses the active language");
                        require(
                            (check->geometry().center().y() == action->geometry().center().y() &&
                             check->geometry().right() < action->geometry().left()) ||
                                check->geometry().bottom() < action->geometry().top(),
                            "the recheck button fits beside or above the download action");
                    }
                    require(percent->isVisible() == (state == UpdateState::Downloading) &&
                                cancel->isVisible() == (state == UpdateState::Downloading) &&
                                progress->isVisible() == (state == UpdateState::Downloading),
                            "download controls are confined to the downloading state");
                    require(action->buttonStyle() ==
                                ((state == UpdateState::Available || state == UpdateState::Ready)
                                     ? AdButton::ButtonStyle::Solid
                                     : AdButton::ButtonStyle::Outline),
                            "download and restart receive the primary visual emphasis");
                    const bool busy = state == UpdateState::Checking ||
                                      state == UpdateState::Verifying ||
                                      state == UpdateState::Applying;
                    require(spin->isVisible() == busy && icon->isVisible() != busy &&
                                (busy ? spin->isActive() : !icon->pixmap().isNull()),
                            "a spinner replaces the status icon only while work is pending");
                    const auto accessibleStatus =
                        state == UpdateState::Downloading
                            ? expectedTranslation(translator, locale, "AboutPageWidget",
                                                  "Downloading %1 of %2 MB")
                                  .arg(5)
                                  .arg(20)
                            : label->text();
                    require(label->textFormat() == Qt::PlainText &&
                                label->accessibleName() == accessibleStatus,
                            "status remains readable as plain text and through accessibility");
                    require(reason->isVisible() == (state == UpdateState::Failed),
                            "an error explanation is only shown for a failed update");
                    if (state == UpdateState::Failed) {
                        require(reason->palette().color(QPalette::WindowText) ==
                                    colors.colorTextSecondary,
                                "the error explanation stays legible when changing themes");
                        require(label->text() == expectedTranslation(translator, locale,
                                                                     "AboutPageWidget",
                                                                     "Update failed") &&
                                    reason->text() == status.error &&
                                    reason->textFormat() == Qt::PlainText &&
                                    reason->height() >= reason->heightForWidth(reason->width()) &&
                                    reason->geometry().top() > label->geometry().bottom(),
                                "wrap the error under its translated heading");
                        require(label->palette().color(QPalette::WindowText) ==
                                    colors.colorErrorText,
                                "update errors follow the active theme's error color");
                    }
                    require(scroll->horizontalScrollBar()->maximum() == 0,
                            "all update states and languages fit without horizontal scrolling");
                    if (label->height() < label->heightForWidth(label->width())) {
                        std::cerr << "Clipped update " << static_cast<int>(state) << ' ' << width
                                  << ' ' << locale.toStdString() << ": " << label->width() << 'x'
                                  << label->height() << " required "
                                  << label->heightForWidth(label->width()) << '\n';
                        std::cerr << "Panel width/minimum/hfw/height " << panel->width() << ' '
                                  << panel->minimumSizeHint().width() << ' '
                                  << panel->heightForWidth(panel->width()) << ' ' << panel->height()
                                  << '\n';
                        scroll->ensureWidgetVisible(label);
                        flushEvents();
                        snapshot(page, QStringLiteral("about-update-clipped"));
                    }
                    require(label->height() >= label->heightForWidth(label->width()),
                            "wrapped update status text is not clipped");
                    for (auto* button : {check, action, cancel}) {
                        if (!button->isVisible()) {
                            continue;
                        }
                        require(button->width() >= button->sizeHint().width(),
                                "every translated update action fits without elision");
                        scroll->ensureWidgetVisible(button);
                        flushEvents();
                        require(scroll->viewport()->rect().contains(QRect(
                                    button->mapTo(scroll->viewport(), QPoint()), button->size())),
                                "update actions can be scrolled fully into view");
                        const QRect statusRect(label->mapTo(panel, QPoint()), label->size());
                        const QRect buttonRect(button->mapTo(panel, QPoint()), button->size());
                        require(panel->rect().contains(buttonRect) &&
                                    !statusRect.intersects(buttonRect),
                                "update actions remain inside the card without overlapping status");
                    }
                    if (state == UpdateState::Downloading) {
                        require(percent->palette().color(QPalette::WindowText) ==
                                    colors.colorTextSecondary,
                                "the percentage follows the download text in both themes");
                        require(percent->text() == QStringLiteral("25%") &&
                                    percent->geometry().left() > label->geometry().right() &&
                                    progress->geometry().left() == label->geometry().left() &&
                                    progress->geometry().right() == percent->geometry().right() &&
                                    progress->geometry().top() > percent->geometry().bottom() &&
                                    progress->geometry().top() > label->geometry().bottom() &&
                                    progress->geometry().bottom() < panel->rect().bottom() - 6 &&
                                    !progress->geometry().intersects(
                                        QRect(cancel->mapTo(panel, QPoint()), cancel->size())),
                                "the track sits below the text with clearance from the panel and "
                                "cancel action");
                        require(progress->percent() == 25 &&
                                    progress->formattedText() == percent->text() &&
                                    progress->height() == progress->sizeHint().height(),
                                "download progress is accurate and uses a slim track");
                    }
                    if (!qEnvironmentVariableIsEmpty("SNOW_SHOT_ABOUT_SNAPSHOT_DIR")) {
                        scroll->verticalScrollBar()->setValue(0);
                        flushEvents();
                        snapshot(page, QStringLiteral("about-update-%1-%2-%3-%4")
                                           .arg(locale)
                                           .arg(appearance == styles::ThemeAppearance::Light
                                                    ? QStringLiteral("light")
                                                    : QStringLiteral("dark"))
                                           .arg(width)
                                           .arg(static_cast<int>(state)));
                    }
                }
            }
            QCoreApplication::removeTranslator(&translator);
        }
    }
    status = {UpdateState::Downloading, {}, {}, 5 * 1048576, 20 * 1048576};
    updates.statusChanged();
    const auto compactText = label->text();
    QTranslator translator;
    require(translator.load(QStringLiteral(SNOW_SHOT_TEST_TRANSLATIONS_DIR "/snow_shot_zh_CN.qm")),
            "load compact download translations");
    QCoreApplication::installTranslator(&translator);
    flushEvents();
    require(
        label->text() == compactText &&
            label->accessibleName() ==
                translator.translate("AboutPageWidget", "Downloading %1 of %2 MB").arg(5).arg(20),
        "the accessible download name retranslates even when the compact text is unchanged");
    QCoreApplication::removeTranslator(&translator);
    flushEvents();
    status = {UpdateState::Downloading, {}, {}, 0, 0};
    updates.statusChanged();
    require(progress->isHidden() && percent->isHidden() && spin->isVisible() && icon->isHidden(),
            "downloads of unknown size use indeterminate progress");
    require(label->text() == QStringLiteral("Downloading…") &&
                label->accessibleName() == QStringLiteral("Downloading update…"),
            "unknown download sizes do not display a misleading zero total");
    status = {UpdateState::Downloading, {}, {}, 512, 1024};
    updates.statusChanged();
    require(percent->isVisible() && percent->text() == QStringLiteral("50%") &&
                progress->isVisible() && progress->percent() == 50 && spin->isHidden() &&
                !label->text().contains(QStringLiteral("0 / 0")),
            "a sub-megabyte download has meaningful progress without a zero total");
    status = {UpdateState::Ready, QStringLiteral("1.2.3"),
              QStringLiteral("Close the recording first.")};
    updates.statusChanged();
    require(action->isEnabled() && reason->isVisible() && reason->text() == status.error &&
                label->accessibleDescription() == status.error &&
                label->palette().color(QPalette::WindowText) ==
                    styles::ThemeManager::instance().themeColorScheme().map.colorWarningText,
            "blocked restarts keep their action and show the reason in the warning color");
#ifdef Q_OS_WIN
    int restartRequests = 0;
    QObject::connect(&updates, &UpdateService::restartRequested, &page, [&] { ++restartRequests; });
    action->click();
    require(restartRequests == 1 && QApplication::activeModalWidget() == nullptr,
            "clicking restart and update immediately requests the update without a dialog");
#endif
    page.hide();
    styles::ThemeManager::instance().setThemeAppearance(styles::ThemeAppearance::Light);
}

void checkLinkStartsManualUpdateCheck() {
    using namespace snow_shot::update;
    QTemporaryDir directory;
    require(directory.isValid(), "create isolated update directory");
    auto options = aboutUpdateOptions();
    options.applicationDirectory = directory.path();
    options.root = directory.path();
    options.storeManaged = false;
    UpdateService updates(std::move(options));
    startAboutUpdates(updates);
    updates.setMode(QStringLiteral("manual"));
    const_cast<UpdateStatus&>(updates.status()).state = UpdateState::Available;
    AboutPageWidget page(nullptr, {}, &updates);
    page.resize(660, 540);
    page.show();
    flushEvents();

    // The Windows fixture and injected macOS driver finish without networking.
    const auto clickAndWait = [&updates](QAbstractButton* button) {
        QString operation;
        QEventLoop loop;
        QObject::connect(&updates, &UpdateService::operationFinished, &loop,
                         [&](const QString& finishedOperation, const QString&) {
                             operation = finishedOperation;
                             loop.quit();
                         });
        button->click();
        if (operation.isEmpty()) {
            QTimer::singleShot(5000, &loop, &QEventLoop::quit);
            loop.exec();
        }
        return operation;
    };
    require(clickAndWait(child<QAbstractButton>(page, "aboutUpdateCheck")) == u"check",
            "the recheck button begins a manual update check");
#ifdef Q_OS_WIN
    auto* retry = child<adqt::widgets::AdButton>(page, "aboutUpdateAction");
    require(updates.status().state == UpdateState::Unavailable && updates.canCheck() &&
                retry->isVisible() && retry->isEnabled(),
            "a missing Windows helper leaves the manual check action available for retry");
    require(clickAndWait(retry) == u"check", "retry starts another update check");
#endif
}

void changingUpdateActionsKeepFocusInThePanel() {
    using namespace snow_shot::update;
    UpdateService updates(aboutUpdateOptions());
    startAboutUpdates(updates);
    auto& status = const_cast<UpdateStatus&>(updates.status());
    status.state = UpdateState::Idle;
    AboutPageWidget page(nullptr, {}, &updates);
    page.resize(660, 540);
    page.show();
    page.activateWindow();
    flushEvents();
    auto* action = child<QAbstractButton>(page, "aboutUpdateAction");
    auto* label = child<QLabel>(page, "aboutUpdateStatus");
    const auto changeState = [&](UpdateState state) {
        status.state = state;
        updates.statusChanged();
        flushEvents();
    };
    {
        // Exercise AdButton's actual release animation without starting an external updater.
        const QSignalBlocker block(action);
        action->setFocus(Qt::MouseFocusReason);
        const QPoint local = action->rect().center();
        const QPoint global = action->mapToGlobal(local);
        QMouseEvent press(QEvent::MouseButtonPress, local, global, Qt::LeftButton, Qt::LeftButton,
                          Qt::NoModifier);
        QMouseEvent release(QEvent::MouseButtonRelease, local, global, Qt::LeftButton, Qt::NoButton,
                            Qt::NoModifier);
        QApplication::sendEvent(action, &press);
        QApplication::sendEvent(action, &release);
        flushEvents();
        require(action->hasFocus(), "mouse activation focuses the update action");
    }
    changeState(UpdateState::Checking);
    require(label->hasFocus(), "checking for updates must not focus the website");
    changeState(UpdateState::Idle);
    QKeyEvent tab(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier);
    QApplication::sendEvent(label, &tab);
    require(action->hasFocus(), "Tab reaches the check action again after completion");

    changeState(UpdateState::Available);
    child<QAbstractButton>(page, "aboutUpdateCheck")->setFocus(Qt::TabFocusReason);
    changeState(UpdateState::Checking);
    require(label->hasFocus(), "hiding the recheck action keeps focus in the panel");
    changeState(UpdateState::Downloading);
    child<QAbstractButton>(page, "aboutUpdateCancel")->setFocus(Qt::TabFocusReason);
    changeState(UpdateState::Verifying);
    require(label->hasFocus(), "retiring cancel keeps focus in the panel");
    auto* link = child<QAbstractButton>(page, "aboutSourceCode");
    link->setFocus(Qt::TabFocusReason);
    changeState(UpdateState::Ready);
    require(link->hasFocus(), "background updates respect focus outside the update panel");
}

void updateStatesKeepThePageInPlace() {
    using namespace snow_shot::update;
    UpdateService updates(aboutUpdateOptions());
    startAboutUpdates(updates);
    auto& status = const_cast<UpdateStatus&>(updates.status());
    QCoreApplication::setApplicationVersion(QStringLiteral(SNOW_SHOT_TEST_VERSION));
    AboutPageWidget page(nullptr, [](const QUrl&) { return true; }, &updates);
    auto* panel = child<QFrame>(page, "aboutVersionPanel");
    auto* logo = child<QLabel>(page, "aboutLogo");
    auto* version = child<QLabel>(page, "aboutVersionValue");
    auto* link = child<QAbstractButton>(page, "aboutWebsite");
    auto* policy = child<QAbstractButton>(page, "aboutPrivacyPolicy");
    auto* progress = child<AdProgress>(page, "aboutUpdateProgress");
    auto* percent = child<QLabel>(page, "aboutUpdatePercent");
    auto* readout = child<QLabel>(page, "aboutUpdateStatus");
    auto* cancel = child<QAbstractButton>(page, "aboutUpdateCancel");
    const auto positions = [&] {
        return std::array{logo->geometry(), version->geometry(), link->geometry(),
                          policy->geometry()};
    };
    page.show();
    for (const QString& locale : {QStringLiteral("en_US"), QStringLiteral("zh_CN"),
                                  QStringLiteral("zh_TW"), QStringLiteral("ru")}) {
        QTranslator translator;
        require(translator.load(QStringLiteral(SNOW_SHOT_TEST_TRANSLATIONS_DIR) +
                                QStringLiteral("/snow_shot_%1.qm").arg(locale)),
                "load update layout translations");
        QCoreApplication::installTranslator(&translator);
        for (const int width : {726, 482, 400, 360, 260}) {
            page.resize(width, 640);
            status = {UpdateState::Idle, {}, {}, 0, 0};
            updates.statusChanged();
            flushEvents();
            const auto initial = positions();
            const auto panelArea = panel->geometry();
            for (const auto state :
                 {UpdateState::Unavailable, UpdateState::Idle, UpdateState::Checking,
                  UpdateState::Available, UpdateState::Downloading, UpdateState::Verifying,
                  UpdateState::Ready, UpdateState::Applying, UpdateState::Failed}) {
                status = {state, QStringLiteral("1.2.3"), {}, 0, 0};
                if (state == UpdateState::Failed) {
                    status.error = QStringLiteral("Network error.\nPlease try again.");
                }
                updates.statusChanged();
                flushEvents();
                if (positions() != initial) {
                    std::cerr << "Unexpected About movement at " << width << ' '
                              << locale.toStdString() << " in state " << static_cast<int>(state)
                              << ": panel height " << panelArea.height() << " -> "
                              << panel->height() << '\n';
                }
                require(positions() == initial, "state changes keep the surrounding page in place");
                require(state == UpdateState::Failed || panel->geometry() == panelArea,
                        "the strip keeps its size unless it needs to show an error explanation");
                if (state != UpdateState::Downloading) {
                    continue;
                }
                QRect track;
                const auto cancelRect = cancel->geometry();
                auto* spin = child<AdSpin>(page, "aboutUpdateSpin");
                require(spin->isVisible() && progress->isHidden() && percent->isHidden(),
                        "unknown download size starts indeterminate without a percentage");
                for (const auto& [mb, total] : {std::pair{0, 120},
                                                {9, 120},
                                                {10, 120},
                                                {60, 120},
                                                {99, 120},
                                                {100, 120},
                                                {120, 120},
                                                {1234, 1234}}) {
                    status.total = total * 1048576;
                    status.received = mb * 1048576;
                    updates.statusChanged();
                    flushEvents();
                    if (track.isNull()) {
                        track = progress->geometry();
                    }
                    require(positions() == initial && panel->geometry() == panelArea &&
                                progress->isVisible() && spin->isHidden() &&
                                progress->geometry() == track && cancel->geometry() == cancelRect,
                            "learning the total and adding digits must not move the track or page");
                    require(readout->fontMetrics().horizontalAdvance(readout->text()) <=
                                readout->width(),
                            "the size readout fits on one line beside the percentage");
                    require(qFuzzyCompare(progress->percent(), 100.0 * mb / total) &&
                                progress->displayedPercent() == progress->percent() &&
                                percent->isVisible() &&
                                percent->text() == QStringLiteral("%1%").arg(100 * mb / total),
                            "download progress follows received bytes");
                }
            }
        }
        QCoreApplication::removeTranslator(&translator);
    }
    page.hide();
}

void aboutPageCentersProductAndVersion() {
    QCoreApplication::setApplicationVersion(QStringLiteral(SNOW_SHOT_TEST_VERSION));
    snow_shot::update::UpdateService updates(aboutUpdateOptions());
    startAboutUpdates(updates);
    AboutPageWidget page(nullptr, [](const QUrl&) { return true; }, &updates);
    page.resize(700, 540);
    page.show();
    flushEvents();
    for (const char* name : {"aboutHero", "aboutArtwork", "aboutTagline", "aboutDescription",
                             "aboutFeature0", "aboutCommunity", "aboutSlogan", "aboutOpenSource"}) {
        require(!page.findChild<QWidget*>(QString::fromLatin1(name)),
                "About has no promotional artwork, slogans or feature list");
    }
    auto* logo = child<QLabel>(page, "aboutLogo");
    auto* title = child<QLabel>(page, "aboutProductName");
    auto* value = child<QLabel>(page, "aboutVersionValue");
    auto* copy = child<QAbstractButton>(page, "aboutCopyVersion");
    auto* notes = child<QAbstractButton>(page, "aboutReleaseNotes");
    auto* panel = child<QFrame>(page, "aboutVersionPanel");
    auto* content = child<QWidget>(page, "pageContent");
    auto* link = child<QAbstractButton>(page, "aboutWebsite");
    auto* policy = child<QAbstractButton>(page, "aboutPrivacyPolicy");
    const auto& metric = styles::ThemeManager::instance().themeColorScheme().metricAlias;
    require(!title->pixmap().isNull() && title->accessibleName() == QStringLiteral("Snow Shot") &&
                title->contentsRect().height() == metric.fontSizeHeading3 &&
                logo->y() >= metric.padding &&
                qAbs(logo->y() - (policy->y() - link->geometry().bottom() - 1)) <= 1,
            "the identity, update panel and links are centered above the footer");
    require(qAbs(logo->geometry().center().x() - content->rect().center().x()) <= 1 &&
                title->alignment().testFlag(Qt::AlignHCenter) &&
                logo->geometry().bottom() < title->geometry().top() &&
                title->geometry().bottom() + metric.paddingXS + 1 == copy->y(),
            "the logo and title are centered above the version");
    require(value->geometry().right() < copy->geometry().left() &&
                copy->geometry().right() < notes->geometry().left() &&
                qAbs(value->geometry().center().y() - notes->geometry().center().y()) <= 1 &&
                notes->geometry().bottom() < panel->geometry().top(),
            "the version, copy action and changelog share one row above the update status");
    auto* divider = page.findChild<adqt::widgets::AdDivider*>();
    require(divider && divider->orientation() == adqt::widgets::AdDivider::Orientation::Vertical &&
                divider->geometry().left() > copy->geometry().right() &&
                divider->geometry().right() < notes->geometry().left(),
            "a single vertical divider separates the changelog");
    const auto* shadow = qobject_cast<QGraphicsDropShadowEffect*>(logo->graphicsEffect());
    require(shadow && shadow->color() == QColor(48, 36, 83, 24),
            "the application logo keeps its soft purple shadow");
    require(value->font().pixelSize() == metric.fontSize &&
                child<QLabel>(page, "aboutUpdateStatus")->font().pixelSize() == metric.fontSize &&
                child<QLabel>(page, "aboutUpdatePercent")->font().pixelSize() ==
                    metric.fontSizeSM &&
                link->iconSize() == QSize(metric.fontSize, metric.fontSize) &&
                copy->iconSize() == link->iconSize(),
            "inline icons match the Ant Design body text and progress uses the small type scale");
    require(qAbs(panel->width() - 32 * metric.fontSize) <= 1 &&
                panel->height() <= 2 * metric.controlHeight &&
                child<QLabel>(page, "aboutUpdateIcon")->width() == metric.fontSize &&
                qAbs(panel->geometry().center().x() - content->rect().center().x()) <= 1,
            "the update strip stays compact and centered in a wide window");
}

void traySystemIconColorSettings() {
#ifdef Q_OS_MACOS
    snow_shot::presentation::GlobalShortcutManager shortcuts;
    settings::BuiltInSettingsBackend backend(shortcuts);
    const auto& registry = settings::builtInSettingsRegistry();
    settings::SettingsRuntimeSession session(registry, backend);
    constexpr auto binding = settings::SettingsSwitchBinding::TrayUseSystemIconColor;
    require(!backend.switchValue(binding), "macOS system icon coloring must default off");
    require(session.applySwitchValue(binding, true) && backend.switchValue(binding) &&
                snow_shot::storage::TraySettings().useSystemIconColor(),
            "the macOS switch must persist enabled system icon coloring through the backend");
    require(session.reset(settings::SettingsSectionReset::Tray) && !backend.switchValue(binding) &&
                !snow_shot::storage::TraySettings().useSystemIconColor(),
            "resetting tray settings must disable macOS system icon coloring");
#endif
}

void traySettingsAndFunctionNavigation() {
    const auto& registry = settings::builtInSettingsRegistry();
    snow_shot::presentation::GlobalShortcutManager shortcuts;
    settings::BuiltInSettingsBackend backend(shortcuts);
    settings::SettingsRuntimeSession session(registry, backend);
    const auto left = settings::SettingsSelectBinding::TrayLeftClickAction;
    const auto middle = settings::SettingsSelectBinding::TrayMiddleClickAction;
    require(backend.resetSection(settings::SettingsSectionReset::Tray), "reset tray settings");
    require(backend.selectValue(left).toString() == QStringLiteral("screenshot") &&
                backend.selectValue(middle).toString() == QStringLiteral("screenshot_fixed"),
            "tray reset must restore distinct defaults");
    for (const auto& action :
         {QStringLiteral("none"), QStringLiteral("screenshot"), QStringLiteral("show_main_window"),
          QStringLiteral("screenshot_copy"), QStringLiteral("screenshot_fixed"),
          QStringLiteral("pin_clipboard_content"), QStringLiteral("restore_last_closed_windows"),
          QStringLiteral("hide_show_all_windows"), QStringLiteral("open_capture_history"),
          QStringLiteral("open_pin_to_screen_management"),
          QStringLiteral("open_function_settings")}) {
        const auto previousMiddle = backend.selectValue(middle);
        require(backend.applySelectValue(left, action) && backend.selectValue(left) == action &&
                    backend.selectValue(middle) == previousMiddle,
                "left-click updates must preserve the middle-click choice");
        require(backend.applySelectValue(middle, action) && backend.selectValue(middle) == action &&
                    backend.selectValue(left) == action,
                "middle-click updates must preserve the left-click choice");
    }
    require(!backend.applySelectValue(middle, QStringLiteral("invalid")) &&
                backend.selectValue(middle).toString() == QStringLiteral("open_function_settings"),
            "invalid writes must preserve the last valid setting");
    auto& configuration = snow_shot::storage::ApplicationStorage::instance().configuration();
    constexpr auto darkIcon = settings::SettingsRadioBinding::TrayDarkIcon;
    constexpr auto darkCustomIcon = settings::SettingsFilePathBinding::TrayDarkCustomIcon;
    require(session.applyRadioValue(darkIcon, QStringLiteral("snow-light")) &&
                backend.radioValue(darkIcon) == QStringLiteral("snow-light") &&
                backend.radioValue(settings::SettingsRadioBinding::TrayIcon) ==
                    QStringLiteral("default") &&
                !session.applyRadioValue(darkIcon, QStringLiteral("invalid")) &&
                backend.radioValue(darkIcon) == QStringLiteral("snow-light"),
            "dark icon settings must have an independent validated radio binding");
    require(
        session.applyFilePathValue(darkCustomIcon, QStringLiteral("dark.png")) &&
            backend.filePathValue(darkCustomIcon) == QStringLiteral("dark.png") &&
            backend.filePathValue(settings::SettingsFilePathBinding::TrayCustomIcon).isEmpty() &&
            backend.filePathStatus(darkCustomIcon).isEmpty() &&
            !backend.filePathStatusError(darkCustomIcon),
        "dark custom icon paths must be independent from regular icons and skin status");
    require(
        configuration.setValues({{QStringLiteral("tray/enabled"), false},
                                 {QStringLiteral("tray/icon"), QStringLiteral("dark")},
                                 {QStringLiteral("tray/custom_icon"), QStringLiteral("test.ico")},
                                 {QStringLiteral("tray/menu_options"), QJsonArray{}}}),
        "modify the icon and menu settings in the merged tray section");
    // macOS omits middle-click from the tray section, so a reset leaves that value alone.
    const auto expectedMiddle = registry.fieldForSelect(middle)
                                    ? QStringLiteral("screenshot_fixed")
                                    : QStringLiteral("open_function_settings");
    require(session.reset(settings::SettingsSectionReset::Tray) &&
                backend.selectValue(left).toString() == QStringLiteral("screenshot") &&
                backend.selectValue(middle).toString() == expectedMiddle,
            "reset must restore the click actions exposed by the tray section");
    for (const QString& key :
         {QStringLiteral("tray/enabled"), QStringLiteral("tray/icon"),
          QStringLiteral("tray/custom_icon"), QStringLiteral("tray/dark_icon"),
          QStringLiteral("tray/dark_custom_icon"), QStringLiteral("tray/menu_options")}) {
        require(configuration.value(key) ==
                    snow_shot::storage::ConfigurationSchema::defaultValue(key),
                "the merged tray reset also restores its icon and menu settings");
    }
    MainWindow window(registry, session);
    window.showGeneralSettings();
    auto* generalCard = window.findChild<ContentCardWidget*>();
    require(generalCard != nullptr &&
                generalCard->currentLocation().pageId == QStringLiteral("general") &&
                generalCard->currentLocation().sectionId == QStringLiteral("language"),
            "the General settings action opens the new General page");
    window.hide();
    window.showScreenshotSettings();
    flushEvents();
    auto* card = window.findChild<ContentCardWidget*>();
    auto* sidebar = window.findChild<SidebarWidget*>();
    require(window.isVisible() && card != nullptr && sidebar != nullptr &&
                card->currentLocation().pageId == QStringLiteral("screenshots") &&
                card->currentLocation().sectionId == QStringLiteral("screenshot-settings") &&
                sidebar->currentRoute() == QStringLiteral("/settings/screenshots"),
            "function settings action must show a hidden window and navigate from another page");
    window.hide();
    window.showAbout();
    flushEvents();
    require(window.isVisible() && card->currentLocation().pageId == QStringLiteral("about") &&
                card->currentLocation().sectionId.isEmpty() &&
                sidebar->currentRoute() == QStringLiteral("/about"),
            "about navigation must show a hidden window and leave the settings pages");
    window.hide();
    window.showPinToScreenManagement();
    flushEvents();
    require(window.isVisible() &&
                card->currentLocation().pageId == QStringLiteral("pin-to-screen-management") &&
                sidebar->currentRoute() == QStringLiteral("/pin-to-screen-management"),
            "pinned management hotkey route must show its page from a hidden window");
    window.hide();
}

void mainNavigationSearchThemesAndLanguages() {
    // Earlier suites in this binary close windows, which now persists their
    // geometry; this suite asserts layout at the default window size.
    require(snow_shot::storage::ApplicationStorage::instance().configuration().setValue(
                QStringLiteral("interface/main_window_geometry"), QJsonObject()),
            "clear remembered main window geometry");
    snow_shot::update::UpdateService updates(aboutUpdateOptions(), qApp);
    startAboutUpdates(updates);
    auto& status = const_cast<snow_shot::update::UpdateStatus&>(updates.status());
    status.state = snow_shot::update::UpdateState::Idle;
    QCoreApplication::setApplicationVersion(QStringLiteral(SNOW_SHOT_TEST_VERSION));
    const auto& registry = settings::builtInSettingsRegistry();
    require(registry.isValid(), "About preserves catalog validity");
    const auto* definition = registry.catalog().pageForRoute(QStringLiteral("/about"));
    require(definition != nullptr && definition->kind == settings::SettingsPageKind::About &&
                definition->sections.isEmpty(),
            "About is a dedicated page without settings sections");
    const auto resolved = registry.catalog().resolveLocation(
        {QStringLiteral("about"), QStringLiteral("stale-section"), QStringLiteral("stale-item")});
    require(resolved.pageId == QStringLiteral("about") && resolved.sectionId.isEmpty() &&
                resolved.itemId.isEmpty(),
            "About discards stale section and item locations");

    snow_shot::presentation::GlobalShortcutManager shortcuts;
    settings::BuiltInSettingsBackend backend(shortcuts);
    settings::SettingsRuntimeSession session(registry, backend);
    MainWindow window(registry, session);
    window.show();
    flushEvents();
    auto* sidebar = window.findChild<SidebarWidget*>();
    auto* card = window.findChild<ContentCardWidget*>();
    auto* header = window.findChild<MainContentHeaderWidget*>();
    require(sidebar != nullptr && card != nullptr && header != nullptr,
            "main interface components");
    auto* menu = sidebar->findChild<adqt::widgets::AdNavigationMenu*>();
    require(menu != nullptr, "main navigation menu");
    QModelIndex aboutIndex;
    for (int row = 0; row < menu->model()->rowCount(); ++row) {
        const auto index = menu->model()->index(row, 0);
        if (index.data(adqt::widgets::AdNavigationMenu::StableIdRole).toString() ==
            QStringLiteral("/about")) {
            aboutIndex = index;
            break;
        }
    }
    require(aboutIndex.isValid() && aboutIndex.data(Qt::DecorationRole).isValid(),
            "About has a top-level navigation item and icon");
    menu->activated(aboutIndex);
    flushEvents();
    auto* page = window.findChild<AboutPageWidget*>();
    require(page != nullptr && page->isVisible() &&
                card->currentRoute() == QStringLiteral("/about") &&
                sidebar->currentRoute() == QStringLiteral("/about"),
            "sidebar activation opens the About page in the main interface");
    require(card->currentSections().isEmpty() && header->isHidden() &&
                !child<adqt::widgets::AdTabs>(*header, "mainSectionTabs")->isVisible(),
            "About hides the entire content header when there are no section tabs");

    const settings::SettingsSearchIndex search(registry);
    const auto results = search.search(QStringLiteral("version"));
    const auto aboutResult = std::find_if(results.cbegin(), results.cend(), [](const auto& result) {
        return result.location.pageId == QStringLiteral("about");
    });
    require(aboutResult != results.cend(), "version search finds About");
    QPointer<AboutPageWidget> previous(page);
    card->setCurrentRoute(QStringLiteral("/settings/general-appearance"));
    flushEvents();
    require(previous.isNull(), "leaving About releases its page and connections");
    require(header->isVisible(), "returning to settings restores the section header");
    snapshot(window, QStringLiteral("navigation-search-with-tabs"));
    auto* searchSelect = sidebar->findChild<adqt::widgets::AdSelect*>();
    require(searchSelect != nullptr, "global search belongs to the navigation sidebar");
    searchSelect->selected(QStringLiteral("page:about"), QStringLiteral("About Snow Shot"));
    flushEvents();
    page = window.findChild<AboutPageWidget*>();
    require(page != nullptr && sidebar->currentRoute() == QStringLiteral("/about"),
            "search navigation opens About and synchronizes the sidebar");

    QImage lightWordmark;
    for (const auto appearance : {styles::ThemeAppearance::Light, styles::ThemeAppearance::Dark}) {
        styles::ThemeManager::instance().setThemeAppearance(appearance);
        flushEvents();
        const auto scheme = styles::ThemeManager::instance().themeColorScheme();
        auto* name = child<QLabel>(*page, "aboutProductName");
        const auto wordmark = name->pixmap();
        require(
            !wordmark.isNull() &&
                qFuzzyCompare(wordmark.devicePixelRatio(), name->devicePixelRatioF()) &&
                child<QLabel>(*page, "aboutVersionValue")->palette().color(QPalette::WindowText) ==
                    scheme.map.colorTextSecondary,
            "About renders the wordmark at display scale and styles the version for the theme");
        if (appearance == styles::ThemeAppearance::Light) {
            lightWordmark = wordmark.toImage();
        } else {
            require(lightWordmark != wordmark.toImage(), "the wordmark adapts to the dark theme");
        }
        require(child<QFrame>(*page, "aboutVersionPanel")
                    ->styleSheet()
                    .contains(scheme.map.colorFillQuaternary.name(QColor::HexArgb)),
                "compact version surface follows the neutral theme tokens");
        require(!child<QLabel>(*page, "aboutLogo")->pixmap().isNull(), "render the Snow Shot icon");
        auto* logo = child<QLabel>(*page, "aboutLogo");
        require(qFuzzyCompare(logo->pixmap().devicePixelRatio(), logo->devicePixelRatioF()),
                "the logo uses the current display pixel ratio");
        snapshot(window, appearance == styles::ThemeAppearance::Light
                             ? QStringLiteral("about-light")
                             : QStringLiteral("about-dark"));
    }

    styles::ThemeManager::instance().setThemeAppearance(styles::ThemeAppearance::Light);
    for (const QString& locale : {QStringLiteral("en_US"), QStringLiteral("zh_CN"),
                                  QStringLiteral("zh_TW"), QStringLiteral("ru")}) {
        QTranslator translator;
        require(translator.load(QStringLiteral(SNOW_SHOT_TEST_TRANSLATIONS_DIR) +
                                QStringLiteral("/snow_shot_%1.qm").arg(locale)),
                "load a compiled application translation catalog");
        QCoreApplication::installTranslator(&translator);
        flushEvents();
        require(searchSelect->placeholder() ==
                    expectedTranslation(translator, locale, "SidebarWidget", "Search function"),
                "sidebar search retranslates with each application catalog");
        const QString translatedTitle =
            expectedTranslation(translator, locale, "AboutPageWidget", "About Snow Shot");
        require(!translatedTitle.isEmpty() && page->accessibleName() == translatedTitle,
                "an open About page retranslates immediately");
        require(child<QLabel>(*page, "aboutVersionValue")->text() ==
                    QStringLiteral(SNOW_SHOT_TEST_VERSION),
                "language changes preserve the release version");
        require(child<QLabel>(*page, "aboutVersionPrefix")->text() ==
                    expectedTranslation(translator, locale, "AboutPageWidget", "Version"),
                "the version prefix follows the current language");
        require(
            child<adqt::widgets::AdButton>(*page, "aboutCopyVersion")->accessibleName() ==
                expectedTranslation(translator, locale, "AboutPageWidget", "Copy version number"),
            "copy action retranslates");
        require(child<QLabel>(*page, "aboutLicense")
                    ->text()
                    .contains(expectedTranslation(translator, locale, "AboutPageWidget",
                                                  "GNU General Public License v3.0 or later")),
                "license details retranslate");
        require(child<adqt::widgets::AdButton>(*page, "aboutUserAgreement")->text() ==
                    expectedTranslation(translator, locale, "AboutPageWidget", "User agreement"),
                "the user agreement link retranslates immediately");
        const auto agreementRect = child<QAbstractButton>(*page, "aboutUserAgreement")->geometry();
        const auto privacyRect = child<QAbstractButton>(*page, "aboutPrivacyPolicy")->geometry();
        require(agreementRect.top() == privacyRect.top() &&
                    agreementRect.right() < privacyRect.left(),
                "translated legal links share one row without overlap");
        require(child<QAbstractButton>(*page, "aboutWebsite")->accessibleName() ==
                        expectedTranslation(translator, locale, "AboutPageWidget",
                                            "Official website") &&
                    child<QAbstractButton>(*page, "aboutFeedback")->text() ==
                        expectedTranslation(translator, locale, "AboutPageWidget", "Feedback"),
                "resource titles follow the active language");
        require(
            child<QAbstractButton>(*page, "aboutUpdateAction")->isVisible() &&
                child<QLabel>(*page, "aboutUpdateStatus")->text() ==
                    expectedTranslation(translator, locale, "AboutPageWidget", "Software updates"),
            "the idle update label follows the active language");
        const QString groupTitle =
            expectedTranslation(translator, locale, "AboutPageWidget", "QQ group 4");
        const QString groupDescription =
            expectedTranslation(translator, locale, "AboutPageWidget",
                                "Discussion and support · group no. %1")
                .arg(QStringLiteral("1131891935"));
        auto* group = child<QAbstractButton>(*page, "aboutQqGroup4");
        require(group->accessibleName() == groupTitle &&
                    group->accessibleDescription() == groupDescription,
                "the QQ group button retranslates its title and description");
        require(group->text() == groupTitle && group->toolTip().startsWith(groupDescription),
                "the QQ group number remains available in the localized tooltip");
        require(sidebar->currentRoute() == QStringLiteral("/about"),
                "translated navigation preserves About selection");
        auto* scroll = page->findChild<adqt::widgets::AdScrollArea*>();
        auto* menuScroll =
            sidebar->findChild<adqt::widgets::AdScrollArea*>(Qt::FindDirectChildrenOnly);
        if (menuScroll) {
            menuScroll->verticalScrollBar()->setValue(menuScroll->verticalScrollBar()->maximum());
            flushEvents();
        }
        snapshot(window, QStringLiteral("about-%1").arg(locale));
        if (locale == QStringLiteral("zh_CN")) {
            using snow_shot::update::UpdateState;
            const auto idle = status;
            auto* panel = child<QFrame>(*page, "aboutVersionPanel");
            const auto strip = panel->geometry();
            status.version = QCoreApplication::applicationVersion();
            updates.statusChanged();
            flushEvents();
            snapshot(window, QStringLiteral("about-zh_CN-current"));
            status = {UpdateState::Downloading, {}, {}, 0, 0};
            updates.statusChanged();
            flushEvents();
            snapshot(window, QStringLiteral("about-zh_CN-unknown-size"));
            status.received = 45 * 1048576;
            status.total = 120 * 1048576;
            updates.statusChanged();
            flushEvents();
            auto* percent = child<QLabel>(*page, "aboutUpdatePercent");
            require(percent->isVisible() && percent->text() == QStringLiteral("37%") &&
                        panel->geometry() == strip,
                    "the download fits the same strip as the current version");
            snapshot(window, QStringLiteral("about-zh_CN-downloading"));
            styles::ThemeManager::instance().setThemeAppearance(styles::ThemeAppearance::Dark);
            flushEvents();
            require(percent->palette().color(QPalette::WindowText) ==
                            styles::ThemeManager::instance()
                                .themeColorScheme()
                                .map.colorTextSecondary &&
                        panel->geometry() == strip,
                    "an active download keeps its geometry and repaints on a theme change");
            snapshot(window, QStringLiteral("about-zh_CN-downloading-dark"));
            status = idle;
            updates.statusChanged();
            flushEvents();
            snapshot(window, QStringLiteral("about-zh_CN-dark"));
            styles::ThemeManager::instance().setThemeAppearance(styles::ThemeAppearance::Light);
            flushEvents();
        }
        if (scroll != nullptr && scroll->verticalScrollBar()->maximum() != 0) {
            std::cerr << "Default About viewport " << scroll->viewport()->width() << 'x'
                      << scroll->viewport()->height() << ", content height "
                      << scroll->widget()->height() << '\n';
        }
        require(scroll != nullptr && scroll->verticalScrollBar()->maximum() == 0,
                "all About information fits in the default window size");
        window.resize(512, 316);
        sidebar->setCollapsed(true);
        flushEvents();
        require(scroll != nullptr && scroll->horizontalScrollBar()->maximum() == 0,
                "narrow About page fits without horizontal scrolling");
        require(scroll->verticalScrollBar()->maximum() > 0,
                "short windows can scroll to all About content");
        snapshot(window, QStringLiteral("about-%1-compact").arg(locale));
        scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum());
        flushEvents();
        snapshot(window, QStringLiteral("about-%1-compact-bottom").arg(locale));
        window.resize(900, 640);
        sidebar->setCollapsed(false);
        QCoreApplication::removeTranslator(&translator);
        flushEvents();
    }
    window.hide();
}
} // namespace

int main(int argc, char** argv) {
    QApplication application(argc, argv);
#ifdef Q_OS_WIN
    // Static Qt's offscreen font database does not discover Windows fonts.
    const QDir fonts(qEnvironmentVariable("WINDIR") + QStringLiteral("/Fonts"));
    for (const QString& file : {QStringLiteral("segoeui.ttf"), QStringLiteral("seguisb.ttf"),
                                QStringLiteral("msyh.ttc"), QStringLiteral("msyhbd.ttc")}) {
        if (QFileInfo::exists(fonts.filePath(file))) {
            QFontDatabase::addApplicationFont(fonts.filePath(file));
        }
    }
#endif
    QCoreApplication::setOrganizationName(QStringLiteral("SnowShotTests"));
    QCoreApplication::setApplicationName(QStringLiteral("about_page_tests"));
    QTemporaryDir directory;
    require(directory.isValid(), "isolated About test storage");
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    require(storage.initialize({directory.path(), directory.path(), 8000}).success,
            "initialize isolated storage");
    styles::ThemeManager::instance().initialize(application);
    if (application.arguments().contains(QStringLiteral("--mixed-dpi-only"))) {
        brandImagesFollowTheScreenWithoutResizing();
        storage.shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--website-links-only"))) {
        websiteLinksFollowApplicationLanguage();
        storage.shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--updates-only"))) {
        updatePolicyAndUnavailableCopy();
        updateStatesFitTheVersionPanel();
        checkLinkStartsManualUpdateCheck();
        changingUpdateActionsKeepFocusInThePanel();
        updateStatesKeepThePageInPlace();
        aboutPageCentersProductAndVersion();
        largerTypeKeepsEveryActionReachable();
        storage.shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--tray-icon-color-only"))) {
        traySystemIconColorSettings();
        storage.shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--tray-click-settings-only"))) {
        traySettingsAndFunctionNavigation();
        storage.shutdown();
        return 0;
    }
    themeAndSkinChangesUpdateOnlyAffectedBackgrounds();
    versionIsExactSelectableAndCopyable();
    absentVersionDoesNotInventARelease();
    stableVersionsDoNotClaimToBePreviews();
    wrappedVersionAndPreviewBadgeFit();
    projectLinksFitWithoutCards();
    projectLinksAreExplicitAccessibleAndRecoverable();
    storeUpdatesOpenMicrosoftStore();
    updatePolicyAndUnavailableCopy();
    updateStatesFitTheVersionPanel();
    checkLinkStartsManualUpdateCheck();
    changingUpdateActionsKeepFocusInThePanel();
    updateStatesKeepThePageInPlace();
    aboutPageCentersProductAndVersion();
    traySystemIconColorSettings();
    traySettingsAndFunctionNavigation();
    mainNavigationSearchThemesAndLanguages();
    largerTypeKeepsEveryActionReachable();
    websiteLinksFollowApplicationLanguage();
    storage.shutdown();
    return 0;
}
