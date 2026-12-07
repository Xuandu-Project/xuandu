#include "pages/painting-restoration/components/PaintingInspector.h"

#include <QCheckBox>
#include <QFont>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QStyle>
#include <QVBoxLayout>

#include <array>
#include <functional>

#include "app/AppTheme.h"

namespace xuandu {

namespace {

constexpr int kMinBrushSizePx = 1;
constexpr int kMaxBrushSizePx = 300;

struct LassoModeSpec {
  LassoSelectionMode mode;
  const char16_t* label;
  const char16_t* tooltip;
};

constexpr std::array<LassoModeSpec, 4> kLassoModeSpecs = {{
    {LassoSelectionMode::Replace, u"新选区", u"新选区"},
    {LassoSelectionMode::Add, u"添加", u"添加到选区（按住 Shift）"},
    {LassoSelectionMode::Subtract, u"减去", u"从选区减去（按住 Alt）"},
    {LassoSelectionMode::Intersect, u"交叉", u"与选区交叉（按住 Shift+Alt）"},
}};

struct CloneSampleSpec {
  CloneSampleMode mode;
  const char16_t* label;
};

constexpr std::array<CloneSampleSpec, 2> kCloneSampleSpecs = {{
    {CloneSampleMode::CurrentLayer, u"当前图层"},
    {CloneSampleMode::AllLayers, u"所有图层"},
}};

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

struct MoveAlignSpec {
  MoveAlignMode mode;
  const char16_t* label;
  const char16_t* tooltip;
};

constexpr std::array<MoveAlignSpec, 6> kMoveAlignSpecs = {{
    {MoveAlignMode::Left, u"左对齐", u"对齐到画布左边缘"},
    {MoveAlignMode::HorizontalCenter, u"水平居中", u"对齐到画布水平中心"},
    {MoveAlignMode::Right, u"右对齐", u"对齐到画布右边缘"},
    {MoveAlignMode::Top, u"顶对齐", u"对齐到画布顶边缘"},
    {MoveAlignMode::VerticalCenter, u"垂直居中", u"对齐到画布垂直中心"},
    {MoveAlignMode::Bottom, u"底对齐", u"对齐到画布底边缘"},
}};

struct LassoActionSpec {
  const char16_t* label;
  const char16_t* tooltip;
};

constexpr std::array<LassoActionSpec, 6> kLassoActionSpecs = {{
    {u"全选", u"全选 (Ctrl+A)"},
    {u"反选", u"反向选择 (Ctrl+Shift+I)"},
    {u"取消选区", u"取消选区 (Ctrl+D)"},
    {u"清除内容", u"删除选区内容 (Delete)"},
    {u"拷贝图层", u"通过拷贝的图层 (Ctrl+J)"},
    {u"剪切图层", u"通过剪切的图层 (Ctrl+Shift+J)"},
}};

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
    QSlider** outSlider = nullptr) {
  auto* container = new QWidget(parent);
  auto* layout = new QVBoxLayout(container);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(3);

  auto* headerLayout = new QHBoxLayout();
  headerLayout->setContentsMargins(0, 0, 0, 0);
  auto* nameLabel = new QLabel(labelText, container);
  nameLabel->setObjectName(QStringLiteral("inspectorFieldLabel"));
  auto* valueLabel = new QLabel(QStringLiteral("%1%2").arg(initialValue).arg(unitSuffix), container);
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

  QObject::connect(slider, &QSlider::valueChanged, container, [valueLabel, unitSuffix, onChanged](int v) {
    valueLabel->setText(QStringLiteral("%1%2").arg(v).arg(unitSuffix));
    if (onChanged) {
      onChanged(v);
    }
  });

  layout->addLayout(headerLayout);
  layout->addWidget(slider);
  return container;
}

}  // namespace

PaintingInspector::PaintingInspector(QWidget* parent) : QFrame(parent) {
  setObjectName(QStringLiteral("paintingInspector"));
  setAccessibleName(QStringLiteral("属性"));
  setAttribute(Qt::WA_StyledBackground, true);

  buildUi();
  applyStyleSheet();
  updateLassoModeButtons();
  updateCloneSampleButtons();
  updateSpotHealingTypeButtons();
  updateVisibleCards();
}

void PaintingInspector::buildUi() {
  auto* rootLayout = new QVBoxLayout(this);
  rootLayout->setContentsMargins(0, 0, 0, 0);
  rootLayout->setSpacing(0);

  auto* header = new QLabel(QStringLiteral("属性"), this);
  header->setObjectName(QStringLiteral("inspectorHeader"));
  QFont headerFont(QString::fromLatin1(theme::kFontUi));
  headerFont.setPixelSize(13);
  headerFont.setWeight(QFont::DemiBold);
  header->setFont(headerFont);
  rootLayout->addWidget(header);

  auto* scrollArea = new QScrollArea(this);
  scrollArea->setObjectName(QStringLiteral("inspectorScroll"));
  scrollArea->setFrameShape(QFrame::NoFrame);
  scrollArea->setWidgetResizable(true);
  scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

  auto* body = new QWidget(scrollArea);
  body->setObjectName(QStringLiteral("inspectorBody"));
  auto* bodyLayout = new QVBoxLayout(body);
  bodyLayout->setContentsMargins(8, 8, 8, 8);
  bodyLayout->setSpacing(8);

  selectionTransformCard_ = buildSelectionTransformCard(body);
  moveCard_ = buildMoveCard(body);
  cloneCard_ = buildCloneStampCard(body);
  lassoCard_ = buildLassoCard(body);
  spotHealingCard_ = buildSpotHealingCard(body);

  bodyLayout->addWidget(selectionTransformCard_);
  bodyLayout->addWidget(moveCard_);
  bodyLayout->addWidget(cloneCard_);
  bodyLayout->addWidget(lassoCard_);
  bodyLayout->addWidget(spotHealingCard_);
  bodyLayout->addStretch(1);

  scrollArea->setWidget(body);
  rootLayout->addWidget(scrollArea, 1);
}

