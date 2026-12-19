#pragma once

#include "snow_shot/shortcuts/shortcutdisplayservice.h"
#include "snow_shot/shortcuts/shortcutresolver.h"

#include <QScopedValueRollback>

namespace snow_shot::shortcuts {

inline ShortcutBinding unavailableForeignShortcut() {
    ShortcutBinding binding{QStringLiteral("W")};
#ifdef Q_OS_WIN
    binding.physicalKeys.insert(ShortcutPlatform::MacOS, 127);
#else
    binding.physicalKeys.insert(ShortcutPlatform::Windows, 0x76);
#endif
    return binding;
}

class ShortcutDisplayServiceTestAccess {
  public:
    // Change a physical letter's legend without installing layouts on the test host.
    static void switchLayouts(Qt::Key letter, const QString& alternate, auto verify) {
        const QKeyCombination key(letter);
        const auto position = static_cast<quint32>(resolveShortcut(key).key);
        const auto original = QKeySequence(key).toString(QKeySequence::PortableText);
        auto& service = ShortcutDisplayService::instance();
        const auto native = service.m_keyLegend;
        for (const auto& legend : {original, alternate, original}) {
            const QScopedValueRollback restore(service.m_keyLegend);
            service.m_keyLegend = [native, position, legend](quint32 code) {
                return code == position ? legend : native(code);
            };
            service.refresh();
            verify(legend);
        }
        service.refresh();
    }
};

} // namespace snow_shot::shortcuts
