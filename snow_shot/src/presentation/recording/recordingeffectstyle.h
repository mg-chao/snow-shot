#ifndef SNOW_SHOT_RECORDINGEFFECTSTYLE_H
#define SNOW_SHOT_RECORDINGEFFECTSTYLE_H
#include "snow_shot/presentation/recordingkeyboardoptions.h"
#include "snow_capture.h"
#include "snow_recording.h"
#include "snow_recording_effects.h"
#include <QString>
#include <QCoreApplication>
#include <QVector>
#include <QByteArray>
#include <QColor>
#include <QGuiApplication>
#include <QFontInfo>
#include <QTextLayout>
#include <utility>

// Resolve on the GUI thread, then carry owned strings to native recording workers.
struct RecordingKeyboardFont {
    QByteArray family;
    QByteArray cjkFamily;
    uint32_t weight;

    RecordingKeyboardFont() {
        const QFont font = QGuiApplication::font();
        family = QFontInfo(font).family().toUtf8();
        weight = static_cast<uint32_t>(font.weight());
        // Ask Qt which font it uses for Han glyphs instead of maintaining an
        // overlay-specific list. This is a font coverage probe, not visible text.
        QTextLayout layout(QString(QChar(0x6C49)), font);
        layout.beginLayout();
        layout.createLine();
        layout.endLayout();
        const auto runs = layout.glyphRuns();
        cjkFamily = runs.isEmpty() ? family : runs.front().rawFont().familyName().toUtf8();
    }

    template <typename Config> void applyTo(Config& config) const {
        config.keyboard_font_family_utf8 = family.constData();
        config.keyboard_cjk_font_family_utf8 = cjkFamily.constData();
        config.keyboard_font_weight = weight;
    }
};

struct RecordingKeyboardLabels {
    QVector<QByteArray> text;
    QVector<SnowCaptureKeyboardLabel> entries;
    QVector<SnowRecordingEffectsKeyLabel> previewEntries;

    explicit RecordingKeyboardLabels(bool enabled) {
        if (!enabled) {
            return;
        }
        const auto add = [this](uint32_t key, const QString& label) {
            text.push_back(label.toUtf8());
            entries.push_back({key, reinterpret_cast<const uint8_t*>(text.back().constData()),
                               static_cast<uint32_t>(text.back().size())});
        };
        // Recording key legends are intentionally independent of the application language.
        // Native effects resolve physical modifier sides and AltGr from the input snapshot.
        const std::pair<uint32_t, const char*> names[] = {
            {0x08, "Backspace"},   {0x09, "Tab"},
            {0x0C, "Clear"},       {0x0D, "Enter"},
            {0x10, "Shift"},       {0x11, "Ctrl"},
            {0x12, "Alt"},         {0x13, "Pause"},
            {0x14, "Caps Lock"},   {0x1B, "Esc"},
            {0x20, "Space"},       {0x21, "Page Up"},
            {0x22, "Page Down"},   {0x23, "End"},
            {0x24, "Home"},        {0x25, "Left"},
            {0x26, "Up"},          {0x27, "Right"},
            {0x28, "Down"},        {0x2C, "Print Screen"},
            {0x2D, "Insert"},      {0x2E, "Delete"},
            {0x5D, "Menu"},        {0x6A, "Num *"},
            {0x6B, "Num +"},       {0x6C, "Num Separator"},
            {0x6D, "Num -"},       {0x6E, "Num ."},
            {0x6F, "Num /"},       {0x90, "Num Lock"},
            {0x91, "Scroll Lock"}, {0xAD, "Mute"},
            {0xAE, "Volume Down"}, {0xAF, "Volume Up"},
            {0xB0, "Next Track"},  {0xB1, "Previous Track"},
            {0xB2, "Stop"},        {0xB3, "Play/Pause"},
        };
        text.reserve(64);
        entries.reserve(64);
        for (const auto& [key, label] : names) {
#ifdef Q_OS_MACOS
            const char* legend = key == 0x12 ? "Option" : label;
            add(key, QString::fromLatin1(legend));
#else
            add(key, QString::fromLatin1(label));
#endif
        }
        for (uint32_t key = 0x60; key <= 0x69; ++key) {
            add(key, QStringLiteral("Num %1").arg(key - 0x60));
        }
        add(0x200, QCoreApplication::translate("RecordingKeyboardLabels", "Left"));
        add(0x201, QCoreApplication::translate("RecordingKeyboardLabels", "Right"));
        add(0x202, QCoreApplication::translate("RecordingKeyboardLabels", "Middle"));
        add(0x203, QCoreApplication::translate("RecordingKeyboardLabels", "Button 4"));
        add(0x204, QCoreApplication::translate("RecordingKeyboardLabels", "Button 5"));
        add(0x205, QCoreApplication::translate("RecordingKeyboardLabels", "Scroll up"));
        add(0x206, QCoreApplication::translate("RecordingKeyboardLabels", "Scroll down"));
        for (const auto& entry : entries) {
            previewEntries.push_back({entry.key_code, reinterpret_cast<const char*>(entry.utf8)});
        }
    }
};

struct RecordingKeyboardTheme {
    QColor background;
    QColor text;
    QColor border;
    RecordingKeyboardTheme(const QColor& backgroundColor = QColor(0, 0, 0, 204),
                           const QColor& foregroundColor = QColor(Qt::white))
        : background(backgroundColor), text(foregroundColor) {
        const int target = qGray(background.rgb()) < 128 ? 255 : 0;
        const auto blend = [target](int channel) { return qRound(channel * 0.75 + target * 0.25); };
        border = QColor(blend(background.red()), blend(background.green()),
                        blend(background.blue()), background.alpha());
    }
};

inline uint32_t recordingRgba(const QColor& color) {
    return (static_cast<uint32_t>(color.red()) << 24U) |
           (static_cast<uint32_t>(color.green()) << 16U) |
           (static_cast<uint32_t>(color.blue()) << 8U) | static_cast<uint32_t>(color.alpha());
}

template <typename Config>
void applyKeyboardOptions(Config& config,
                          const snow_shot::presentation::RecordingKeyboardOptions& options) {
    const RecordingKeyboardTheme theme(options.backgroundColor, options.foregroundColor);
    config.show_keyboard = options.visible;
    config.keyboard_size = static_cast<uint32_t>(options.size);
    config.keyboard_background_rgba = recordingRgba(theme.background);
    config.keyboard_text_rgba = recordingRgba(theme.text);
    config.keyboard_border_rgba = recordingRgba(theme.border);
    config.record_number_keys = options.recordNumberKeys;
    config.record_letters_and_symbols = options.recordLettersAndSymbols;
    config.record_control_keys = options.recordControlKeys;
    config.preserve_keyboard_shortcuts = options.preserveKeyboardShortcuts;
    config.merge_consecutive_text = options.mergeConsecutiveText;
}
#endif