QWidget* PaintingInspector::buildMoveCard(QWidget* parent) {
  auto* card = new QFrame(parent);
  card->setObjectName(QStringLiteral("toolPropsCard"));
  card->setAccessibleName(QStringLiteral("移动工具选项"));

  auto* layout = new QVBoxLayout(card);
  layout->setContentsMargins(7, 7, 7, 7);
  layout->setSpacing(7);

  layout->addWidget(createCardTitleRow(QStringLiteral("移动工具"), QStringLiteral("V"), card));

  moveTransformCheck_ = new QCheckBox(QStringLiteral("显示边界框"), card);
  moveTransformCheck_->setObjectName(QStringLiteral("inspectorCheckBox"));
  moveTransformCheck_->setChecked(moveOptions_.showTransformControls);
  moveTransformCheck_->setCursor(Qt::PointingHandCursor);
  connect(moveTransformCheck_, &QCheckBox::toggled, this, [this](bool checked) {
    moveOptions_.showTransformControls = checked;
    emit moveShowTransformChanged(checked);
  });
  layout->addWidget(moveTransformCheck_);

  auto* alignLabel = new QLabel(QStringLiteral("对齐画布"), card);
  alignLabel->setObjectName(QStringLiteral("inspectorFieldLabel"));
  layout->addWidget(alignLabel);

  auto* alignGrid = new QGridLayout();
  alignGrid->setContentsMargins(0, 0, 0, 0);
  alignGrid->setSpacing(4);
  for (std::size_t i = 0; i < kMoveAlignSpecs.size(); ++i) {
    const auto& spec = kMoveAlignSpecs[i];
    auto* btn = new QPushButton(QString::fromUtf16(spec.label), card);
    btn->setObjectName(QStringLiteral("inspectorMoveAlignButton"));
    btn->setToolTip(QString::fromUtf16(spec.tooltip));
    btn->setCursor(Qt::PointingHandCursor);
    btn->setEnabled(false);
    btn->setFocusPolicy(Qt::TabFocus);
    connect(btn, &QPushButton::clicked, this, [this, mode = spec.mode]() {
      emit moveAlignRequested(mode);
    });
    moveAlignButtons_[i] = btn;
    alignGrid->addWidget(btn, static_cast<int>(i / 3), static_cast<int>(i % 3));
  }
  layout->addLayout(alignGrid);

  moveStatusBox_ = new QLabel(QStringLiteral("当前无可移动内容"), card);
  moveStatusBox_->setObjectName(QStringLiteral("moveStatusBox"));
  layout->addWidget(moveStatusBox_);

  auto* hint = new QLabel(
      QStringLiteral("拖动移动图层或选区像素；Shift 锁定水平/垂直/45°；Alt 拖动复制；方向键微调 1px（Shift 10px）。"),
      card);
  hint->setObjectName(QStringLiteral("inspectorHintLabel"));
  hint->setWordWrap(true);
  layout->addWidget(hint);

  return card;
}

