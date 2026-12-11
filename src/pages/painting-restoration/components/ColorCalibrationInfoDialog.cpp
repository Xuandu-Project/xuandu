#include "pages/painting-restoration/components/ColorCalibrationInfoDialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTableWidget>
#include <QVBoxLayout>

#include <cmath>

#include "app/AppTheme.h"

namespace xuandu {

namespace {

void paintSwatchFrame(QFrame* frame, const QColor& c) {
  if (!frame) {
    return;
  }
  const QString hex = c.isValid() ? c.name() : QStringLiteral("#262626");
  frame->setStyleSheet(
      QStringLiteral("background-color: %1; border: 1px solid #5a5a5a; border-radius: 2px;").arg(hex));
}

QIcon makeComparisonSwatchIcon(const QColor& afterCol, const QColor& targetCol, bool hasTarget) {
  QPixmap pix(36, 18);
  pix.fill(QColor(0x20, 0x20, 0x20));
  QPainter p(&pix);
  if (hasTarget && targetCol.isValid()) {
    p.fillRect(1, 1, 17, 16, afterCol.isValid() ? afterCol : QColor(0x28, 0x28, 0x28));
    p.fillRect(18, 1, 17, 16, targetCol);
    p.setPen(QColor(0x14, 0x14, 0x14));
    p.drawLine(18, 1, 18, 16);
  } else {
    p.fillRect(1, 1, 34, 16, afterCol.isValid() ? afterCol : QColor(0x28, 0x28, 0x28));
  }
  p.setPen(QColor(0x64, 0x64, 0x64));
  p.drawRect(0, 0, 35, 17);
  return QIcon(pix);
}

QString fmtCmykHsbCompact(const CmykColor& cmyk, const HsbColor& hsb) {
  return QStringLiteral("C%1 M%2 Y%3 K%4\nH%5° S%6% B%7%")
      .arg(std::lround(cmyk.c))
      .arg(std::lround(cmyk.m))
      .arg(std::lround(cmyk.y))
      .arg(std::lround(cmyk.k))
      .arg(std::lround(hsb.h))
      .arg(std::lround(hsb.s))
      .arg(std::lround(hsb.b));
}

}  // namespace

ColorCalibrationInfoDialog::ColorCalibrationInfoDialog(QWidget* parent)
    : QDialog(parent, Qt::Tool | Qt::WindowTitleHint | Qt::WindowCloseButtonHint) {
  setObjectName(QStringLiteral("colorCalibrationInfoDialog"));
  setWindowTitle(QStringLiteral("颜色信息与色卡校验（CMYK / HSB）"));
  resize(760, 490);
  setMinimumSize(620, 400);

  buildUi();
  applyStyleSheet();
}

void ColorCalibrationInfoDialog::buildUi() {
  auto* root = new QVBoxLayout(this);
  root->setContentsMargins(10, 10, 10, 10);
  root->setSpacing(8);

  // 1. Live Eyedropper Readout Panel
  auto* liveFrame = new QFrame(this);
  liveFrame->setObjectName(QStringLiteral("calibInfoCard"));
  auto* liveLay = new QVBoxLayout(liveFrame);
  liveLay->setContentsMargins(10, 8, 10, 8);
  liveLay->setSpacing(6);

  auto* liveHeader = new QHBoxLayout();
  auto* liveTitle = new QLabel(QStringLiteral("实时吸管读数（原图 → 校色后）"), liveFrame);
  liveTitle->setObjectName(QStringLiteral("calibSectionTitle"));
  iccProfileLabel_ = new QLabel(
      QStringLiteral("CMYK 配置：%1").arg(activeCmykProfileDescription()), liveFrame);
  iccProfileLabel_->setObjectName(QStringLiteral("calibMetaLabel"));
  liveHeader->addWidget(liveTitle, 1);
  liveHeader->addWidget(iccProfileLabel_, 0);
  liveLay->addLayout(liveHeader);

  auto* liveRow = new QHBoxLayout();
  liveRow->setSpacing(10);

  liveBeforeSwatch_ = new QFrame(liveFrame);
  liveBeforeSwatch_->setFixedSize(36, 36);
  liveBeforeText_ = new QLabel(
      QStringLiteral("调整前：--\nCMYK -- / HSB --"), liveFrame);
  liveBeforeText_->setObjectName(QStringLiteral("calibMonoText"));

  liveAfterSwatch_ = new QFrame(liveFrame);
  liveAfterSwatch_->setFixedSize(36, 36);
  liveAfterText_ = new QLabel(
      QStringLiteral("调整后：--\nCMYK -- / HSB --"), liveFrame);
  liveAfterText_->setObjectName(QStringLiteral("calibMonoText"));

  liveRow->addWidget(liveBeforeSwatch_);
  liveRow->addWidget(liveBeforeText_, 1);
  liveRow->addWidget(liveAfterSwatch_);
  liveRow->addWidget(liveAfterText_, 1);
  liveLay->addLayout(liveRow);
  root->addWidget(liveFrame);

  // 2. Controls Bar (Sample size, Tolerance, Pin toggle, Load Example Official Targets)
  auto* bar = new QHBoxLayout();
  bar->setSpacing(6);

  auto* szLbl = new QLabel(QStringLiteral("取样范围"), this);
  sampleSizeCombo_ = new QComboBox(this);
  sampleSizeCombo_->addItem(QStringLiteral("点样本 1×1"), static_cast<int>(EyedropperSampleSize::Point1x1));
  sampleSizeCombo_->addItem(QStringLiteral("3×3 平均"), static_cast<int>(EyedropperSampleSize::Average3x3));
  sampleSizeCombo_->addItem(QStringLiteral("5×5 平均"), static_cast<int>(EyedropperSampleSize::Average5x5));
  sampleSizeCombo_->addItem(QStringLiteral("11×11 平均"), static_cast<int>(EyedropperSampleSize::Average11x11));
  sampleSizeCombo_->setCurrentIndex(2);
  connect(sampleSizeCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this]() {
    if (!syncingUi_) {
      emit sampleSizeChanged(
          static_cast<EyedropperSampleSize>(sampleSizeCombo_->currentData().toInt()));
    }
  });

