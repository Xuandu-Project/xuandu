#include "pages/painting-restoration/components/inspector/ColorCalibrationInspectorCard.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QRadioButton>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QVBoxLayout>

#include <algorithm>

#include "pages/painting-restoration/components/CurveEditorWidget.h"
#include "pages/painting-restoration/components/inspector/InspectorCardUtils.h"

namespace xuandu {

namespace {

QPushButton* makeCompactButton(
    const QString& text,
    const QString& objectName,
    QWidget* parent) {
  auto* btn = new QPushButton(text, parent);
  btn->setObjectName(objectName);
  btn->setCursor(Qt::PointingHandCursor);
  btn->setFocusPolicy(Qt::TabFocus);
  btn->setMinimumWidth(0);
  btn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  return btn;
}

void configureCompactCombo(QComboBox* combo) {
  combo->setMinimumWidth(0);
  combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  combo->setMinimumContentsLength(6);
  combo->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
}

struct SliderSpinRow {
  QWidget* container = nullptr;
  QSlider* slider = nullptr;
  QSpinBox* spin = nullptr;
};

SliderSpinRow makeSliderSpinRow(
    const QString& labelText,
    int minVal,
    int maxVal,
    const QString& suffix,
    QWidget* parent) {
  SliderSpinRow row;
  row.container = new QWidget(parent);
  row.container->setMinimumWidth(0);
  auto* v = new QVBoxLayout(row.container);
  v->setContentsMargins(0, 0, 0, 0);
  v->setSpacing(2);

  auto* top = new QHBoxLayout();
  top->setContentsMargins(0, 0, 0, 0);
  top->setSpacing(4);

  auto* lbl = new QLabel(labelText, row.container);
  lbl->setObjectName(QStringLiteral("inspectorFieldLabel"));
  lbl->setMinimumWidth(0);

  row.spin = new QSpinBox(row.container);
  row.spin->setObjectName(QStringLiteral("inspectorCalibSpinBox"));
  row.spin->setRange(minVal, maxVal);
  row.spin->setSuffix(suffix);
  row.spin->setFixedWidth(68);
  row.spin->setAlignment(Qt::AlignRight | Qt::AlignVCenter);

  top->addWidget(lbl, 1);
  top->addWidget(row.spin, 0);

  row.slider = new QSlider(Qt::Horizontal, row.container);
  row.slider->setObjectName(QStringLiteral("inspectorSlider"));
  row.slider->setRange(minVal, maxVal);
  row.slider->setMinimumWidth(0);

  v->addLayout(top);
  v->addWidget(row.slider);
  return row;
}

}  // namespace

ColorCalibrationInspectorCard::ColorCalibrationInspectorCard(QWidget* parent) : QFrame(parent) {
  setObjectName(QStringLiteral("inspectorToolCard"));
  setMinimumWidth(0);
  setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  buildUi();
}

void ColorCalibrationInspectorCard::buildUi() {
  auto* root = new QVBoxLayout(this);
  root->setContentsMargins(9, 9, 9, 9);
  root->setSpacing(7);

  root->addWidget(inspector_ui::createCardTitleRow(
      QStringLiteral("手动校色"), QStringLiteral("PS"), this));

  // Top utility bar: Preview toggle + Color Card Info Panel + Pin Swatch toggle
  auto* topBar = new QHBoxLayout();
  topBar->setContentsMargins(0, 0, 0, 0);
  topBar->setSpacing(4);

  previewCheck_ = new QCheckBox(QStringLiteral("预览"), this);
  previewCheck_->setObjectName(QStringLiteral("inspectorCheckBox"));
  previewCheck_->setChecked(true);
  previewCheck_->setToolTip(QStringLiteral("勾选实时查看校色效果，取消勾选快速对比原图"));
  connect(previewCheck_, &QCheckBox::toggled, this, [this](bool checked) {
    if (syncingUi_) {
      return;
    }
    stack_.previewEnabled = checked;
    emit previewEnabledChanged(checked);
  });

  infoPanelBtn_ = makeCompactButton(
      QStringLiteral("色卡校验面板"), QStringLiteral("inspectorCalibToolButton"), this);
  infoPanelBtn_->setToolTip(QStringLiteral("打开颜色信息与色卡 CMYK/HSB 误差校验浮窗"));
  connect(infoPanelBtn_, &QPushButton::clicked, this, &ColorCalibrationInspectorCard::openInfoPanelRequested);

  pinModeBtn_ = makeCompactButton(
      QStringLiteral("钉色卡点"), QStringLiteral("inspectorCalibToolButton"), this);
  pinModeBtn_->setCheckable(true);
  pinModeBtn_->setToolTip(QStringLiteral("开启后在画布色卡上点击即可放置固定取样点 #1~#8"));
  connect(pinModeBtn_, &QPushButton::toggled, this, [this](bool checked) {
    if (syncingUi_) {
      return;
    }
    emit togglePinModeRequested(checked);
  });

  topBar->addWidget(previewCheck_, 0);
  topBar->addWidget(infoPanelBtn_, 1);
  topBar->addWidget(pinModeBtn_, 1);
  root->addLayout(topBar);

  // Non-destructive Adjustment Layer Stack section
  buildStackSection(this);

  // Active layer parameter editor stack
  editorStack_ = new QStackedWidget(this);
  editorStack_->setObjectName(QStringLiteral("inspectorCalibEditorStack"));
  editorStack_->setMinimumWidth(0);

  auto* emptyPage = new QWidget(editorStack_);
  auto* emptyLay = new QVBoxLayout(emptyPage);
  emptyLay->setContentsMargins(4, 10, 4, 10);
  auto* emptyLbl = new QLabel(
      QStringLiteral("请点击上方按钮新建调整图层，或点击「标准组」一键创建 PS 校色流程（曲线 + 亮度 + 色相/饱和度 + 可选颜色）。"),
      emptyPage);
  emptyLbl->setObjectName(QStringLiteral("inspectorHintLabel"));
  emptyLbl->setWordWrap(true);
  emptyLay->addWidget(emptyLbl);
  emptyLay->addStretch(1);
  editorStack_->addWidget(emptyPage);  // index 0

  buildBrightnessEditor();     // index 1
  buildCurvesEditor();         // index 2
  buildHueSatEditor();         // index 3
  buildSelectiveColorEditor(); // index 4
  root->addWidget(editorStack_);

  // Preset Save / Load row
  auto* presetRow = new QHBoxLayout();
  presetRow->setContentsMargins(0, 0, 0, 0);
  presetRow->setSpacing(4);
  auto* savePresetBtn = makeCompactButton(
      QStringLiteral("保存预设"), QStringLiteral("inspectorCalibActionButton"), this);
  auto* loadPresetBtn = makeCompactButton(
      QStringLiteral("加载预设"), QStringLiteral("inspectorCalibActionButton"), this);
  connect(savePresetBtn, &QPushButton::clicked, this, &ColorCalibrationInspectorCard::savePresetRequested);
  connect(loadPresetBtn, &QPushButton::clicked, this, &ColorCalibrationInspectorCard::loadPresetRequested);
  presetRow->addWidget(savePresetBtn, 1);
  presetRow->addWidget(loadPresetBtn, 1);
  root->addLayout(presetRow);

  // Primary bake + Clear all row
  auto* applyRow = new QHBoxLayout();
  applyRow->setContentsMargins(0, 0, 0, 0);
  applyRow->setSpacing(4);
  bakeBtn_ = makeCompactButton(
      QStringLiteral("合并应用到图层"), QStringLiteral("inspectorCalibPrimaryButton"), this);
  bakeBtn_->setToolTip(QStringLiteral("将上方全部非破坏性调整图层合并写入当前图像图层（支持 Ctrl+Z 撤销）"));
  connect(bakeBtn_, &QPushButton::clicked, this, &ColorCalibrationInspectorCard::bakeAdjustmentsRequested);

  clearAllBtn_ = makeCompactButton(
      QStringLiteral("清空"), QStringLiteral("inspectorCalibActionButton"), this);
  clearAllBtn_->setFixedWidth(54);
  connect(clearAllBtn_, &QPushButton::clicked, this, &ColorCalibrationInspectorCard::clearAllAdjustmentsRequested);

  applyRow->addWidget(bakeBtn_, 1);
  applyRow->addWidget(clearAllBtn_, 0);
  root->addLayout(applyRow);
}

void ColorCalibrationInspectorCard::buildStackSection(QWidget* parent) {
  auto* root = qobject_cast<QVBoxLayout*>(parent->layout());

  auto* stackLbl = new QLabel(QStringLiteral("非破坏性调整图层"), parent);
  stackLbl->setObjectName(QStringLiteral("inspectorFieldLabel"));
  root->addWidget(stackLbl);

  // Quick-add grid: 5 compact buttons (4 types + 1-click standard PS calibration group)
  auto* addGrid = new QGridLayout();
  addGrid->setContentsMargins(0, 0, 0, 0);
  addGrid->setHorizontalSpacing(4);
  addGrid->setVerticalSpacing(4);

  auto* addBcBtn = makeCompactButton(QStringLiteral("+ 亮度"), QStringLiteral("inspectorCalibAddButton"), parent);
  auto* addCrvBtn = makeCompactButton(QStringLiteral("+ 曲线"), QStringLiteral("inspectorCalibAddButton"), parent);
  auto* addHsBtn = makeCompactButton(QStringLiteral("+ 色相"), QStringLiteral("inspectorCalibAddButton"), parent);
  auto* addScBtn = makeCompactButton(QStringLiteral("+ 可选色"), QStringLiteral("inspectorCalibAddButton"), parent);
  auto* stdBtn = makeCompactButton(QStringLiteral("一键标准校色组"), QStringLiteral("inspectorCalibToolButton"), parent);

  connect(addBcBtn, &QPushButton::clicked, this, [this]() {
    emit addAdjustmentLayerRequested(ColorAdjustmentType::BrightnessContrast);
  });
  connect(addCrvBtn, &QPushButton::clicked, this, [this]() {
    emit addAdjustmentLayerRequested(ColorAdjustmentType::Curves);
  });
  connect(addHsBtn, &QPushButton::clicked, this, [this]() {
    emit addAdjustmentLayerRequested(ColorAdjustmentType::HueSaturation);
  });
  connect(addScBtn, &QPushButton::clicked, this, [this]() {
    emit addAdjustmentLayerRequested(ColorAdjustmentType::SelectiveColor);
  });
  connect(stdBtn, &QPushButton::clicked, this, &ColorCalibrationInspectorCard::createStandardStackRequested);

  addGrid->addWidget(addBcBtn, 0, 0);
  addGrid->addWidget(addCrvBtn, 0, 1);
  addGrid->addWidget(addHsBtn, 1, 0);
  addGrid->addWidget(addScBtn, 1, 1);
  addGrid->addWidget(stdBtn, 2, 0, 1, 2);
  root->addLayout(addGrid);

  layerList_ = new QListWidget(parent);
  layerList_->setObjectName(QStringLiteral("inspectorCalibLayerList"));
  layerList_->setFixedHeight(106);
  layerList_->setMinimumWidth(0);
  layerList_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  layerList_->setSelectionMode(QAbstractItemView::SingleSelection);

  connect(layerList_, &QListWidget::currentRowChanged, this, [this](int row) {
    if (syncingUi_) {
      return;
    }
    if (row >= 0 && row < layerList_->count()) {
      selectedLayerId_ = layerList_->item(row)->data(Qt::UserRole).toString();
    } else {
      selectedLayerId_.clear();
    }
    loadSelectedLayerIntoEditor();
  });

  connect(layerList_, &QListWidget::itemChanged, this, [this](QListWidgetItem* item) {
    if (syncingUi_ || !item) {
      return;
    }
    const QString id = item->data(Qt::UserRole).toString();
    const bool enabled = (item->checkState() == Qt::Checked);
    emit adjustmentLayerEnabledChanged(id, enabled);
  });
  root->addWidget(layerList_);

  // Stack order + delete + opacity row
  auto* stackCtrl = new QHBoxLayout();
  stackCtrl->setContentsMargins(0, 0, 0, 0);
  stackCtrl->setSpacing(4);

  moveUpBtn_ = makeCompactButton(QStringLiteral("上移"), QStringLiteral("inspectorCalibActionButton"), parent);
  moveDownBtn_ = makeCompactButton(QStringLiteral("下移"), QStringLiteral("inspectorCalibActionButton"), parent);
  deleteLayerBtn_ = makeCompactButton(QStringLiteral("删除"), QStringLiteral("inspectorCalibActionButton"), parent);

  connect(moveUpBtn_, &QPushButton::clicked, this, [this]() {
    if (!selectedLayerId_.isEmpty()) {
      // Displayed top-to-bottom (reversed), so visual "Up" moves layer later (+1) in evaluation order
      emit adjustmentLayerMoveRequested(selectedLayerId_, +1);
    }
  });
  connect(moveDownBtn_, &QPushButton::clicked, this, [this]() {
    if (!selectedLayerId_.isEmpty()) {
      emit adjustmentLayerMoveRequested(selectedLayerId_, -1);
    }
  });
  connect(deleteLayerBtn_, &QPushButton::clicked, this, [this]() {
    if (!selectedLayerId_.isEmpty()) {
      emit adjustmentLayerDeleteRequested(selectedLayerId_);
    }
  });

  stackCtrl->addWidget(moveUpBtn_, 1);
  stackCtrl->addWidget(moveDownBtn_, 1);
  stackCtrl->addWidget(deleteLayerBtn_, 1);
  root->addLayout(stackCtrl);

  // Layer opacity row
  auto* opRow = new QHBoxLayout();
  opRow->setContentsMargins(0, 0, 0, 0);
  opRow->setSpacing(6);
  auto* opLbl = new QLabel(QStringLiteral("不透明度"), parent);
  opLbl->setObjectName(QStringLiteral("inspectorFieldLabel"));
  opacitySlider_ = new QSlider(Qt::Horizontal, parent);
  opacitySlider_->setObjectName(QStringLiteral("inspectorSlider"));
  opacitySlider_->setRange(0, 100);
  opacitySlider_->setValue(100);
  opacitySlider_->setMinimumWidth(0);
  opacityValueLabel_ = new QLabel(QStringLiteral("100%"), parent);
  opacityValueLabel_->setObjectName(QStringLiteral("inspectorValueLabel"));
  opacityValueLabel_->setFixedWidth(36);
  opacityValueLabel_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);

