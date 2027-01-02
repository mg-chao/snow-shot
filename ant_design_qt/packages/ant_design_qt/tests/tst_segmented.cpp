#include <QAccessible>
#include <QDir>
#include <QHBoxLayout>
#include <QImage>
#include <QPainter>
#include <QPointer>
#include <QRadioButton>
#include <QSet>
#include <QSignalSpy>
#include <QVariantAnimation>
#include <QVBoxLayout>
#include <QtTest>

#include "antd_icons.h"
#include "theme/theme.h"
#include "widgets/form.h"
#include "widgets/segmented.h"

using adqt::widgets::AdSegmented;

namespace {

AdSegmented::Option makeOption(const QString& value, const QString& label = QString(),
                               bool enabled = true) {
  AdSegmented::Option option;
  option.value = value;
  option.label = label.isNull() ? value : label;
  option.enabled = enabled;
  return option;
}

QList<QRadioButton*> optionButtons(AdSegmented* segmented) {
  QList<QRadioButton*> result = segmented->findChildren<QRadioButton*>(
      QStringLiteral("ad-segmented-item"), Qt::FindDirectChildrenOnly);
  std::sort(result.begin(), result.end(), [](const QRadioButton* lhs, const QRadioButton* rhs) {
    return lhs->property("optionIndex").toInt() < rhs->property("optionIndex").toInt();
  });
  return result;
}

}  // namespace

class SegmentedTest final : public QObject {
  Q_OBJECT

 private slots:
  void firstEnabledOptionBecomesSelected();
  void valuesAndSignalsFollowQtProperties();
  void formBindingRestoresAndObservesSelection_data();
  void formBindingRestoresAndObservesSelection();
  void formListBindingRestoresAndObservesSelection();
  void dynamicOptionsKeepSelectionConsistent();
  void optionUpdatesHaveDeterministicSignals();
  void disabledOptionsAreSkippedByKeyboard();
  void focusFollowsSelectionChanges();
  void mouseActivationAndGlobalDisable();
  void mouseActivationUsesEntireOption();
  void activationSurvivesOptionMutation();
  void activationSurvivesOwnerDeletion();
  void optionMutationSurvivesOwnerDeletion();
  void propertiesAndOptionDataRoundTrip();
  void geometryFollowsOrientationDistributionAndRtl();
  void selectionFollowsLiveOptionGeometry();
  void sizeHintsAndCustomizationHooks();
  void optionButtonsExposeRadioAccessibility();
  void rendersRepresentativeStates();
};

void SegmentedTest::firstEnabledOptionBecomesSelected() {
  AdSegmented segmented;
  QSignalSpy indexChanged(&segmented, &AdSegmented::currentIndexChanged);
  QSignalSpy valueChanged(&segmented, &AdSegmented::currentValueChanged);

  AdSegmented::Option disabled =
      makeOption(QStringLiteral("daily"), QStringLiteral("Daily"), false);
  QCOMPARE(segmented.addOption(disabled), 0);
  QCOMPARE(segmented.currentIndex(), -1);
  QVERIFY(!segmented.currentValue().isValid());
  QCOMPARE(indexChanged.count(), 0);
  QCOMPARE(valueChanged.count(), 0);

  QCOMPARE(segmented.addOption(QStringLiteral("Weekly")), 1);
  QCOMPARE(segmented.currentIndex(), 1);
  QCOMPARE(segmented.currentValue(), QVariant(QStringLiteral("Weekly")));
  QCOMPARE(indexChanged.count(), 1);
  QCOMPARE(valueChanged.count(), 1);
  QCOMPARE(segmented.addOption(QStringLiteral("Weekly")), -1);
  QCOMPARE(segmented.count(), 2);
  QCOMPARE(segmented.optionLabel(1), QStringLiteral("Weekly"));
  QCOMPARE(segmented.option(1).value, QVariant(QStringLiteral("Weekly")));
}