  auto* tolLbl = new QLabel(QStringLiteral("误差容限"), this);
  toleranceSpin_ = new QDoubleSpinBox(this);
  toleranceSpin_->setRange(0.5, 15.0);
  toleranceSpin_->setSingleStep(0.5);
  toleranceSpin_->setDecimals(1);
  toleranceSpin_->setValue(2.0);
  toleranceSpin_->setSuffix(QStringLiteral("%"));
  toleranceSpin_->setFixedWidth(68);
  connect(toleranceSpin_, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double v) {
    if (!syncingUi_) {
      emit tolerancePctChanged(v);
    }
  });

  pinToggleBtn_ = new QPushButton(QStringLiteral("在画布钉取样点"), this);
  pinToggleBtn_->setObjectName(QStringLiteral("calibAccentButton"));
  pinToggleBtn_->setCheckable(true);
  pinToggleBtn_->setCursor(Qt::PointingHandCursor);
  connect(pinToggleBtn_, &QPushButton::toggled, this, [this](bool checked) {
    if (!syncingUi_) {
      emit togglePinModeRequested(checked);
    }
  });

  bar->addWidget(szLbl);
  bar->addWidget(sampleSizeCombo_);
  bar->addWidget(tolLbl);
  bar->addWidget(toleranceSpin_);
  bar->addStretch(1);
  bar->addWidget(pinToggleBtn_);
  root->addLayout(bar);

  // 3. Color Card Comparison Table
  table_ = new QTableWidget(0, 6, this);
  table_->setObjectName(QStringLiteral("calibSwatchTable"));
  table_->setHorizontalHeaderLabels({
      QStringLiteral("编号 / 名称"),
      QStringLiteral("对比色块"),
      QStringLiteral("调整前 (CMYK / HSB)"),
      QStringLiteral("调整后 (CMYK / HSB)"),
      QStringLiteral("官方目标色卡"),
      QStringLiteral("误差校验"),
  });
  table_->setSelectionBehavior(QAbstractItemView::SelectRows);
  table_->setSelectionMode(QAbstractItemView::SingleSelection);
  table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  table_->verticalHeader()->setVisible(false);
  table_->verticalHeader()->setDefaultSectionSize(44);
  table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
  table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
  table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
  table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
  table_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
  table_->horizontalHeader()->setSectionResizeMode(5, QHeaderView::ResizeToContents);
  table_->setIconSize(QSize(36, 18));

  connect(table_, &QTableWidget::currentCellChanged, this, [this](int curRow, int, int, int) {
    if (syncingUi_) {
      return;
    }
    if (curRow >= 0 && curRow < static_cast<int>(rows_.size())) {
      selectedPinIndex_ = rows_[static_cast<std::size_t>(curRow)].point.index;
    } else {
      selectedPinIndex_ = -1;
    }
    loadSelectedSamplerToEditor();
  });
  root->addWidget(table_, 1);

  // 4. Target Official Swatch Editor for Selected Pin
  targetEditorBox_ = new QFrame(this);
  targetEditorBox_->setObjectName(QStringLiteral("calibInfoCard"));
  auto* edLay = new QVBoxLayout(targetEditorBox_);
  edLay->setContentsMargins(10, 8, 10, 8);
  edLay->setSpacing(6);

  auto* edTop = new QHBoxLayout();
  edTop->setSpacing(6);
  auto* nameLbl = new QLabel(QStringLiteral("色卡名称"), targetEditorBox_);
  pinLabelEdit_ = new QLineEdit(targetEditorBox_);
  pinLabelEdit_->setFixedWidth(110);
  hasTargetCheck_ = new QCheckBox(QStringLiteral("启用官方目标数值校验"), targetEditorBox_);
  useLiveAsTargetBtn_ = new QPushButton(QStringLiteral("从当前吸管填入目标"), targetEditorBox_);
  useLiveAsTargetBtn_->setCursor(Qt::PointingHandCursor);
  removePinBtn_ = new QPushButton(QStringLiteral("删除该点"), targetEditorBox_);
  removePinBtn_->setCursor(Qt::PointingHandCursor);
  clearPinsBtn_ = new QPushButton(QStringLiteral("清空全部"), targetEditorBox_);
  clearPinsBtn_->setCursor(Qt::PointingHandCursor);

  edTop->addWidget(nameLbl);
  edTop->addWidget(pinLabelEdit_);
  edTop->addWidget(hasTargetCheck_);
  edTop->addStretch(1);
  edTop->addWidget(useLiveAsTargetBtn_);
  edTop->addWidget(removePinBtn_);
  edTop->addWidget(clearPinsBtn_);
  edLay->addLayout(edTop);

  auto* spinGrid = new QGridLayout();
  spinGrid->setHorizontalSpacing(6);
  spinGrid->setVerticalSpacing(4);

  auto makeSpin = [&](int minV, int maxV, const QString& suffix) {
    auto* sp = new QSpinBox(targetEditorBox_);
    sp->setRange(minV, maxV);
    sp->setSuffix(suffix);
    sp->setFixedWidth(68);
    connect(sp, qOverload<int>(&QSpinBox::valueChanged), this, [this]() {
      if (!syncingUi_) {
        emitCurrentTargetUpdate();
      }
    });
    return sp;
  };

  targetCSpin_ = makeSpin(0, 100, QStringLiteral("%"));
  targetMSpin_ = makeSpin(0, 100, QStringLiteral("%"));
  targetYSpin_ = makeSpin(0, 100, QStringLiteral("%"));
  targetKSpin_ = makeSpin(0, 100, QStringLiteral("%"));
  targetHSpin_ = makeSpin(0, 360, QStringLiteral("°"));
  targetSSpin_ = makeSpin(0, 100, QStringLiteral("%"));
  targetBSpin_ = makeSpin(0, 100, QStringLiteral("%"));

  spinGrid->addWidget(new QLabel(QStringLiteral("目标 CMYK:"), targetEditorBox_), 0, 0);
  spinGrid->addWidget(new QLabel(QStringLiteral("C"), targetEditorBox_), 0, 1);
  spinGrid->addWidget(targetCSpin_, 0, 2);
  spinGrid->addWidget(new QLabel(QStringLiteral("M"), targetEditorBox_), 0, 3);
  spinGrid->addWidget(targetMSpin_, 0, 4);
  spinGrid->addWidget(new QLabel(QStringLiteral("Y"), targetEditorBox_), 0, 5);
  spinGrid->addWidget(targetYSpin_, 0, 6);
  spinGrid->addWidget(new QLabel(QStringLiteral("K"), targetEditorBox_), 0, 7);
  spinGrid->addWidget(targetKSpin_, 0, 8);

  spinGrid->addWidget(new QLabel(QStringLiteral("目标 HSB:"), targetEditorBox_), 1, 0);
  spinGrid->addWidget(new QLabel(QStringLiteral("H"), targetEditorBox_), 1, 1);
  spinGrid->addWidget(targetHSpin_, 1, 2);
  spinGrid->addWidget(new QLabel(QStringLiteral("S"), targetEditorBox_), 1, 3);
  spinGrid->addWidget(targetSSpin_, 1, 4);
  spinGrid->addWidget(new QLabel(QStringLiteral("B"), targetEditorBox_), 1, 5);
  spinGrid->addWidget(targetBSpin_, 1, 6);
  spinGrid->setColumnStretch(9, 1);
  edLay->addLayout(spinGrid);

  connect(pinLabelEdit_, &QLineEdit::editingFinished, this, [this]() {
    if (!syncingUi_) {
      emitCurrentTargetUpdate();
    }
  });
  connect(hasTargetCheck_, &QCheckBox::toggled, this, [this]() {
    if (!syncingUi_) {
      emitCurrentTargetUpdate();
    }
  });
  connect(useLiveAsTargetBtn_, &QPushButton::clicked, this, [this]() {
    if (!lastLiveReading_.valid || selectedPinIndex_ <= 0) {
      return;
    }
    syncingUi_ = true;
    hasTargetCheck_->setChecked(true);
    targetCSpin_->setValue(static_cast<int>(std::lround(lastLiveReading_.beforeCmyk.c)));
    targetMSpin_->setValue(static_cast<int>(std::lround(lastLiveReading_.beforeCmyk.m)));
    targetYSpin_->setValue(static_cast<int>(std::lround(lastLiveReading_.beforeCmyk.y)));
    targetKSpin_->setValue(static_cast<int>(std::lround(lastLiveReading_.beforeCmyk.k)));
    targetHSpin_->setValue(static_cast<int>(std::lround(lastLiveReading_.beforeHsb.h)));
    targetSSpin_->setValue(static_cast<int>(std::lround(lastLiveReading_.beforeHsb.s)));
    targetBSpin_->setValue(static_cast<int>(std::lround(lastLiveReading_.beforeHsb.b)));
    syncingUi_ = false;
    emitCurrentTargetUpdate();
  });
  connect(removePinBtn_, &QPushButton::clicked, this, [this]() {
    if (selectedPinIndex_ > 0) {
      emit removeSamplerRequested(selectedPinIndex_);
    }
  });
  connect(clearPinsBtn_, &QPushButton::clicked, this, &ColorCalibrationInfoDialog::clearSamplersRequested);

  root->addWidget(targetEditorBox_);

  paintSwatchFrame(liveBeforeSwatch_, {});
  paintSwatchFrame(liveAfterSwatch_, {});
  loadSelectedSamplerToEditor();
}

