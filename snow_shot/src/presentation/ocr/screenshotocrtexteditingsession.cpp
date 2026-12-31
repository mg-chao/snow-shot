#include "snow_shot/presentation/screenshotocrtexteditingsession.h"

#include "screenshotocrtextprojection.h"

#include <algorithm>
#include <utility>
#include <QCryptographicHash>
#include <QScopedValueRollback>
#include <QTextCursor>

namespace {
struct TextDifference {
    qsizetype prefix;
    qsizetype removed;
    qsizetype inserted;
};
void normalizeParagraphSeparators(QString& text) {
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    text.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    text.replace(QLatin1Char('\n'), QChar::ParagraphSeparator);
}

TextDifference difference(const QString& before, const QString& after) {
    const auto size = std::min(before.size(), after.size());
    qsizetype prefix = 0;
    while (prefix < size && before.at(prefix) == after.at(prefix))
        ++prefix;
    if (prefix > 0 && prefix < size && before.at(prefix).isLowSurrogate())
        --prefix;
    qsizetype suffix = 0;
    while (suffix < size - prefix &&
           before.at(before.size() - suffix - 1) == after.at(after.size() - suffix - 1))
        ++suffix;
    if (suffix > 0 && suffix < before.size() && before.at(before.size() - suffix).isLowSurrogate())
        --suffix;
    return {prefix, before.size() - prefix - suffix, after.size() - prefix - suffix};
}
} // namespace

ScreenshotOcrTextEditingSession::ScreenshotOcrTextEditingSession(QString originalText,
                                                                 bool preserveSource)
    : m_source(std::make_shared<Source>(std::move(originalText), preserveSource)) {
    m_document.setUndoRedoEnabled(false);
    m_document.setPlainText(m_source->original);
    if (preserveSource) {
        m_preservedSource = m_source->original;
        updatePreservedSourceMapping(m_document.toRawText());
        m_sourceChangeConnection =
            QObject::connect(&m_document, &QTextDocument::contentsChange,
                             [this](int position, int removed, int added) {
                                 synchronizePreservedSource(position, removed, added);
                             });
    }
    m_baseline = m_draft = m_source->normalized;
    m_documentChangeConnection = QObject::connect(&m_document, &QTextDocument::contentsChanged,
                                                  [this]() { recordCurrentText(); });
}

ScreenshotOcrTextEditingSession::~ScreenshotOcrTextEditingSession() {
    // The document outlives the history members during teardown. Its callbacks must
    // stop before member destruction, while the editor's document tracking stays intact.
    QObject::disconnect(m_sourceChangeConnection);
    QObject::disconnect(m_documentChangeConnection);
}

const QString&
ScreenshotOcrTextEditingSession::originalText(snow_shot::OcrSourceCoordinates coordinates) const {
    return coordinates == snow_shot::OcrSourceCoordinates::Original ? m_source->original
                                                                    : m_source->normalized;
}

void ScreenshotOcrTextEditingSession::refreshOriginalText(const QString& text) {
    if (text == originalText())
        return;
    const bool unedited = !canUndo() && !canRedo() && m_draft == m_source->normalized;
    m_source = std::make_shared<Source>(text, m_source->preserveSource);
    if (unedited)
        establishHistory(originalText());
}

QString ScreenshotOcrTextEditingSession::text() const {
    return m_draft;
}

QByteArray ScreenshotOcrTextEditingSession::contentCheckpoint() const {
    if (m_contentCheckpoint.isEmpty())
        m_contentCheckpoint = QCryptographicHash::hash(text().toUtf8(), QCryptographicHash::Sha256);
    return m_contentCheckpoint;
}

QTextDocument* ScreenshotOcrTextEditingSession::document() {
    return &m_document;
}

bool ScreenshotOcrTextEditingSession::replaceText(const QString& text) {
    if (text == m_draft)
        return false;
    const auto draft = m_source->editorText(text);
    if (draft == m_draft)
        return false;
    appendHistory(draft, {});
    applyText(draft);
    return true;
}

