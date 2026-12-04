#include "snow_shot/presentation/selectedtexttranslationcoordinator.h"
#include "snow_shot/presentation/selectedtexttranslationcontroller.h"
#include "snow_shot/presentation/components/standalonetranslationwindow.h"
#include "snow_shot/storage/configurationstore.h"

#include <QCursor>
#include <QGuiApplication>
#include <QScreen>

namespace snow_shot::presentation {
namespace {
const QString kMasterKey = QStringLiteral("extended_features/translation_page_enabled");
const QString kStandaloneKey = QStringLiteral("extended_features/standalone_translation_window");
} // namespace

SelectedTextTranslationCoordinator::SelectedTextTranslationCoordinator(
    storage::ConfigurationStore& configuration, SnowShotApiClient* client, QObject* parent,
    std::unique_ptr<SelectedTextCaptureBackend> backend, ScreenProvider screenProvider)
    : QObject(parent), m_configuration(configuration),
      m_capture(backend ? new SelectedTextTranslationController(std::move(backend), this)
                        : new SelectedTextTranslationController(this)),
      m_window(new StandaloneTranslationWindow(client, this)),
      m_screenProvider(screenProvider ? std::move(screenProvider)
                                      : [] { return QGuiApplication::screenAt(QCursor::pos()); }) {
    connect(m_capture, &SelectedTextTranslationController::captureStarted, this,
            &SelectedTextTranslationCoordinator::beginCapturePresentation);
    connect(m_capture, &SelectedTextTranslationController::textReady, this,
            &SelectedTextTranslationCoordinator::finishCapturePresentation);
    connect(
        &configuration, &storage::ConfigurationStore::valuesCommitted, this,
        [this](storage::ConfigurationWriteOrigin origin, const auto& before, const auto& values) {
            const auto changed = [&before, &values](const QString& key) {
                return values.contains(key) && before.value(key) != values.value(key);
            };
            if (origin == storage::ConfigurationWriteOrigin::Remote ||
                (!changed(kMasterKey) && !changed(kStandaloneKey))) {
                return;
            }
            cancelCapture();
            if (!m_configuration.value(kMasterKey).toBool() ||
                !m_configuration.value(kStandaloneKey).toBool()) {
                m_window->close();
            }
        });
}

SelectedTextTranslationCoordinator::~SelectedTextTranslationCoordinator() {
    shutdown();
}

void SelectedTextTranslationCoordinator::capture(const std::optional<QString>& localSelection) {
    if (m_shutdown || m_capture->pending() || !m_configuration.value(kMasterKey).toBool()) {
        return;
    }
    m_standalone = m_configuration.value(kStandaloneKey).toBool();
    m_screen = m_screenProvider();
    if (!m_standalone && localSelection) {
        beginCapturePresentation();
        finishCapturePresentation(*localSelection);
    } else {
        m_capture->capture();
    }
}

void SelectedTextTranslationCoordinator::presentText(const QString& text) {
    if (m_shutdown || !m_configuration.value(kMasterKey).toBool()) {
        return;
    }
    cancelCapture();
    auto* screen = m_screenProvider();
    if (m_configuration.value(kStandaloneKey).toBool()) {
        m_window->showTranslation(text, screen);
    } else {
        emit mainTranslationRequested(text);
    }
}

void SelectedTextTranslationCoordinator::beginCapturePresentation() {
    if (m_standalone) {
        m_window->beginSelectedTextTranslation(m_screen);
    } else {
        emit mainTranslationCaptureStarted();
    }
}

void SelectedTextTranslationCoordinator::finishCapturePresentation(const QString& text) {
    m_screen.clear();
    if (m_standalone) {
        m_window->finishSelectedTextTranslation(text);
    } else {
        emit mainTranslationCaptureFinished(text);
    }
}

void SelectedTextTranslationCoordinator::cancelCapture() {
    if (!m_capture->pending()) {
        return;
    }
    m_capture->cancel();
    m_screen.clear();
    if (m_standalone) {
        m_window->cancelSelectedTextTranslation();
    } else {
        emit mainTranslationCaptureCancelled();
    }
}

void SelectedTextTranslationCoordinator::shutdown() {
    if (m_shutdown) {
        return;
    }
    m_shutdown = true;
    cancelCapture();
    m_capture->shutdown();
    m_window->close();
}
} // namespace snow_shot::presentation
