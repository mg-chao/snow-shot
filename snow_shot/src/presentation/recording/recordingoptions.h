#pragma once

#include "snow_shot/presentation/recordinginputs.h"
#include "snow_shot/presentation/recordingkeyboardoptions.h"
#include "snow_shot/storage/settingsadapters.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QRect>

namespace snow_shot::presentation::recording {

inline QColor progressBarColorFromString(const QString& value) {
    const QString normalized = value.trimmed();
    return normalized.size() == 9 && normalized.startsWith(u'#')
               ? storage::colorFromRgbaString(normalized)
               : QColor(normalized);
}

inline QColor recordingColor(const QJsonObject& options, const char* key, const QColor& fallback) {
    const auto value = options.value(QLatin1String(key));
    return value.isString() ? QColor(value.toString()) : fallback;
}

inline RecordingKeyboardOptions recordingKeyboardOptions(const storage::RecordingSettings& settings,
                                                         const QJsonObject& options = {}) {
    return {
        .visible = options.value(QStringLiteral("show_keyboard")).toBool(settings.showKeyboard()),
        .size = options.value(QStringLiteral("keyboard_size")).toInt(settings.keyboardSize()),
        .backgroundColor =
            recordingColor(options, "keyboard_background", settings.keyboardBackgroundColor()),
        .foregroundColor =
            recordingColor(options, "keyboard_foreground", settings.keyboardForegroundColor()),
        .recordNumberKeys =
            options.value(QStringLiteral("record_number_keys")).toBool(settings.recordNumberKeys()),
        .recordLettersAndSymbols = options.value(QStringLiteral("record_letters_and_symbols"))
                                       .toBool(settings.recordLettersAndSymbols()),
        .recordControlKeys = options.value(QStringLiteral("record_control_keys"))
                                 .toBool(settings.recordControlKeys()),
        .preserveKeyboardShortcuts = options.value(QStringLiteral("preserve_keyboard_shortcuts"))
                                         .toBool(settings.preserveKeyboardShortcuts()),
        .mergeConsecutiveText = options.value(QStringLiteral("merge_consecutive_text"))
                                    .toBool(settings.mergeConsecutiveText()),
    };
}

// A resolved selection. Manual sessions use saved settings, while automation
// validates a private candidate before it takes ownership of the selection.
struct RecordingOptions {
    QString outputFormat;
    bool postProcessingEnabled;
    QString postProcessingEffect;
    bool microphoneEnabled;
    QString microphoneDeviceId;
    MicrophoneNoiseReduction microphoneNoiseReduction;
    bool systemAudioEnabled;
    int systemAudioGainDb;
    int microphoneGainDb;
    int startDelaySeconds;
    bool showCursor;
    bool followMouse;
    bool followMouseSmoothMovement;
    bool followMouseReduceJitter;
    bool followMouseOptimizeFullScreen;
    RecordingKeyboardOptions keyboard;
    bool webcamEnabled;
    int webcamSize;
    int webcamFrameRate;
    QPoint webcamOffset;
    QString webcamShape;
    int webcamOrientation;
    bool recordMouseClicks;
    bool recordMouseScrolling;
    bool mouseHighlightEnabled;
    int mouseTrailDurationMs;
    int progressBarSize;
    QColor progressBarColor;
    QColor mouseTrailColor;
    QColor mouseClickColor;
    QColor mouseHighlightColor;
    int mouseHighlightRadius;

    static RecordingOptions load(const QJsonObject& options = {}) {
        const storage::RecordingSettings settings;
        return {
            .outputFormat =
                options.value(QStringLiteral("format")).toString(settings.outputFormat()),
            .postProcessingEnabled = options.value(QStringLiteral("post_processing"))
                                         .toBool(settings.postProcessingEnabled()),
            .postProcessingEffect = options.value(QStringLiteral("post_processing_effect"))
                                        .toString(settings.postProcessingEffect()),
            .microphoneEnabled =
                options.value(QStringLiteral("microphone")).toBool(settings.microphoneEnabled()),
            .microphoneDeviceId = settings.microphoneDeviceId(),
            .microphoneNoiseReduction = parseMicrophoneNoiseReduction(
                options.value(QStringLiteral("microphone_noise_reduction"))
                    .toString(settings.microphoneNoiseReduction())),
            .systemAudioEnabled =
                options.value(QStringLiteral("system_audio")).toBool(settings.systemAudioEnabled()),
            .systemAudioGainDb = options.value(QStringLiteral("system_audio_gain_db"))
                                     .toInt(settings.systemAudioGainDb()),
            .microphoneGainDb = options.value(QStringLiteral("microphone_gain_db"))
                                    .toInt(settings.microphoneGainDb()),
            .startDelaySeconds = options.value(QStringLiteral("start_delay_seconds"))
                                     .toInt(settings.startDelaySeconds()),
            .showCursor =
                options.value(QStringLiteral("show_cursor")).toBool(settings.showCursor()),
            .followMouse =
                options.value(QStringLiteral("follow_mouse")).toBool(settings.followMouse()),
            .followMouseSmoothMovement = settings.followMouseSmoothMovement(),
            .followMouseReduceJitter = settings.followMouseReduceJitter(),
            .followMouseOptimizeFullScreen = settings.followMouseOptimizeFullScreen(),
            .keyboard = recordingKeyboardOptions(settings, options),
            .webcamEnabled =
                options.value(QStringLiteral("webcam")).toBool(settings.webcamEnabled()),
            .webcamSize = options.value(QStringLiteral("webcam_size")).toInt(settings.webcamSize()),
            .webcamFrameRate = options.value(QStringLiteral("webcam_frame_rate"))
                                   .toInt(settings.webcamFrameRate()),
            .webcamOffset = QPoint(settings.webcamOffsetLeft(), settings.webcamOffsetBottom()),
            .webcamShape =
                options.value(QStringLiteral("webcam_shape")).toString(settings.webcamShape()),
            .webcamOrientation = settings.webcamOrientation(),
            .recordMouseClicks = options.value(QStringLiteral("record_mouse_clicks"))
                                     .toBool(settings.recordMouseClicks()),
            .recordMouseScrolling = options.value(QStringLiteral("record_mouse_scrolling"))
                                        .toBool(settings.recordMouseScrolling()),
            .mouseHighlightEnabled = options.value(QStringLiteral("mouse_highlight"))
                                         .toBool(settings.mouseHighlightEnabled()),
            .mouseTrailDurationMs = options.value(QStringLiteral("mouse_trail_duration_ms"))
                                        .toInt(settings.mouseTrailDurationMs()),
            .progressBarSize = options.value(QStringLiteral("progress_bar_size"))
                                   .toInt(settings.progressBarSize()),
            .progressBarColor =
                options.contains(QStringLiteral("progress_bar_color"))
                    ? progressBarColorFromString(
                          options.value(QStringLiteral("progress_bar_color")).toString())
                    : settings.progressBarColor(),
            .mouseTrailColor = recordingColor(options, "mouse_trail", settings.mouseTrailColor()),
            .mouseClickColor = recordingColor(options, "mouse_click", settings.mouseClickColor()),
            .mouseHighlightColor =
                recordingColor(options, "mouse_highlight_color", settings.mouseHighlightColor()),
            .mouseHighlightRadius = options.value(QStringLiteral("mouse_highlight_radius"))
                                        .toInt(settings.mouseHighlightRadius()),
        };
    }