QWidget* PaintingInspector::buildCloneStampCard(QWidget* parent) {
  auto* card = new QFrame(parent);
  card->setObjectName(QStringLiteral("toolPropsCard"));
  card->setAccessibleName(QStringLiteral("仿制图章选项"));

  auto* layout = new QVBoxLayout(card);
  layout->setContentsMargins(7, 7, 7, 7);
  layout->setSpacing(7);

  layout->addWidget(createCardTitleRow(QStringLiteral("仿制图章"), QStringLiteral("S"), card));

  layout->addWidget(createSliderField(
      QStringLiteral("画笔大小"),
      kMinBrushSizePx,
      kMaxBrushSizePx,
      cloneOptions_.sizePx,
      QStringLiteral(" px"),
      card,
      [this](int value) {
        cloneOptions_.sizePx = value;
        emit cloneSizeChanged(value);
      },
      &cloneSizeSlider_));

  layout->addWidget(createSliderField(
      QStringLiteral("硬度"),
      0,
      100,
      cloneOptions_.hardness,
      QStringLiteral("%"),
      card,
      [this](int value) {
        cloneOptions_.hardness = value;
        emit cloneHardnessChanged(value);
      },
      &cloneHardnessSlider_));

  layout->addWidget(createSliderField(
      QStringLiteral("不透明度"),
      1,
      100,
      cloneOptions_.opacity,
      QStringLiteral("%"),
      card,
      [this](int value) {
        cloneOptions_.opacity = value;
        emit cloneOpacityChanged(value);
      },
      &cloneOpacitySlider_));

  layout->addWidget(createSliderField(
      QStringLiteral("流量"),
      1,
      100,
      cloneOptions_.flow,
      QStringLiteral("%"),
      card,
      [this](int value) {
        cloneOptions_.flow = value;
        emit cloneFlowChanged(value);
      },
      &cloneFlowSlider_));

  cloneAlignedCheck_ = new QCheckBox(QStringLiteral("对齐"), card);
  cloneAlignedCheck_->setObjectName(QStringLiteral("inspectorCheckBox"));
  cloneAlignedCheck_->setChecked(cloneOptions_.aligned);
  cloneAlignedCheck_->setCursor(Qt::PointingHandCursor);
  connect(cloneAlignedCheck_, &QCheckBox::toggled, this, [this](bool checked) {
    cloneOptions_.aligned = checked;
    emit cloneAlignedChanged(checked);
  });
  layout->addWidget(cloneAlignedCheck_);

  auto* sampleLabel = new QLabel(QStringLiteral("样本"), card);
  sampleLabel->setObjectName(QStringLiteral("inspectorFieldLabel"));
  layout->addWidget(sampleLabel);

  auto* sampleGrid = new QGridLayout();
  sampleGrid->setContentsMargins(0, 0, 0, 0);
  sampleGrid->setSpacing(4);
  for (std::size_t i = 0; i < kCloneSampleSpecs.size(); ++i) {
    const auto& spec = kCloneSampleSpecs[i];
    auto* btn = new QPushButton(QString::fromUtf16(spec.label), card);
    btn->setObjectName(QStringLiteral("inspectorModeButton"));
    btn->setCursor(Qt::PointingHandCursor);
    btn->setFocusPolicy(Qt::TabFocus);
    connect(btn, &QPushButton::clicked, this, [this, mode = spec.mode]() {
      cloneOptions_.sampleMode = mode;
      updateCloneSampleButtons();
      emit cloneSampleModeChanged(mode);
    });
    cloneSampleButtons_[i] = btn;
    sampleGrid->addWidget(btn, 0, static_cast<int>(i));
  }
  layout->addLayout(sampleGrid);

  cloneStatusBox_ = new QLabel(QStringLiteral("未定义源点"), card);
  cloneStatusBox_->setObjectName(QStringLiteral("cloneStatusBox"));
  layout->addWidget(cloneStatusBox_);

  cloneNoticeLabel_ = new QLabel(card);
  cloneNoticeLabel_->setObjectName(QStringLiteral("cloneNoticeBox"));
  cloneNoticeLabel_->setWordWrap(true);
  cloneNoticeLabel_->hide();
  layout->addWidget(cloneNoticeLabel_);

  auto* hint = new QLabel(
      QStringLiteral("按住 Alt 点击画布取样，左键涂抹仿制，[ / ] 调节大小，Shift+[ / ] 调节硬度，空格拖动画布。"),
      card);
  hint->setObjectName(QStringLiteral("inspectorHintLabel"));
  hint->setWordWrap(true);
  layout->addWidget(hint);

  return card;
}

