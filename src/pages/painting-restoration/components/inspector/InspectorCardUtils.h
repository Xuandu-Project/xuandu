#pragma once

#include <QString>

#include <functional>

class QSlider;
class QWidget;

namespace xuandu::inspector_ui {

inline constexpr int kMinBrushSizePx = 1;
inline constexpr int kMaxBrushSizePx = 300;

void refreshWidgetStyle(QWidget* widget);

QWidget* createCardTitleRow(const QString& title, const QString& shortcut, QWidget* parent);

QWidget* createSliderField(
    const QString& labelText,
    int minValue,
    int maxValue,
    int initialValue,
    const QString& unitSuffix,
    QWidget* parent,
    const std::function<void(int)>& onChanged,
    QSlider** outSlider = nullptr);

}  // namespace xuandu::inspector_ui
