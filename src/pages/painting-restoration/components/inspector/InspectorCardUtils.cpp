#include "pages/painting-restoration/components/inspector/InspectorCardUtils.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QSlider>
#include <QStyle>
#include <QVBoxLayout>
#include <QWidget>

namespace xuandu::inspector_ui {

void refreshWidgetStyle(QWidget* widget) {
  if (!widget) {
    return;
  }
  widget->style()->unpolish(widget);
  widget->style()->polish(widget);
  widget->update();
}

QWidget* createCardTitleRow(const QString& title, const QString& shortcut, QWidget* parent) {
  auto* row = new QWidget(parent);
  auto* layout = new QHBoxLayout(row);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(6);

  auto* titleLabel = new QLabel(title, row);
  titleLabel->setObjectName(QStringLiteral("inspectorCardTitle"));

  auto* shortcutLabel = new QLabel(shortcut, row);
  shortcutLabel->setObjectName(QStringLiteral("inspectorCardShortcut"));

  layout->addWidget(titleLabel);
  layout->addStretch(1);
  layout->addWidget(shortcutLabel);
  return row;
}

QWidget* createSliderField(
    const QString& labelText,
    int minValue,
    int maxValue,
    int initialValue,
    const QString& unitSuffix,
    QWidget* parent,
    const std::function<void(int)>& onChanged,
    QSlider** outSlider) {
  auto* container = new QWidget(parent);
  auto* layout = new QVBoxLayout(container);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(3);

  auto* headerLayout = new QHBoxLayout();
  headerLayout->setContentsMargins(0, 0, 0, 0);
  auto* nameLabel = new QLabel(labelText, container);
  nameLabel->setObjectName(QStringLiteral("inspectorFieldLabel"));
  auto* valueLabel =
      new QLabel(QStringLiteral("%1%2").arg(initialValue).arg(unitSuffix), container);
  valueLabel->setObjectName(QStringLiteral("inspectorFieldLabel"));

  headerLayout->addWidget(nameLabel);
  headerLayout->addStretch(1);
  headerLayout->addWidget(valueLabel);

  auto* slider = new QSlider(Qt::Horizontal, container);
  slider->setObjectName(QStringLiteral("inspectorSlider"));
  slider->setRange(minValue, maxValue);
  slider->setValue(initialValue);
  slider->setCursor(Qt::PointingHandCursor);
  if (outSlider) {
    *outSlider = slider;
  }

  QObject::connect(
      slider, &QSlider::valueChanged, container, [valueLabel, unitSuffix, onChanged](int v) {
        valueLabel->setText(QStringLiteral("%1%2").arg(v).arg(unitSuffix));
        if (onChanged) {
          onChanged(v);
        }
      });

  layout->addLayout(headerLayout);
  layout->addWidget(slider);
  return container;
}

}  // namespace xuandu::inspector_ui