  connect(opacitySlider_, &QSlider::sliderPressed, this, [this]() { beginInteractiveEdit(); });
  connect(opacitySlider_, &QSlider::valueChanged, this, [this](int val) {
    opacityValueLabel_->setText(QStringLiteral("%1%").arg(val));
    if (syncingUi_) {
      return;
    }
    if (!editBaseline_.has_value()) {
      beginInteractiveEdit();
    }
    if (auto* layer = findLayerMutable(selectedLayerId_)) {
      layer->opacity = val;
      emitLiveLayerPreview();
      if (!opacitySlider_->isSliderDown()) {
        commitInteractiveEdit(QStringLiteral("调整图层不透明度"));
      }
    }
  });
  connect(opacitySlider_, &QSlider::sliderReleased, this, [this]() {
    commitInteractiveEdit(QStringLiteral("调整图层不透明度"));
  });

  opRow->addWidget(opLbl, 0);
  opRow->addWidget(opacitySlider_, 1);
  opRow->addWidget(opacityValueLabel_, 0);
  root->addLayout(opRow);
}

void ColorCalibrationInspectorCard::buildBrightnessEditor() {
  auto* page = new QWidget(editorStack_);
  page->setMinimumWidth(0);
  auto* lay = new QVBoxLayout(page);
  lay->setContentsMargins(0, 4, 0, 0);
  lay->setSpacing(6);

  auto bRow = makeSliderSpinRow(QStringLiteral("亮度"), -150, 150, {}, page);
  bcBrightnessSlider_ = bRow.slider;
  bcBrightnessSpin_ = bRow.spin;

  auto cRow = makeSliderSpinRow(QStringLiteral("对比度"), -50, 100, {}, page);
  bcContrastSlider_ = cRow.slider;
  bcContrastSpin_ = cRow.spin;

  bcLegacyCheck_ = new QCheckBox(QStringLiteral("使用旧版 (线性算法)"), page);
  bcLegacyCheck_->setObjectName(QStringLiteral("inspectorCheckBox"));

  auto* resetBtn = makeCompactButton(
      QStringLiteral("重置亮度/对比度"), QStringLiteral("inspectorCalibActionButton"), page);

  auto bindSliderSpin = [this](QSlider* slider, QSpinBox* spin, auto setter, const QString& label) {
    connect(slider, &QSlider::sliderPressed, this, [this]() { beginInteractiveEdit(); });
    connect(slider, &QSlider::valueChanged, this, [this, spin, setter, label, slider](int v) {
      if (syncingUi_) {
        return;
      }
      {
        QSignalBlocker b(spin);
        spin->setValue(v);
      }
      if (!editBaseline_.has_value()) {
        beginInteractiveEdit();
      }
      if (auto* layer = findLayerMutable(selectedLayerId_)) {
        setter(layer->brightnessContrast, v);
        emitLiveLayerPreview();
        if (!slider->isSliderDown()) {
          commitInteractiveEdit(label);
        }
      }
    });
    connect(slider, &QSlider::sliderReleased, this, [this, label]() {
      commitInteractiveEdit(label);
    });
    connect(spin, qOverload<int>(&QSpinBox::valueChanged), this, [this, slider, setter, label](int v) {
      if (syncingUi_) {
        return;
      }
      {
        QSignalBlocker b(slider);
        slider->setValue(v);
      }
      beginInteractiveEdit();
      if (auto* layer = findLayerMutable(selectedLayerId_)) {
        setter(layer->brightnessContrast, v);
        emitLiveLayerPreview();
        commitInteractiveEdit(label);
      }
    });
  };

  bindSliderSpin(
      bcBrightnessSlider_,
      bcBrightnessSpin_,
      [](BrightnessContrastParams& p, int v) { p.brightness = v; },
      QStringLiteral("调整亮度"));
  bindSliderSpin(
      bcContrastSlider_,
      bcContrastSpin_,
      [](BrightnessContrastParams& p, int v) { p.contrast = v; },
      QStringLiteral("调整对比度"));

  connect(bcLegacyCheck_, &QCheckBox::toggled, this, [this](bool checked) {
    if (syncingUi_) {
      return;
    }
    beginInteractiveEdit();
    if (auto* layer = findLayerMutable(selectedLayerId_)) {
      layer->brightnessContrast.useLegacy = checked;
      emitLiveLayerPreview();
      commitInteractiveEdit(QStringLiteral("切换亮度对比度模式"));
    }
  });

  connect(resetBtn, &QPushButton::clicked, this, [this]() {
    beginInteractiveEdit();
    if (auto* layer = findLayerMutable(selectedLayerId_)) {
      layer->brightnessContrast = BrightnessContrastParams{};
      loadSelectedLayerIntoEditor();
      emitLiveLayerPreview();
      commitInteractiveEdit(QStringLiteral("重置亮度/对比度"));
    }
  });

  lay->addWidget(bRow.container);
  lay->addWidget(cRow.container);
  lay->addWidget(bcLegacyCheck_);
  lay->addWidget(resetBtn);
  lay->addStretch(1);
  editorStack_->addWidget(page);
}

