#include "pages/painting-restoration/components/inspector/SelectionTransformInspectorCard.h"

#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

#include <array>
#include <utility>

#include "pages/painting-restoration/components/inspector/InspectorCardUtils.h"

namespace xuandu {

SelectionTransformInspectorCard::SelectionTransformInspectorCard(QWidget* parent) : QFrame(parent) {
  setObjectName(QStringLiteral("toolPropsCard"));
  setAccessibleName(QStringLiteral("变换选区选项"));

  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(7, 7, 7, 7);
  layout->setSpacing(7);

  layout->addWidget(
      inspector_ui::createCardTitleRow(QStringLiteral("变换选区"), QStringLiteral("扭曲"), this));

  auto* modeLabel = new QLabel(QStringLiteral("变换模式"), this);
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
    auto* btn = new QPushButton(modeSpecs[i].first, this);
    btn->setObjectName(QStringLiteral("inspectorModeButton"));
    btn->setCursor(Qt::PointingHandCursor);
    btn->setFocusPolicy(Qt::TabFocus);
    const SelectionTransformMode mode = modeSpecs[i].second;
    connect(btn, &QPushButton::clicked, this, [this, mode]() {
      mode_ = mode;
      updateModeButtons();
      emit modeChanged(mode);
    });
    modeButtons_[i] = btn;
    modeRow->addWidget(btn, 1);
  }
  layout->addLayout(modeRow);

  auto* quickGrid = new QGridLayout();
  quickGrid->setContentsMargins(0, 0, 0, 0);
  quickGrid->setSpacing(4);

  auto addQuickBtn = [&](const QString& text, int row, int col, auto slotFn) {
    auto* btn = new QPushButton(text, this);
    btn->setObjectName(QStringLiteral("inspectorTransformActionButton"));
    btn->setCursor(Qt::PointingHandCursor);
    btn->setFocusPolicy(Qt::TabFocus);
    connect(btn, &QPushButton::clicked, this, slotFn);
    quickGrid->addWidget(btn, row, col);
  };
  addQuickBtn(QStringLiteral("水平翻转"), 0, 0, [this]() { emit flipHRequested(); });
  addQuickBtn(QStringLiteral("垂直翻转"), 0, 1, [this]() { emit flipVRequested(); });
  addQuickBtn(QStringLiteral("顺转 90°"), 1, 0, [this]() { emit rotate90Requested(true); });
  addQuickBtn(QStringLiteral("逆转 90°"), 1, 1, [this]() { emit rotate90Requested(false); });
  layout->addLayout(quickGrid);

  auto* confirmRow = new QHBoxLayout();
  confirmRow->setContentsMargins(0, 0, 0, 0);
  confirmRow->setSpacing(4);

  auto* resetBtn = new QPushButton(QStringLiteral("重置"), this);
  resetBtn->setObjectName(QStringLiteral("inspectorTransformActionButton"));
  resetBtn->setCursor(Qt::PointingHandCursor);
  connect(
      resetBtn, &QPushButton::clicked, this, &SelectionTransformInspectorCard::resetRequested);

  auto* cancelBtn = new QPushButton(QStringLiteral("取消"), this);
  cancelBtn->setObjectName(QStringLiteral("inspectorTransformActionButton"));
  cancelBtn->setToolTip(QStringLiteral("取消变换 (Esc)"));
  cancelBtn->setCursor(Qt::PointingHandCursor);
  connect(
      cancelBtn, &QPushButton::clicked, this, &SelectionTransformInspectorCard::cancelRequested);

  auto* commitBtn = new QPushButton(QStringLiteral("应用"), this);
  commitBtn->setObjectName(QStringLiteral("inspectorTransformCommitButton"));
  commitBtn->setToolTip(QStringLiteral("应用选区变换 (Enter)"));
  commitBtn->setCursor(Qt::PointingHandCursor);
  connect(
      commitBtn, &QPushButton::clicked, this, &SelectionTransformInspectorCard::commitRequested);

  confirmRow->addWidget(resetBtn, 1);
  confirmRow->addWidget(cancelBtn, 1);
  confirmRow->addWidget(commitBtn, 1);
  layout->addLayout(confirmRow);

  auto* hint = new QLabel(
      QStringLiteral(
          "扭曲模式可自由拖曳任意角点或边中点；Alt 对称变形，Shift 轴向吸附，右键画布切换模式，Enter/双击确认，Esc 取消。"),
      this);
  hint->setObjectName(QStringLiteral("inspectorHintLabel"));
  hint->setWordWrap(true);
  layout->addWidget(hint);

  hide();
  updateModeButtons();
}

void SelectionTransformInspectorCard::setMode(SelectionTransformMode mode) {
  mode_ = mode;
  updateModeButtons();
}

void SelectionTransformInspectorCard::updateModeButtons() {
  if (modeButtons_[0]) {
    modeButtons_[0]->setProperty("active", mode_ == SelectionTransformMode::FreeTransform);
    inspector_ui::refreshWidgetStyle(modeButtons_[0]);
  }
  if (modeButtons_[1]) {
    modeButtons_[1]->setProperty("active", mode_ == SelectionTransformMode::Distort);
    inspector_ui::refreshWidgetStyle(modeButtons_[1]);
  }
}

}  // namespace xuandu