    bool operator==(const RecordingOptions&) const = default;

    [[nodiscard]] RecordingInputs inputs() const {
        return RecordingInputs::resolve(outputFormat, microphoneEnabled, systemAudioEnabled,
                                        microphoneDeviceId, microphoneNoiseReduction);
    }

    [[nodiscard]] bool needsInputMonitoringPermission() const {
        return inputs().capturesScreen() &&
               (keyboard.visible || recordMouseClicks || recordMouseScrolling ||
                mouseTrailColor.alpha() != 0 || mouseClickColor.alpha() != 0);
    }

    [[nodiscard]] QJsonObject toJson(const QRect& recordingRegion,
                                     MicrophoneNoiseReduction effectiveReduction) const {
        return {
            {QStringLiteral("region"),
             QJsonArray{recordingRegion.x(), recordingRegion.y(), recordingRegion.width(),
                        recordingRegion.height()}},
            {QStringLiteral("format"), outputFormat},
            {QStringLiteral("post_processing"), postProcessingEnabled},
            {QStringLiteral("post_processing_effect"), postProcessingEffect},
            {QStringLiteral("progress_bar_size"), progressBarSize},
            {QStringLiteral("progress_bar_color"), storage::colorToRgbaString(progressBarColor)},
            {QStringLiteral("microphone"), microphoneEnabled},
            {QStringLiteral("microphone_noise_reduction"),
             microphoneNoiseReductionId(effectiveReduction).toString()},
            {QStringLiteral("system_audio"), systemAudioEnabled},
            {QStringLiteral("system_audio_gain_db"), systemAudioGainDb},
            {QStringLiteral("microphone_gain_db"), microphoneGainDb},
            {QStringLiteral("show_cursor"), showCursor},
            {QStringLiteral("follow_mouse"), followMouse},
            {QStringLiteral("show_keyboard"), keyboard.visible},
            {QStringLiteral("record_number_keys"), keyboard.recordNumberKeys},
            {QStringLiteral("record_letters_and_symbols"), keyboard.recordLettersAndSymbols},
            {QStringLiteral("record_control_keys"), keyboard.recordControlKeys},
            {QStringLiteral("preserve_keyboard_shortcuts"), keyboard.preserveKeyboardShortcuts},
            {QStringLiteral("merge_consecutive_text"), keyboard.mergeConsecutiveText},
            {QStringLiteral("webcam"), webcamEnabled},
            {QStringLiteral("webcam_size"), webcamSize},
            {QStringLiteral("webcam_frame_rate"), webcamFrameRate},
            {QStringLiteral("webcam_offset_left"), webcamOffset.x()},
            {QStringLiteral("webcam_offset_bottom"), webcamOffset.y()},
            {QStringLiteral("webcam_shape"), webcamShape},
            {QStringLiteral("webcam_orientation"), webcamOrientation},
            {QStringLiteral("record_mouse_clicks"), recordMouseClicks},
            {QStringLiteral("record_mouse_scrolling"), recordMouseScrolling},
            {QStringLiteral("mouse_highlight"), mouseHighlightEnabled},
            {QStringLiteral("start_delay_seconds"), startDelaySeconds},
            {QStringLiteral("keyboard_size"), keyboard.size},
            {QStringLiteral("mouse_trail_duration_ms"), mouseTrailDurationMs},
            {QStringLiteral("mouse_trail"), mouseTrailColor.name(QColor::HexArgb)},
            {QStringLiteral("mouse_click"), mouseClickColor.name(QColor::HexArgb)},
            {QStringLiteral("mouse_highlight_color"), mouseHighlightColor.name(QColor::HexArgb)},
            {QStringLiteral("mouse_highlight_radius"), mouseHighlightRadius},
            {QStringLiteral("keyboard_background"), keyboard.backgroundColor.name(QColor::HexArgb)},
            {QStringLiteral("keyboard_foreground"),
             keyboard.foregroundColor.name(QColor::HexArgb)}};
    }
};

} // namespace snow_shot::presentation::recording