bool ScreenshotOcrTextEditingSession::reset() {
    const auto original = m_source->normalized;
    if (m_baseline == original && m_draft == original) {
        m_transforms.reset();
        return false;
    }
    appendHistory(original, {});
    applyText(original);
    return true;
}

ScreenshotOcrTextEditingSession::Projection
ScreenshotOcrTextEditingSession::currentTransforms() const {
    if (m_transforms)
        return *m_transforms;
    Projection state;
    if (m_baseline == m_source->normalized)
        state.source = m_source;
    return state;
}

bool ScreenshotOcrTextEditingSession::setTransforms(const QString& formatting,
                                                    const QString& punctuation,
                                                    const QVector<ScreenshotOcrTextSlice>& layout) {
    auto state = currentTransforms();
    state.formatting = formatting == u"keep" || formatting == u"remove" || formatting == u"smart"
                           ? formatting
                           : QString{};
    state.punctuation = punctuation == u"half" || punctuation == u"full" ? punctuation : QString{};
    // Never replay source geometry over a manual edit or a replaced source.
    if (state.formatting == u"smart" && !canMapSource())
        return false;
    state.paragraphs = state.formatting == u"smart" ? layout : QVector<ScreenshotOcrTextSlice>{};
    return commitFormatting(std::move(state));
}

bool ScreenshotOcrTextEditingSession::setFormatting(const QString& value,
                                                    const QVector<ScreenshotOcrTextSlice>& layout) {
    return setTransforms(value, punctuation(), layout);
}

bool ScreenshotOcrTextEditingSession::setPunctuation(const QString& value) {
    auto state = currentTransforms();
    state.punctuation = value == u"half" || value == u"full" ? value : QString{};
    return commitFormatting(std::move(state));
}

bool ScreenshotOcrTextEditingSession::commitFormatting(Projection transforms) {
    const auto draft = transforms.render(m_baseline);
    auto state = std::make_shared<Projection>(std::move(transforms));
    if (draft == m_draft) {
        m_transforms = std::move(state);
        return false;
    }
    appendHistory(std::nullopt, std::move(state));
    applyText(draft);
    return true;
}

const QString& ScreenshotOcrTextEditingSession::formatting() const {
    static const QString empty;
    return m_transforms ? m_transforms->formatting : empty;
}

const QString& ScreenshotOcrTextEditingSession::punctuation() const {
    static const QString empty;
    return m_transforms ? m_transforms->punctuation : empty;
}

bool ScreenshotOcrTextEditingSession::canMapSource() const {
    return m_transforms ? m_transforms->source == m_source : m_baseline == m_source->normalized;
}

std::optional<ScreenshotOcrTextSelection> ScreenshotOcrTextEditingSession::mapSourceSelection(
    const ScreenshotOcrTextSelection& selection,
    snow_shot::OcrSourceCoordinates coordinates) const {
    if (selection.ranges.isEmpty())
        return selection;
    const auto& source = originalText(coordinates);
    if (!canMapSource() || !selection.validFor(source))
        return std::nullopt;
    if (!m_transforms && source.size() == m_baseline.size())
        return selection;
    return currentTransforms().mapSelection(m_baseline, selection, coordinates);
}

std::optional<ScreenshotOcrTextSelection>
ScreenshotOcrTextEditingSession::convertCase(snow_shot::OcrCaseConversion conversion,
                                             ScreenshotOcrTextSelection selection) {
    if (!selection.validFor(m_draft))
        return std::nullopt;
    const auto result =
        snow_shot::presentation::convertOcrTextCase(m_draft, conversion, selection.ranges);
    if (result.text == m_draft)
        return selection;
    for (auto& range : selection.ranges) {
        const auto start = result.expansions.mapPosition(range.start);
        range = {start, result.expansions.mapPosition(range.start + range.length) - start};
    }
    auto state = currentTransforms();
    const auto baseline = state.applyCase(m_baseline, m_draft, result);
    appendHistory(baseline, std::make_shared<Projection>(std::move(state)));
    const auto expectedRevision = m_revision + 1;
    applyText(result.text);
    // A synchronous observer may edit the document, even back to the same text.
    if (m_revision != expectedRevision)
        return std::nullopt;
    return selection;
}

