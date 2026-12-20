// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/screenshotrecognitionsessioncontroller.h"
#include "snow_shot/presentation/screenshottranslationdocument.h"

#include <QMimeData>
#include <variant>

namespace adqt::widgets {
class AdMessageHandle;
}

// An immutable render request shared by attached and detached clipboard operations.
struct ScreenshotRecognitionSessionController::TranslationImageCopy {
    ScreenshotExportCoordinator::Work render;
    qint64 workingBytes;

    static TranslationImageCopy fromOverlay(ScreenshotRecognitionImageSnapshot snapshot);
    [[nodiscard]] ScreenshotExportJobHandle start(QObject* receiver, CopyPrepared prepared) &&;
};

// One operation owns the reservation and all asynchronous copy work. The session keeps
// the recognition providers and their caches, including requests already in flight.
struct ScreenshotRecognitionSessionController::CopyJob final : QObject {
    using Session = ScreenshotRecognitionSessionController;
    using Publication = ScreenshotClipboardService::PublicationId;
    enum class Destination { Clipboard, CaptureExport };
    enum class Stage {
        Detached,
        SourceImage,
        ToolResult,
        Recognition,
        Formatting,
        Translation,
        Rendering,
        Publishing,
        Finished
    };
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    struct Overlay {
        ScreenshotRecognitionImageSnapshot snapshot;
        std::weak_ptr<const ScreenshotOcrPresentation> filteredPresentation;
    };
#endif
    struct Recognition {
        QString formatting;
        QString punctuation;
    };
    struct Draft {
        QString text;
    };
    struct PendingDraft {
        std::shared_ptr<ScreenshotOcrTextEditingSession> editor;
    };
    struct Translation {
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
        snow_shot::storage::ScreenshotTranslationConfiguration configuration;
        snow_shot::translation::TranslationPreferences preferences;
#endif
    };
    struct ToolResult {
#if SNOW_SHOT_ENABLE_DOCUMENT_RECOGNITION
        QString documentSelection;
        bool asFile = false;
#endif
    };
    struct SourceImage {
        ScreenshotExportCoordinator::Work render;
        qint64 workingBytes;
    };
    struct Request {
        std::optional<SourceImage> image;
        std::variant<Recognition, Draft, PendingDraft, Translation, ToolResult> source;
        std::unique_ptr<QMimeData> selection;
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
        // Only a request for image output needs a layout snapshot.
        std::variant<std::monostate, ScreenshotTranslationDocumentStyle, Overlay> output;
#endif
        [[nodiscard]] const Translation* translation() const {
            return std::get_if<Translation>(&source);
        }
    };

    CopyJob(Session& session, Publication publication, Destination destination, Request request);
    static Request snapshot(Session& session, ScreenshotRecognitionCopy intent, bool translate,
                            QImage filteredImage, QRectF filteredCanvasRect);
    void start();
    [[nodiscard]] bool processingResult() const;
    void showBackgroundMessage();
    bool eventFilter(QObject* watched, QEvent* event) override;
    [[nodiscard]] bool closeBackgroundMessage();
    void invalidateProvider(QString error);
    void prepareToolResult();
    void renderSource(SourceImage image);
    void prepareText();
    void prepareEditor(const PendingDraft& draft);
    void textReady(QString text);
    void renderImage(TranslationImageCopy image);
    void publish(QString text);
    void deliver(std::unique_ptr<QMimeData> mime, QString error = {});
    bool finish(ScreenshotActionResult result, std::unique_ptr<QMimeData> mime = {});
    [[nodiscard]] bool current() const;
    [[nodiscard]] bool detached() const {
        return destination == Destination::CaptureExport;
    }

    Session& session;
    const Publication publication;
    const Destination destination;
    Request request;
    Stage stage = Stage::Detached;
    QString invalidationError;
    CopyPrepared prepared;
    std::function<void(bool)> published;
    bool fullTextCopyMessageShown = false;
    QPointer<adqt::widgets::AdMessageHandle> backgroundMessage;
    ScreenshotExportJobHandle imageJob;
    ScreenshotClipboardCommitHandle commit;
};