void ColorCalibrationInspectorCard::buildCurvesEditor() {
  auto* page = new QWidget(editorStack_);
  page->setMinimumWidth(0);
  auto* lay = new QVBoxLayout(page);
  lay->setContentsMargins(0, 4, 0, 0);
  lay->setSpacing(6);

  auto* chRow = new QHBoxLayout();
  chRow->setContentsMargins(0, 0, 0, 0);
  chRow->setSpacing(6);
  auto* chLbl = new QLabel(QStringLiteral("通道"), page);
  chLbl->setObjectName(QStringLiteral("inspectorFieldLabel"));
  curveChannelCombo_ = new QComboBox(page);
  curveChannelCombo_->setObjectName(QStringLiteral("inspectorCalibCombo"));
  configureCompactCombo(curveChannelCombo_);
  curveChannelCombo_->addItem(QStringLiteral("RGB (复合)"), static_cast<int>(CurveChannel::Rgb));
  curveChannelCombo_->addItem(QStringLiteral("红 (Red)"), static_cast<int>(CurveChannel::Red));
  curveChannelCombo_->addItem(QStringLiteral("绿 (Green)"), static_cast<int>(CurveChannel::Green));
  curveChannelCombo_->addItem(QStringLiteral("蓝 (Blue)"), static_cast<int>(CurveChannel::Blue));
  chRow->addWidget(chLbl, 0);
  chRow->addWidget(curveChannelCombo_, 1);
  lay->addLayout(chRow);

  curveEditor_ = new CurveEditorWidget(page);
  lay->addWidget(curveEditor_);

  // Exact Input / Output spinboxes (allows typing Output=10 on black point directly!)
  auto* ioRow = new QHBoxLayout();
  ioRow->setContentsMargins(0, 0, 0, 0);
  ioRow->setSpacing(4);
  auto* inLbl = new QLabel(QStringLiteral("输入"), page);
  inLbl->setObjectName(QStringLiteral("inspectorFieldLabel"));
  curveInputSpin_ = new QSpinBox(page);
  curveInputSpin_->setObjectName(QStringLiteral("inspectorCalibSpinBox"));
  curveInputSpin_->setRange(0, 255);
  auto* outLbl = new QLabel(QStringLiteral("输出"), page);
  outLbl->setObjectName(QStringLiteral("inspectorFieldLabel"));
  curveOutputSpin_ = new QSpinBox(page);
  curveOutputSpin_->setObjectName(QStringLiteral("inspectorCalibSpinBox"));
  curveOutputSpin_->setRange(0, 255);

  ioRow->addWidget(inLbl, 0);
  ioRow->addWidget(curveInputSpin_, 1);
  ioRow->addWidget(outLbl, 0);
  ioRow->addWidget(curveOutputSpin_, 1);
  lay->addLayout(ioRow);

  auto* btnRow = new QHBoxLayout();
  btnRow->setContentsMargins(0, 0, 0, 0);
  btnRow->setSpacing(4);
  curveDeletePtBtn_ = makeCompactButton(
      QStringLiteral("删控制点"), QStringLiteral("inspectorCalibActionButton"), page);
  auto* resetChBtn = makeCompactButton(
      QStringLiteral("重置曲线"), QStringLiteral("inspectorCalibActionButton"), page);
  btnRow->addWidget(curveDeletePtBtn_, 1);
  btnRow->addWidget(resetChBtn, 1);
  lay->addLayout(btnRow);

  auto currentChannel = [this]() -> CurveChannel {
    return static_cast<CurveChannel>(curveChannelCombo_->currentData().toInt());
  };

  connect(curveChannelCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this]() {
    if (!syncingUi_) {
      syncCurveControlsFromLayer();
    }
  });

  connect(
      curveEditor_,
      &CurveEditorWidget::selectedPointChanged,
      this,
      [this](int /*idx*/, int x, int y, bool canDel) {
        QSignalBlocker b1(curveInputSpin_);
        QSignalBlocker b2(curveOutputSpin_);
        curveInputSpin_->setValue(x);
        curveOutputSpin_->setValue(y);
        curveDeletePtBtn_->setEnabled(canDel);
      });

  connect(
      curveEditor_,
      &CurveEditorWidget::pointsPreviewChanged,
      this,
      [this, currentChannel](const std::vector<CurvePoint>& pts) {
        if (syncingUi_) {
          return;
        }
        if (auto* layer = findLayerMutable(selectedLayerId_)) {
          layer->curves.points(currentChannel()) = pts;
          emitLiveLayerPreview();
        }
      });

  connect(
      curveEditor_,
      &CurveEditorWidget::pointsCommitted,
      this,
      [this, currentChannel](
          const std::vector<CurvePoint>& beforePts, const std::vector<CurvePoint>& afterPts) {
        if (syncingUi_) {
          return;
        }
        if (const auto* layer = findLayer(selectedLayerId_)) {
          ColorAdjustmentLayer before = *layer;
          before.curves.points(currentChannel()) = beforePts;
          ColorAdjustmentLayer after = *layer;
          after.curves.points(currentChannel()) = afterPts;
          emit adjustmentLayerCommitted(before, after, QStringLiteral("调整曲线"));
        }
      });

  connect(curveInputSpin_, qOverload<int>(&QSpinBox::valueChanged), this, [this](int x) {
    if (syncingUi_) {
      return;
    }
    curveEditor_->setSelectedPointCoords(x, curveOutputSpin_->value(), true);
  });
  connect(curveOutputSpin_, qOverload<int>(&QSpinBox::valueChanged), this, [this](int y) {
    if (syncingUi_) {
      return;
    }
    curveEditor_->setSelectedPointCoords(curveInputSpin_->value(), y, true);
  });

  connect(curveDeletePtBtn_, &QPushButton::clicked, this, [this]() {
    curveEditor_->removeSelectedPoint();
  });

  connect(resetChBtn, &QPushButton::clicked, this, [this, currentChannel]() {
    beginInteractiveEdit();
    if (auto* layer = findLayerMutable(selectedLayerId_)) {
      layer->curves.points(currentChannel()) = {{0, 0}, {255, 255}};
      syncCurveControlsFromLayer();
      emitLiveLayerPreview();
      commitInteractiveEdit(QStringLiteral("重置曲线通道"));
    }
  });

  lay->addStretch(1);
  editorStack_->addWidget(page);
}

