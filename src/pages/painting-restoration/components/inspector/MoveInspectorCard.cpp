#include "pages/painting-restoration/components/inspector/MoveInspectorCard.h"

#include <QCheckBox>
#include <QGridLayout>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

#include <array>

#include "pages/painting-restoration/components/inspector/InspectorCardUtils.h"

namespace xuandu {

namespace {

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

}  // namespace

MoveInspectorCard::MoveInspectorCard(QWidget* parent) : QFrame(parent) {
  setObjectName(QStringLiteral("toolPropsCard"));
  setAccessibleName(QStringLiteral("移动工具选项"));

  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(7, 7, 7, 7);
  layout->setSpacing(7);

  layout->addWidget(
      inspector_ui::createCardTitleRow(QStringLiteral("移动工具"), QStringLiteral("V"), this));

  transformCheck_ = new QCheckBox(QStringLiteral("显示边界框"), this);
  transformCheck_->setObjectName(QStringLiteral("inspectorCheckBox"));
  transformCheck_->setChecked(options_.showTransformControls);
  transformCheck_->setCursor(Qt::PointingHandCursor);
  connect(transformCheck_, &QCheckBox::toggled, this, [this](bool checked) {
    options_.showTransformControls = checked;
    emit showTransformChanged(checked);
  });
  layout->addWidget(transformCheck_);

  auto* alignLabel = new QLabel(QStringLiteral("对齐画布"), this);
  alignLabel->setObjectName(QStringLiteral("inspectorFieldLabel"));
  layout->addWidget(alignLabel);

  auto* alignGrid = new QGridLayout();
  alignGrid->setContentsMargins(0, 0, 0, 0);
  alignGrid->setSpacing(4);
  for (std::size_t i = 0; i < kMoveAlignSpecs.size(); ++i) {
    const auto& spec = kMoveAlignSpecs[i];
    auto* btn = new QPushButton(QString::fromUtf16(spec.label), this);
    btn->setObjectName(QStringLiteral("inspectorMoveAlignButton"));
    btn->setToolTip(QString::fromUtf16(spec.tooltip));
    btn->setCursor(Qt::PointingHandCursor);
    btn->setEnabled(false);
    btn->setFocusPolicy(Qt::TabFocus);
    connect(btn, &QPushButton::clicked, this, [this, mode = spec.mode]() {
      emit alignRequested(mode);
    });
    alignButtons_[i] = btn;
    alignGrid->addWidget(btn, static_cast<int>(i / 3), static_cast<int>(i % 3));
  }
  layout->addLayout(alignGrid);

  statusBox_ = new QLabel(QStringLiteral("当前无可移动内容"), this);
  statusBox_->setObjectName(QStringLiteral("moveStatusBox"));
  layout->addWidget(statusBox_);

  auto* hint = new QLabel(
      QStringLiteral(
          "拖动移动图层或选区像素；Shift 锁定水平/垂直/45°；Alt 拖动复制；方向键微调 1px（Shift "
          "10px）。"),
      this);
  hint->setObjectName(QStringLiteral("inspectorHintLabel"));
  hint->setWordWrap(true);
  layout->addWidget(hint);
}

void MoveInspectorCard::setOptions(const MoveToolUiOptions& options) {
  options_ = options;
  if (transformCheck_ && transformCheck_->isChecked() != options.showTransformControls) {
    transformCheck_->setChecked(options.showTransformControls);
  }
}

void MoveInspectorCard::setTargetState(
    bool hasMovableContent,
    bool hasSelection,
    const QRect& bounds) {
  for (auto* btn : alignButtons_) {
    if (btn) {
      btn->setEnabled(hasMovableContent && !bounds.isEmpty());
    }
  }
  if (statusBox_) {
    if (!hasMovableContent || bounds.isEmpty()) {
      statusBox_->setText(QStringLiteral("当前无可移动内容"));
    } else if (hasSelection) {
      statusBox_->setText(
          QStringLiteral("选区像素：%1 × %2 px").arg(bounds.width()).arg(bounds.height()));
    } else {
      statusBox_->setText(
          QStringLiteral("当前图层：%1 × %2 px").arg(bounds.width()).arg(bounds.height()));
    }
  }
}

}  // namespace xuandu
