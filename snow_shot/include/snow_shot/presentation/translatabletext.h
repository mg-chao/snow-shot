#ifndef SNOW_SHOT_PRESENTATION_TRANSLATABLETEXT_H
#define SNOW_SHOT_PRESENTATION_TRANSLATABLETEXT_H

#include <QCoreApplication>
#include <QString>

namespace snow_shot::presentation::settings {

struct TranslatableText {
    const char* context = nullptr;
    const char* source = nullptr;

    [[nodiscard]] bool isValid() const {
        return context != nullptr && source != nullptr && *context != '\0' && *source != '\0';
    }
    [[nodiscard]] QString translated() const {
        return isValid() ? QCoreApplication::translate(context, source) : QString();
    }
};

} // namespace snow_shot::presentation::settings

#endif // SNOW_SHOT_PRESENTATION_TRANSLATABLETEXT_H