void SegmentedTest::valuesAndSignalsFollowQtProperties() {
  AdSegmented segmented;
  segmented.addOption(makeOption(QStringLiteral("map"), QStringLiteral("Map")));
  segmented.addOption(makeOption(QStringLiteral("transit"), QStringLiteral("Transit")));
  segmented.addOption(makeOption(QStringLiteral("satellite"), QStringLiteral("Satellite")));

  QSignalSpy indexChanged(&segmented, &AdSegmented::currentIndexChanged);
  QSignalSpy valueChanged(&segmented, &AdSegmented::currentValueChanged);
  QSignalSpy changed(&segmented, &AdSegmented::currentChanged);

  segmented.setCurrentValue(QStringLiteral("satellite"));
  QCOMPARE(segmented.currentIndex(), 2);
  QCOMPARE(indexChanged.count(), 1);
  QCOMPARE(valueChanged.count(), 1);
  QCOMPARE(changed.count(), 1);

  segmented.setCurrentIndex(1);
  QCOMPARE(segmented.currentValue(), QVariant(QStringLiteral("transit")));
  QCOMPARE(indexChanged.count(), 2);
  QCOMPARE(valueChanged.count(), 2);

  segmented.setCurrentIndex(99);
  QCOMPARE(segmented.currentIndex(), 1);
  segmented.setCurrentIndex(-1);
  QCOMPARE(segmented.currentIndex(), -1);
  QVERIFY(!segmented.currentValue().isValid());
  for (QRadioButton* button : optionButtons(&segmented)) {
    QVERIFY(!button->isChecked());
  }

  segmented.setCurrentValue(QStringLiteral("missing"));
  QCOMPARE(segmented.currentIndex(), -1);
  QCOMPARE(indexChanged.count(), 3);
  QCOMPARE(valueChanged.count(), 3);
}

void SegmentedTest::formBindingRestoresAndObservesSelection_data() {
  QTest::addColumn<QVariant>("first");
  QTest::addColumn<QVariant>("second");
  QTest::newRow("string-values") << QVariant(QStringLiteral("shadow"))
                                 << QVariant(QStringLiteral("border"));
  QTest::newRow("integer-values") << QVariant(0) << QVariant(1);
}

void SegmentedTest::formBindingRestoresAndObservesSelection() {
  QFETCH(QVariant, first);
  QFETCH(QVariant, second);
  adqt::widgets::AdForm form;
  auto* segmented = new AdSegmented;
  segmented->setAnimated(false);
  segmented->addOption(QStringLiteral("First"), first);
  segmented->addOption(QStringLiteral("Second"), second);
  const QString key = QStringLiteral("choice");
  form.setInitialValues({{key, second}});
  form.addField(QStringLiteral("Choice"), segmented, key);
  QCOMPARE(segmented->currentValue(), second);
  QCOMPARE(form.value(key), second);
  QVERIFY(optionButtons(segmented).at(1)->isChecked());

  form.show();
  QCoreApplication::processEvents();
  QSignalSpy fieldChanged(&form, &adqt::widgets::AdForm::fieldValueChanged);
  QSignalSpy controlChanged(segmented, &AdSegmented::currentValueChanged);
  form.setValues({{key, first}});
  QCOMPARE(segmented->currentValue(), first);
  QCOMPARE(form.values().value(key), first);
  QVERIFY(optionButtons(segmented).at(0)->isChecked());
  QCOMPARE(fieldChanged.count(), 1);
  QCOMPARE(controlChanged.count(), 0);

  fieldChanged.clear();
  QTest::mouseClick(optionButtons(segmented).at(1), Qt::LeftButton);
  QCOMPARE(form.value(key), second);
  QCOMPARE(fieldChanged.count(), 1);
  QCOMPARE(fieldChanged.first().at(1), second);
  QCOMPARE(controlChanged.count(), 1);

  form.setValue(key, QVariant());
  QCOMPARE(segmented->currentIndex(), -1);
  QVERIFY(!form.value(key).isValid());
  for (QRadioButton* button : optionButtons(segmented)) {
    QVERIFY(!button->isChecked());
  }
  form.resetFields();
  QCOMPARE(segmented->currentValue(), second);
  QCOMPARE(form.value(key), second);
  QVERIFY(optionButtons(segmented).at(1)->isChecked());
  QVERIFY(!form.isFieldDirty(key));
}

void SegmentedTest::formListBindingRestoresAndObservesSelection() {
  adqt::widgets::AdFormList list;
  list.setRowFactory([](int, QWidget* parent) {
    auto* segmented = new AdSegmented(parent);
    segmented->addOption(QStringLiteral("First"), 0);
    segmented->addOption(QStringLiteral("Second"), 1);
    return segmented;
  });
  list.setValues({1, 0});
  QCOMPARE(list.values(), QVariantList({1, 0}));
  auto* first = qobject_cast<AdSegmented*>(list.rowWidget(0));
  QVERIFY(first);
  QCOMPARE(first->currentIndex(), 1);
  QSignalSpy changed(&list, &adqt::widgets::AdFormList::valuesChanged);
  first->setCurrentIndex(0);
  QCOMPARE(list.values(), QVariantList({0, 0}));
  QCOMPARE(changed.count(), 1);
  list.setValues({0, 1});
  QCOMPARE(list.values(), QVariantList({0, 1}));
}

