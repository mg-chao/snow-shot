#include "theme/theme_manager.h"
#include "theme/theme_types.h"
#include "widgets/checkbox.h"

#include <QApplication>
#include <QFont>
#include <QLabel>
#include <QMenu>
#include <QWidget>

#include <cstdlib>
#include <iostream>

namespace {

void require(bool condition, const char* message) {
  if (!condition) {
    std::cerr << message << '\n';
    std::exit(1);
  }
}

void requireSmoothOutlines(const QFont& font, const char* message) {
  require(font.hintingPreference() == QFont::PreferNoHinting, message);
}

}  // namespace

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  auto& manager = adqt::theme::ThemeManager::instance();

  const QFont platformFont = QApplication::font();
  QFont platformMenuFont = platformFont;
  platformMenuFont.setFamily(QStringLiteral("platform-menu-font"));
  platformMenuFont.setPointSize(17);
  QApplication::setFont(platformMenuFont, "QMenu");
  manager.applyTo(app);

  // An unrelated window can carry its own scope while unscoped pins use the global tokens.
  {
    QWidget window;
    QWidget scope;
    QWidget child(&scope);
    adqt::theme::ThemeOverride overrideValue;
    overrideValue.primary = QColor("#167345");
    manager.setScopeOverride(&scope, overrideValue);
    require(manager.resolveTheme(&window).colorPrimary ==
                    manager.globalResolvedTheme().values.colorPrimary &&
                manager.resolveTheme(&child).colorPrimary ==
                    manager.resolve(&child).values.colorPrimary &&
                manager.resolveTheme(&window, &child).colorPrimary == *overrideValue.primary,
            "token lookup respects global, ancestor and logical owner scopes");
    manager.clearScopeOverride(&scope);
    require(manager.resolveTheme(&child).colorPrimary ==
                manager.globalResolvedTheme().values.colorPrimary,
            "clearing the scope returns to the current global tokens");
  }

  // The theme owns application typography: every surface resolving from the application
  // font renders smooth outlines at fractional device scale factors.
  requireSmoothOutlines(QApplication::font(),
                        "the themed application font must render unhinted outlines");
  {
    adqt::widgets::AdCheckbox checkbox;
    const auto original = checkbox.sizeHint();
    auto tokens = checkbox.componentTokens();
    tokens.metrics.labelFontScale = 1.5;
    checkbox.setComponentTokens(tokens);
    require(checkbox.sizeHint().height() > original.height(),
            "scaling the checkbox font alone must update its line height");
    checkbox.resetComponentTokens();
    require(checkbox.sizeHint() == original,
            "removing the font scale must restore the theme metrics");
  }
  for (const char* popupClass : {"QTipLabel", "QMessageBox", "QMenu"}) {
    requireSmoothOutlines(QApplication::font(popupClass),
                          "popup class fonts must render unhinted outlines");
  }

  QWidget standalone;  // models overlay, palette, and tray windows without owners
  requireSmoothOutlines(standalone.font(),
                        "parentless top-level widgets must inherit unhinted outlines");

  auto* anchored = new QWidget(&standalone);
  QFont sizeOnly;
  sizeOnly.setPixelSize(20);  // partially configured fonts keep merging with the chain
  anchored->setFont(sizeOnly);
  requireSmoothOutlines(anchored->font(),
                        "partially configured fonts must inherit unhinted outlines");
  auto* label = new QLabel(QStringLiteral("Preview"), anchored);
  QFont weightOnly;
  weightOnly.setWeight(QFont::DemiBold);
  label->setFont(weightOnly);
  requireSmoothOutlines(label->font(), "child labels must inherit unhinted outlines");
  delete anchored;

  QMenu menu;  // seeds its font from the QMenu class font, not from an owner chain
  requireSmoothOutlines(menu.font(), "menus must render unhinted outlines");

  // A configured theme font keeps its family and size while gaining the outline policy,
  // and the resolved token matches what the application actually renders with.
  adqt::theme::ThemeConfig config = manager.config();
  config.appFont = QFont(QStringLiteral("theme-typography-probe"));
  config.appFont.setPixelSize(15);
  manager.setConfig(config);
  require(QApplication::font().family() == QStringLiteral("theme-typography-probe") &&
              QApplication::font().pixelSize() == 15,
          "configured theme fonts must keep their family and size");
  requireSmoothOutlines(QApplication::font(),
                        "configured theme fonts must render unhinted outlines");
  QWidget resolver;
  requireSmoothOutlines(manager.resolveTheme(&resolver).appFont,
                        "resolved theme tokens must carry the unhinted outline policy");

  // Returning to the unconfigured state restores the captured platform font, still with
  // the design system's outline policy.
  config.appFont = QFont();
  manager.setConfig(config);
  requireSmoothOutlines(QApplication::font(),
                        "restored platform fonts must keep unhinted outlines");
  for (const char* popupClass : {"QTipLabel", "QMessageBox", "QMenu"}) {
    requireSmoothOutlines(QApplication::font(popupClass),
                          "popup class fonts must stay unhinted after config changes");
  }

  require(QApplication::font().family() == platformFont.family(),
          "resetting theme typography restores the original platform family");
  require(QApplication::font("QMenu").family() == platformMenuFont.family(),
          "resetting typography restores the platform-specific menu family");
  config.appFont = QFont();
  config.appFont.setFamily(QStringLiteral("family-only-probe"));
  manager.setConfig(config);
  require(QApplication::font("QMenu").family() == QStringLiteral("family-only-probe") &&
              QApplication::font("QMenu").pointSize() == platformMenuFont.pointSize(),
          "family-only overrides reach native menus without changing their size");
  require(QApplication::font().pointSize() == platformFont.pointSize(),
          "family-only overrides preserve platform application font size");
  config.appFont = QFont();
  manager.setConfig(config);
  require(QApplication::font().family() == platformFont.family(),
          "clearing a family-only override restores the platform font");

  return 0;
}
