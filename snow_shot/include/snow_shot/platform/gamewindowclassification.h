#ifndef SNOW_SHOT_PLATFORM_GAMEWINDOWCLASSIFICATION_H
#define SNOW_SHOT_PLATFORM_GAMEWINDOWCLASSIFICATION_H

#include <QJsonObject>
#include <QStringList>
#include <chrono>
#include <functional>

namespace snow_shot::platform {

// The lookup returns only full executable paths registered under this GameConfigStore index.
using GameConfigStoreLookup = std::function<QStringList(const QString& parentKey)>;

[[nodiscard]] QString gameConfigStoreParentKey(const QString& executablePath);
[[nodiscard]] bool isWindowsGameWindow(const QString& executablePath, const QString& windowClass,
                                       const GameConfigStoreLookup& registeredPaths);
// Only installation evidence is reusable. The window rectangle and shell's
// exclusive fullscreen state must be queried independently on every sample.
struct WindowsGameIdentity {
    quint32 processId;
    quint64 creationTime;
    QString executablePath;
    QString windowClass;

    bool operator==(const WindowsGameIdentity&) const = default;
};

class WindowsGameMetadataCache final {
  public:
    using Clock = std::chrono::steady_clock;
    [[nodiscard]] bool matches(const WindowsGameIdentity& identity,
                               const GameConfigStoreLookup& registeredPaths,
                               Clock::time_point now = Clock::now());

  private:
    WindowsGameIdentity m_identity{};
    Clock::time_point m_expires{};
    bool m_matched = false;
};

[[nodiscard]] bool isMacOSGameApplication(const QJsonObject& bundleMetadata);

} // namespace snow_shot::platform

#endif // SNOW_SHOT_PLATFORM_GAMEWINDOWCLASSIFICATION_H
