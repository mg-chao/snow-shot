// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/firstpresentation.h"
#include "snow_shot/app/shelllaunchcoordinator.h"

#include "snow_shot/app/shellimagelaunch.h"
#include "snow_shot/update/relaunchintent.h"

#include <QCoreApplication>
#include <QDir>

#include <cstdlib>
#include <functional>
#include <initializer_list>
#include <iostream>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

using Coordinator = snow_shot::app::ShellLaunchCoordinator;

QStringList pinArguments(const QStringList& paths) {
    QStringList result;
    for (const auto& path : paths)
        result << QStringLiteral("--edit-with-snow-shot") << path;
    return result;
}

Coordinator::Request files(const QStringList& paths, bool foreground = false) {
    auto arguments = pinArguments(paths);
    if (foreground)
        arguments.append(QStringLiteral("--show-main-window"));
    return Coordinator::parse(arguments);
}

void screenClipLaunches() {
    using Clip = snow_shot::app::CaptureLaunch;
    using Operands = snow_shot::app::ScreenClipOperands;
    const auto check = [](std::initializer_list<const char*> args, Operands expected) {
        QStringList forwarded;
        for (const auto* arg : args)
            forwarded.append(QString::fromLatin1(arg));
        forwarded.removeFirst();
        const auto request = Coordinator::parse(forwarded);
        require(snow_shot::app::classifyScreenClipOperands(static_cast<int>(args.size()),
                                                           args.begin()) == expected &&
                    snow_shot::app::classifyScreenClipOperands(forwarded) == expected &&
                    std::holds_alternative<Clip>(request) == (expected == Operands::Capture) &&
                    std::holds_alternative<Coordinator::Invalid>(request) ==
                        (expected == Operands::Invalid),
                "pre-Qt and forwarded operands must agree on mixed commands");
    };
    check({"app"}, Operands::Unrelated);
    check({"app", "-platform", "offscreen"}, Operands::Unrelated);
    check({"app", "MS-SCREENCLIP:"}, Operands::Invalid);
    check({"app", "--screenclip", "MS-SCREENCLIP:"}, Operands::Capture);
    check({"app", "--screenclip", "ms-screenclip:"}, Operands::Capture);
    check({"app", "--screenclip", "ms-screenclip://capture/video"}, Operands::Capture);
    check({"app", "--screenclip", "file:///example"}, Operands::Invalid);
    check({"app", "ms-screenclip:", "-platform", "offscreen"}, Operands::Invalid);
    check({"app", "-platform", "offscreen", "--screenclip", "ms-screenclip:"}, Operands::Invalid);

    const auto hotkey = snow_shot::app::processLaunchOperands(
        {QStringLiteral("app"), QStringLiteral("--screenclip"),
         QStringLiteral("ms-screenclip://?source=PrintScreen")});
    require(std::get<Clip>(Coordinator::parse(hotkey)) == Clip::Screenshot,
            "the registered command passes a Windows shortcut as a URI operand");

    const auto parse = [](const char* value) {
        const auto request =
            Coordinator::parse({QStringLiteral("--screenclip"), QString::fromLatin1(value)});
        require(std::holds_alternative<Clip>(request) ||
                    std::holds_alternative<Coordinator::Invalid>(request),
                "a screen clip is immediate and never a file launch");
        return request;
    };
    for (const auto* value :
         {"ms-screenclip:", "ms-screenclip://?source=HotKey",
          "ms-screenclip:///?source=PrintScreen", "ms-screenclip:capture?clippingMode=Window",
          "ms-screenclip://capture?type=snapshot", "ms-screenclip://capture/image",
          "ms-screenclip://capture/image?window&rectangle&enabledModes=RecordAllModes",
          "MS-SCREENCLIP://CAPTURE/Image?Freeform&api-version=2.0&auto-save&redirect-uri=other://"
          "app",
          "ms-screenclip://capture/image?enabledModes=Unknown&type=recording"}) {
        require(std::get<Clip>(parse(value)) == Clip::Screenshot,
                "image requests use the ordinary screenshot action regardless of capture options");
    }
    for (const auto* value :
         {"ms-screenclip://capture/video", "ms-screenclip://?source=HotKey&TYPE=Recording",
          "ms-screenclip://capture/video?freeform&enabledModes=SnippingAllModes&auto-save"}) {
        require(std::get<Clip>(parse(value)) == Clip::ScreenRecord,
                "recording requests use the ordinary recording action");
    }
    for (const auto* invalid :
         {"ms-screenclip://discover?redirect-uri=other://app", "ms-screenclip://example/capture",
          "ms-screenclip://capture/other", "ms-screenclip://capture:123/image",
          "ms-screenclip://user@capture/image?window",
          "ms-screenclip://capture/image?freeform#fragment",
          "ms-screenclip://capture/image?rectangle&source=%GG", "ms-screenclip://?type=unknown",
          "ms-screenclip://?type=snip", "ms-screenclip://?type=screenshot",
          "ms-screenclip://?type=recording&type=snapshot", "file:///example"}) {
        const auto request = parse(invalid);
        require(std::get<Coordinator::Invalid>(request) == Coordinator::Invalid::ScreenClip,
                invalid);
    }
    const auto invalidClip = [](const QStringList& arguments) {
        return std::get<Coordinator::Invalid>(Coordinator::parse(arguments)) ==
               Coordinator::Invalid::ScreenClip;
    };
    require(
        invalidClip({QStringLiteral("--screenclip"),
                     QStringLiteral("ms-screenclip:") + QString(8200, u'a')}) &&
            invalidClip({QStringLiteral("--screenclip")}) &&
            invalidClip({QStringLiteral("ms-screenclip:"), QStringLiteral("--show-main-window")}) &&
            invalidClip(
                {QStringLiteral("--skip-startup-update"), QStringLiteral("ms-screenclip:")}),
        "bad operands cannot inject another launch action");
    for (const auto action : {Clip::Screenshot, Clip::ScreenRecord})
        require(std::get<Clip>(Coordinator::parse(snow_shot::app::screenClipArguments(action))) ==
                    action,
                "canonical IPC preserves the capture action");
    Coordinator coordinator;
    for (const auto& request : {parse("ms-screenclip:"), parse("ms-screenclip://capture/video"),
                                parse("ms-screenclip://discover")}) {
        require(!coordinator.acceptsUpdate(request, [](const auto&) { return true; }),
                "captures and invalid URIs cannot be acknowledged for update transfer");
        coordinator.retainUpdate(request);
        const auto pending = coordinator.takeUpdate();
        require(pending.arguments.isEmpty() && !pending.foreground &&
                    coordinator.takeStorage().arguments.isEmpty(),
                "captures must never be replayed after an update or storage migration");
    }
}