void SegmentedTest::dynamicOptionsKeepSelectionConsistent() {
  AdSegmented segmented;
  segmented.addOption(QStringLiteral("Daily"));
  segmented.addOption(QStringLiteral("Weekly"));
  segmented.addOption(QStringLiteral("Monthly"));
  segmented.setCurrentValue(QStringLiteral("Weekly"));

  segmented.removeOption(1);
  QCOMPARE(segmented.currentIndex(), 1);
  QCOMPARE(segmented.currentValue(), QVariant(QStringLiteral("Monthly")));

  segmented.insertOption(1, makeOption(QStringLiteral("Weekly")));
  QCOMPARE(segmented.currentIndex(), 2);
  QCOMPARE(segmented.currentValue(), QVariant(QStringLiteral("Monthly")));

  segmented.setCurrentValue(QStringLiteral("Quarterly"));
  QCOMPARE(segmented.currentIndex(), 2);
  segmented.addOption(QStringLiteral("Quarterly"));
  QCOMPARE(segmented.currentIndex(), 2);
  QCOMPARE(segmented.currentValue(), QVariant(QStringLiteral("Monthly")));

  segmented.setOptions({makeOption(QStringLiteral("weekly"), QStringLiteral("Weekly"), false),
                        makeOption(QStringLiteral("quarterly"), QStringLiteral("Quarterly"))});
  QCOMPARE(segmented.currentIndex(), 1);
  QCOMPARE(segmented.currentValue(), QVariant(QStringLiteral("quarterly")));

  segmented.clear();
  QCOMPARE(segmented.count(), 0);
  QCOMPARE(segmented.currentIndex(), -1);
  QVERIFY(!segmented.currentValue().isValid());
}

void SegmentedTest::optionUpdatesHaveDeterministicSignals() {
  AdSegmented segmented;
  const QList<AdSegmented::Option> options = {
      makeOption(QStringLiteral("daily"), QStringLiteral("Daily")),
      makeOption(QStringLiteral("weekly"), QStringLiteral("Weekly")),
      makeOption(QStringLiteral("monthly"), QStringLiteral("Monthly"))};
  segmented.setOptions(options);
  segmented.setCurrentIndex(1);

  QSignalSpy optionsChanged(&segmented, &AdSegmented::optionsChanged);
  QSignalSpy indexChanged(&segmented, &AdSegmented::currentIndexChanged);
  QSignalSpy valueChanged(&segmented, &AdSegmented::currentValueChanged);
  QSignalSpy changed(&segmented, &AdSegmented::currentChanged);

  segmented.setOptions(options);
  QCOMPARE(optionsChanged.count(), 0);
  QCOMPARE(indexChanged.count(), 0);
  QCOMPARE(valueChanged.count(), 0);

  segmented.setOptionEnabled(1, false);
  QCOMPARE(segmented.currentIndex(), 2);
  QCOMPARE(segmented.currentValue(), QVariant(QStringLiteral("monthly")));
  QCOMPARE(optionsChanged.count(), 1);
  QCOMPARE(indexChanged.count(), 1);
  QCOMPARE(valueChanged.count(), 1);
  QCOMPARE(changed.count(), 1);

  segmented.setOptionEnabled(2, false);
  QCOMPARE(segmented.currentIndex(), 0);
  QCOMPARE(segmented.currentValue(), QVariant(QStringLiteral("daily")));
  QCOMPARE(optionsChanged.count(), 2);
  QCOMPARE(indexChanged.count(), 2);
  QCOMPARE(valueChanged.count(), 2);

  segmented.setOptionEnabled(0, false);
  QCOMPARE(segmented.currentIndex(), -1);
  QVERIFY(!segmented.currentValue().isValid());
  segmented.setCurrentIndex(1);
  QCOMPARE(segmented.currentIndex(), -1);

  segmented.setOptionEnabled(1, true);
  QCOMPARE(segmented.currentIndex(), 1);
  QCOMPARE(segmented.currentValue(), QVariant(QStringLiteral("weekly")));
}

void SegmentedTest::disabledOptionsAreSkippedByKeyboard() {
  AdSegmented segmented;
  segmented.addOption(makeOption(QStringLiteral("daily"), QStringLiteral("Daily")));
  segmented.addOption(makeOption(QStringLiteral("weekly"), QStringLiteral("Weekly"), false));
  segmented.addOption(makeOption(QStringLiteral("monthly"), QStringLiteral("Monthly")));
  segmented.show();
  QVERIFY(QTest::qWaitForWindowExposed(&segmented));

  const QList<QRadioButton*> buttons = optionButtons(&segmented);
  QCOMPARE(buttons.size(), 3);
  buttons.at(0)->setFocus(Qt::TabFocusReason);
  QSignalSpy activated(&segmented, &AdSegmented::activated);
  QTest::keyClick(buttons.at(0), Qt::Key_Right);
  QCOMPARE(segmented.currentIndex(), 2);
  QCOMPARE(activated.count(), 1);

  QTest::keyClick(buttons.at(2), Qt::Key_Right);
  QCOMPARE(segmented.currentIndex(), 0);
  QTest::keyClick(buttons.at(0), Qt::Key_End);
  QCOMPARE(segmented.currentIndex(), 2);
  QTest::keyClick(buttons.at(2), Qt::Key_Home);
  QCOMPARE(segmented.currentIndex(), 0);
}