void ScreenshotOcrTextEditingSession::establishBaseline(const QString& text) {
    m_source = std::make_shared<Source>(text, m_source->preserveSource);
    establishHistory(originalText());
}

void ScreenshotOcrTextEditingSession::establishHistory(const QString& text) {
    ++m_baselineRevision;
    m_transforms.reset();
    m_history.clear();
    m_historyIndex = 0;
    const bool alreadyDisplayed = m_streamedText && *m_streamedText == text;
    m_streamedText.reset();
    if (alreadyDisplayed) {
        m_baseline = m_draft;
        return;
    }
    m_baseline = text == originalText() ? m_source->normalized : m_source->editorText(text);
    applyText(m_baseline);
}

void ScreenshotOcrTextEditingSession::replaceTextWithoutHistory(const QString& text) {
    m_streamedText = text;
    const auto draft = m_source->editorText(text);
    if (draft != m_draft)
        ++m_revision;
    m_draft = draft;
    updateDocument(text);
}

void ScreenshotOcrTextEditingSession::appendStreamedText(const QString& text) {
    if (m_source->preserveSource || !m_streamedText || !text.startsWith(*m_streamedText)) {
        replaceTextWithoutHistory(text);
        return;
    }
    auto suffix = text.mid(m_streamedText->size());
    if (m_streamedText->endsWith(u'\r') && suffix.startsWith(u'\n'))
        suffix.remove(0, 1);
    m_streamedText = text;
    if (suffix.isEmpty())
        return;
    ++m_revision;
    m_draft += m_source->editorText(suffix);
    normalizeParagraphSeparators(suffix);
    m_contentCheckpoint.clear();
    QTextCursor cursor(&m_document);
    cursor.movePosition(QTextCursor::End);
    // Avoid reading the whole document for each streamed suffix. Our connection
    // runs first and consumes only this append, before observers can edit again.
    const QScopedValueRollback<bool> append(m_expectingStreamAppend, true);
    cursor.insertText(suffix);
}

void ScreenshotOcrTextEditingSession::recordCurrentText() {
    if (std::exchange(m_expectingStreamAppend, false))
        return;
    // Programmatic writes have already set m_draft. Compare each notification
    // independently so nested cursor edits are recorded as their own steps.
    if (m_source->preserveSource)
        synchronizePreservedSource();
    const QString current = m_source->preserveSource ? m_preservedSource : m_document.toPlainText();
    if (current == m_draft)
        return;
    m_streamedText.reset();
    m_contentCheckpoint.clear();
    ++m_revision;
    m_draft = current;
    appendHistory(current, {});
}

void ScreenshotOcrTextEditingSession::appendHistory(std::optional<QString> newBaseline,
                                                    TransformState transforms) {
    TextEdit edit{0, {}, {}, m_transforms, transforms};
    if (newBaseline) {
        const auto change = difference(m_baseline, *newBaseline);
        edit.position = change.prefix;
        edit.removed = m_baseline.mid(change.prefix, change.removed);
        edit.inserted = newBaseline->mid(change.prefix, change.inserted);
        ++m_baselineRevision;
        m_baseline = std::move(*newBaseline);
    }
    m_history.resize(m_historyIndex);
    m_history.push_back(std::move(edit));
    m_transforms = std::move(transforms);
    ++m_historyIndex;
}

void ScreenshotOcrTextEditingSession::applyText(const QString& text) {
    m_streamedText.reset();
    if (text == m_draft)
        return;
    ++m_revision;
    m_draft = text;
    updateDocument(text);
}