void classificationPreservesLaunchPolicy() {
    const QString image = QDir::temp().filePath(QStringLiteral("image one.PNG"));
    const QString document = QDir::temp().filePath(QStringLiteral("notes.MD"));
    const QString unsupported = QDir::temp().filePath(QStringLiteral("unknown.bin"));
    const auto request = files({image, unsupported, document, image});
    require(std::get<Coordinator::Files>(request).arguments ==
                pinArguments({image, document, image}),
            "classification preserves ordered repeated supported files");
    const auto invalid = Coordinator::parse(
        {QStringLiteral("--edit-with-snow-shot"), image, QStringLiteral("--edit-with-snow-shot")});
    require(std::get<Coordinator::Invalid>(invalid) == Coordinator::Invalid::Files,
            "malformed operands reject the whole file request");
    using Activation = Coordinator::Activation;
    require(std::get<Activation>(Coordinator::parse({})) == Activation::Normal &&
                std::get<Activation>(Coordinator::parse({QStringLiteral("--autostart")})) ==
                    Activation::Autostart &&
                std::get<Activation>(Coordinator::parse(
                    {QStringLiteral("--autostart"), QStringLiteral("--show-main-window")})) ==
                    Activation::Foreground,
            "ordinary activation, quiet autostart and explicit foreground remain distinct");
}

void prospectiveAdmissionAndReplayOwnDifferentStates() {
    Coordinator coordinator;
    const QStringList batch = {QStringLiteral("--explorer-selection"),
                               QStringLiteral("{be2c0d98-226f-4dd2-b3b7-f57b8ee36c7a}")};
    coordinator.retainStorage(std::get<Coordinator::Files>(Coordinator::parse(batch)));
    require(coordinator.takeStorage().arguments == batch,
            "storage replay preserves the selection token");
    coordinator.retainUpdate(Coordinator::parse(batch));
    require(coordinator.updateArguments() ==
                    batch + QStringList{QStringLiteral("--skip-startup-update")} &&
                coordinator.takeUpdate().arguments == batch,
            "updater replay preserves the selection token");
    require(std::holds_alternative<Coordinator::Invalid>(
                Coordinator::parse({batch.first(), QStringLiteral("../file")})),
            "batch IDs must be GUIDs");
    const QString first = QDir::temp().filePath(QStringLiteral("first.png"));
    const QString second = QDir::temp().filePath(QStringLiteral("second.md"));
    const auto firstRequest = files({first});
    const auto secondRequest = files({second}, true);
    const auto fitsTwo = [](const QStringList& arguments) {
        return arguments.count(QStringLiteral("--edit-with-snow-shot")) <= 2;
    };
    require(coordinator.acceptsUpdate(firstRequest, fitsTwo) &&
                coordinator.acceptsUpdate(firstRequest, fitsTwo),
            "repeated transport inspection does not reserve or duplicate launch intent");
    coordinator.retainUpdate(firstRequest);
    require(coordinator.acceptsUpdate(secondRequest, fitsTwo),
            "prospective admission includes previously accepted update paths");
    coordinator.retainUpdate(secondRequest);
    const auto expected = pinArguments({first, second});
    require(coordinator.updateArguments() ==
                    QStringList{QStringLiteral("--show-main-window")} + expected +
                        QStringList{QStringLiteral("--skip-startup-update")} &&
                !coordinator.acceptsUpdate(firstRequest, fitsTwo),
            "cumulative capacity rejects only new intent while retaining the accepted batch");
    const auto invalid = Coordinator::parse({QStringLiteral("--edit-with-snow-shot")});
    require(!coordinator.acceptsUpdate(invalid, [](const auto&) { return true; }) &&
                !coordinator.acceptsUpdate(firstRequest, [](const auto&) { return false; }),
            "malformed or post-commit launches must not receive an acceptance receipt");

    coordinator.retainStorage(std::get<Coordinator::Files>(files({second})));
    const auto rollback = coordinator.takeUpdate();
    require(rollback.arguments == expected && rollback.foreground,
            "failed updater handoff transfers every accepted file and foreground intent to replay");
    const auto empty = coordinator.takeUpdate();
    require(empty.arguments.isEmpty() && !empty.foreground,
            "rollback can consume an update batch only once");
    coordinator.retainUpdate(firstRequest);
    const auto storageReplay = coordinator.takeStorage();
    require(storageReplay.arguments == pinArguments({second}) && !storageReplay.foreground &&
                coordinator.takeStorage().arguments.isEmpty() &&
                coordinator.takeUpdate().arguments == pinArguments({first}),
            "reentrant requests form new batches and storage/update ownership stays independent");
}

