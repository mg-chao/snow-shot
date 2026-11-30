#include "snow_shot/app/shellimagelaunch.h"
#include "snow_shot/app/supportedpinfiles.h"

#include <QCoreApplication>
#include <QDir>

#include <cstdlib>
#include <iostream>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

void launchArguments() {
    using namespace snow_shot::app;
    const QStringList paths{QDir::temp().filePath(QStringLiteral("image one.png")),
                            QDir::temp().filePath(QStringLiteral("图片 two.JPEG")),
                            QDir::temp().filePath(QStringLiteral("bitmap three.BMP")),
                            QDir::temp().filePath(QStringLiteral("scan one.TIF")),
                            QDir::temp().filePath(QStringLiteral("scan two.tiff")),
                            QDir::temp().filePath(QStringLiteral("document 四.MD")),
                            QDir::temp().filePath(QStringLiteral("styles.CSS")),
                            QDir::temp().filePath(QStringLiteral("page.html")),
                            QDir::temp().filePath(QStringLiteral("notes.txt"))};
    auto arguments = shellImageLaunchArguments(paths);
    arguments.prepend(QStringLiteral("snow-shot.exe"));
    arguments.append(QStringLiteral("--show-main-window"));
    arguments.append(QStringLiteral("--skip-startup-update"));
    const auto parsed = parseShellImageLaunchRequest(arguments);
    require(parsed.requested && parsed.valid && parsed.paths == paths,
            "repeated shell operands preserve spaced Unicode paths and order");
    const auto normal = parseShellImageLaunchRequest(
        {QStringLiteral("snow-shot.exe"), QStringLiteral("--autostart")});
    require(!normal.requested && normal.valid && normal.paths.isEmpty(),
            "normal launch flags do not become image requests");

    const QString flag = QStringLiteral("--edit-with-snow-shot");
    for (const QStringList& invalid :
         {QStringList{flag}, QStringList{flag, QString{}},
          QStringList{flag, QStringLiteral("relative.png")},
          QStringList{flag, QStringLiteral("--autostart")}, QStringList{flag, paths.first(), flag},
          QStringList{flag, paths.first() + QChar(0)},
          QStringList{flag, paths.first() + QChar(127)}, QStringList{flag, paths.first() + u'\n'},
          QStringList{flag, paths.first() + u'"'}}) {
        const auto request = parseShellImageLaunchRequest(invalid);
        require(request.requested && !request.valid && request.paths.isEmpty(),
                "malformed shell operands reject the whole request without activation");
    }
#ifdef Q_OS_WIN
    require(!parseShellImageLaunchRequest({flag, QStringLiteral("/rooted.png")}).valid &&
                !parseShellImageLaunchRequest({flag, QStringLiteral("C:relative.png")}).valid,
            "Windows shell operands must include a drive or UNC root");
    const QStringList windowsPaths{QStringLiteral("C:\\images\\one.png"),
                                   QStringLiteral("\\\\server\\share\\图片 two.jpeg")};
    const QStringList secondCopy{QStringLiteral("D:/portable/snow_shot.exe")};
    require(processLaunchOperands(secondCopy).isEmpty() &&
                !parseShellImageLaunchRequest(secondCopy).requested,
            "a normal launch from another installation retains foreground activation, including "
            "legacy IPC frames that still contain the sender's executable");
    const auto forwarded = processLaunchOperands(secondCopy + windowsPaths);
    require(forwarded == shellImageLaunchArguments(windowsPaths) &&
                parseShellImageLaunchRequest(forwarded).paths == windowsPaths,
            "Open with forwards every positional file as a typed operand");
    require(parseShellImageLaunchRequest(shellImageLaunchArguments(windowsPaths)).paths ==
                windowsPaths,
            "drive and UNC operands survive forwarding without command-string parsing");
#endif
}

void imageSuffixes() {
    const auto extensions = snow_shot::image::supportedImageFileExtensions();
    require(extensions ==
                QStringList{QStringLiteral("gif"), QStringLiteral("apng"), QStringLiteral("png"),
                            QStringLiteral("jpg"), QStringLiteral("jpeg"), QStringLiteral("webp"),
                            QStringLiteral("jxl"), QStringLiteral("avif"), QStringLiteral("bmp"),
                            QStringLiteral("tif"), QStringLiteral("tiff")},
            "shell registration covers the formats accepted by Snow Shot's file image reader");
    require(!extensions.contains(QStringLiteral("txt")) &&
                !extensions.contains(QStringLiteral("html")) &&
                !extensions.contains(QStringLiteral("htm")),
            "image-only workflows retain their own extension catalog");
    const auto pinExtensions = snow_shot::app::supportedPinFileExtensions();
    for (const auto& format : snow_shot::app::kPinDocumentFileFormats)
        require(pinExtensions.contains(QLatin1String(format.suffix)) &&
                    snow_shot::app::pinDocumentFileFormat(
                        QString::fromLatin1(format.suffix).toUpper()) == format.format,
                "Explorer launch admission includes every document suffix case-insensitively");
}

void classicActionArguments() {
    using namespace snow_shot;
    const auto path = QDir::temp().filePath(QStringLiteral("图片 one.PNG"));
    QStringList arguments;
    for (size_t index = 0; index < platform::windows::shellActionIds.size(); ++index) {
        const auto flag = QStringLiteral("--explorer-file=%1")
                              .arg(QLatin1StringView(platform::windows::shellActionIds[index]));
        require(app::shellFileAction(flag) == static_cast<platform::windows::ShellAction>(index),
                "each classic command maps to its stable action");
        arguments << flag << path;
    }
    const auto request = app::parseShellImageLaunchRequest(arguments);
    require(request.requested && request.valid && request.replayArguments == arguments &&
                request.paths.size() == 6,
            "all classic actions preserve the action and path through replay");
    for (const QStringList& invalid :
         {QStringList{arguments.first()}, QStringList{arguments.first(), QStringLiteral("a.png")},
          QStringList{QStringLiteral("--explorer-file=unknown"), path},
          QStringList{arguments.first(), path + u'"'}}) {
        const auto rejected = app::parseShellImageLaunchRequest(invalid);
        require(rejected.requested && !rejected.valid && rejected.replayArguments.isEmpty(),
                "malformed classic operands are rejected without replay");
    }
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    launchArguments();
    imageSuffixes();
    classicActionArguments();
    return EXIT_SUCCESS;
}