void ColorCalibrationInspectorCard::buildHueSatEditor() {
  auto* page = new QWidget(editorStack_);
  page->setMinimumWidth(0);
  auto* lay = new QVBoxLayout(page);
  lay->setContentsMargins(0, 4, 0, 0);
  lay->setSpacing(6);

  auto* chRow = new QHBoxLayout();
  chRow->setContentsMargins(0, 0, 0, 0);
  chRow->setSpacing(6);
  auto* chLbl = new QLabel(QStringLiteral("颜色"), page);
  chLbl->setObjectName(QStringLiteral("inspectorFieldLabel"));
  hsChannelCombo_ = new QComboBox(page);
  hsChannelCombo_->setObjectName(QStringLiteral("inspectorCalibCombo"));
  configureCompactCombo(hsChannelCombo_);
  for (int i = 0; i < 7; ++i) {
    const auto ch = static_cast<HueSatChannel>(i);
    hsChannelCombo_->addItem(hueSatChannelName(ch), i);
  }
  chRow->addWidget(chLbl, 0);
  chRow->addWidget(hsChannelCombo_, 1);
  lay->addLayout(chRow);

  auto hRow = makeSliderSpinRow(QStringLiteral("色相"), -180, 180, QStringLiteral("°"), page);
  hsHueSlider_ = hRow.slider;
  hsHueSpin_ = hRow.spin;

  auto sRow = makeSliderSpinRow(QStringLiteral("饱和度"), -100, 100, {}, page);
  hsSatSlider_ = sRow.slider;
  hsSatSpin_ = sRow.spin;

  auto lRow = makeSliderSpinRow(QStringLiteral("明度"), -100, 100, {}, page);
  hsLightSlider_ = lRow.slider;
  hsLightSpin_ = lRow.spin;

  auto* resetBtn = makeCompactButton(
      QStringLiteral("重置当前色系"), QStringLiteral("inspectorCalibActionButton"), page);

  auto currentCh = [this]() -> HueSatChannel {
    return static_cast<HueSatChannel>(hsChannelCombo_->currentData().toInt());
  };

  connect(hsChannelCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this]() {
    if (!syncingUi_) {
      syncHueSatControlsFromLayer();
    }
  });

  auto bindHs = [this, currentCh](QSlider* slider, QSpinBox* spin, auto setter, const QString& label) {
    connect(slider, &QSlider::sliderPressed, this, [this]() { beginInteractiveEdit(); });
    connect(slider, &QSlider::valueChanged, this, [this, spin, currentCh, setter, label, slider](int v) {
      if (syncingUi_) {
        return;
      }
      {
        QSignalBlocker b(spin);
        spin->setValue(v);
      }
      if (!editBaseline_.has_value()) {
        beginInteractiveEdit();
      }
      if (auto* layer = findLayerMutable(selectedLayerId_)) {
        setter(layer->hueSaturation.channel(currentCh()), v);
        refreshHueSatChannelLabels();
        emitLiveLayerPreview();
        if (!slider->isSliderDown()) {
          commitInteractiveEdit(label);
        }
      }
    });
    connect(slider, &QSlider::sliderReleased, this, [this, label]() {
      commitInteractiveEdit(label);
    });
    connect(spin, qOverload<int>(&QSpinBox::valueChanged), this, [this, slider, currentCh, setter, label](int v) {
      if (syncingUi_) {
        return;
      }
      {
        QSignalBlocker b(slider);
        slider->setValue(v);
      }
      beginInteractiveEdit();
      if (auto* layer = findLayerMutable(selectedLayerId_)) {
        setter(layer->hueSaturation.channel(currentCh()), v);
        refreshHueSatChannelLabels();
        emitLiveLayerPreview();
        commitInteractiveEdit(label);
      }
    });
  };

  bindHs(hsHueSlider_, hsHueSpin_, [](HueSatChannelValues& c, int v) { c.hue = v; }, QStringLiteral("调整色相"));
  bindHs(hsSatSlider_, hsSatSpin_, [](HueSatChannelValues& c, int v) { c.saturation = v; }, QStringLiteral("调整饱和度"));
  bindHs(hsLightSlider_, hsLightSpin_, [](HueSatChannelValues& c, int v) { c.lightness = v; }, QStringLiteral("调整明度"));

  connect(resetBtn, &QPushButton::clicked, this, [this, currentCh]() {
    beginInteractiveEdit();
    if (auto* layer = findLayerMutable(selectedLayerId_)) {
      layer->hueSaturation.channel(currentCh()) = HueSatChannelValues{};
      syncHueSatControlsFromLayer();
      refreshHueSatChannelLabels();
      emitLiveLayerPreview();
      commitInteractiveEdit(QStringLiteral("重置色相/饱和度"));
    }
  });

  lay->addWidget(hRow.container);
  lay->addWidget(sRow.container);
  lay->addWidget(lRow.container);
  lay->addWidget(resetBtn);
  lay->addStretch(1);
  editorStack_->addWidget(page);
}

