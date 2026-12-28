// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QString>
#include <utility>
#include <variant>

namespace snow_shot::presentation {

// Keep editor failures independent of the active language. Services may also return
// diagnostic text that must be displayed verbatim, even if it matches an editor label.
class ImageEditingError final {
  public:
    enum class Code {
        LoadFailed,
        ImageTooLarge,
        FinderAccessDenied,
        FileManagerTimeout,
        FileManagerUnavailable,
        FileSelectionFailed,
        StripIntersectsFilter,
        EditFailed,
        ExportPreparationFailed,
        ExportStartFailed,
        PrintingUnavailable,
        OpenWithLaunchFailed,
        AirDropPreparationFailed,
        UploadNotConfigured,
        NoRecognitionResult,
    };
    using enum Code;

    ImageEditingError() = default;
    ImageEditingError(Code code) : m_value(code) {}
    explicit ImageEditingError(QString detail) : m_value(std::move(detail)) {}

    [[nodiscard]] bool isEmpty() const {
        const auto* detail = std::get_if<QString>(&m_value);
        return detail && detail->isEmpty();
    }
    [[nodiscard]] QString text() const;
    bool operator==(const ImageEditingError&) const = default;

  private:
    std::variant<QString, Code> m_value;
};

} // namespace snow_shot::presentation