void classicActionsSurviveDeferredReplay() {
    const auto image = QDir::temp().filePath(QStringLiteral("图片 one.PNG"));
    const auto document = QDir::temp().filePath(QStringLiteral("notes.MD"));
    const auto stitch = QStringLiteral("--explorer-file=stitch_images");
    const auto annotate = QStringLiteral("--explorer-file=pin_to_screen_and_annotate");
    const auto first = Coordinator::parse({stitch, image, stitch, document});
    const auto second = Coordinator::parse({annotate, document});
    const auto text = QDir::temp().filePath(QStringLiteral("notes.TXT"));
    const auto compress = QStringLiteral("--explorer-file=compress_images");
    const auto skipped = Coordinator::parse({compress, text});
    const auto mixed = Coordinator::parse({compress, image, compress, text});
    require(std::get<Coordinator::Files>(skipped).arguments.isEmpty() &&
                std::get<Coordinator::Files>(mixed).arguments == QStringList{compress, image},
            "compression silently skips text and only dispatches the selected PNG");
    require(std::get<Coordinator::Files>(first).arguments == QStringList{stitch, image} &&
                std::get<Coordinator::Files>(second).arguments == QStringList{annotate, document},
            "only pin actions accept document paths");

    Coordinator coordinator;
    coordinator.retainStorage(std::get<Coordinator::Files>(first));
    coordinator.retainStorage(std::get<Coordinator::Files>(second));
    coordinator.retainStorage(std::get<Coordinator::Files>(first));
    const QStringList ordered{stitch, image, annotate, document, stitch, image};
    require(coordinator.takeStorage().arguments == ordered,
            "storage replay preserves the arrival order and repeated actions");

    coordinator.retainUpdate(first);
    coordinator.retainUpdate(second);
    coordinator.retainUpdate(first);
    require(coordinator.takeUpdate().arguments == ordered,
            "updater replay preserves classic action IDs and operands exactly");
}

void cumulativeAdmissionUsesSerializedTransferBudget() {
    Coordinator coordinator;
    const QString prefix = QDir::temp().filePath(QString());
    const auto longRequest =
        files({prefix + QString(9000, QChar(0x56fe)) + QStringLiteral(".png")});
    const auto serializedFits = [](const QStringList& arguments) {
        return snow_shot::update::relaunchIntentFits(arguments, QStringLiteral("snow-shot.exe"));
    };
    require(!coordinator.acceptsUpdate(longRequest, serializedFits),
            "UTF-8 transfer bytes can exceed capacity before Windows command units do");
    const auto partial = files({prefix + QString(5000, u'a') + QStringLiteral(".png")});
    require(coordinator.acceptsUpdate(partial, serializedFits), "one large path fits");
    for (int index = 0; index < 4; ++index)
        coordinator.retainUpdate(partial);
    require(!coordinator.acceptsUpdate(partial, serializedFits) &&
                coordinator.takeUpdate().arguments.size() == 8,
            "admission counts the complete escaped cumulative transfer without dropping repeats");
}

void firstFileCompletionFollowsPresentationOwnership() {
    int completions = 0;
    {
        snow_shot::presentation::FirstPresentation completion([&] { ++completions; });
    }
    require(completions == 1,
            "invalid or deferred file launch settles the startup continuation on return");
    std::function<void()> presented;
    {
        snow_shot::presentation::FirstPresentation completion([&] { ++completions; });
        presented = completion.take();
        require(!completion.take(), "presentation is the only owner after continuation transfer");
    }
    require(completions == 1, "background startup waits for actual first-file presentation");
    presented();
    require(completions == 2, "first-file presentation can resume background startup");
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    screenClipLaunches();
    classificationPreservesLaunchPolicy();
    prospectiveAdmissionAndReplayOwnDifferentStates();
    classicActionsSurviveDeferredReplay();
    cumulativeAdmissionUsesSerializedTransferBudget();
    firstFileCompletionFollowsPresentationOwnership();
    return EXIT_SUCCESS;
}
