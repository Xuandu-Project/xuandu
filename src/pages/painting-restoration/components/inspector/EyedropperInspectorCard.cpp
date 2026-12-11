#include "pages/painting-restoration/components/inspector/EyedropperInspectorCard.h"

#include <QButtonGroup>
#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QRadioButton>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QVBoxLayout>

#include <cmath>

#include "pages/painting-restoration/components/inspector/InspectorCardUtils.h"

namespace xuandu {

namespace {

void setSwatchBg(QFrame* frame, const QColor& col) {
  if (!frame) {
    return;
  }
  if (!col.isValid()) {
    frame->setStyleSheet(QStringLiteral("background-color: #252525; border: 1px solid #484848;"));
    return;
  }
  frame->setStyleSheet(
      QStringLiteral("background-color: %1; border: 1px solid #565656;").arg(col.name()));
}

}  // namespace

EyedropperInspectorCard::EyedropperInspectorCard(QWidget* parent) : QFrame(parent) {
  setObjectName(QStringLiteral("inspectorToolCard"));
  setMinimumWidth(0);
  setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  buildUi();
}

void EyedropperInspectorCard::buildUi() {
  auto* root = new QVBoxLayout(this);
  root->setContentsMargins(9, 9, 9, 9);
  root->setSpacing(7);

  root->addWidget(inspector_ui::createCardTitleRow(
      QStringLiteral("吸管 / 取样器"), QStringLiteral("I"), this));

  // Mode toggle
  auto* modeLbl = new QLabel(QStringLiteral("工具模式"), this);
  modeLbl->setObjectName(QStringLiteral("inspectorFieldLabel"));
  root->addWidget(modeLbl);

  liveRadio_ = new QRadioButton(QStringLiteral("吸管 (实时读数)"), this);
  liveRadio_->setObjectName(QStringLiteral("inspectorRadio"));
  pinRadio_ = new QRadioButton(QStringLiteral("颜色取样器 (钉色卡 #1~#8)"), this);
  pinRadio_->setObjectName(QStringLiteral("inspectorRadio"));
  liveRadio_->setChecked(true);

  auto* modeGroup = new QButtonGroup(this);
  modeGroup->addButton(liveRadio_, 0);
  modeGroup->addButton(pinRadio_, 1);
  connect(pinRadio_, &QRadioButton::toggled, this, [this](bool checked) {
    if (!syncingUi_) {
      emit pinModeChanged(checked);
    }
  });
  root->addWidget(liveRadio_);
  root->addWidget(pinRadio_);

  // Sample size selector
  auto* szLbl = new QLabel(QStringLiteral("取样大小"), this);
  szLbl->setObjectName(QStringLiteral("inspectorFieldLabel"));
  sampleSizeCombo_ = new QComboBox(this);
  sampleSizeCombo_->setObjectName(QStringLiteral("inspectorCalibCombo"));
  sampleSizeCombo_->setMinimumWidth(0);
  sampleSizeCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  sampleSizeCombo_->setMinimumContentsLength(6);
  sampleSizeCombo_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  sampleSizeCombo_->addItem(QStringLiteral("点样本 (1×1)"), static_cast<int>(EyedropperSampleSize::Point1x1));
  sampleSizeCombo_->addItem(QStringLiteral("3×3 平均"), static_cast<int>(EyedropperSampleSize::Average3x3));
  sampleSizeCombo_->addItem(QStringLiteral("5×5 平均 (推荐)"), static_cast<int>(EyedropperSampleSize::Average5x5));
  sampleSizeCombo_->addItem(QStringLiteral("11×11 平均"), static_cast<int>(EyedropperSampleSize::Average11x11));
  sampleSizeCombo_->setCurrentIndex(2);
  connect(sampleSizeCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this]() {
    if (!syncingUi_) {
      emit sampleSizeChanged(
          static_cast<EyedropperSampleSize>(sampleSizeCombo_->currentData().toInt()));
    }
  });
  root->addWidget(szLbl);
  root->addWidget(sampleSizeCombo_);

  // Compact live readout box
  auto* readoutBox = new QFrame(this);
  readoutBox->setObjectName(QStringLiteral("inspectorCalibReadoutBox"));
  auto* roLay = new QVBoxLayout(readoutBox);
  roLay->setContentsMargins(7, 7, 7, 7);
  roLay->setSpacing(4);

  auto* swatchRow = new QHBoxLayout();
  swatchRow->setContentsMargins(0, 0, 0, 0);
  swatchRow->setSpacing(6);
  beforeSwatch_ = new QFrame(readoutBox);
  beforeSwatch_->setFixedSize(26, 20);
  afterSwatch_ = new QFrame(readoutBox);
  afterSwatch_->setFixedSize(26, 20);
  auto* arrowLbl = new QLabel(QStringLiteral("原 → 调"), readoutBox);
  arrowLbl->setObjectName(QStringLiteral("inspectorHintLabel"));
  swatchRow->addWidget(beforeSwatch_);
  swatchRow->addWidget(afterSwatch_);
  swatchRow->addWidget(arrowLbl, 1);
  roLay->addLayout(swatchRow);

