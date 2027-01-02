// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/app/shelllaunchcoordinator.h"

#include "snow_shot/app/shellimagelaunch.h"
#include "snow_shot/app/supportedpinfiles.h"
#include "snow_shot/update/relaunchintent.h"

#include <QFileInfo>
#include <utility>

namespace snow_shot::app {

void ShellLaunchCoordinator::Files::append(const Files& files) {
    arguments.append(files.arguments);
    foreground |= files.foreground;
}

ShellLaunchCoordinator::Request ShellLaunchCoordinator::parse(const QStringList& arguments) {
    switch (classifyScreenClipOperands(arguments)) {
    case ScreenClipOperands::Invalid:
        return Invalid::ScreenClip;
    case ScreenClipOperands::Capture:
        if (const auto action = parseScreenClipUri(arguments.last()))
            return *action;
        return Invalid::ScreenClip;
    case ScreenClipOperands::Unrelated:
        break;
    }

    const auto files = parseShellImageLaunchRequest(arguments);
    if (!files.valid)
        return Invalid::Files;
    const bool foreground = arguments.contains(QStringLiteral("--show-main-window"));
    if (!files.requested) {
        if (!foreground && arguments.contains(QStringLiteral("--autostart")))
            return Activation::Autostart;
        return foreground ? Activation::Foreground : Activation::Normal;
    }
    Files request{{}, foreground};
    const auto pinFormats = supportedPinFileExtensions();
    const auto imageFormats = image::supportedImageFileExtensions();
    for (qsizetype i = 0; i < files.replayArguments.size(); i += 2) {
        const auto flag = files.replayArguments.at(i);
        const auto path = files.replayArguments.at(i + 1);
        if (flag == u"--explorer-selection") {
            request.arguments << flag << path;
            continue;
        }
        const auto action = shellFileAction(flag);
        if (!action)
            continue;
        const auto& supported =
            platform::windows::acceptsDocuments(*action) ? pinFormats : imageFormats;
        if (supported.contains(QFileInfo(path).suffix().toLower()))
            request.arguments << flag << path;
    }
    return request;
}

bool ShellLaunchCoordinator::appendUpdate(Files& pending, const Request& request) {
    if (const auto* files = std::get_if<Files>(&request))
        pending.append(*files);
    else if (const auto* activation = std::get_if<Activation>(&request))
        pending.foreground |= *activation != Activation::Autostart;
    else
        return false;
    return true;
}

bool ShellLaunchCoordinator::acceptsUpdate(const Request& request,
                                           const UpdateAdmission& admission) const {
    auto candidate = m_update;
    return appendUpdate(candidate, request) && admission(update::startupUpdateShellArguments(
                                                   candidate.foreground, candidate.arguments));
}

void ShellLaunchCoordinator::retainUpdate(const Request& request) {
    appendUpdate(m_update, request);
}

QStringList ShellLaunchCoordinator::updateArguments() const {
    return update::startupUpdateShellArguments(m_update.foreground, m_update.arguments);
}

void ShellLaunchCoordinator::retainStorage(const Files& files) {
    m_storage.append(files);
}

ShellLaunchCoordinator::Files ShellLaunchCoordinator::takeUpdate() {
    return std::exchange(m_update, {});
}

ShellLaunchCoordinator::Files ShellLaunchCoordinator::takeStorage() {
    return std::exchange(m_storage, {});
}

} // namespace snow_shot::app