void SegmentedTest::focusFollowsSelectionChanges() {
  AdSegmented segmented;
  segmented.addOption(makeOption(QStringLiteral("daily"), QStringLiteral("Daily")));
  segmented.addOption(makeOption(QStringLiteral("weekly"), QStringLiteral("Weekly")));
  segmented.addOption(makeOption(QStringLiteral("monthly"), QStringLiteral("Monthly")));
  segmented.setCurrentIndex(1);
  segmented.show();
  QVERIFY(QTest::qWaitForWindowExposed(&segmented));

  QList<QRadioButton*> buttons = optionButtons(&segmented);
  buttons.at(1)->setFocus(Qt::TabFocusReason);
  QVERIFY(buttons.at(1)->hasFocus());

  segmented.setOptionEnabled(1, false);
  buttons = optionButtons(&segmented);
  QCOMPARE(segmented.currentIndex(), 2);
  QVERIFY(buttons.at(2)->hasFocus());

  segmented.removeOption(2);
  QCoreApplication::processEvents();
  buttons = optionButtons(&segmented);
  QCOMPARE(segmented.currentIndex(), 0);
  QVERIFY(buttons.at(0)->hasFocus());

  segmented.insertOption(0, makeOption(QStringLiteral("hourly"), QStringLiteral("Hourly")));
  QCoreApplication::processEvents();
  buttons = optionButtons(&segmented);
  QCOMPARE(segmented.currentIndex(), 1);
  QCOMPARE(segmented.currentValue(), QVariant(QStringLiteral("daily")));
  QVERIFY(buttons.at(1)->hasFocus());

  AdSegmented single;
  single.addOption(QStringLiteral("Only"));
  single.show();
  QVERIFY(QTest::qWaitForWindowExposed(&single));
  QSignalSpy activated(&single, &AdSegmented::activated);
  QRadioButton* onlyButton = optionButtons(&single).first();
  onlyButton->setFocus(Qt::TabFocusReason);
  QTest::keyClick(onlyButton, Qt::Key_Right);
  QCOMPARE(activated.count(), 0);
}

void SegmentedTest::mouseActivationAndGlobalDisable() {
  AdSegmented segmented;
  segmented.addOption(QStringLiteral("List"));
  segmented.addOption(QStringLiteral("Kanban"));
  segmented.show();
  QVERIFY(QTest::qWaitForWindowExposed(&segmented));
  const QList<QRadioButton*> buttons = optionButtons(&segmented);
  QCOMPARE(buttons.size(), 2);

  QSignalSpy activated(&segmented, &AdSegmented::activated);
  QTest::mouseClick(buttons.at(1), Qt::LeftButton);
  QCOMPARE(segmented.currentIndex(), 1);
  QCOMPARE(activated.count(), 1);

  segmented.setEnabled(false);
  QTest::mouseClick(buttons.at(0), Qt::LeftButton);
  QCOMPARE(segmented.currentIndex(), 1);
  QCOMPARE(activated.count(), 1);
}

void SegmentedTest::mouseActivationUsesEntireOption() {
  for (const auto orientation : {Qt::Horizontal, Qt::Vertical}) {
    for (const auto direction : {Qt::LeftToRight, Qt::RightToLeft}) {
      for (const bool iconOnly : {false, true}) {
        AdSegmented segmented;
        segmented.setDistribution(AdSegmented::Distribution::Fill);
        segmented.setOrientation(orientation);
        segmented.setLayoutDirection(direction);
        auto first = makeOption(QStringLiteral("first"), QStringLiteral("A"));
        auto second = makeOption(QStringLiteral("second"), QStringLiteral("B"));
        if (iconOnly) {
          first.label.clear();
          second.label.clear();
          first.icon = adqt::icons::antd::outlined::Bars();
          second.icon = adqt::icons::antd::outlined::Appstore();
        }
        segmented.setOptions({first, second});
        segmented.resize(480, 160);
        segmented.show();
        QVERIFY(QTest::qWaitForWindowExposed(&segmented));
        const auto buttons = optionButtons(&segmented);
        auto* target = buttons.at(1);
        const QRect bounds = target->rect();
        const QList<QPoint> points{bounds.center(), QPoint(1, bounds.center().y()),
                                   QPoint(bounds.right() - 1, bounds.center().y()),
                                   QPoint(bounds.center().x(), 1),
                                   QPoint(bounds.center().x(), bounds.bottom() - 1)};
        QSignalSpy activated(&segmented, &AdSegmented::activated);
        for (const auto& point : points) {
          segmented.setCurrentIndex(0);
          const auto count = activated.count();
          QTest::mouseClick(target, Qt::LeftButton, Qt::NoModifier, point);
          QCOMPARE(segmented.currentValue(), QVariant(QStringLiteral("second")));
          QCOMPARE(activated.count(), count + 1);
        }

        segmented.setCurrentIndex(0);
        const auto count = activated.count();
        QTest::mousePress(target, Qt::LeftButton, Qt::NoModifier, bounds.center());
        QTest::mouseRelease(target, Qt::LeftButton, Qt::NoModifier,
                            QPoint(bounds.right() + 5, bounds.center().y()));
        QCOMPARE(segmented.currentIndex(), 0);
        QCOMPARE(activated.count(), count);
        segmented.setOptionEnabled(1, false);
        QTest::mouseClick(target, Qt::LeftButton, Qt::NoModifier, bounds.center());
        QCOMPARE(segmented.currentIndex(), 0);
        QCOMPARE(activated.count(), count);
      }
    }
  }
}