void ColorCalibrationInfoDialog::applyStyleSheet() {
  setStyleSheet(QStringLiteral(
      "QDialog#colorCalibrationInfoDialog { background-color: #202328; color: #e2e6ec; font-size: 12px; }"
      "QFrame#calibInfoCard { background-color: #262a31; border: 1px solid #3a404a; border-radius: 4px; }"
      "QLabel#calibSectionTitle { color: #f0f4f8; font-weight: 600; font-size: 12px; }"
      "QLabel#calibMetaLabel { color: #96a0ae; font-size: 11px; }"
      "QLabel#calibMonoText { color: #dce3ec; font-family: Consolas, 'Courier New', monospace; font-size: 11px; }"
      "QTableWidget#calibSwatchTable { background-color: #1b1e23; alternate-background-color: #21252b;"
      "  border: 1px solid #3a404a; gridline-color: #2f353f; color: #e2e6ec; font-size: 11px; }"
      "QTableWidget#calibSwatchTable::item:selected { background-color: #2c4a72; color: #ffffff; }"
      "QHeaderView::section { background-color: #282d35; color: #cfd6e0; border: 0px; border-right: 1px solid #3a404a;"
      "  border-bottom: 1px solid #3a404a; padding: 4px 6px; font-size: 11px; font-weight: 600; }"
      "QPushButton { background-color: #323741; color: #e2e6ec; border: 1px solid #484f5c; border-radius: 3px;"
      "  padding: 4px 9px; font-size: 12px; }"
      "QPushButton:hover { background-color: #3d4450; }"
      "QPushButton:disabled { color: #6e7580; background-color: #272b32; }"
      "QPushButton#calibAccentButton:checked { background-color: #2a70c9; border-color: #4a96f5; color: #ffffff; }"
      "QComboBox, QSpinBox, QDoubleSpinBox, QLineEdit { background-color: #1c2026; color: #e4e8ee;"
      "  border: 1px solid #434a57; border-radius: 3px; padding: 2px 5px; font-size: 12px; }"));
}