  cmykLabel_ = new QLabel(QStringLiteral("CMYK: -- / -- / -- / --"), readoutBox);
  cmykLabel_->setObjectName(QStringLiteral("inspectorCalibMonoLabel"));
  cmykLabel_->setWordWrap(true);
  hsbLabel_ = new QLabel(QStringLiteral("HSB:  --° / --% / --%"), readoutBox);
  hsbLabel_->setObjectName(QStringLiteral("inspectorCalibMonoLabel"));
  hsbLabel_->setWordWrap(true);
  rgbLabel_ = new QLabel(QStringLiteral("RGB:  --, --, --"), readoutBox);
  rgbLabel_->setObjectName(QStringLiteral("inspectorCalibMonoLabel"));
  rgbLabel_->setWordWrap(true);

  roLay->addWidget(cmykLabel_);
  roLay->addWidget(hsbLabel_);
  roLay->addWidget(rgbLabel_);
  root->addWidget(readoutBox);

  pinCountLabel_ = new QLabel(QStringLiteral("已钉色卡取样点：0 / 8"), this);
  pinCountLabel_->setObjectName(QStringLiteral("inspectorHintLabel"));
  root->addWidget(pinCountLabel_);

  auto* openBtn = new QPushButton(QStringLiteral("打开色卡校验面板"), this);
  openBtn->setObjectName(QStringLiteral("inspectorCalibPrimaryButton"));
  openBtn->setCursor(Qt::PointingHandCursor);
  openBtn->setMinimumWidth(0);
  connect(openBtn, &QPushButton::clicked, this, &EyedropperInspectorCard::openInfoPanelRequested);
  root->addWidget(openBtn);

  clearPinsBtn_ = new QPushButton(QStringLiteral("清空全部取样点"), this);
  clearPinsBtn_->setObjectName(QStringLiteral("inspectorCalibActionButton"));
  clearPinsBtn_->setCursor(Qt::PointingHandCursor);
  clearPinsBtn_->setMinimumWidth(0);
  clearPinsBtn_->setEnabled(false);
  connect(clearPinsBtn_, &QPushButton::clicked, this, &EyedropperInspectorCard::clearPinsRequested);
  root->addWidget(clearPinsBtn_);

  auto* hint = new QLabel(
      QStringLiteral("提示：Shift+点击可快速钉色卡点；拖动已有编号点可微调位置；Alt+点击可删除该点。"),
      this);
  hint->setObjectName(QStringLiteral("inspectorHintLabel"));
  hint->setWordWrap(true);
  root->addWidget(hint);

  setSwatchBg(beforeSwatch_, {});
  setSwatchBg(afterSwatch_, {});
}

void EyedropperInspectorCard::setPinMode(bool pinMode) {
  syncingUi_ = true;
  if (pinMode) {
    pinRadio_->setChecked(true);
  } else {
    liveRadio_->setChecked(true);
  }
  syncingUi_ = false;
}

void EyedropperInspectorCard::setSampleSize(EyedropperSampleSize size) {
  syncingUi_ = true;
  const int idx = sampleSizeCombo_->findData(static_cast<int>(size));
  if (idx >= 0) {
    sampleSizeCombo_->setCurrentIndex(idx);
  }
  syncingUi_ = false;
}

void EyedropperInspectorCard::setLiveReading(const SampledColorReading& reading) {
  if (!reading.valid) {
    return;
  }
  setSwatchBg(beforeSwatch_, reading.beforeRgb);
  setSwatchBg(afterSwatch_, reading.afterRgb);
  cmykLabel_->setText(QStringLiteral("CMYK: %1 / %2 / %3 / %4%")
                          .arg(std::lround(reading.afterCmyk.c))
                          .arg(std::lround(reading.afterCmyk.m))
                          .arg(std::lround(reading.afterCmyk.y))
                          .arg(std::lround(reading.afterCmyk.k)));
  hsbLabel_->setText(QStringLiteral("HSB:  %1° / %2% / %3%")
                         .arg(std::lround(reading.afterHsb.h))
                         .arg(std::lround(reading.afterHsb.s))
                         .arg(std::lround(reading.afterHsb.b)));
  rgbLabel_->setText(QStringLiteral("RGB:  %1, %2, %3")
                         .arg(reading.afterRgb.red())
                         .arg(reading.afterRgb.green())
                         .arg(reading.afterRgb.blue()));
}

void EyedropperInspectorCard::setPinCount(int count) {
  pinCountLabel_->setText(QStringLiteral("已钉色卡取样点：%1 / 8").arg(count));
  clearPinsBtn_->setEnabled(count > 0);
}

}  // namespace xuandu