QWidget* PaintingInspector::buildLassoCard(QWidget* parent) {
  auto* card = new QFrame(parent);
  card->setObjectName(QStringLiteral("toolPropsCard"));
  card->setAccessibleName(QStringLiteral("套索工具选项"));

  auto* layout = new QVBoxLayout(card);
  layout->setContentsMargins(7, 7, 7, 7);
  layout->setSpacing(7);

  layout->addWidget(createCardTitleRow(QStringLiteral("套索选区"), QStringLiteral("L"), card));

  auto* modeGrid = new QGridLayout();
  modeGrid->setContentsMargins(0, 0, 0, 0);
  modeGrid->setSpacing(4);
  for (std::size_t i = 0; i < kLassoModeSpecs.size(); ++i) {
    const auto& spec = kLassoModeSpecs[i];
    auto* btn = new QPushButton(QString::fromUtf16(spec.label), card);
    btn->setObjectName(QStringLiteral("inspectorModeButton"));
    btn->setToolTip(QString::fromUtf16(spec.tooltip));
    btn->setCursor(Qt::PointingHandCursor);
    btn->setFocusPolicy(Qt::TabFocus);
    connect(btn, &QPushButton::clicked, this, [this, mode = spec.mode]() {
      lassoOptions_.mode = mode;
      updateLassoModeButtons();
      emit lassoModeChanged(mode);
    });
    lassoModeButtons_[i] = btn;
    modeGrid->addWidget(btn, static_cast<int>(i / 2), static_cast<int>(i % 2));
  }
  layout->addLayout(modeGrid);

  layout->addWidget(createSliderField(
      QStringLiteral("羽化"),
      0,
      100,
      lassoOptions_.featherPx,
      QStringLiteral(" px"),
      card,
      [this](int value) {
        lassoOptions_.featherPx = value;
        emit lassoFeatherChanged(value);
      },
      &lassoFeatherSlider_));

  lassoAntiAliasCheck_ = new QCheckBox(QStringLiteral("消除锯齿"), card);
  lassoAntiAliasCheck_->setObjectName(QStringLiteral("inspectorCheckBox"));
  lassoAntiAliasCheck_->setChecked(lassoOptions_.antiAlias);
  lassoAntiAliasCheck_->setCursor(Qt::PointingHandCursor);
  connect(lassoAntiAliasCheck_, &QCheckBox::toggled, this, [this](bool checked) {
    lassoOptions_.antiAlias = checked;
    emit lassoAntiAliasChanged(checked);
  });
  layout->addWidget(lassoAntiAliasCheck_);

  auto* actionGrid = new QGridLayout();
  actionGrid->setContentsMargins(0, 0, 0, 0);
  actionGrid->setSpacing(4);
  for (std::size_t i = 0; i < kLassoActionSpecs.size(); ++i) {
    const auto& spec = kLassoActionSpecs[i];
    auto* btn = new QPushButton(QString::fromUtf16(spec.label), card);
    btn->setObjectName(QStringLiteral("inspectorActionButton"));
    btn->setToolTip(QString::fromUtf16(spec.tooltip));
    btn->setCursor(Qt::PointingHandCursor);
    btn->setEnabled(false);
    btn->setFocusPolicy(Qt::TabFocus);
    connect(btn, &QPushButton::clicked, this, [this, idx = i]() {
      switch (idx) {
        case 0:
          emit lassoSelectAllRequested();
          break;
        case 1:
          emit lassoInvertRequested();
          break;
        case 2:
          emit lassoDeselectRequested();
          break;
        case 3:
          emit lassoClearContentRequested();
          break;
        case 4:
          emit lassoLayerViaCopyRequested();
          break;
        case 5:
          emit lassoLayerViaCutRequested();
          break;
        default:
          break;
      }
    });
    lassoActionButtons_[i] = btn;
    actionGrid->addWidget(btn, static_cast<int>(i / 2), static_cast<int>(i % 2));
  }
  layout->addLayout(actionGrid);

  colorRangeQuickButton_ = new QPushButton(QStringLiteral("色彩范围…"), card);
  colorRangeQuickButton_->setObjectName(QStringLiteral("inspectorColorRangeButton"));
  colorRangeQuickButton_->setToolTip(QStringLiteral("按颜色/明度精确创建选区（选择 → 色彩范围）"));
  colorRangeQuickButton_->setCursor(Qt::PointingHandCursor);
  colorRangeQuickButton_->setEnabled(false);
  colorRangeQuickButton_->setFocusPolicy(Qt::TabFocus);
  connect(colorRangeQuickButton_, &QPushButton::clicked, this, &PaintingInspector::colorRangeRequested);
  layout->addWidget(colorRangeQuickButton_);

  transformSelectionQuickButton_ = new QPushButton(QStringLiteral("变换选区 → 扭曲"), card);
  transformSelectionQuickButton_->setObjectName(QStringLiteral("inspectorTransformSelectionButton"));
  transformSelectionQuickButton_->setToolTip(
      QStringLiteral("对当前选区进行自由扭曲变形（选择 → 变换选区 → 扭曲）"));
  transformSelectionQuickButton_->setCursor(Qt::PointingHandCursor);
  transformSelectionQuickButton_->setEnabled(false);
  transformSelectionQuickButton_->setFocusPolicy(Qt::TabFocus);
  connect(transformSelectionQuickButton_, &QPushButton::clicked, this, [this]() {
    emit transformSelectionRequested(SelectionTransformMode::Distort);
  });
  layout->addWidget(transformSelectionQuickButton_);

  lassoStatusBox_ = new QLabel(QStringLiteral("当前无选区"), card);
  lassoStatusBox_->setObjectName(QStringLiteral("lassoStatusBox"));
  layout->addWidget(lassoStatusBox_);

  lassoNoticeLabel_ = new QLabel(card);
  lassoNoticeLabel_->setObjectName(QStringLiteral("cloneNoticeBox"));
  lassoNoticeLabel_->setWordWrap(true);
  lassoNoticeLabel_->hide();
  layout->addWidget(lassoNoticeLabel_);

  auto* hint = new QLabel(
      QStringLiteral("拖动绘制选区，Shift 加选，Alt 减选，Shift+Alt 交叉，拖选区内部可移动，按住空格拖动画布。"),
      card);
  hint->setObjectName(QStringLiteral("inspectorHintLabel"));
  hint->setWordWrap(true);
  layout->addWidget(hint);

  return card;
}