void ColorCalibrationInfoDialog::setLiveReading(const SampledColorReading& reading) {
  lastLiveReading_ = reading;
  if (!reading.valid) {
    return;
  }
  paintSwatchFrame(liveBeforeSwatch_, reading.beforeRgb);
  paintSwatchFrame(liveAfterSwatch_, reading.afterRgb);

  liveBeforeText_->setText(
      QStringLiteral("调整前 RGB(%1,%2,%3)  坐标(%4,%5)\nC%6 M%7 Y%8 K%9 | H%10° S%11% B%12%")
          .arg(reading.beforeRgb.red())
          .arg(reading.beforeRgb.green())
          .arg(reading.beforeRgb.blue())
          .arg(std::lround(reading.imagePos.x()))
          .arg(std::lround(reading.imagePos.y()))
          .arg(std::lround(reading.beforeCmyk.c))
          .arg(std::lround(reading.beforeCmyk.m))
          .arg(std::lround(reading.beforeCmyk.y))
          .arg(std::lround(reading.beforeCmyk.k))
          .arg(std::lround(reading.beforeHsb.h))
          .arg(std::lround(reading.beforeHsb.s))
          .arg(std::lround(reading.beforeHsb.b)));

  liveAfterText_->setText(
      QStringLiteral("调整后 RGB(%1,%2,%3)\nC%4 M%5 Y%6 K%7 | H%8° S%9% B%10%")
          .arg(reading.afterRgb.red())
          .arg(reading.afterRgb.green())
          .arg(reading.afterRgb.blue())
          .arg(std::lround(reading.afterCmyk.c))
          .arg(std::lround(reading.afterCmyk.m))
          .arg(std::lround(reading.afterCmyk.y))
          .arg(std::lround(reading.afterCmyk.k))
          .arg(std::lround(reading.afterHsb.h))
          .arg(std::lround(reading.afterHsb.s))
          .arg(std::lround(reading.afterHsb.b)));
}