void ColorCalibrationInspectorCard::buildSelectiveColorEditor() {
  auto* page = new QWidget(editorStack_);
  page->setMinimumWidth(0);
  auto* lay = new QVBoxLayout(page);
  lay->setContentsMargins(0, 4, 0, 0);
  lay->setSpacing(6);

  auto* chRow = new QHBoxLayout();
  chRow->setContentsMargins(0, 0, 0, 0);
  chRow->setSpacing(6);
  auto* chLbl = new QLabel(QStringLiteral("颜色"), page);
  chLbl->setObjectName(QStringLiteral("inspectorFieldLabel"));
  scChannelCombo_ = new QComboBox(page);
  scChannelCombo_->setObjectName(QStringLiteral("inspectorCalibCombo"));
  configureCompactCombo(scChannelCombo_);
  for (int i = 0; i < 9; ++i) {
    const auto ch = static_cast<SelectiveColorChannel>(i);
    scChannelCombo_->addItem(selectiveColorChannelName(ch), i);
  }
  chRow->addWidget(chLbl, 0);
  chRow->addWidget(scChannelCombo_, 1);
  lay->addLayout(chRow);

  auto cRow = makeSliderSpinRow(QStringLiteral("青色 (C)"), -100, 100, QStringLiteral("%"), page);
  scCyanSlider_ = cRow.slider;
  scCyanSpin_ = cRow.spin;

  auto mRow = makeSliderSpinRow(QStringLiteral("洋红 (M)"), -100, 100, QStringLiteral("%"), page);
  scMagentaSlider_ = mRow.slider;
  scMagentaSpin_ = mRow.spin;

  auto yRow = makeSliderSpinRow(QStringLiteral("黄色 (Y)"), -100, 100, QStringLiteral("%"), page);
  scYellowSlider_ = yRow.slider;
  scYellowSpin_ = yRow.spin;

  auto kRow = makeSliderSpinRow(QStringLiteral("黑色 (K)"), -100, 100, QStringLiteral("%"), page);
  scBlackSlider_ = kRow.slider;
  scBlackSpin_ = kRow.spin;

  // Relative / Absolute method toggle
  auto* methodRow = new QHBoxLayout();
  methodRow->setContentsMargins(0, 0, 0, 0);
  methodRow->setSpacing(8);
  auto* methodLbl = new QLabel(QStringLiteral("方法"), page);
  methodLbl->setObjectName(QStringLiteral("inspectorFieldLabel"));
  scRelativeRadio_ = new QRadioButton(QStringLiteral("相对"), page);
  scRelativeRadio_->setObjectName(QStringLiteral("inspectorRadio"));
  scAbsoluteRadio_ = new QRadioButton(QStringLiteral("绝对"), page);
  scAbsoluteRadio_->setObjectName(QStringLiteral("inspectorRadio"));
  scRelativeRadio_->setChecked(true);
  auto* methodGroup = new QButtonGroup(page);
  methodGroup->addButton(scRelativeRadio_, 0);
  methodGroup->addButton(scAbsoluteRadio_, 1);
  methodRow->addWidget(methodLbl, 0);
  methodRow->addWidget(scRelativeRadio_, 0);
  methodRow->addWidget(scAbsoluteRadio_, 0);
  methodRow->addStretch(1);

  auto* resetBtn = makeCompactButton(
      QStringLiteral("重置当前颜色"), QStringLiteral("inspectorCalibActionButton"), page);

  auto currentCh = [this]() -> SelectiveColorChannel {
    return static_cast<SelectiveColorChannel>(scChannelCombo_->currentData().toInt());
  };

  connect(scChannelCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this]() {
    if (!syncingUi_) {
      syncSelectiveControlsFromLayer();
    }
  });

  auto bindSc = [this, currentCh](QSlider* slider, QSpinBox* spin, auto setter, const QString& label) {
    connect(slider, &QSlider::sliderPressed, this, [this]() { beginInteractiveEdit(); });
    connect(slider, &QSlider::valueChanged, this, [this, spin, currentCh, setter, label, slider](int v) {
      if (syncingUi_) {
        return;
      }
      {
        QSignalBlocker b(spin);
        spin->setValue(v);
      }
      if (!editBaseline_.has_value()) {
        beginInteractiveEdit();
      }
      if (auto* layer = findLayerMutable(selectedLayerId_)) {
        setter(layer->selectiveColor.channel(currentCh()), v);
        refreshSelectiveChannelLabels();
        emitLiveLayerPreview();
        if (!slider->isSliderDown()) {
          commitInteractiveEdit(label);
        }
      }
    });
    connect(slider, &QSlider::sliderReleased, this, [this, label]() {
      commitInteractiveEdit(label);
    });
    connect(spin, qOverload<int>(&QSpinBox::valueChanged), this, [this, slider, currentCh, setter, label](int v) {
      if (syncingUi_) {
        return;
      }
      {
        QSignalBlocker b(slider);
        slider->setValue(v);
      }
      beginInteractiveEdit();
      if (auto* layer = findLayerMutable(selectedLayerId_)) {
        setter(layer->selectiveColor.channel(currentCh()), v);
        refreshSelectiveChannelLabels();
        emitLiveLayerPreview();
        commitInteractiveEdit(label);
      }
    });
  };

  bindSc(scCyanSlider_, scCyanSpin_, [](SelectiveColorChannelValues& c, int v) { c.cyan = v; }, QStringLiteral("调整可选颜色(青)"));
  bindSc(scMagentaSlider_, scMagentaSpin_, [](SelectiveColorChannelValues& c, int v) { c.magenta = v; }, QStringLiteral("调整可选颜色(洋红)"));
  bindSc(scYellowSlider_, scYellowSpin_, [](SelectiveColorChannelValues& c, int v) { c.yellow = v; }, QStringLiteral("调整可选颜色(黄)"));
  bindSc(scBlackSlider_, scBlackSpin_, [](SelectiveColorChannelValues& c, int v) { c.black = v; }, QStringLiteral("调整可选颜色(黑)"));

  connect(scAbsoluteRadio_, &QRadioButton::toggled, this, [this](bool absMode) {
    if (syncingUi_) {
      return;
    }
    beginInteractiveEdit();
    if (auto* layer = findLayerMutable(selectedLayerId_)) {
      layer->selectiveColor.absolute = absMode;
      emitLiveLayerPreview();
      commitInteractiveEdit(QStringLiteral("切换可选颜色方法"));
    }
  });

  connect(resetBtn, &QPushButton::clicked, this, [this, currentCh]() {
    beginInteractiveEdit();
    if (auto* layer = findLayerMutable(selectedLayerId_)) {
      layer->selectiveColor.channel(currentCh()) = SelectiveColorChannelValues{};
      syncSelectiveControlsFromLayer();
      refreshSelectiveChannelLabels();
      emitLiveLayerPreview();
      commitInteractiveEdit(QStringLiteral("重置可选颜色"));
    }
  });

  lay->addWidget(cRow.container);
  lay->addWidget(mRow.container);
  lay->addWidget(yRow.container);
  lay->addWidget(kRow.container);
  lay->addLayout(methodRow);
  lay->addWidget(resetBtn);
  lay->addStretch(1);
  editorStack_->addWidget(page);
}

