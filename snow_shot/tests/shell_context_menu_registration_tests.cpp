#include "shell_context_menu_test_registry.h"
#include "snow_shot/app/supportedpinfiles.h"

#include <QCoreApplication>
#include <QDir>
#include <QSettings>
#include <QUuid>

#include <cstdlib>
#include <iostream>

namespace {
using namespace shell_context_menu_tests;

QString fileVerb(const QString& extension, const QString& action) {
    return Registry::path(extension, snow_shot::app::edition::registryName() +
                                         QStringLiteral(".File.") + action);
}

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

void actionsAndRollback() {
    Registry registry;
    auto options = registry.options();
    const auto executable = QDir::toNativeSeparators(options.executablePath);
    options.fileExtensions.append(QStringLiteral("md"));
    windows::ShellContextMenuRegistration registration(options);
    windows::ShellMenuPreferences prefs;
    windows::ShellContextMenuRegistryKey legacy;
    legacy.exists = true;
    legacy.values.insert(QStringLiteral("ProductId"),
                         stringValue(snow_shot::app::edition::productId()));
    registry.keys.insert(Registry::path(QStringLiteral("obsolete")), legacy);
    registry.keys.insert(fileVerb(QStringLiteral("obsolete"), QStringLiteral("pin_to_screen")),
                         legacy);
    const auto oldWildcard = QStringLiteral("software\\snowshottests\\*\\shell\\") +
                             snow_shot::app::edition::registryName().toLower() +
                             QStringLiteral(".pin_to_screen");
    registry.keys.insert(oldWildcard, legacy);
    prefs.actions = {'P', 'A', '.', '-', 'E', '-'};
    require(registration.change(prefs).success && registry.keys.size() == 12 &&
                !registry.keys.contains(oldWildcard),
            "four actions register on images and documents, and stale wildcard verbs are "
            "removed");
    const auto broad = registry.keys;
    const auto writes = registry.writes;
    require(registration.change(prefs).success && registry.writes == writes,
            "startup reconciliation is idempotent");
    const auto pngPin = fileVerb(QStringLiteral("png"), QStringLiteral("pin_to_screen"));
    const auto mdPin = fileVerb(QStringLiteral("md"), QStringLiteral("pin_to_screen"));
    const auto verb = registry.keys.value(pngPin);
    require(stringText(verb.values.value({})) == QStringLiteral("Pin to screen (&P)") &&
                stringText(verb.values.value(QStringLiteral("MultiSelectModel"))) ==
                    QStringLiteral("Player"),
            "pin uses the assigned menu key and is offered for multi-selection");
    require(
        registry.keys.value(mdPin) == verb &&
            registry.keys.contains(fileVerb(QStringLiteral("md"), QStringLiteral("edit_images"))) &&
            !registry.keys.contains(
                fileVerb(QStringLiteral("obsolete"), QStringLiteral("pin_to_screen"))),
        "per-extension verbs use the same command and title, for all checked actions on "
        "documents");
    prefs.actions = {'P', 'A', '.', '.', 'E', '.'};
    require(registration.change(prefs).success && registry.keys.size() == 18,
            "all six actions register for images");
    for (const auto* id : windows::shellActionIds) {
        const auto action = QString::fromLatin1(id);
        const auto key = registry.keys.value(fileVerb(QStringLiteral("png"), action));
        const auto command = key.children.value(QStringLiteral("command"));
        require(command.exists && stringText(command.values.value({})) ==
                                      QStringLiteral("\"%1\" --explorer-file=%2 \"%3\"")
                                          .arg(executable, action, QStringLiteral("%1")),
                "each classic action passes one quoted path to the edition executable");
    }
    prefs.actions = {'P', 'A', '.', '-', 'E', '-'};
    require(registration.change(prefs).success && registry.keys == broad,
            "unchecked actions remove their classic commands");
    prefs.merge = true;
    require(!registration.change(prefs, [] { return false; }).success && registry.keys == broad,
            "switching layouts rolls back every direct verb on failure");
    require(registration.change(prefs).success && registry.keys.size() == 4,
            "the three extensions share a single set of subcommands");
    const auto menu = snow_shot::app::edition::registryName() + QStringLiteral(".MenuActions");
    const auto definitions = (options.classesRoot + u'\\' + menu).toLower();
    const auto parent = registry.keys.value(Registry::path(QStringLiteral("md"), menu));
    require(stringText(parent.values.value(QStringLiteral("MUIVerb"))) ==
                    snow_shot::app::edition::productName() &&
                stringText(parent.values.value(QStringLiteral("ExtendedSubCommandsKey"))) == menu &&
                parent == registry.keys.value(Registry::path(QStringLiteral("png"), menu)),
            "images and documents show the same edition-labeled cascade");
    auto children = [&] {
        return registry.keys.value(definitions).children.value(QStringLiteral("shell")).children;
    };
    require(
        children().size() == 4 && children().first() == verb &&
            children().last() ==
                broad.value(fileVerb(QStringLiteral("png"), QStringLiteral("edit_images"))),
        "subcommands retain the checked actions, ordered labels, shortcuts and quoted commands");
    const auto saved = registry.keys;
    auto& foreignChild =
        registry.keys[definitions].children[QStringLiteral("shell")].children.first();
    foreignChild.values[QStringLiteral("ProductId")] = stringValue(QStringLiteral("foreign"));
    const auto withForeignChild = registry.keys;
    require(!registration.change(prefs).success && registry.keys == withForeignChild,
            "another application's subcommand cannot be overwritten");
    registry.keys = saved;
    prefs.actions[0] = 'K';
    require(registration.refreshLabels(prefs).success &&
                stringText(children().first().values.value({})) ==
                    QStringLiteral("Pin to screen (&K)"),
            "label refresh reaches shared subcommands");
    prefs.mode = windows::ShellContextMenuMode::ImageFiles;
    require(registration.change(prefs).success && registry.keys.size() == 3 &&
                !registry.keys.contains(Registry::path(QStringLiteral("md"), menu)),
            "image-only cascade excludes documents");
    prefs.mode = windows::ShellContextMenuMode::Disabled;
    require(registration.change(prefs).success && registry.keys.isEmpty(),
            "disabled removes cascades and children");
    prefs.mode = windows::ShellContextMenuMode::ImageAndDocumentFiles;
    prefs.actions.fill('-');
    require(registration.change(prefs).success && registry.keys.isEmpty(),
            "no checked actions hides the menu");
    prefs.actions[5] = '.';
    require(registration.change(prefs).success && registry.keys.size() == 3 &&
                registry.keys.contains(
                    fileVerb(QStringLiteral("md"), QStringLiteral("compress_images"))) &&
                !registry.keys.contains(definitions),
            "one checked action appears directly on documents");
    prefs.actions = {'P', 'A', '.', '-', 'E', '-'};
    prefs.merge = false;
    require(registration.change(prefs).success && registry.keys == broad,
            "turning merging off restores direct actions");
    prefs.mode = windows::ShellContextMenuMode::ImageFiles;
    registry.writesBeforeFailure = 1;
    require(!registration.change(prefs).success && registry.keys == broad,
            "partial native writes roll back");
    require(!registration.change(prefs, [] { return false; }).success && registry.keys == broad,
            "a failed preference commit restores every verb");
    require(registration.change(prefs).success && registry.keys.size() == 8 &&
                !registry.keys.contains(mdPin) && registry.keys.contains(pngPin),
            "scope updates reach Explorer");
    prefs.actions[0] = 'Q';
    require(registration.refreshLabels(prefs).success &&
                stringText(registry.keys.value(pngPin).values.value({})) ==
                    QStringLiteral("Pin to screen (&Q)") &&
                registry.keys.value(pngPin).children == verb.children,
            "label refresh updates the extension verb and preserves its command");
    auto foreign = verb;
    foreign.values.insert(QStringLiteral("ProductId"), stringValue(QStringLiteral("foreign")));
    registry.keys.insert(pngPin, foreign);
    require(!registration.change(prefs).success && registry.keys.value(pngPin) == foreign,
            "foreign ownership prevents overwriting");
    prefs.mode = windows::ShellContextMenuMode::Disabled;
    require(registration.change(prefs).success && registry.keys.size() == 1 &&
                registry.keys.value(pngPin) == foreign,
            "disable removes only owned registrations");
}

void migratesOwnedComVerbs() {
    Registry registry;
    auto options = registry.options();
    windows::ShellContextMenuRegistration registration(options);
    const windows::ShellMenuPreferences prefs;
    const auto pin = QStringLiteral("pin_to_screen");
    const auto jpeg = fileVerb(QStringLiteral("jpg"), pin);
    const auto png = fileVerb(QStringLiteral("png"), pin);
    const QChar edition(snow_shot::app::edition::isMini ? u'C' : u'B');
    const auto clsid =
        QStringLiteral("{3F1E90A2-7D4B-4F21-9D8A-6B0C5E2F70%1%2}").arg(edition).arg(0);
    const auto classPath =
        options.classesRoot.toLower() + QStringLiteral("\\clsid\\") + clsid.toLower();
    const auto foreignClass =
        (options.classesRoot +
         QStringLiteral("\\clsid\\{3F1E90A2-7D4B-4F21-9D8A-6B0C5E2F70%1%2}").arg(edition).arg(1))
            .toLower();
    windows::ShellContextMenuRegistryKey owned;
    owned.exists = true;
    owned.values.insert(QStringLiteral("ProductId"),
                        stringValue(snow_shot::app::edition::productId()));
    auto inprocVerb = owned;
    inprocVerb.values.insert(QStringLiteral("ExplorerCommandHandler"), stringValue(clsid));
    inprocVerb.values.insert(QStringLiteral("Extended"), stringValue({}));
    auto& custom = inprocVerb.children[QStringLiteral("custom")];
    custom.exists = true;
    custom.values.insert(QStringLiteral("Opaque"), {3, QByteArray("\0\1\2", 3)});
    auto delegateVerb = owned;
    auto& previousCommand = delegateVerb.children[QStringLiteral("command")];
    previousCommand.exists = true;
    previousCommand.values.insert(QStringLiteral("DelegateExecute"), stringValue(clsid));
    previousCommand.values.insert(QStringLiteral("OtherValue"),
                                  stringValue(QStringLiteral("keep")));
    auto shellClass = owned;
    shellClass.children[QStringLiteral("InprocServer32")].exists = true;
    shellClass.children[QStringLiteral("LocalServer32")].exists = true;
    registry.keys.insert(png, inprocVerb);
    registry.keys.insert(jpeg, delegateVerb);
    registry.keys.insert(classPath, shellClass);
    auto& foreign = registry.keys[foreignClass];
    foreign.exists = true;
    foreign.values.insert(QStringLiteral("ProductId"), stringValue(QStringLiteral("foreign")));
    const auto before = registry.keys;
    require(!registration.change(prefs, [] { return false; }).success && registry.keys == before,
            "a failed migration restores both legacy activation paths");
    require(registration.change(prefs).success && !registry.keys.contains(classPath) &&
                registry.keys.value(foreignClass) == before.value(foreignClass),
            "migration removes only the owned legacy class");
    const auto migratedPng = registry.keys.value(png);
    const auto pngCommand = migratedPng.children.value(QStringLiteral("command"));
    const auto jpegCommand = registry.keys.value(jpeg).children.value(QStringLiteral("command"));
    require(
        !migratedPng.values.contains(QStringLiteral("ExplorerCommandHandler")) &&
            migratedPng.values.contains(QStringLiteral("Extended")) &&
            migratedPng.children.value(QStringLiteral("custom")) ==
                before.value(png).children.value(QStringLiteral("custom")) &&
            !jpegCommand.values.contains(QStringLiteral("DelegateExecute")) &&
            jpegCommand.values.value({}) == pngCommand.values.value({}) &&
            stringText(jpegCommand.values.value(QStringLiteral("OtherValue"))) ==
                QStringLiteral("keep"),
        "migration replaces both COM handlers with the classic command and preserves custom data");
}

#ifdef Q_OS_WIN
void isolatedNativeRegistry() {
    const QString root = QStringLiteral("Software\\SnowShotTests\\") +
                         QUuid::createUuid().toString(QUuid::WithoutBraces);
    QSettings neighbors(QStringLiteral("HKEY_CURRENT_USER\\") + root, QSettings::NativeFormat);
    neighbors.setValue(QStringLiteral("SystemFileAssociations/.PNG/shell/ParentValue"), 123);
    neighbors.setValue(QStringLiteral("SystemFileAssociations/.png/shell/Other.Edit/Custom"),
                       QStringLiteral("keep neighbor"));
    neighbors.sync();
    require(neighbors.status() == QSettings::NoError, "create isolated native registry fixture");
    windows::ShellContextMenuRegistration::Options options;
    options.classesRoot = root;
    options.executablePath =
        QStringLiteral("C:/Native Snow Shot/雪/") + snow_shot::app::edition::executableName();
    options.fileExtensions = {QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("bmp")};
    windows::ShellContextMenuRegistration registration(std::move(options));
    windows::ShellMenuPreferences prefs;
    prefs.actions[0] = 'E';
    require(registration.change(prefs).success, "enable an isolated native verb");
    const auto before = registration.snapshot();
    require(before.valid && std::count_if(before.keys.cbegin(), before.keys.cend(),
                                          [](const auto& key) { return key.exists; }) == 3,
            "only the three classic extension verbs are registered");
    prefs.mode = windows::ShellContextMenuMode::Disabled;
    require(!registration.change(prefs, [] { return false; }).success &&
                registration.snapshot().keys == before.keys,
            "a failed commit restores native keys");
    prefs.mode = windows::ShellContextMenuMode::ImageFiles;
    prefs.merge = true;
    prefs.actions[5] = '.';
    require(registration.change(prefs).success, "enable the isolated native cascade");
    neighbors.sync();
    const auto cascade = QStringLiteral("SystemFileAssociations/.PNG/shell/") +
                         snow_shot::app::edition::registryName() +
                         QStringLiteral(".MenuActions/MUIVerb");
    require(neighbors.value(cascade).toString() == snow_shot::app::edition::productName(),
            "a pre-existing uppercase extension key receives the cascade");
    prefs.mode = windows::ShellContextMenuMode::Disabled;
    require(registration.change(prefs).success, "disable the isolated native cascade");
    const auto disabled = registration.snapshot();
    require(disabled.valid && std::all_of(disabled.keys.cbegin(), disabled.keys.cend(),
                                          [](const auto& key) { return !key.exists; }),
            "native removal deletes BMP with the other owned image verbs");
    neighbors.sync();
    require(neighbors.value(QStringLiteral("SystemFileAssociations/.png/shell/ParentValue")) ==
                    123 &&
                neighbors.value(
                    QStringLiteral("SystemFileAssociations/.png/shell/Other.Edit/Custom")) ==
                    QStringLiteral("keep neighbor"),
            "native removal preserves adjacent registry values and unrelated verbs");
    neighbors.remove(QString());
    neighbors.sync();
    require(neighbors.status() == QSettings::NoError,
            "remove only the isolated test registry root");
}
#endif
} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    actionsAndRollback();
    migratesOwnedComVerbs();
#ifdef Q_OS_WIN
    isolatedNativeRegistry();
#endif
    std::cout << "Shell context menu registration tests passed\n";
    return 0;
}
