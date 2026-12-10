#include "pages/painting-restoration/components/inspector/CloneStampInspectorCard.h"

#include <QCheckBox>
#include <QGridLayout>
#include <QLabel>
#include <QPushButton>
#include <QSlider>
#include <QVBoxLayout>

#include <array>

#include "pages/painting-restoration/components/inspector/InspectorCardUtils.h"

namespace xuandu {

namespace {

struct CloneSampleSpec {
  CloneSampleMode mode;
  const char16_t* label;
};

constexpr std::array<CloneSampleSpec, 2> kCloneSampleSpecs = {{
    {CloneSampleMode::CurrentLayer, u"当前图层"},
    {CloneSampleMode::AllLayers, u"所有图层"},
}};

}  // namespace

CloneStampInspectorCard::CloneStampInspectorCard(QWidget* parent) : QFrame(parent) {
  setObjectName(QStringLiteral("toolPropsCard"));
  setAccessibleName(QStringLiteral("仿制图章选项"));

  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(7, 7, 7, 7);
  layout->setSpacing(7);

  layout->addWidget(
      inspector_ui::createCardTitleRow(QStringLiteral("仿制图章"), QStringLiteral("S"), this));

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

  layout->addWidget(inspector_ui::createSliderField(
      QStringLiteral("不透明度"),
      1,
      100,
      options_.opacity,
      QStringLiteral("%"),
      this,
      [this](int value) {
        options_.opacity = value;
        emit opacityChanged(value);
      },
      &opacitySlider_));

  layout->addWidget(inspector_ui::createSliderField(
      QStringLiteral("流量"),
      1,
      100,
      options_.flow,
      QStringLiteral("%"),
      this,
      [this](int value) {
        options_.flow = value;
        emit flowChanged(value);
      },
      &flowSlider_));

  alignedCheck_ = new QCheckBox(QStringLiteral("对齐"), this);
  alignedCheck_->setObjectName(QStringLiteral("inspectorCheckBox"));
  alignedCheck_->setChecked(options_.aligned);
  alignedCheck_->setCursor(Qt::PointingHandCursor);
  connect(alignedCheck_, &QCheckBox::toggled, this, [this](bool checked) {
    options_.aligned = checked;
    emit alignedChanged(checked);
  });
  layout->addWidget(alignedCheck_);

  auto* sampleLabel = new QLabel(QStringLiteral("样本"), this);
  sampleLabel->setObjectName(QStringLiteral("inspectorFieldLabel"));
  layout->addWidget(sampleLabel);

  auto* sampleGrid = new QGridLayout();
  sampleGrid->setContentsMargins(0, 0, 0, 0);
  sampleGrid->setSpacing(4);
  for (std::size_t i = 0; i < kCloneSampleSpecs.size(); ++i) {
    const auto& spec = kCloneSampleSpecs[i];
    auto* btn = new QPushButton(QString::fromUtf16(spec.label), this);
    btn->setObjectName(QStringLiteral("inspectorModeButton"));
    btn->setCursor(Qt::PointingHandCursor);
    btn->setFocusPolicy(Qt::TabFocus);
    connect(btn, &QPushButton::clicked, this, [this, mode = spec.mode]() {
      options_.sampleMode = mode;
      updateSampleButtons();
      emit sampleModeChanged(mode);
    });
    sampleButtons_[i] = btn;
    sampleGrid->addWidget(btn, 0, static_cast<int>(i));
  }
  layout->addLayout(sampleGrid);

  statusBox_ = new QLabel(QStringLiteral("未定义源点"), this);
  statusBox_->setObjectName(QStringLiteral("cloneStatusBox"));
  layout->addWidget(statusBox_);

  noticeLabel_ = new QLabel(this);
  noticeLabel_->setObjectName(QStringLiteral("cloneNoticeBox"));
  noticeLabel_->setWordWrap(true);
  noticeLabel_->hide();
  layout->addWidget(noticeLabel_);

  auto* hint = new QLabel(
      QStringLiteral(
          "按住 Alt 点击画布取样，左键涂抹仿制，[ / ] 调节大小，Shift+[ / ] 调节硬度，空格拖动画布。"),
      this);
  hint->setObjectName(QStringLiteral("inspectorHintLabel"));
  hint->setWordWrap(true);
  layout->addWidget(hint);

  updateSampleButtons();
}

void CloneStampInspectorCard::setOptions(const CloneStampUiOptions& options) {
  options_ = options;
  if (sizeSlider_ && sizeSlider_->value() != options.sizePx) {
    sizeSlider_->setValue(options.sizePx);
  }
  if (hardnessSlider_ && hardnessSlider_->value() != options.hardness) {
    hardnessSlider_->setValue(options.hardness);
  }
  if (opacitySlider_ && opacitySlider_->value() != options.opacity) {
    opacitySlider_->setValue(options.opacity);
  }
  if (flowSlider_ && flowSlider_->value() != options.flow) {
    flowSlider_->setValue(options.flow);
  }
  if (alignedCheck_ && alignedCheck_->isChecked() != options.aligned) {
    alignedCheck_->setChecked(options.aligned);
  }
  updateSampleButtons();
}

void CloneStampInspectorCard::setSamplePoint(std::optional<QPoint> samplePoint) {
  if (!statusBox_) {
    return;
  }
  if (samplePoint.has_value()) {
    statusBox_->setText(
        QStringLiteral("已定义源点：(%1, %2)").arg(samplePoint->x()).arg(samplePoint->y()));
  } else {
    statusBox_->setText(QStringLiteral("未定义源点"));
  }
}

void CloneStampInspectorCard::setNotice(const QString& notice) {
  if (!noticeLabel_) {
    return;
  }
  noticeLabel_->setText(notice);
  noticeLabel_->setVisible(!notice.isEmpty());
}

void CloneStampInspectorCard::updateSampleButtons() {
  for (std::size_t i = 0; i < kCloneSampleSpecs.size(); ++i) {
    if (sampleButtons_[i]) {
      sampleButtons_[i]->setProperty("active", options_.sampleMode == kCloneSampleSpecs[i].mode);
      inspector_ui::refreshWidgetStyle(sampleButtons_[i]);
    }
  }
}

}  // namespace xuandu