void ColorCalibrationInspectorCard::setAdjustmentStack(
    const ColorAdjustmentStack& stack,
    const QString& preferSelectLayerId) {
  stack_ = stack;
  if (!preferSelectLayerId.isEmpty() && findLayer(preferSelectLayerId) != nullptr) {
    selectedLayerId_ = preferSelectLayerId;
  } else if (selectedLayerId_.isEmpty() || findLayer(selectedLayerId_) == nullptr) {
    selectedLayerId_ =
        stack_.layers.empty() ? QString{} : stack_.layers.back().id;
  }

  syncingUi_ = true;
  previewCheck_->setChecked(stack_.previewEnabled);
  refreshLayerList();
  loadSelectedLayerIntoEditor();
  bakeBtn_->setEnabled(hasCanvasImage_ && stack_.hasActiveEffect());
  clearAllBtn_->setEnabled(!stack_.layers.empty());
  syncingUi_ = false;
}

void ColorCalibrationInspectorCard::setHistogram(const std::array<int, 256>& histogram) {
  if (curveEditor_) {
    curveEditor_->setHistogram(histogram);
  }
}

void ColorCalibrationInspectorCard::setHasCanvasImage(bool hasImage) {
  hasCanvasImage_ = hasImage;
  bakeBtn_->setEnabled(hasCanvasImage_ && stack_.hasActiveEffect());
}

