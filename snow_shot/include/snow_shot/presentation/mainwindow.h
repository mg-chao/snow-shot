#ifndef SNOW_SHOT_PRESENTATION_MAINWINDOW_H
#define SNOW_SHOT_PRESENTATION_MAINWINDOW_H

#include <QByteArray>
#include <QMainWindow>
#include <QStringList>
#include <optional>

#include "snow_shot/app/edition.h"
#include "snow_shot/presentation/globalshortcuttypes.h"
#include "snow_shot/presentation/globalmousetypes.h"
#include "snow_shot/presentation/historybatchexportrequest.h"
#include "snow_shot/presentation/windowgeometrymemory.h"
#include "snow_shot/storage/capturehistorytypes.h"

class SnowShotApiClient;
class QCloseEvent;
class QEvent;
class QResizeEvent;
class QWidget;
class SidebarWidget;
class ContentCardWidget;
class MainContentHeaderWidget;
class TitleBarWidget;
namespace snow_shot::presentation::styles {
struct ThemeColorScheme;
}
namespace snow_shot::presentation {
class MainWindowSkinWidget;
}
namespace snow_shot::presentation::settings {
struct SettingsLocation;
class SettingsRegistry;
class SettingsRuntimeSession;
} // namespace snow_shot::presentation::settings

class MainWindow : public QMainWindow {
    Q_OBJECT

  public:
    MainWindow(const snow_shot::presentation::settings::SettingsRegistry& registry,
               snow_shot::presentation::settings::SettingsRuntimeSession& runtimeSession,
               QWidget* parent = nullptr, SnowShotApiClient* translationClient = nullptr);

    void setVisible(bool visible) override;
    void showAndActivate();
    void showGeneralSettings();
    void showScreenshotSettings();
    void showLocation(const snow_shot::presentation::settings::SettingsLocation& location);
    void showAbout();
    void showAppPermissions(const QString& permissionId = {});
    void showScreenshotHistory();
    void showPinToScreenManagement();
    void trackHistoryBatchExport(QObject& session);
    void openTranslationPage();
    void showTranslation(const QString& text);
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    [[nodiscard]] std::optional<QString> selectedTextBeforeTranslation() const;
    void beginSelectedTextTranslation();
    void finishSelectedTextTranslation(const QString& text);
    void cancelSelectedTextTranslation();
#endif

  signals:
    void aboutToShowAndActivate();
    void screenshotRequested();
    void quickActionRequested(snow_shot::presentation::GlobalShortcutAction action);
    void
    globalMouseDragRequested(snow_shot::presentation::settings::SettingsGlobalMouseAction action);
    void screenshotHistoryEditRequested(const QString& recordId);
    void imageDragRequested(QObject* gesture,
                            const snow_shot::presentation::HistoryExportEntries& entries);
    void
    historyBatchExportRequested(const snow_shot::presentation::HistoryBatchExportRequest& request);
    void screenshotHistoryPinRequested(const QString& recordId);
    void screenshotHistoryStitchImagesRequested(
        const QVector<snow_shot::storage::CaptureHistoryRecord>& records);
    void screenshotHistorySplitRequested(const snow_shot::storage::CaptureHistoryRecord& record);
    void
    screenshotHistoryImageEditingRequested(const snow_shot::storage::CaptureHistoryRecord& record);
    void screenshotHistoryImageCompressionRequested(
        const snow_shot::storage::CaptureHistoryRecord& record);
    void pinnedWindowStitchImagesRequested(const QStringList& recordIds);
    void pinnedWindowSplitRequested(const QString& recordId);
    void pinnedWindowImageEditingRequested(const QString& recordId);
    void pinnedWindowImageCompressionRequested(const QString& recordId);

  protected:
    bool event(QEvent* event) override;
    void changeEvent(QEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
#ifdef Q_OS_WIN
    bool nativeEvent(const QByteArray& eventType, void* message, qintptr* result) override;
#endif

  private:
    void buildUi();
    void showEmptyTranslationWarning();
    void applyTheme(const snow_shot::presentation::styles::ThemeColorScheme& scheme);
    void syncSkinBackground();
    void applySkinAppearance();
    void syncTitleBarBottomShadowGeometry();
    void setupDwmShadow();
#ifdef Q_OS_MACOS
    void setupNativeTitleBar();
#endif
    SnowShotApiClient* m_translationClient = nullptr;
    TitleBarWidget* m_titleBar = nullptr;
    SidebarWidget* m_sidebar = nullptr;
    MainContentHeaderWidget* m_contentHeader = nullptr;
    ContentCardWidget* m_contentCard = nullptr;
    const snow_shot::presentation::settings::SettingsRegistry& m_settingsRegistry;
    snow_shot::presentation::settings::SettingsRuntimeSession& m_runtimeSession;
    QWidget* m_titleBarBottomShadow = nullptr;
    snow_shot::presentation::MainWindowSkinWidget* m_skinBackground = nullptr;
    QWidget* m_body = nullptr;
    QWidget* m_contentShell = nullptr;
    QWidget* m_contentArea = nullptr;
    // Member (not a QObject child) so the destructor still runs while QWidget is
    // alive and can persist visible-space geometry on shutdown delete.
    snow_shot::presentation::WindowGeometryMemory m_geometryMemory;
    bool m_isApplyingTheme = false;
};

#endif // SNOW_SHOT_PRESENTATION_MAINWINDOW_H
