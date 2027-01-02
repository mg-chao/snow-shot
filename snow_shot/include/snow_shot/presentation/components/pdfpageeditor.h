// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/pdfpage.h"
#include <QWidget>

class QHBoxLayout;
namespace adqt::widgets {
class AdFormItem;
class AdLineEdit;
class AdSelect;
class AdSegmented;
} // namespace adqt::widgets

class PdfPageEditor final : public QWidget {
    Q_OBJECT
  public:
    explicit PdfPageEditor(QWidget* parent = nullptr);
    [[nodiscard]] static qreal readMillimeters(const adqt::widgets::AdLineEdit* field);
    static void setMillimeters(adqt::widgets::AdLineEdit* field, qreal value);
    void setPage(const snow_shot::pdf::PageSettings& page, bool allowImageSize = true);
    [[nodiscard]] const snow_shot::pdf::PageSettings& page() const {
        return m_page;
    }
    void addMarginRowField(adqt::widgets::AdFormItem* field);

  signals:
    void pageEdited(const QString& field);

  protected:
    void changeEvent(QEvent* event) override;

  private:
    void refresh();
    void updatePapers();
    bool m_allowImageSize = true;
    void retranslateUi();
    snow_shot::pdf::PageSettings m_page;
    adqt::widgets::AdSelect* m_paper;
    adqt::widgets::AdSegmented* m_orientation;
    adqt::widgets::AdLineEdit* m_width;
    adqt::widgets::AdLineEdit* m_height;
    adqt::widgets::AdLineEdit* m_margin;
    QWidget* m_dimensions;
    QWidget* m_spacing;
    QHBoxLayout* m_marginRow;
    adqt::widgets::AdFormItem* m_widthField;
    adqt::widgets::AdFormItem* m_heightField;
    adqt::widgets::AdFormItem* m_paperField = nullptr;
    adqt::widgets::AdFormItem* m_orientationField = nullptr;
    adqt::widgets::AdFormItem* m_marginField = nullptr;
};