void ScreenshotOcrTextEditingSession::updateDocument(const QString& text) {
    m_contentCheckpoint.clear();
    // Qt normalizes line endings to one paragraph separator per document position.
    // Replace only the changed span so streamed appends retain existing layouts and cursors.
    QString normalized = text;
    normalizeParagraphSeparators(normalized);
    const auto change = difference(m_document.toRawText(), normalized);
    if (m_source->preserveSource) {
        // Publish the expected raw-to-source offsets before Qt emits signals.
        // A nested edit must see the new CRLF mapping and keep its own changes.
        m_preservedSource = text;
        updatePreservedSourceMapping(normalized);
    }
    if (change.removed || change.inserted) {
        QTextCursor cursor(&m_document);
        cursor.setPosition(static_cast<int>(change.prefix));
        cursor.setPosition(static_cast<int>(change.prefix + change.removed),
                           QTextCursor::KeepAnchor);
        cursor.insertText(normalized.mid(change.prefix, change.inserted));
    }
}

void ScreenshotOcrTextEditingSession::updatePreservedSourceMapping(const QString& rawText) {
    m_documentRawText = rawText;
    m_documentSourceOffsets.clear();
    m_documentSourceOffsets.reserve(m_documentRawText.size() + 1);
    m_documentSourceOffsets.push_back(0);
    for (qsizetype index = 0; index < m_preservedSource.size(); ++index) {
        // QTextDocument stores every paragraph as one U+2029, including a CRLF pair.
        if (m_preservedSource.at(index) == QLatin1Char('\r') &&
            index + 1 < m_preservedSource.size() &&
            m_preservedSource.at(index + 1) == QLatin1Char('\n')) {
            ++index;
        }
        m_documentSourceOffsets.push_back(index + 1);
    }
}

void ScreenshotOcrTextEditingSession::synchronizePreservedSource(int position, int charsRemoved,
                                                                 int charsAdded) {
    const QString current = m_document.toRawText();
    if (current == m_documentRawText)
        return;
    const qsizetype start = std::clamp<qsizetype>(position, 0, m_documentRawText.size());
    const qsizetype end = std::min(start + charsRemoved, m_documentRawText.size());
    const qsizetype sourceStart = m_documentSourceOffsets.at(start);
    const qsizetype sourceEnd = m_documentSourceOffsets.at(end);
    QString inserted = current.mid(start, charsAdded);
    inserted.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
    m_preservedSource.replace(sourceStart, sourceEnd - sourceStart, inserted);
    updatePreservedSourceMapping(current);
}

void ScreenshotOcrTextEditingSession::synchronizePreservedSource() {
    const QString current = m_document.toRawText();
    if (current == m_documentRawText)
        return;
    // A detached document may have no layout and emit only contentsChanged. Preserve
    // unchanged source spans using its raw text until the editor installs a layout.
    qsizetype prefix = 0;
    const qsizetype commonSize = std::min(current.size(), m_documentRawText.size());
    while (prefix < commonSize && current.at(prefix) == m_documentRawText.at(prefix))
        ++prefix;
    qsizetype suffix = 0;
    while (suffix < commonSize - prefix &&
           current.at(current.size() - suffix - 1) ==
               m_documentRawText.at(m_documentRawText.size() - suffix - 1)) {
        ++suffix;
    }
    synchronizePreservedSource(static_cast<int>(prefix),
                               static_cast<int>(m_documentRawText.size() - prefix - suffix),
                               static_cast<int>(current.size() - prefix - suffix));
}

void ScreenshotOcrTextEditingSession::renderHistory() {
    ++m_baselineRevision;
    const auto draft = m_transforms ? m_transforms->render(m_baseline) : m_baseline;
    applyText(draft);
}

void ScreenshotOcrTextEditingSession::undo() {
    if (!canUndo())
        return;
    const auto& edit = m_history.at(--m_historyIndex);
    m_transforms = edit.before;
    m_baseline.replace(edit.position, edit.inserted.size(), edit.removed);
    renderHistory();
}

void ScreenshotOcrTextEditingSession::redo() {
    if (!canRedo())
        return;
    const auto& edit = m_history.at(m_historyIndex++);
    m_transforms = edit.after;
    m_baseline.replace(edit.position, edit.removed.size(), edit.inserted);
    renderHistory();
}

bool ScreenshotOcrTextEditingSession::canUndo() const {
    return m_historyIndex > 0;
}

bool ScreenshotOcrTextEditingSession::canRedo() const {
    return m_historyIndex < m_history.size();
}
