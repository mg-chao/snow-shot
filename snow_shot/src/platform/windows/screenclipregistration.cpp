// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/platform/windows/screenclipregistration.h"

#include "snow_shot/app/distribution.h"
#include "snow_shot/app/edition.h"

#include <QCoreApplication>
#include <QDir>
#include <QUrlQuery>

namespace snow_shot::platform::windows {
namespace {
QUrl settingsPage(const QString& kind, const QString& identifier) {
    QUrl result(QStringLiteral("ms-settings:defaultapps"));
    QUrlQuery query;
    query.addQueryItem(kind, identifier);
    result.setQuery(query);
    return result;
}

} // namespace

ScreenClipSettings ScreenClipRegistration::prepare() const {
    if (!packageFamily.isEmpty())
        return {settingsPage(QStringLiteral("registeredAUMID"),
                             packageFamily + QStringLiteral("!SnowShot")),
                {screenclip::Status::Unchanged}};

    const auto id = app::edition::registryName();
    const screenclip::Application application{
        id.toStdWString(), app::edition::productName().toStdWString(),
        QDir::toNativeSeparators(QDir::cleanPath(executable)).toStdWString()};
    const auto prepared = screenclip::prepare(userSoftware, machineSoftware, application);
    const auto kind = prepared.target == screenclip::Target::Machine
                          ? QStringLiteral("registeredAppMachine")
                          : QStringLiteral("registeredAppUser");
    return {settingsPage(kind, id), prepared.result};
}

ScreenClipSettings prepareScreenClipSettings() {
    return ScreenClipRegistration{QCoreApplication::applicationFilePath(),
                                  app::distribution::policy().packageFamily}
        .prepare();
}
} // namespace snow_shot::platform::windows
