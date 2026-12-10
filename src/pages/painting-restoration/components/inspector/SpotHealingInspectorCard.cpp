#include "pages/painting-restoration/components/inspector/SpotHealingInspectorCard.h"

#include <QCheckBox>
#include <QLabel>
#include <QPushButton>
#include <QSlider>
#include <QVBoxLayout>

#include <array>

#include "pages/painting-restoration/components/inspector/InspectorCardUtils.h"

namespace xuandu {

namespace {

struct SpotTypeSpec {
  SpotHealingType type;
  const char16_t* label;
  const char16_t* tooltip;
};

constexpr std::array<SpotTypeSpec, 3> kSpotTypeSpecs = {{
    {SpotHealingType::ContentAware, u"内容识别", u"多尺度纹理匹配 + 泊松融合（推荐）"},
    {SpotHealingType::ProximityMatch, u"近似匹配", u"周边最佳局部纹理块 + 泊松融合"},
    {SpotHealingType::CreateTexture, u"创建纹理", u"合成纸绢微纹理 + 泊松融合"},
}};

}  // namespace

SpotHealingInspectorCard::SpotHealingInspectorCard(QWidget* parent) : QFrame(parent) {
  setObjectName(QStringLiteral("toolPropsCard"));
  setAccessibleName(QStringLiteral("污点修复画笔选项"));

  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(7, 7, 7, 7);
  layout->setSpacing(7);

  layout->addWidget(
      inspector_ui::createCardTitleRow(QStringLiteral("污点修复画笔"), QStringLiteral("J"), this));

  layout->addWidget(inspector_ui::createSliderField(
      QStringLiteral("画笔大小"),
      inspector_ui::kMinBrushSizePx,
      inspector_ui::kMaxBrushSizePx,
      options_.sizePx,
      QStringLiteral(" px"),
      this,
      [this](int value) {
        options_.sizePx = value;
        emit sizeChanged(value);
      },
      &sizeSlider_));

  layout->addWidget(inspector_ui::createSliderField(
      QStringLiteral("硬度"),
      0,
      100,
      options_.hardness,
      QStringLiteral("%"),
      this,
      [this](int value) {
        options_.hardness = value;
        emit hardnessChanged(value);
      },
      &hardnessSlider_));

  auto* typeLabel = new QLabel(QStringLiteral("类型"), this);
  typeLabel->setObjectName(QStringLiteral("inspectorFieldLabel"));
  layout->addWidget(typeLabel);

  auto* typeLayout = new QVBoxLayout();
  typeLayout->setContentsMargins(0, 0, 0, 0);
  typeLayout->setSpacing(4);
  for (std::size_t i = 0; i < kSpotTypeSpecs.size(); ++i) {
    const auto& spec = kSpotTypeSpecs[i];
    auto* btn = new QPushButton(QString::fromUtf16(spec.label), this);
    btn->setObjectName(QStringLiteral("inspectorModeButton"));
    btn->setToolTip(QString::fromUtf16(spec.tooltip));
    btn->setCursor(Qt::PointingHandCursor);
    btn->setFocusPolicy(Qt::TabFocus);
    connect(btn, &QPushButton::clicked, this, [this, type = spec.type]() {
      options_.type = type;
      updateTypeButtons();
      emit typeChanged(type);
    });
    typeButtons_[i] = btn;
    typeLayout->addWidget(btn);
  }
  layout->addLayout(typeLayout);

  sampleAllCheck_ = new QCheckBox(QStringLiteral("对所有图层取样"), this);
  sampleAllCheck_->setObjectName(QStringLiteral("inspectorCheckBox"));
  sampleAllCheck_->setChecked(options_.sampleAllLayers);
  sampleAllCheck_->setCursor(Qt::PointingHandCursor);
  connect(sampleAllCheck_, &QCheckBox::toggled, this, [this](bool checked) {
    options_.sampleAllLayers = checked;
    emit sampleAllChanged(checked);
  });
  layout->addWidget(sampleAllCheck_);

  auto* hint = new QLabel(
      QStringLiteral(
          "直接左键涂抹污点或折痕，松手自动无痕修复；[ / ] 调节大小，Shift+[ / ] 调节硬度，支持套索选区保护。"),
      this);
  hint->setObjectName(QStringLiteral("inspectorHintLabel"));
  hint->setWordWrap(true);
  layout->addWidget(hint);

  updateTypeButtons();
}

void SpotHealingInspectorCard::setOptions(const SpotHealingUiOptions& options) {
  options_ = options;
  if (sizeSlider_ && sizeSlider_->value() != options.sizePx) {
    sizeSlider_->setValue(options.sizePx);
  }
  if (hardnessSlider_ && hardnessSlider_->value() != options.hardness) {
    hardnessSlider_->setValue(options.hardness);
  }
  if (sampleAllCheck_ && sampleAllCheck_->isChecked() != options.sampleAllLayers) {
    sampleAllCheck_->setChecked(options.sampleAllLayers);
  }
  updateTypeButtons();
}

void SpotHealingInspectorCard::updateTypeButtons() {
  for (std::size_t i = 0; i < kSpotTypeSpecs.size(); ++i) {
    if (typeButtons_[i]) {
      typeButtons_[i]->setProperty("active", options_.type == kSpotTypeSpecs[i].type);
      inspector_ui::refreshWidgetStyle(typeButtons_[i]);
    }
  }
}

}  // namespace xuandu