void ColorCalibrationInfoDialog::setSamplers(const std::vector<SamplerRowData>& rows) {
  rows_ = rows;
  syncingUi_ = true;

  table_->setRowCount(static_cast<int>(rows_.size()));
  int selectRow = -1;
  for (int i = 0; i < static_cast<int>(rows_.size()); ++i) {
    const SamplerRowData& row = rows_[static_cast<std::size_t>(i)];
    if (row.point.index == selectedPinIndex_) {
      selectRow = i;
    }

    auto* idItem = new QTableWidgetItem(
        QStringLiteral("#%1 %2").arg(row.point.index).arg(row.point.label));
    table_->setItem(i, 0, idItem);

    auto* swatchItem = new QTableWidgetItem(
        makeComparisonSwatchIcon(
            row.reading.afterRgb, row.point.targetDisplayColor, row.point.hasTarget),
        row.point.hasTarget ? QStringLiteral("调|标") : QStringLiteral("调"));
    table_->setItem(i, 1, swatchItem);

    table_->setItem(
        i,
        2,
        new QTableWidgetItem(
            row.reading.valid ? fmtCmykHsbCompact(row.reading.beforeCmyk, row.reading.beforeHsb)
                              : QStringLiteral("--")));
    table_->setItem(
        i,
        3,
        new QTableWidgetItem(
            row.reading.valid ? fmtCmykHsbCompact(row.reading.afterCmyk, row.reading.afterHsb)
                              : QStringLiteral("--")));
    table_->setItem(
        i,
        4,
        new QTableWidgetItem(
            row.point.hasTarget ? fmtCmykHsbCompact(row.point.targetCmyk, row.point.targetHsb)
                                : QStringLiteral("未设置目标")));

    QString statusText = QStringLiteral("未校验");
    QColor statusColor(0x9a, 0xa4, 0xb2);
    if (row.point.hasTarget && row.reading.valid) {
      const double maxDelta = std::max(row.reading.maxCmykDeltaPct, row.reading.maxHsbSbDeltaPct);
      if (row.reading.withinTolerance) {
        statusText = QStringLiteral("✓ 达标\nΔ %1%").arg(maxDelta, 0, 'f', 1);
        statusColor = QColor(0x52, 0xd9, 0x82);
      } else if (maxDelta <= tolerancePct() * 2.5) {
        statusText = QStringLiteral("△ 接近\nΔ %1%").arg(maxDelta, 0, 'f', 1);
        statusColor = QColor(0xff, 0xc4, 0x4d);
      } else {
        statusText = QStringLiteral("✗ 偏色\nΔ %1%").arg(maxDelta, 0, 'f', 1);
        statusColor = QColor(0xf4, 0x6b, 0x6b);
      }
    }
    auto* errItem = new QTableWidgetItem(statusText);
    errItem->setForeground(statusColor);
    errItem->setTextAlignment(Qt::AlignCenter);
    table_->setItem(i, 5, errItem);
  }

  if (selectRow < 0 && !rows_.empty()) {
    selectRow = 0;
    selectedPinIndex_ = rows_[0].point.index;
  } else if (rows_.empty()) {
    selectedPinIndex_ = -1;
  }

  if (selectRow >= 0) {
    table_->selectRow(selectRow);
  }

  clearPinsBtn_->setEnabled(!rows_.empty());
  syncingUi_ = false;
  loadSelectedSamplerToEditor();
}

