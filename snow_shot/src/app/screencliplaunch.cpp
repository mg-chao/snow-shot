// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/app/screencliplaunch.h"

#include <QUrl>
#include <QUrlQuery>

namespace snow_shot::app {
namespace {
using Operands = ScreenClipOperands;

Operands classify(qsizetype count, const auto& operand) {
    constexpr QLatin1StringView flag("--screenclip");
    constexpr QLatin1StringView scheme("ms-screenclip:");
    for (qsizetype i = 0; i < count; ++i) {
        const auto arg = operand(i);
        if (arg == flag)
            return i == 0 && count == 2 && operand(1).startsWith(scheme, Qt::CaseInsensitive)
                       ? Operands::Capture
                       : Operands::Invalid;
        if (arg.startsWith(scheme, Qt::CaseInsensitive))
            return Operands::Invalid;
    }
    return Operands::Unrelated;
}
} // namespace

ScreenClipOperands classifyScreenClipOperands(int argc, const char* const* argv) {
    return classify(argc - 1, [&](qsizetype i) { return QLatin1StringView(argv[i + 1]); });
}

ScreenClipOperands classifyScreenClipOperands(const QStringList& arguments) {
    return classify(arguments.size(), [&](qsizetype i) { return QStringView(arguments.at(i)); });
}

QStringList screenClipArguments(CaptureLaunch action) {
    return {QStringLiteral("--screenclip"), action == CaptureLaunch::ScreenRecord
                                                ? QStringLiteral("ms-screenclip://capture/video")
                                                : QStringLiteral("ms-screenclip://capture/image")};
}

std::optional<CaptureLaunch> parseScreenClipUri(const QString& raw) {
    if (raw.size() > 8192)
        return std::nullopt;
    const QUrl url(raw, QUrl::StrictMode);
    if (url.scheme() != u"ms-screenclip" || !url.isValid() || url.hasFragment() ||
        url.port() != -1 || url.authority() != url.host())
        return std::nullopt;
    const QString path = url.path().toLower();
    const bool capture = url.host() == u"capture";
    if (capture && path == u"/image")
        return CaptureLaunch::Screenshot;
    if (capture && path == u"/video")
        return CaptureLaunch::ScreenRecord;

    // Windows hotkeys may use a bare URI or the older capture endpoint.
    const bool shell =
        (url.host().isEmpty() && (path.isEmpty() || path == u"/" || path == u"capture")) ||
        (capture && (path.isEmpty() || path == u"/"));
    if (!shell)
        return std::nullopt;

    std::optional<CaptureLaunch> action;
    const auto query = QUrlQuery(url).queryItems(QUrl::FullyDecoded);
    for (const auto& [key, value] : query) {
        if (key.compare(u"type", Qt::CaseInsensitive) != 0)
            continue;
        if (action)
            return std::nullopt;
        const auto type = value.toLower();
        if (type == u"recording")
            action = CaptureLaunch::ScreenRecord;
        else if (type == u"snapshot")
            action = CaptureLaunch::Screenshot;
        else
            return std::nullopt;
    }
    return action.value_or(CaptureLaunch::Screenshot);
}
} // namespace snow_shot::app