void ColorCalibrationInspectorCard::setPinModeActive(bool active) {
  QSignalBlocker b(pinModeBtn_);
  pinModeBtn_->setChecked(active);
}

const ColorAdjustmentLayer* ColorCalibrationInspectorCard::findLayer(const QString& id) const {
  for (const auto& l : stack_.layers) {
    if (l.id == id) {
      return &l;
    }
  }
  return nullptr;
}

ColorAdjustmentLayer* ColorCalibrationInspectorCard::findLayerMutable(const QString& id) {
  for (auto& l : stack_.layers) {
    if (l.id == id) {
      return &l;
    }
  }
  return nullptr;
}

void ColorCalibrationInspectorCard::refreshLayerList() {
  QSignalBlocker b(layerList_);
  layerList_->clear();
  int selectRow = -1;
  // Display top-of-stack at top (reverse of evaluation order, matching Photoshop Layers panel!)
  for (int i = static_cast<int>(stack_.layers.size()) - 1; i >= 0; --i) {
    const ColorAdjustmentLayer& layer = stack_.layers[static_cast<std::size_t>(i)];
    const QString label = layer.isIdentity()
                              ? layer.name
                              : QStringLiteral("%1  ●").arg(layer.name);
    auto* item = new QListWidgetItem(label, layerList_);
    item->setFlags(item->flags() | Qt::ItemIsUserCheckable | Qt::ItemIsSelectable | Qt::ItemIsEnabled);
    item->setCheckState(layer.enabled ? Qt::Checked : Qt::Unchecked);
    item->setData(Qt::UserRole, layer.id);
    if (layer.id == selectedLayerId_) {
      selectRow = layerList_->count() - 1;
    }
  }
  if (selectRow >= 0) {
    layerList_->setCurrentRow(selectRow);
  }
}

void ColorCalibrationInspectorCard::loadSelectedLayerIntoEditor() {
  const bool prevSync = syncingUi_;
  syncingUi_ = true;

  const ColorAdjustmentLayer* layer = findLayer(selectedLayerId_);
  const bool hasSel = (layer != nullptr);
  moveUpBtn_->setEnabled(hasSel && stack_.layers.size() > 1);
  moveDownBtn_->setEnabled(hasSel && stack_.layers.size() > 1);
  deleteLayerBtn_->setEnabled(hasSel);
  opacitySlider_->setEnabled(hasSel);

  if (!layer) {
    opacitySlider_->setValue(100);
    opacityValueLabel_->setText(QStringLiteral("100%"));
    editorStack_->setCurrentIndex(0);
    syncingUi_ = prevSync;
    return;
  }

  opacitySlider_->setValue(layer->opacity);
  opacityValueLabel_->setText(QStringLiteral("%1%").arg(layer->opacity));

  switch (layer->type) {
    case ColorAdjustmentType::BrightnessContrast:
      editorStack_->setCurrentIndex(1);
      bcBrightnessSlider_->setValue(layer->brightnessContrast.brightness);
      bcBrightnessSpin_->setValue(layer->brightnessContrast.brightness);
      bcContrastSlider_->setValue(layer->brightnessContrast.contrast);
      bcContrastSpin_->setValue(layer->brightnessContrast.contrast);
      bcLegacyCheck_->setChecked(layer->brightnessContrast.useLegacy);
      break;
    case ColorAdjustmentType::Curves:
      editorStack_->setCurrentIndex(2);
      syncCurveControlsFromLayer();
      break;
    case ColorAdjustmentType::HueSaturation:
      editorStack_->setCurrentIndex(3);
      refreshHueSatChannelLabels();
      syncHueSatControlsFromLayer();
      break;
    case ColorAdjustmentType::SelectiveColor:
      editorStack_->setCurrentIndex(4);
      refreshSelectiveChannelLabels();
      syncSelectiveControlsFromLayer();
      break;
  }

  syncingUi_ = prevSync;
}