QWidget* PaintingInspector::buildSelectionTransformCard(QWidget* parent) {
  auto* card = new QFrame(parent);
  card->setObjectName(QStringLiteral("toolPropsCard"));
  card->setAccessibleName(QStringLiteral("变换选区选项"));

  auto* layout = new QVBoxLayout(card);
  layout->setContentsMargins(7, 7, 7, 7);
  layout->setSpacing(7);

  layout->addWidget(createCardTitleRow(QStringLiteral("变换选区"), QStringLiteral("扭曲"), card));

  auto* modeLabel = new QLabel(QStringLiteral("变换模式"), card);
  modeLabel->setObjectName(QStringLiteral("inspectorFieldLabel"));
  layout->addWidget(modeLabel);

  auto* modeRow = new QHBoxLayout();
  modeRow->setContentsMargins(0, 0, 0, 0);
  modeRow->setSpacing(4);
  const std::array<std::pair<QString, SelectionTransformMode>, 2> modeSpecs = {
      {{QStringLiteral("自由变换"), SelectionTransformMode::FreeTransform},
       {QStringLiteral("扭曲"), SelectionTransformMode::Distort}},
  };
  for (std::size_t i = 0; i < modeSpecs.size(); ++i) {
    auto* btn = new QPushButton(modeSpecs[i].first, card);
    btn->setObjectName(QStringLiteral("inspectorModeButton"));
    btn->setCursor(Qt::PointingHandCursor);
    btn->setFocusPolicy(Qt::TabFocus);
    const SelectionTransformMode mode = modeSpecs[i].second;
    connect(btn, &QPushButton::clicked, this, [this, mode]() {
      selTransformMode_ = mode;
      updateSelectionTransformModeButtons();
      emit selectionTransformModeChanged(mode);
    });
    selTransformModeButtons_[i] = btn;
    modeRow->addWidget(btn, 1);
  }
  layout->addLayout(modeRow);

  auto* quickGrid = new QGridLayout();
  quickGrid->setContentsMargins(0, 0, 0, 0);
  quickGrid->setSpacing(4);

  auto addQuickBtn = [&](const QString& text, int row, int col, auto slotFn) {
    auto* btn = new QPushButton(text, card);
    btn->setObjectName(QStringLiteral("inspectorTransformActionButton"));
    btn->setCursor(Qt::PointingHandCursor);
    btn->setFocusPolicy(Qt::TabFocus);
    connect(btn, &QPushButton::clicked, this, slotFn);
    quickGrid->addWidget(btn, row, col);
  };
  addQuickBtn(QStringLiteral("水平翻转"), 0, 0, [this]() { emit selectionTransformFlipHRequested(); });
  addQuickBtn(QStringLiteral("垂直翻转"), 0, 1, [this]() { emit selectionTransformFlipVRequested(); });
  addQuickBtn(QStringLiteral("顺转 90°"), 1, 0, [this]() { emit selectionTransformRotate90Requested(true); });
  addQuickBtn(QStringLiteral("逆转 90°"), 1, 1, [this]() { emit selectionTransformRotate90Requested(false); });
  layout->addLayout(quickGrid);

  auto* confirmRow = new QHBoxLayout();
  confirmRow->setContentsMargins(0, 0, 0, 0);
  confirmRow->setSpacing(4);

  auto* resetBtn = new QPushButton(QStringLiteral("重置"), card);
  resetBtn->setObjectName(QStringLiteral("inspectorTransformActionButton"));
  resetBtn->setCursor(Qt::PointingHandCursor);
  connect(resetBtn, &QPushButton::clicked, this, &PaintingInspector::selectionTransformResetRequested);

  auto* cancelBtn = new QPushButton(QStringLiteral("取消"), card);
  cancelBtn->setObjectName(QStringLiteral("inspectorTransformActionButton"));
  cancelBtn->setToolTip(QStringLiteral("取消变换 (Esc)"));
  cancelBtn->setCursor(Qt::PointingHandCursor);
  connect(cancelBtn, &QPushButton::clicked, this, &PaintingInspector::selectionTransformCancelRequested);

  auto* commitBtn = new QPushButton(QStringLiteral("应用"), card);
  commitBtn->setObjectName(QStringLiteral("inspectorTransformCommitButton"));
  commitBtn->setToolTip(QStringLiteral("应用选区变换 (Enter)"));
  commitBtn->setCursor(Qt::PointingHandCursor);
  connect(commitBtn, &QPushButton::clicked, this, &PaintingInspector::selectionTransformCommitRequested);

  confirmRow->addWidget(resetBtn, 1);
  confirmRow->addWidget(cancelBtn, 1);
  confirmRow->addWidget(commitBtn, 1);
  layout->addLayout(confirmRow);

  auto* hint = new QLabel(
      QStringLiteral("扭曲模式可自由拖曳任意角点或边中点；Alt 对称变形，Shift 轴向吸附，右键画布切换模式，Enter/双击确认，Esc 取消。"),
      card);
  hint->setObjectName(QStringLiteral("inspectorHintLabel"));
  hint->setWordWrap(true);
  layout->addWidget(hint);

  card->hide();
  return card;
}

QWidget* PaintingInspector::buildSpotHealingCard(QWidget* parent) {
  auto* card = new QFrame(parent);
  card->setObjectName(QStringLiteral("toolPropsCard"));
  card->setAccessibleName(QStringLiteral("污点修复画笔选项"));

  auto* layout = new QVBoxLayout(card);
  layout->setContentsMargins(7, 7, 7, 7);
  layout->setSpacing(7);

  layout->addWidget(createCardTitleRow(QStringLiteral("污点修复画笔"), QStringLiteral("J"), card));

  layout->addWidget(createSliderField(
      QStringLiteral("画笔大小"),
      kMinBrushSizePx,
      kMaxBrushSizePx,
      spotHealingOptions_.sizePx,
      QStringLiteral(" px"),
      card,
      [this](int value) {
        spotHealingOptions_.sizePx = value;
        emit spotHealingSizeChanged(value);
      },
      &spotSizeSlider_));

  layout->addWidget(createSliderField(
      QStringLiteral("硬度"),
      0,
      100,
      spotHealingOptions_.hardness,
      QStringLiteral("%"),
      card,
      [this](int value) {
        spotHealingOptions_.hardness = value;
        emit spotHealingHardnessChanged(value);
      },
      &spotHardnessSlider_));

  auto* typeLabel = new QLabel(QStringLiteral("类型"), card);
  typeLabel->setObjectName(QStringLiteral("inspectorFieldLabel"));
  layout->addWidget(typeLabel);

  auto* typeLayout = new QVBoxLayout();
  typeLayout->setContentsMargins(0, 0, 0, 0);
  typeLayout->setSpacing(4);
  for (std::size_t i = 0; i < kSpotTypeSpecs.size(); ++i) {
    const auto& spec = kSpotTypeSpecs[i];
    auto* btn = new QPushButton(QString::fromUtf16(spec.label), card);
    btn->setObjectName(QStringLiteral("inspectorModeButton"));
    btn->setToolTip(QString::fromUtf16(spec.tooltip));
    btn->setCursor(Qt::PointingHandCursor);
    btn->setFocusPolicy(Qt::TabFocus);
    connect(btn, &QPushButton::clicked, this, [this, type = spec.type]() {
      spotHealingOptions_.type = type;
      updateSpotHealingTypeButtons();
      emit spotHealingTypeChanged(type);
    });
    spotTypeButtons_[i] = btn;
    typeLayout->addWidget(btn);
  }
  layout->addLayout(typeLayout);

  spotSampleAllCheck_ = new QCheckBox(QStringLiteral("对所有图层取样"), card);
  spotSampleAllCheck_->setObjectName(QStringLiteral("inspectorCheckBox"));
  spotSampleAllCheck_->setChecked(spotHealingOptions_.sampleAllLayers);
  spotSampleAllCheck_->setCursor(Qt::PointingHandCursor);
  connect(spotSampleAllCheck_, &QCheckBox::toggled, this, [this](bool checked) {
    spotHealingOptions_.sampleAllLayers = checked;
    emit spotHealingSampleAllChanged(checked);
  });
  layout->addWidget(spotSampleAllCheck_);

  auto* hint = new QLabel(
      QStringLiteral("直接左键涂抹污点或折痕，松手自动无痕修复；[ / ] 调节大小，Shift+[ / ] 调节硬度，支持套索选区保护。"),
      card);
  hint->setObjectName(QStringLiteral("inspectorHintLabel"));
  hint->setWordWrap(true);
  layout->addWidget(hint);

  return card;
}

void PaintingInspector::applyStyleSheet() {
  const QString qss = QStringLiteral(
      "QFrame#paintingInspector {"
      "  background-color: %1;"
      "  border: 1px solid %2;"
      "}"
      "QLabel#inspectorHeader {"
      "  padding: 5px 8px;"
      "  background-color: #2b2b2b;"
      "  color: #e0e0e0;"
      "  border-bottom: 1px solid %2;"
      "}"
      "QScrollArea#inspectorScroll, QWidget#inspectorBody {"
      "  background: transparent;"
      "}"
      "QFrame#toolPropsCard {"
      "  border: 1px solid #4e6b8a;"
      "  border-radius: 3px;"
      "  background-color: #262e38;"
      "}"
      "QLabel#inspectorCardTitle {"
      "  color: #e4f0ff;"
      "  font-size: 12px;"
      "  font-weight: 600;"
      "}"
      "QLabel#inspectorCardShortcut {"
      "  padding: 0px 5px;"
      "  border: 1px solid #59799c;"
      "  border-radius: 2px;"
      "  background-color: #1f2a36;"
      "  color: #b8d7ff;"
      "  font-size: 11px;"
      "}"
      "QLabel#inspectorFieldLabel {"
      "  color: #c8c8c8;"
      "  font-size: 12px;"
      "}"
      "QLabel#cloneStatusBox, QLabel#moveStatusBox, QLabel#lassoStatusBox {"
      "  padding: 4px 6px;"
      "  border: 1px solid #445364;"
      "  border-radius: 3px;"
      "  background-color: #1f262e;"
      "  color: #b8cde3;"
      "  font-size: 11px;"
      "}"
      "QLabel#cloneNoticeBox {"
      "  padding: 5px 6px;"
      "  border: 1px solid #8c6b36;"
      "  border-radius: 3px;"
      "  background-color: #3b2f1c;"
      "  color: #f6dca8;"
      "  font-size: 11px;"
      "}"
      "QLabel#inspectorHintLabel {"
      "  color: #a8b5c4;"
      "  font-size: 11px;"
      "}"
      "QCheckBox#inspectorCheckBox {"
      "  color: #d6d6d6;"
      "  font-size: 12px;"
      "  spacing: 6px;"
      "}"
      "QPushButton#inspectorModeButton, QPushButton#inspectorActionButton,"
      "QPushButton#inspectorColorRangeButton, QPushButton#inspectorTransformSelectionButton,"
      "QPushButton#inspectorTransformActionButton, QPushButton#inspectorMoveAlignButton {"
      "  padding: 4px 4px;"
      "  border: 1px solid #555555;"
      "  border-radius: 3px;"
      "  background-color: #3a3a3a;"
      "  color: #e0e0e0;"
      "  font-size: 12px;"
      "  outline: none;"
      "}"
      "QPushButton#inspectorTransformCommitButton {"
      "  padding: 4px 4px;"
      "  border: 1px solid #5aa9ff;"
      "  border-radius: 3px;"
      "  background-color: #2c5582;"
      "  color: #ffffff;"
      "  font-size: 12px;"
      "  font-weight: 600;"
      "  outline: none;"
      "}"
      "QPushButton#inspectorTransformCommitButton:hover {"
      "  background-color: #36689e;"
      "}"
      "QPushButton#inspectorModeButton:hover:enabled,"
      "QPushButton#inspectorActionButton:hover:enabled,"
      "QPushButton#inspectorColorRangeButton:hover:enabled,"
      "QPushButton#inspectorTransformSelectionButton:hover:enabled,"
      "QPushButton#inspectorTransformActionButton:hover:enabled,"
      "QPushButton#inspectorMoveAlignButton:hover:enabled {"
      "  background-color: #4b4b4b;"
      "}"
      "QPushButton#inspectorModeButton[active=\"true\"] {"
      "  border: 1px solid #5aa9ff;"
      "  background-color: #2c5582;"
      "  color: #ffffff;"
      "  font-weight: 600;"
      "}"
      "QPushButton#inspectorActionButton:disabled,"
      "QPushButton#inspectorColorRangeButton:disabled,"
      "QPushButton#inspectorTransformSelectionButton:disabled,"
      "QPushButton#inspectorTransformActionButton:disabled,"
      "QPushButton#inspectorMoveAlignButton:disabled {"
      "  color: #888888;"
      "  background-color: #323232;"
      "  border: 1px solid #444444;"
      "}"
      "QSlider#inspectorSlider::groove:horizontal {"
      "  height: 4px;"
      "  border-radius: 2px;"
      "  background: #525252;"
      "}"
      "QSlider#inspectorSlider::handle:horizontal {"
      "  width: 10px;"
      "  height: 10px;"
      "  margin: -3px 0px;"
      "  border: 1px solid #1f1f1f;"
      "  border-radius: 5px;"
      "  background: #d8d8d8;"
      "}"
      "QSlider#inspectorSlider::handle:horizontal:hover {"
      "  background: #f0f0f0;"
      "}"
      "QScrollBar:vertical {"
      "  width: 10px;"
      "  background: %1;"
      "}"
      "QScrollBar::handle:vertical {"
      "  background: #4a4a4a;"
      "  border: 2px solid %1;"
      "  border-radius: 5px;"
      "  min-height: 24px;"
      "}"
      "QScrollBar::handle:vertical:hover {"
      "  background: #626262;"
      "}"
      "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical {"
      "  height: 0px;"
      "}")
                          .arg(QString::fromLatin1(theme::kColorPanel))
                          .arg(QString::fromLatin1(theme::kColorLine));
  setStyleSheet(qss);
}

void PaintingInspector::setActiveTool(PaintingActiveTool tool) {
  if (activeTool_ == tool) {
    return;
  }
  activeTool_ = tool;
  updateVisibleCards();
}

void PaintingInspector::setMoveToolOptions(const MoveToolUiOptions& options) {
  moveOptions_ = options;
  if (moveTransformCheck_ && moveTransformCheck_->isChecked() != options.showTransformControls) {
    moveTransformCheck_->setChecked(options.showTransformControls);
  }
}

void PaintingInspector::setMoveTargetState(
    bool hasMovableContent,
    bool hasSelection,
    const QRect& bounds) {
  for (auto* btn : moveAlignButtons_) {
    if (btn) {
      btn->setEnabled(hasMovableContent && !bounds.isEmpty());
    }
  }
  if (moveStatusBox_) {
    if (!hasMovableContent || bounds.isEmpty()) {
      moveStatusBox_->setText(QStringLiteral("当前无可移动内容"));
    } else if (hasSelection) {
      moveStatusBox_->setText(
          QStringLiteral("选区像素：%1 × %2 px").arg(bounds.width()).arg(bounds.height()));
    } else {
      moveStatusBox_->setText(
          QStringLiteral("当前图层：%1 × %2 px").arg(bounds.width()).arg(bounds.height()));
    }
  }
}

void PaintingInspector::setLassoOptions(const LassoUiOptions& options) {
  lassoOptions_ = options;
  if (lassoFeatherSlider_ && lassoFeatherSlider_->value() != options.featherPx) {
    lassoFeatherSlider_->setValue(options.featherPx);
  }
  if (lassoAntiAliasCheck_ && lassoAntiAliasCheck_->isChecked() != options.antiAlias) {
    lassoAntiAliasCheck_->setChecked(options.antiAlias);
  }
  updateLassoModeButtons();
}

void PaintingInspector::setLassoSelectionState(
    bool hasCanvas,
    bool hasSelection,
    const QRect& bounds,
    bool hasVisibleContour,
    bool canExtractPixels) {
  // 0: 全选, 1: 反选, 2: 取消选区, 3: 清除内容, 4: 拷贝图层, 5: 剪切图层
  if (lassoActionButtons_[0]) {
    lassoActionButtons_[0]->setEnabled(hasCanvas);
  }
  if (lassoActionButtons_[1]) {
    lassoActionButtons_[1]->setEnabled(hasSelection);
  }
  if (lassoActionButtons_[2]) {
    lassoActionButtons_[2]->setEnabled(hasSelection);
  }
  const bool canEditPixels = hasSelection && canExtractPixels;
  if (lassoActionButtons_[3]) {
    lassoActionButtons_[3]->setEnabled(canEditPixels);
  }
  if (lassoActionButtons_[4]) {
    lassoActionButtons_[4]->setEnabled(canEditPixels);
  }
  if (lassoActionButtons_[5]) {
    lassoActionButtons_[5]->setEnabled(canEditPixels);
  }
  if (colorRangeQuickButton_) {
    colorRangeQuickButton_->setEnabled(canExtractPixels);
  }
  if (transformSelectionQuickButton_) {
    transformSelectionQuickButton_->setEnabled(hasSelection);
  }

  if (lassoStatusBox_) {
    if (hasSelection && !bounds.isEmpty()) {
      lassoStatusBox_->setText(
          QStringLiteral("选区：%1 × %2 px").arg(bounds.width()).arg(bounds.height()));
    } else {
      lassoStatusBox_->setText(QStringLiteral("当前无选区"));
    }
  }
  if (lassoNoticeLabel_) {
    if (hasSelection && !hasVisibleContour) {
      lassoNoticeLabel_->setText(QStringLiteral("任何像素都不大于 50% 选择，选区边将不可见。"));
      lassoNoticeLabel_->show();
    } else {
      lassoNoticeLabel_->clear();
      lassoNoticeLabel_->hide();
    }
  }
}

void PaintingInspector::setCloneStampOptions(const CloneStampUiOptions& options) {
  cloneOptions_ = options;
  if (cloneSizeSlider_ && cloneSizeSlider_->value() != options.sizePx) {
    cloneSizeSlider_->setValue(options.sizePx);
  }
  if (cloneHardnessSlider_ && cloneHardnessSlider_->value() != options.hardness) {
    cloneHardnessSlider_->setValue(options.hardness);
  }
  if (cloneOpacitySlider_ && cloneOpacitySlider_->value() != options.opacity) {
    cloneOpacitySlider_->setValue(options.opacity);
  }
  if (cloneFlowSlider_ && cloneFlowSlider_->value() != options.flow) {
    cloneFlowSlider_->setValue(options.flow);
  }
  if (cloneAlignedCheck_ && cloneAlignedCheck_->isChecked() != options.aligned) {
    cloneAlignedCheck_->setChecked(options.aligned);
  }
  updateCloneSampleButtons();
}

void PaintingInspector::setCloneSamplePoint(std::optional<QPoint> samplePoint) {
  if (!cloneStatusBox_) {
    return;
  }
  if (samplePoint.has_value()) {
    cloneStatusBox_->setText(
        QStringLiteral("已定义源点：(%1, %2)").arg(samplePoint->x()).arg(samplePoint->y()));
  } else {
    cloneStatusBox_->setText(QStringLiteral("未定义源点"));
  }
}

void PaintingInspector::setCloneNotice(const QString& notice) {
  if (!cloneNoticeLabel_) {
    return;
  }
  cloneNoticeLabel_->setText(notice);
  cloneNoticeLabel_->setVisible(!notice.isEmpty());
}

void PaintingInspector::setSpotHealingOptions(const SpotHealingUiOptions& options) {
  spotHealingOptions_ = options;
  if (spotSizeSlider_ && spotSizeSlider_->value() != options.sizePx) {
    spotSizeSlider_->setValue(options.sizePx);
  }
  if (spotHardnessSlider_ && spotHardnessSlider_->value() != options.hardness) {
    spotHardnessSlider_->setValue(options.hardness);
  }
  if (spotSampleAllCheck_ && spotSampleAllCheck_->isChecked() != options.sampleAllLayers) {
    spotSampleAllCheck_->setChecked(options.sampleAllLayers);
  }
  updateSpotHealingTypeButtons();
}

void PaintingInspector::setSelectionTransformState(bool active, SelectionTransformMode mode) {
  selTransformActive_ = active;
  selTransformMode_ = mode;
  updateSelectionTransformModeButtons();
  updateVisibleCards();
}

void PaintingInspector::applyResponsiveMetrics(int panelWidth) {
  setFixedWidth(panelWidth);
}

void PaintingInspector::updateVisibleCards() {
  if (selectionTransformCard_) {
    selectionTransformCard_->setVisible(selTransformActive_);
  }
  if (moveCard_) {
    moveCard_->setVisible(!selTransformActive_ && activeTool_ == PaintingActiveTool::Move);
  }
  if (cloneCard_) {
    cloneCard_->setVisible(!selTransformActive_ && activeTool_ == PaintingActiveTool::CloneStamp);
  }
  if (lassoCard_) {
    lassoCard_->setVisible(!selTransformActive_ && activeTool_ == PaintingActiveTool::Lasso);
  }
  if (spotHealingCard_) {
    spotHealingCard_->setVisible(
        !selTransformActive_ && activeTool_ == PaintingActiveTool::SpotHealing);
  }
}

void PaintingInspector::updateSelectionTransformModeButtons() {
  if (selTransformModeButtons_[0]) {
    selTransformModeButtons_[0]->setProperty(
        "active", selTransformMode_ == SelectionTransformMode::FreeTransform);
    refreshWidgetStyle(selTransformModeButtons_[0]);
  }
  if (selTransformModeButtons_[1]) {
    selTransformModeButtons_[1]->setProperty(
        "active", selTransformMode_ == SelectionTransformMode::Distort);
    refreshWidgetStyle(selTransformModeButtons_[1]);
  }
}

void PaintingInspector::updateLassoModeButtons() {
  for (std::size_t i = 0; i < kLassoModeSpecs.size(); ++i) {
    if (lassoModeButtons_[i]) {
      lassoModeButtons_[i]->setProperty("active", lassoOptions_.mode == kLassoModeSpecs[i].mode);
      refreshWidgetStyle(lassoModeButtons_[i]);
    }
  }
}

void PaintingInspector::updateCloneSampleButtons() {
  for (std::size_t i = 0; i < kCloneSampleSpecs.size(); ++i) {
    if (cloneSampleButtons_[i]) {
      cloneSampleButtons_[i]->setProperty(
          "active", cloneOptions_.sampleMode == kCloneSampleSpecs[i].mode);
      refreshWidgetStyle(cloneSampleButtons_[i]);
    }
  }
}

void PaintingInspector::updateSpotHealingTypeButtons() {
  for (std::size_t i = 0; i < kSpotTypeSpecs.size(); ++i) {
    if (spotTypeButtons_[i]) {
      spotTypeButtons_[i]->setProperty(
          "active", spotHealingOptions_.type == kSpotTypeSpecs[i].type);
      refreshWidgetStyle(spotTypeButtons_[i]);
    }
  }
}

}  // namespace xuandu