void SegmentedTest::activationSurvivesOptionMutation() {
  for (const bool keyboard : {false, true}) {
    for (const bool replace : {false, true}) {
      AdSegmented segmented;
      segmented.setOptions(
          {makeOption(QStringLiteral("daily")), makeOption(QStringLiteral("weekly"))});
      QSignalSpy activated(&segmented, &AdSegmented::activated);
      connect(&segmented, &AdSegmented::currentIndexChanged, &segmented, [&](int index) {
        if (index != 1) {
          return;
        }
        if (replace) {
          segmented.setOptions({makeOption(QStringLiteral("replacement"))});
        } else {
          segmented.clear();
        }
      });

      const QList<QRadioButton*> buttons = optionButtons(&segmented);
      if (keyboard) {
        QKeyEvent press(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
        QCoreApplication::sendEvent(buttons.at(0), &press);
      } else {
        buttons.at(1)->click();
      }

      QCOMPARE(segmented.count(), replace ? 1 : 0);
      QCOMPARE(segmented.currentValue(),
               replace ? QVariant(QStringLiteral("replacement")) : QVariant());
      QCOMPARE(activated.count(), 1);
      QCOMPARE(activated.at(0).at(0).toInt(), 1);
      QCOMPARE(activated.at(0).at(1), QVariant(QStringLiteral("weekly")));
    }
  }
}

void SegmentedTest::activationSurvivesOwnerDeletion() {
  for (const bool keyboard : {false, true}) {
    for (const int signal : {0, 1, 2}) {
      QPointer<AdSegmented> segmented = new AdSegmented;
      segmented->setOptions(
          {makeOption(QStringLiteral("daily")), makeOption(QStringLiteral("weekly"))});
      int activatedCount = 0;
      connect(segmented, &AdSegmented::activated, this,
              [&](int, const QVariant&) { ++activatedCount; });
      const auto deleteOwner = [&] { delete segmented.data(); };
      if (signal == 0) {
        connect(segmented, &AdSegmented::currentIndexChanged, this, deleteOwner);
      } else if (signal == 1) {
        connect(segmented, &AdSegmented::currentValueChanged, this, deleteOwner);
      } else {
        connect(segmented, &AdSegmented::currentChanged, this, deleteOwner);
      }

      const QList<QRadioButton*> buttons = optionButtons(segmented);
      if (keyboard) {
        QKeyEvent press(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
        QCoreApplication::sendEvent(buttons.at(0), &press);
      } else {
        buttons.at(1)->click();
      }
      QVERIFY(segmented.isNull());
      QCOMPARE(activatedCount, 0);
    }
  }
}

void SegmentedTest::optionMutationSurvivesOwnerDeletion() {
  for (const int mutation : {0, 1, 2, 3, 4}) {
    QPointer<AdSegmented> segmented = new AdSegmented;
    segmented->setOptions(
        {makeOption(QStringLiteral("daily")), makeOption(QStringLiteral("weekly"))});
    segmented->setCurrentIndex(1);
    connect(segmented, &AdSegmented::currentIndexChanged, this, [&] { delete segmented.data(); });
    if (mutation == 0) {
      segmented->insertOption(0, makeOption(QStringLiteral("hourly")));
    } else if (mutation == 1) {
      segmented->removeOption(1);
    } else if (mutation == 2) {
      segmented->clear();
    } else if (mutation == 3) {
      segmented->setOptions({makeOption(QStringLiteral("monthly"))});
    } else {
      segmented->setOptionEnabled(1, false);
    }
    QVERIFY(segmented.isNull());
  }
}

void SegmentedTest::propertiesAndOptionDataRoundTrip() {
  adqt::icons::antd::ensureRegistered();
  AdSegmented segmented;
  AdSegmented::Option option = makeOption(QStringLiteral("list"), QStringLiteral("List"));
  option.icon = adqt::icons::antd::outlined::Bars();
  option.tooltip = QStringLiteral("List view");
  option.data = 42;
  segmented.addOption(option);

  segmented.setControlSize(AdSegmented::ControlSize::Large);
  segmented.setOrientation(Qt::Vertical);
  segmented.setDistribution(AdSegmented::Distribution::Fill);
  segmented.setShape(AdSegmented::Shape::Round);
  segmented.setAnimated(false);
  QCOMPARE(segmented.controlSize(), AdSegmented::ControlSize::Large);
  QCOMPARE(segmented.orientation(), Qt::Vertical);
  QCOMPARE(segmented.distribution(), AdSegmented::Distribution::Fill);
  QCOMPARE(segmented.shape(), AdSegmented::Shape::Round);
  QVERIFY(!segmented.animated());
  QCOMPARE(segmented.optionTooltip(0), QStringLiteral("List view"));
  QCOMPARE(segmented.optionData(0), QVariant(42));
  QVERIFY(adqt::icons::isValid(segmented.optionIcon(0)));

  segmented.setOptionLabel(0, QStringLiteral("Rows"));
  segmented.setOptionTooltip(0, QStringLiteral("Row view"));
  segmented.setOptionData(0, QStringLiteral("rows"));
  segmented.setOptionEnabled(0, false);
  QCOMPARE(segmented.optionLabel(0), QStringLiteral("Rows"));
  QCOMPARE(segmented.optionTooltip(0), QStringLiteral("Row view"));
  QCOMPARE(segmented.optionData(0), QVariant(QStringLiteral("rows")));
  QVERIFY(!segmented.isOptionEnabled(0));
}

void SegmentedTest::geometryFollowsOrientationDistributionAndRtl() {
  AdSegmented segmented;
  segmented.addOption(QStringLiteral("Daily"));
  segmented.addOption(QStringLiteral("Weekly"));
  segmented.addOption(QStringLiteral("Monthly"));
  segmented.setDistribution(AdSegmented::Distribution::Fill);
  segmented.resize(480, segmented.sizeHint().height());
  segmented.show();
  QVERIFY(QTest::qWaitForWindowExposed(&segmented));
  QCoreApplication::processEvents();

  const QRect first = segmented.optionRect(0);
  const QRect second = segmented.optionRect(1);
  const QRect third = segmented.optionRect(2);
  QVERIFY(first.width() > 100);
  QVERIFY(std::abs(first.width() - second.width()) <= 1);
  QVERIFY(std::abs(second.width() - third.width()) <= 1);
  QVERIFY(first.left() < second.left());

  segmented.setLayoutDirection(Qt::RightToLeft);
  QCoreApplication::processEvents();
  QVERIFY(segmented.optionRect(0).left() > segmented.optionRect(1).left());

  segmented.setOrientation(Qt::Vertical);
  segmented.resize(220, 240);
  QCoreApplication::processEvents();
  QVERIFY(segmented.optionRect(0).top() < segmented.optionRect(1).top());
  QCOMPARE(segmented.optionAt(segmented.optionRect(2).center()), 2);
}

void SegmentedTest::selectionFollowsLiveOptionGeometry() {
  AdSegmented segmented;
  segmented.setDistribution(AdSegmented::Distribution::Fill);
  const QColor selected(15, 175, 89);
  const QColor track(40, 44, 54);
  AdSegmented::ComponentTokens tokens;
  tokens.colors.itemSelectedBackground = selected;
  tokens.colors.trackBackground = track;
  tokens.colors.itemHoverBackground = Qt::transparent;
  segmented.setComponentTokens(tokens);
  segmented.addOption(QStringLiteral("First"));
  segmented.addOption(QStringLiteral("Second"));
  segmented.resize(328, segmented.sizeHint().height());
  segmented.show();
  QVERIFY(QTest::qWaitForWindowExposed(&segmented));

  // A visible control can replace its children without resizing. Qt lays out the new
  // buttons after insertion, so their initial geometry is not the final paint target.
  const auto verifySelection = [&] {
    QCoreApplication::processEvents();
    const QImage image = segmented.grab().toImage();
    const auto dpr = image.devicePixelRatio();
    for (int i = 0; i < segmented.count(); ++i) {
      const QRect rect = segmented.optionRect(i);
      QVERIFY(rect.width() > 100);
      const QColor expected = i == segmented.currentIndex() ? selected : track;
      for (const int x : {rect.left() + 6, rect.right() - 6}) {
        QCOMPARE(image.pixelColor(qRound(x * dpr), qRound(rect.center().y() * dpr)), expected);
      }
    }
  };
  verifySelection();
  segmented.clear();
  segmented.addOption(QStringLiteral("Portrait"));
  segmented.addOption(QStringLiteral("Landscape"));
  verifySelection();

  // Freeze the transition halfway, then move both endpoints by resizing the track.
  segmented.setCurrentIndex(1);
  auto* animation = segmented.findChild<QVariantAnimation*>(Qt::FindDirectChildrenOnly);
  QVERIFY(animation);
  QCOMPARE(animation->state(), QAbstractAnimation::Running);
  animation->pause();
  animation->setCurrentTime(animation->duration() / 2);
  segmented.resize(520, segmented.height());
  const QImage frame = segmented.grab().toImage();
  const auto dpr = frame.devicePixelRatio();
  const QRect first = segmented.optionRect(0);
  const QRect second = segmented.optionRect(1);
  for (const int x : {first.right() - 15, second.left() + 15}) {
    QCOMPARE(frame.pixelColor(qRound(x * dpr), qRound(first.center().y() * dpr)), selected);
  }

  segmented.setAnimated(false);
  verifySelection();
  const QPointer<QWidget> button = segmented.childAt(segmented.optionRect(1).center());
  QVERIFY(button);
  segmented.setOptions({makeOption(QStringLiteral("Portrait"), QStringLiteral("Vertical")),
                        makeOption(QStringLiteral("Landscape"), QStringLiteral("Horizontal"))});
  QCOMPARE(segmented.currentIndex(), 1);
  QVERIFY(button && button->isVisible());
  QCOMPARE(segmented.childAt(segmented.optionRect(1).center()), button.data());
  QCOMPARE(button->accessibleName(), QStringLiteral("Horizontal"));
  verifySelection();
}

void SegmentedTest::sizeHintsAndCustomizationHooks() {
  AdSegmented segmented;
  segmented.addOption(QStringLiteral("Daily"));
  segmented.addOption(QStringLiteral("Weekly"));
  const adqt::theme::ThemeMapToken theme =
      adqt::theme::ThemeManager::instance().resolveTheme(&segmented);
  const QSize medium = segmented.sizeHint();
  QCOMPARE(medium.height(), qRound(theme.controlHeight));
  segmented.setControlSize(AdSegmented::ControlSize::Small);
  const QSize small = segmented.sizeHint();
  QCOMPARE(small.height(), qRound(theme.controlHeightSM));
  segmented.setControlSize(AdSegmented::ControlSize::Large);
  const QSize large = segmented.sizeHint();
  QCOMPARE(large.height(), qRound(theme.controlHeightLG));
  QVERIFY(small.height() < medium.height());
  QVERIFY(large.height() > medium.height());

  AdSegmented::ComponentTokens tokens;
  tokens.metrics.horizontalPadding = 30;
  tokens.metrics.trackPadding = 4;
  tokens.colors.trackBackground = QColor(QStringLiteral("#ffe7ba"));
  QSignalSpy tokenChanges(&segmented, &AdSegmented::componentTokensChanged);
  segmented.setComponentTokens(tokens);
  segmented.setComponentTokens(tokens);
  QCOMPARE(tokenChanges.count(), 1);
  QVERIFY(segmented.sizeHint().width() > large.width());

  segmented.setItemSizeHintCallback([](const AdSegmented::Option&, AdSegmented::ControlSize,
                                       const QFont&) { return QSize(120, 56); });
  QCOMPARE(segmented.sizeHint().height(), 64);
  QVERIFY(segmented.sizeHint().width() >= 248);

  int paintCount = 0;
  QColor paintedForeground;
  int paintedFontPixels = 0;
  AdSegmented::SemanticStyles semanticStyles;
  semanticStyles.root.textColor = QColor(QStringLiteral("#722ed1"));
  QFont semanticFont = segmented.font();
  semanticFont.setPixelSize(19);
  semanticStyles.root.font = semanticFont;
  QSignalSpy semanticChanges(&segmented, &AdSegmented::semanticStylesChanged);
  segmented.setSemanticStyles(semanticStyles);
  segmented.setSemanticStyles(semanticStyles);
  QCOMPARE(semanticChanges.count(), 1);
  segmented.setItemPaintCallback([&paintCount, &paintedForeground, &paintedFontPixels](
                                     QPainter& painter, const AdSegmented::ItemPaintInfo& info) {
    ++paintCount;
    paintedForeground = info.foreground;
    paintedFontPixels = info.font.pixelSize();
    painter.setPen(info.foreground);
    painter.drawText(info.contentRect, Qt::AlignCenter, info.option.label.toUpper());
  });
  segmented.show();
  QVERIFY(QTest::qWaitForWindowExposed(&segmented));
  const QImage image = segmented.grab().toImage();
  QVERIFY(!image.isNull());
  QVERIFY(paintCount >= 2);
  QCOMPARE(paintedForeground, QColor(QStringLiteral("#722ed1")));
  QCOMPARE(paintedFontPixels, 19);
}

void SegmentedTest::optionButtonsExposeRadioAccessibility() {
  AdSegmented segmented;
  segmented.addOption(QStringLiteral("Daily"));
  segmented.addOption(QStringLiteral("Weekly"));
  const QList<QRadioButton*> buttons = optionButtons(&segmented);
  QCOMPARE(buttons.size(), 2);
  QAccessibleInterface* interface = QAccessible::queryAccessibleInterface(buttons.first());
  QVERIFY(interface != nullptr);
  QCOMPARE(interface->role(), QAccessible::RadioButton);
  QCOMPARE(interface->text(QAccessible::Name), QStringLiteral("Daily"));
  QVERIFY(interface->state().checked);
}

void SegmentedTest::rendersRepresentativeStates() {
  adqt::icons::antd::ensureRegistered();
  auto& themeManager = adqt::theme::ThemeManager::instance();
  const adqt::theme::ThemeConfig originalConfig = themeManager.config();
  themeManager.applyTo(*qApp);

  QWidget showcase;
  showcase.resize(760, 420);
  auto* layout = new QVBoxLayout(&showcase);
  layout->setContentsMargins(24, 24, 24, 24);
  layout->setSpacing(20);

  auto* basic = new AdSegmented;
  basic->addOption(QStringLiteral("Daily"));
  basic->addOption(QStringLiteral("Weekly"));
  basic->addOption(QStringLiteral("Monthly"));
  basic->setCurrentIndex(1);
  auto* icons = new AdSegmented;
  AdSegmented::Option list = makeOption(QStringLiteral("list"), QStringLiteral("List"));
  list.icon = adqt::icons::antd::outlined::Bars();
  AdSegmented::Option kanban = makeOption(QStringLiteral("kanban"), QStringLiteral("Kanban"));
  kanban.icon = adqt::icons::antd::outlined::Appstore();
  icons->addOption(list);
  icons->addOption(kanban);
  icons->setShape(AdSegmented::Shape::Round);
  auto* disabled = new AdSegmented;
  disabled->addOption(QStringLiteral("Map"));
  disabled->addOption(QStringLiteral("Transit"));
  disabled->addOption(QStringLiteral("Satellite"));
  disabled->setEnabled(false);
  auto* vertical = new AdSegmented;
  vertical->setOrientation(Qt::Vertical);
  vertical->addOption(QStringLiteral("Overview"));
  vertical->addOption(makeOption(QStringLiteral("details"), QStringLiteral("Details"), false));
  vertical->addOption(QStringLiteral("Activity"));

  layout->addWidget(basic, 0, Qt::AlignLeft);
  layout->addWidget(icons, 0, Qt::AlignLeft);
  layout->addWidget(disabled, 0, Qt::AlignLeft);
  layout->addWidget(vertical, 0, Qt::AlignLeft);
  layout->addStretch();

  const QString snapshotDirectory = qEnvironmentVariable("ADQT_SEGMENTED_SNAPSHOT_DIR");
  auto renderScheme = [&](adqt::theme::ThemeScheme scheme, const QString& fileName) {
    themeManager.setPreset(scheme, adqt::theme::ThemeDensity::Comfortable);
    const adqt::theme::ThemeMapToken colors = themeManager.resolveTheme(&showcase);
    QPalette palette = showcase.palette();
    palette.setColor(QPalette::Window, colors.colorBgContainer);
    palette.setColor(QPalette::WindowText, colors.colorText);
    showcase.setPalette(palette);
    showcase.setAutoFillBackground(true);
    showcase.show();
    QVERIFY(QTest::qWaitForWindowExposed(&showcase));
    QCoreApplication::processEvents();
    const QImage image = showcase.grab().toImage().convertToFormat(QImage::Format_ARGB32);
    QCOMPARE(image.size(), showcase.size());
    QSet<QRgb> colorsFound;
    for (int y = 0; y < image.height(); y += 6) {
      for (int x = 0; x < image.width(); x += 6) {
        colorsFound.insert(image.pixel(x, y));
      }
    }
    QVERIFY2(colorsFound.size() > 12,
             "Segmented rendering should contain track, thumb, text, icon, and disabled colors");
    if (!snapshotDirectory.isEmpty()) {
      QDir().mkpath(snapshotDirectory);
      QVERIFY(image.save(QDir(snapshotDirectory).filePath(fileName)));
    }
  };

  renderScheme(adqt::theme::ThemeScheme::Light, QStringLiteral("segmented-light.png"));
  renderScheme(adqt::theme::ThemeScheme::Dark, QStringLiteral("segmented-dark.png"));
  themeManager.setConfig(originalConfig);
}

QTEST_MAIN(SegmentedTest)

#include "tst_segmented.moc"