void ColorCalibrationInspectorCard::refreshHueSatChannelLabels() {
  const ColorAdjustmentLayer* layer = findLayer(selectedLayerId_);
  if (!layer) {
    return;
  }
  QSignalBlocker b(hsChannelCombo_);
  for (int i = 0; i < 7; ++i) {
    const auto ch = static_cast<HueSatChannel>(i);
    const bool modified = !layer->hueSaturation.channel(ch).isIdentity();
    hsChannelCombo_->setItemText(
        i, modified ? QStringLiteral("%1 ●").arg(hueSatChannelName(ch)) : hueSatChannelName(ch));
  }
}

void ColorCalibrationInspectorCard::refreshSelectiveChannelLabels() {
  const ColorAdjustmentLayer* layer = findLayer(selectedLayerId_);
  if (!layer) {
    return;
  }
  QSignalBlocker b(scChannelCombo_);
  for (int i = 0; i < 9; ++i) {
    const auto ch = static_cast<SelectiveColorChannel>(i);
    const bool modified = !layer->selectiveColor.channel(ch).isIdentity();
    scChannelCombo_->setItemText(
        i,
        modified ? QStringLiteral("%1 ●").arg(selectiveColorChannelName(ch))
                 : selectiveColorChannelName(ch));
  }
}

void ColorCalibrationInspectorCard::syncCurveControlsFromLayer() {
  const ColorAdjustmentLayer* layer = findLayer(selectedLayerId_);
  if (!layer || layer->type != ColorAdjustmentType::Curves) {
    return;
  }
  const auto ch = static_cast<CurveChannel>(curveChannelCombo_->currentData().toInt());
  curveEditor_->setChannel(ch);
  curveEditor_->setControlPoints(layer->curves.points(ch));
}

void ColorCalibrationInspectorCard::syncHueSatControlsFromLayer() {
  const ColorAdjustmentLayer* layer = findLayer(selectedLayerId_);
  if (!layer || layer->type != ColorAdjustmentType::HueSaturation) {
    return;
  }
  const auto ch = static_cast<HueSatChannel>(hsChannelCombo_->currentData().toInt());
  const HueSatChannelValues& v = layer->hueSaturation.channel(ch);
  QSignalBlocker b1(hsHueSlider_);
  QSignalBlocker b2(hsHueSpin_);
  QSignalBlocker b3(hsSatSlider_);
  QSignalBlocker b4(hsSatSpin_);
  QSignalBlocker b5(hsLightSlider_);
  QSignalBlocker b6(hsLightSpin_);
  hsHueSlider_->setValue(v.hue);
  hsHueSpin_->setValue(v.hue);
  hsSatSlider_->setValue(v.saturation);
  hsSatSpin_->setValue(v.saturation);
  hsLightSlider_->setValue(v.lightness);
  hsLightSpin_->setValue(v.lightness);
}

void ColorCalibrationInspectorCard::syncSelectiveControlsFromLayer() {
  const ColorAdjustmentLayer* layer = findLayer(selectedLayerId_);
  if (!layer || layer->type != ColorAdjustmentType::SelectiveColor) {
    return;
  }
  const auto ch = static_cast<SelectiveColorChannel>(scChannelCombo_->currentData().toInt());
  const SelectiveColorChannelValues& v = layer->selectiveColor.channel(ch);
  QSignalBlocker b1(scCyanSlider_);
  QSignalBlocker b2(scCyanSpin_);
  QSignalBlocker b3(scMagentaSlider_);
  QSignalBlocker b4(scMagentaSpin_);
  QSignalBlocker b5(scYellowSlider_);
  QSignalBlocker b6(scYellowSpin_);
  QSignalBlocker b7(scBlackSlider_);
  QSignalBlocker b8(scBlackSpin_);
  QSignalBlocker b9(scRelativeRadio_);
  QSignalBlocker b10(scAbsoluteRadio_);
  scCyanSlider_->setValue(v.cyan);
  scCyanSpin_->setValue(v.cyan);
  scMagentaSlider_->setValue(v.magenta);
  scMagentaSpin_->setValue(v.magenta);
  scYellowSlider_->setValue(v.yellow);
  scYellowSpin_->setValue(v.yellow);
  scBlackSlider_->setValue(v.black);
  scBlackSpin_->setValue(v.black);
  scRelativeRadio_->setChecked(!layer->selectiveColor.absolute);
  scAbsoluteRadio_->setChecked(layer->selectiveColor.absolute);
}

void ColorCalibrationInspectorCard::beginInteractiveEdit() {
  if (const auto* layer = findLayer(selectedLayerId_)) {
    editBaseline_ = *layer;
  }
}

void ColorCalibrationInspectorCard::emitLiveLayerPreview() {
  if (const auto* layer = findLayer(selectedLayerId_)) {
    bakeBtn_->setEnabled(hasCanvasImage_ && stack_.hasActiveEffect());
    emit adjustmentLayerPreviewed(*layer);
  }
}

void ColorCalibrationInspectorCard::commitInteractiveEdit(const QString& label) {
  if (!editBaseline_.has_value()) {
    return;
  }
  const ColorAdjustmentLayer before = *editBaseline_;
  editBaseline_.reset();
  if (const auto* after = findLayer(before.id)) {
    if (*after != before) {
      refreshLayerList();
      emit adjustmentLayerCommitted(before, *after, label);
    }
  }
}

}  // namespace xuandu