void ColorCalibrationInfoDialog::setSampleSize(EyedropperSampleSize size) {
  syncingUi_ = true;
  const int idx = sampleSizeCombo_->findData(static_cast<int>(size));
  if (idx >= 0) {
    sampleSizeCombo_->setCurrentIndex(idx);
  }
  syncingUi_ = false;
}

void ColorCalibrationInfoDialog::setPinModeActive(bool active) {
  syncingUi_ = true;
  pinToggleBtn_->setChecked(active);
  syncingUi_ = false;
}

void ColorCalibrationInfoDialog::setTolerancePct(double tolerancePct) {
  syncingUi_ = true;
  toleranceSpin_->setValue(tolerancePct);
  syncingUi_ = false;
}

double ColorCalibrationInfoDialog::tolerancePct() const {
  return toleranceSpin_ ? toleranceSpin_->value() : 2.0;
}

void ColorCalibrationInfoDialog::loadSelectedSamplerToEditor() {
  const ColorSamplerPoint* found = nullptr;
  for (const auto& r : rows_) {
    if (r.point.index == selectedPinIndex_) {
      found = &r.point;
      break;
    }
  }

  const bool hasSel = (found != nullptr);
  pinLabelEdit_->setEnabled(hasSel);
  hasTargetCheck_->setEnabled(hasSel);
  useLiveAsTargetBtn_->setEnabled(hasSel);
  removePinBtn_->setEnabled(hasSel);

  const bool enableSpins = hasSel && found->hasTarget;
  targetCSpin_->setEnabled(enableSpins);
  targetMSpin_->setEnabled(enableSpins);
  targetYSpin_->setEnabled(enableSpins);
  targetKSpin_->setEnabled(enableSpins);
  targetHSpin_->setEnabled(enableSpins);
  targetSSpin_->setEnabled(enableSpins);
  targetBSpin_->setEnabled(enableSpins);

  syncingUi_ = true;
  if (found) {
    pinLabelEdit_->setText(found->label);
    hasTargetCheck_->setChecked(found->hasTarget);
    targetCSpin_->setValue(static_cast<int>(std::lround(found->targetCmyk.c)));
    targetMSpin_->setValue(static_cast<int>(std::lround(found->targetCmyk.m)));
    targetYSpin_->setValue(static_cast<int>(std::lround(found->targetCmyk.y)));
    targetKSpin_->setValue(static_cast<int>(std::lround(found->targetCmyk.k)));
    targetHSpin_->setValue(static_cast<int>(std::lround(found->targetHsb.h)));
    targetSSpin_->setValue(static_cast<int>(std::lround(found->targetHsb.s)));
    targetBSpin_->setValue(static_cast<int>(std::lround(found->targetHsb.b)));
  } else {
    pinLabelEdit_->clear();
    hasTargetCheck_->setChecked(false);
  }
  syncingUi_ = false;
}

void ColorCalibrationInfoDialog::emitCurrentTargetUpdate() {
  if (selectedPinIndex_ <= 0) {
    return;
  }
  const bool hasTarget = hasTargetCheck_->isChecked();
  targetCSpin_->setEnabled(hasTarget);
  targetMSpin_->setEnabled(hasTarget);
  targetYSpin_->setEnabled(hasTarget);
  targetKSpin_->setEnabled(hasTarget);
  targetHSpin_->setEnabled(hasTarget);
  targetSSpin_->setEnabled(hasTarget);
  targetBSpin_->setEnabled(hasTarget);

  CmykColor cmyk{
      static_cast<double>(targetCSpin_->value()),
      static_cast<double>(targetMSpin_->value()),
      static_cast<double>(targetYSpin_->value()),
      static_cast<double>(targetKSpin_->value()),
  };
  HsbColor hsb{
      static_cast<double>(targetHSpin_->value()),
      static_cast<double>(targetSSpin_->value()),
      static_cast<double>(targetBSpin_->value()),
  };
  const QColor disp = hsbToRgb(hsb);
  emit samplerTargetUpdated(selectedPinIndex_, pinLabelEdit_->text(), hasTarget, cmyk, hsb, disp);
}

}  // namespace xuandu
