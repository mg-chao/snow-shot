#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTOCRTEXTEDITINGSESSION_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTOCRTEXTEDITINGSESSION_H

#include "snow_shot/presentation/screenshotocrtextedit.h"

#include <QString>
#include <QTextDocument>
#include <QVector>

#include <memory>
#include <optional>

namespace snow_shot::presentation {
class OcrTextSource;
class OcrTextProjection;
} // namespace snow_shot::presentation

class ScreenshotOcrTextEditingSession final {
  public:
    explicit ScreenshotOcrTextEditingSession(QString originalText, bool preserveSource = false);
    ~ScreenshotOcrTextEditingSession();

    [[nodiscard]] const QString& originalText(snow_shot::OcrSourceCoordinates coordinates =
                                                  snow_shot::OcrSourceCoordinates::Original) const;
    // Refreshes the source while retaining an edited draft and its undo history.
    void refreshOriginalText(const QString& text);
    [[nodiscard]] QString text() const;
    [[nodiscard]] QByteArray contentCheckpoint() const;
    [[nodiscard]] QTextDocument* document();
    // Counts text changes only. Attaching a view can change QTextDocument's layout revision.
    [[nodiscard]] quint64 revision() const {
        return m_revision;
    }
    // Paragraph grouping depends on the unformatted text. Changing punctuation
    // can change the visible revision without invalidating that text.
    [[nodiscard]] quint64 baselineRevision() const {
        return m_baselineRevision;
    }

    // Replaces the complete draft as one text-history step.
    bool replaceText(const QString& text);
    bool reset();
    bool setTransforms(const QString& formatting, const QString& punctuation,
                       const QVector<ScreenshotOcrTextSlice>& layout = {});
    bool setFormatting(const QString& value, const QVector<ScreenshotOcrTextSlice>& layout = {});
    bool setPunctuation(const QString& value);
    [[nodiscard]] bool canMapSource() const;
    [[nodiscard]] std::optional<ScreenshotOcrTextSelection>
    mapSourceSelection(const ScreenshotOcrTextSelection& selection,
                       snow_shot::OcrSourceCoordinates coordinates =
                           snow_shot::OcrSourceCoordinates::Original) const;
    [[nodiscard]] std::optional<ScreenshotOcrTextSelection>
    convertCase(snow_shot::OcrCaseConversion conversion, ScreenshotOcrTextSelection selection);
    [[nodiscard]] const QString& formatting() const;
    [[nodiscard]] const QString& punctuation() const;
    void establishBaseline(const QString& text);
    void establishHistory(const QString& text);
    void replaceTextWithoutHistory(const QString& text);
    void appendStreamedText(const QString& text);
    void undo();
    void redo();
    [[nodiscard]] bool canUndo() const;
    [[nodiscard]] bool canRedo() const;

  private:
    void recordCurrentText();
    void applyText(const QString& text);
    void updateDocument(const QString& text);
    using Source = snow_shot::presentation::OcrTextSource;
    using Projection = snow_shot::presentation::OcrTextProjection;
    using TransformState = std::shared_ptr<const Projection>;
    [[nodiscard]] Projection currentTransforms() const;
    void appendHistory(std::optional<QString> newBaseline, TransformState transforms);
    bool commitFormatting(Projection transforms);
    void renderHistory();
    void updatePreservedSourceMapping(const QString& rawText);
    void synchronizePreservedSource();
    void synchronizePreservedSource(int position, int charsRemoved, int charsAdded);
    std::shared_ptr<const Source> m_source;
    // History stores differences in unformatted text. Layout and punctuation
    // remain independently reversible even after a selection changes length.
    QString m_baseline;
    QString m_draft;
    TransformState m_transforms;
    QString m_preservedSource;
    QString m_documentRawText;
    std::optional<QString> m_streamedText;
    QVector<qsizetype> m_documentSourceOffsets;
    QTextDocument m_document;
    QMetaObject::Connection m_sourceChangeConnection;
    QMetaObject::Connection m_documentChangeConnection;
    struct TextEdit {
        qsizetype position;
        QString removed;
        QString inserted;
        TransformState before;
        TransformState after;
    };
    QVector<TextEdit> m_history;
    mutable QByteArray m_contentCheckpoint;
    quint64 m_revision = 0;
    quint64 m_baselineRevision = 0;
    int m_historyIndex = 0;
    bool m_expectingStreamAppend = false;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTOCRTEXTEDITINGSESSION_H
