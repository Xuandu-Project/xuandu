#include "pages/painting-restoration/components/inspector/LassoInspectorCard.h"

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

}  // namespace

LassoInspectorCard::LassoInspectorCard(QWidget* parent) : QFrame(parent) {
  setObjectName(QStringLiteral("toolPropsCard"));
  setAccessibleName(QStringLiteral("套索工具选项"));

  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(7, 7, 7, 7);
  layout->setSpacing(7);

  layout->addWidget(
      inspector_ui::createCardTitleRow(QStringLiteral("套索选区"), QStringLiteral("L"), this));

  auto* modeGrid = new QGridLayout();
  modeGrid->setContentsMargins(0, 0, 0, 0);
  modeGrid->setSpacing(4);
  for (std::size_t i = 0; i < kLassoModeSpecs.size(); ++i) {
    const auto& spec = kLassoModeSpecs[i];
    auto* btn = new QPushButton(QString::fromUtf16(spec.label), this);
    btn->setObjectName(QStringLiteral("inspectorModeButton"));
    btn->setToolTip(QString::fromUtf16(spec.tooltip));
    btn->setCursor(Qt::PointingHandCursor);
    btn->setFocusPolicy(Qt::TabFocus);
    connect(btn, &QPushButton::clicked, this, [this, mode = spec.mode]() {
      options_.mode = mode;
      updateModeButtons();
      emit modeChanged(mode);
    });
    modeButtons_[i] = btn;
    modeGrid->addWidget(btn, static_cast<int>(i / 2), static_cast<int>(i % 2));
  }
  layout->addLayout(modeGrid);

  layout->addWidget(inspector_ui::createSliderField(
      QStringLiteral("羽化"),
      0,
      100,
      options_.featherPx,
      QStringLiteral(" px"),
      this,
      [this](int value) {
        options_.featherPx = value;
        emit featherChanged(value);
      },
      &featherSlider_));

  antiAliasCheck_ = new QCheckBox(QStringLiteral("消除锯齿"), this);
  antiAliasCheck_->setObjectName(QStringLiteral("inspectorCheckBox"));
  antiAliasCheck_->setChecked(options_.antiAlias);
  antiAliasCheck_->setCursor(Qt::PointingHandCursor);
  connect(antiAliasCheck_, &QCheckBox::toggled, this, [this](bool checked) {
    options_.antiAlias = checked;
    emit antiAliasChanged(checked);
  });
  layout->addWidget(antiAliasCheck_);

  auto* actionGrid = new QGridLayout();
  actionGrid->setContentsMargins(0, 0, 0, 0);
  actionGrid->setSpacing(4);
  for (std::size_t i = 0; i < kLassoActionSpecs.size(); ++i) {
    const auto& spec = kLassoActionSpecs[i];
    auto* btn = new QPushButton(QString::fromUtf16(spec.label), this);
    btn->setObjectName(QStringLiteral("inspectorActionButton"));
    btn->setToolTip(QString::fromUtf16(spec.tooltip));
    btn->setCursor(Qt::PointingHandCursor);
    btn->setEnabled(false);
    btn->setFocusPolicy(Qt::TabFocus);
    connect(btn, &QPushButton::clicked, this, [this, idx = i]() {
      switch (idx) {
        case 0:
          emit selectAllRequested();
          break;
        case 1:
          emit invertRequested();
          break;
        case 2:
          emit deselectRequested();
          break;
        case 3:
          emit clearContentRequested();
          break;
        case 4:
          emit layerViaCopyRequested();
          break;
        case 5:
          emit layerViaCutRequested();
          break;
        default:
          break;
      }
    });
    actionButtons_[i] = btn;
    actionGrid->addWidget(btn, static_cast<int>(i / 2), static_cast<int>(i % 2));
  }
  layout->addLayout(actionGrid);

  colorRangeQuickButton_ = new QPushButton(QStringLiteral("色彩范围…"), this);
  colorRangeQuickButton_->setObjectName(QStringLiteral("inspectorColorRangeButton"));
  colorRangeQuickButton_->setToolTip(QStringLiteral("按颜色/明度精确创建选区（选择 → 色彩范围）"));
  colorRangeQuickButton_->setCursor(Qt::PointingHandCursor);
  colorRangeQuickButton_->setEnabled(false);
  colorRangeQuickButton_->setFocusPolicy(Qt::TabFocus);
  connect(
      colorRangeQuickButton_, &QPushButton::clicked, this, &LassoInspectorCard::colorRangeRequested);
  layout->addWidget(colorRangeQuickButton_);

  transformSelectionQuickButton_ = new QPushButton(QStringLiteral("变换选区 → 扭曲"), this);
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

  statusBox_ = new QLabel(QStringLiteral("当前无选区"), this);
  statusBox_->setObjectName(QStringLiteral("lassoStatusBox"));
  layout->addWidget(statusBox_);

  noticeLabel_ = new QLabel(this);
  noticeLabel_->setObjectName(QStringLiteral("cloneNoticeBox"));
  noticeLabel_->setWordWrap(true);
  noticeLabel_->hide();
  layout->addWidget(noticeLabel_);

  auto* hint = new QLabel(
      QStringLiteral(
          "拖动绘制选区，Shift 加选，Alt 减选，Shift+Alt 交叉，拖选区内部可移动，按住空格拖动画布。"),
      this);
  hint->setObjectName(QStringLiteral("inspectorHintLabel"));
  hint->setWordWrap(true);
  layout->addWidget(hint);

  updateModeButtons();
}

void LassoInspectorCard::setOptions(const LassoUiOptions& options) {
  options_ = options;
  if (featherSlider_ && featherSlider_->value() != options.featherPx) {
    featherSlider_->setValue(options.featherPx);
  }
  if (antiAliasCheck_ && antiAliasCheck_->isChecked() != options.antiAlias) {
    antiAliasCheck_->setChecked(options.antiAlias);
  }
  updateModeButtons();
}

void LassoInspectorCard::setSelectionState(
    bool hasCanvas,
    bool hasSelection,
    const QRect& bounds,
    bool hasVisibleContour,
    bool canExtractPixels) {
  if (actionButtons_[0]) {
    actionButtons_[0]->setEnabled(hasCanvas);
  }
  if (actionButtons_[1]) {
    actionButtons_[1]->setEnabled(hasSelection);
  }
  if (actionButtons_[2]) {
    actionButtons_[2]->setEnabled(hasSelection);
  }
  const bool canEditPixels = hasSelection && canExtractPixels;
  if (actionButtons_[3]) {
    actionButtons_[3]->setEnabled(canEditPixels);
  }
  if (actionButtons_[4]) {
    actionButtons_[4]->setEnabled(canEditPixels);
  }
  if (actionButtons_[5]) {
    actionButtons_[5]->setEnabled(canEditPixels);
  }
  if (colorRangeQuickButton_) {
    colorRangeQuickButton_->setEnabled(canExtractPixels);
  }
  if (transformSelectionQuickButton_) {
    transformSelectionQuickButton_->setEnabled(hasSelection);
  }

  if (statusBox_) {
    if (hasSelection && !bounds.isEmpty()) {
      statusBox_->setText(
          QStringLiteral("选区：%1 × %2 px").arg(bounds.width()).arg(bounds.height()));
    } else {
      statusBox_->setText(QStringLiteral("当前无选区"));
    }
  }
  if (noticeLabel_) {
    if (hasSelection && !hasVisibleContour) {
      noticeLabel_->setText(QStringLiteral("任何像素都不大于 50% 选择，选区边将不可见。"));
      noticeLabel_->show();
    } else {
      noticeLabel_->clear();
      noticeLabel_->hide();
    }
  }
}

void LassoInspectorCard::updateModeButtons() {
  for (std::size_t i = 0; i < kLassoModeSpecs.size(); ++i) {
    if (modeButtons_[i]) {
      modeButtons_[i]->setProperty("active", options_.mode == kLassoModeSpecs[i].mode);
      inspector_ui::refreshWidgetStyle(modeButtons_[i]);
    }
  }
}

}  // namespace xuandu
