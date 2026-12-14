#include "pages/painting-restoration/components/PaintingTools.h"

#include <QFont>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QSizePolicy>
#include <QStyle>
#include <QVBoxLayout>

#include <algorithm>
#include <array>

#include "app/AppTheme.h"
#include "pages/painting-restoration/components/ColorWheel.h"

namespace xuandu {

namespace {

enum class ToolButtonId {
  NewLayer,
  DuplicateLayer,
  NewGroup,
  Move,
  Lasso,
  CloneStamp,
  SpotHealing,
  AiRestoration,
  ColorCalibration,
  Eyedropper,
};

struct ToolButtonSpec {
  ToolButtonId id;
  const char16_t* label;
};

constexpr std::array<ToolButtonSpec, 10> kPaintingToolSpecs = {{
    {ToolButtonId::NewLayer, u"新建图层"},
    {ToolButtonId::DuplicateLayer, u"复制图层"},
    {ToolButtonId::NewGroup, u"新建组"},
    {ToolButtonId::Move, u"移动工具"},
    {ToolButtonId::Lasso, u"套索工具"},
    {ToolButtonId::CloneStamp, u"仿制图章"},
    {ToolButtonId::SpotHealing, u"污点修复画笔"},
    {ToolButtonId::AiRestoration, u"AI 自动修复"},
    {ToolButtonId::ColorCalibration, u"手动校色"},
    {ToolButtonId::Eyedropper, u"吸管工具"},
}};

void refreshWidgetStyle(QWidget* widget) {
  if (!widget) {
    return;
  }
  widget->style()->unpolish(widget);
  widget->style()->polish(widget);
  widget->update();
}

}  // namespace

PaintingTools::PaintingTools(QWidget* parent) : QFrame(parent) {
  setObjectName(QStringLiteral("paintingTools"));
  setAccessibleName(QStringLiteral("书画修复工具"));
  setAttribute(Qt::WA_StyledBackground, true);

  buildUi();
  applyStyleSheet();
  setCanDuplicateLayer(false);
  updateToolButtonStates();
}

void PaintingTools::buildUi() {
  auto* rootLayout = new QVBoxLayout(this);
  rootLayout->setContentsMargins(8, 8, 8, 8);
  rootLayout->setSpacing(8);

  QFont baseFont(QString::fromLatin1(theme::kFontUi));
  baseFont.setPixelSize(14);

  backButton_ = new QPushButton(QStringLiteral("返回"), this);
  backButton_->setObjectName(QStringLiteral("paintingBackButton"));
  backButton_->setFont(baseFont);
  backButton_->setCursor(Qt::PointingHandCursor);
  backButton_->setFocusPolicy(Qt::TabFocus);
  connect(backButton_, &QPushButton::clicked, this, &PaintingTools::backRequested);
  rootLayout->addWidget(backButton_);

  auto* projectBtnRow = new QHBoxLayout();
  projectBtnRow->setContentsMargins(0, 0, 0, 0);
  projectBtnRow->setSpacing(5);

  QFont projectBtnFont(QString::fromLatin1(theme::kFontUi));
  projectBtnFont.setPixelSize(12);
  projectBtnFont.setWeight(QFont::DemiBold);

  saveProjectButton_ = new QPushButton(QStringLiteral("保存项目"), this);
  saveProjectButton_->setObjectName(QStringLiteral("paintingSaveProjectButton"));
  saveProjectButton_->setToolTip(QStringLiteral("保存项目 (.yunhua) (Ctrl+S)"));
  saveProjectButton_->setFont(projectBtnFont);
  saveProjectButton_->setCursor(Qt::PointingHandCursor);
  saveProjectButton_->setFocusPolicy(Qt::TabFocus);
  saveProjectButton_->setMinimumWidth(0);
  saveProjectButton_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  connect(saveProjectButton_, &QPushButton::clicked, this, &PaintingTools::saveProjectRequested);

  saveAsProjectButton_ = new QPushButton(QStringLiteral("另存为"), this);
  saveAsProjectButton_->setObjectName(QStringLiteral("paintingSaveAsProjectButton"));
  saveAsProjectButton_->setToolTip(QStringLiteral("项目另存为 (.yunhua) (Ctrl+Shift+S)"));
  saveAsProjectButton_->setFont(projectBtnFont);
  saveAsProjectButton_->setCursor(Qt::PointingHandCursor);
  saveAsProjectButton_->setFocusPolicy(Qt::TabFocus);
  saveAsProjectButton_->setMinimumWidth(0);
  saveAsProjectButton_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  connect(saveAsProjectButton_, &QPushButton::clicked, this, &PaintingTools::saveProjectAsRequested);

  projectBtnRow->addWidget(saveProjectButton_, 1);
  projectBtnRow->addWidget(saveAsProjectButton_, 1);
  rootLayout->addLayout(projectBtnRow);

  openButton_ = new QPushButton(QStringLiteral("打开图片"), this);
  openButton_->setObjectName(QStringLiteral("paintingOpenButton"));
  openButton_->setToolTip(QStringLiteral("打开图像文件 (Ctrl+O)"));
  QFont openFont = baseFont;
  openFont.setWeight(QFont::DemiBold);
  openButton_->setFont(openFont);
  openButton_->setCursor(Qt::PointingHandCursor);
  openButton_->setFocusPolicy(Qt::TabFocus);
  connect(openButton_, &QPushButton::clicked, this, &PaintingTools::openFileRequested);
  rootLayout->addWidget(openButton_);

  importErrorLabel_ = new QLabel(this);
  importErrorLabel_->setObjectName(QStringLiteral("paintingImportError"));
  importErrorLabel_->setWordWrap(true);
  importErrorLabel_->hide();
  rootLayout->addWidget(importErrorLabel_);

  auto* wheelPanel = new QWidget(this);
  wheelPanel->setObjectName(QStringLiteral("colorWheelPanel"));
  auto* wheelLayout = new QVBoxLayout(wheelPanel);
  wheelLayout->setContentsMargins(4, 2, 4, 2);
  wheelLayout->setSpacing(6);
  wheelLayout->setAlignment(Qt::AlignCenter);

  colorWheel_ = new ColorWheel(wheelPanel);
  wheelLayout->addWidget(colorWheel_, 0, Qt::AlignCenter);

  auto* swatchRow = new QWidget(wheelPanel);
  swatchRow->setObjectName(QStringLiteral("colorWheelSwatchRow"));
  auto* swatchLayout = new QHBoxLayout(swatchRow);
  swatchLayout->setContentsMargins(4, 2, 4, 2);
  swatchLayout->setSpacing(6);
  swatchLayout->setAlignment(Qt::AlignCenter);

  colorSwatch_ = new QFrame(swatchRow);
  colorSwatch_->setObjectName(QStringLiteral("colorWheelSwatch"));
  colorSwatch_->setFixedSize(18, 18);

  colorHexLabel_ = new QLabel(swatchRow);
  colorHexLabel_->setObjectName(QStringLiteral("colorWheelHexLabel"));
  colorHexLabel_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);

  swatchLayout->addWidget(colorSwatch_);
  swatchLayout->addWidget(colorHexLabel_);
  wheelLayout->addWidget(swatchRow, 0, Qt::AlignCenter);

  connect(colorWheel_, &ColorWheel::colorChanged, this, &PaintingTools::syncColorReadout);
  syncColorReadout(colorWheel_->color());
  rootLayout->addWidget(wheelPanel);

  auto* toolScroll = new QScrollArea(this);
  toolScroll->setObjectName(QStringLiteral("paintingToolScroll"));
  toolScroll->setFrameShape(QFrame::NoFrame);
  toolScroll->setWidgetResizable(true);
  toolScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

  auto* toolListContainer = new QWidget(toolScroll);
  toolListContainer->setObjectName(QStringLiteral("paintingToolList"));
  auto* toolListLayout = new QVBoxLayout(toolListContainer);
  toolListLayout->setContentsMargins(0, 0, 2, 0);
  toolListLayout->setSpacing(5);

  QFont toolFont(QString::fromLatin1(theme::kFontUi));
  toolFont.setPixelSize(13);

  for (const auto& spec : kPaintingToolSpecs) {
    auto* button = new QPushButton(QString::fromUtf16(spec.label), toolListContainer);
    button->setObjectName(QStringLiteral("paintingToolButton"));
    button->setFont(toolFont);
    button->setCursor(Qt::PointingHandCursor);
    button->setFocusPolicy(Qt::TabFocus);
    button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    switch (spec.id) {
      case ToolButtonId::NewLayer:
        button->setToolTip(QStringLiteral("新建透明图层 (Ctrl+Shift+N)"));
        connect(button, &QPushButton::clicked, this, &PaintingTools::createLayerRequested);
        break;
      case ToolButtonId::DuplicateLayer:
        duplicateLayerButton_ = button;
        button->setToolTip(QStringLiteral("复制选中图层或组 (Ctrl+J)"));
        connect(button, &QPushButton::clicked, this, &PaintingTools::duplicateLayerRequested);
        break;
      case ToolButtonId::NewGroup:
        button->setToolTip(QStringLiteral("新建图层组（按 Ctrl+G 可将选中图层直接编组）"));
        connect(button, &QPushButton::clicked, this, &PaintingTools::createGroupRequested);
        break;
      case ToolButtonId::Move:
        moveButton_ = button;
        button->setToolTip(QStringLiteral("移动工具 (V)"));
        connect(button, &QPushButton::clicked, this, &PaintingTools::toggleMoveRequested);
        break;
      case ToolButtonId::Lasso:
        lassoButton_ = button;
        button->setToolTip(QStringLiteral("套索工具 (L)"));
        connect(button, &QPushButton::clicked, this, &PaintingTools::toggleLassoRequested);
        break;
      case ToolButtonId::CloneStamp:
        cloneStampButton_ = button;
        button->setToolTip(QStringLiteral("仿制图章 (S)"));
        connect(button, &QPushButton::clicked, this, &PaintingTools::toggleCloneStampRequested);
        break;
      case ToolButtonId::SpotHealing:
        spotHealingButton_ = button;
        button->setToolTip(QStringLiteral("污点修复画笔 (J)"));
        connect(button, &QPushButton::clicked, this, &PaintingTools::toggleSpotHealingRequested);
        break;
      case ToolButtonId::AiRestoration:
        aiRestorationButton_ = button;
        button->setToolTip(QStringLiteral("AI 大模型局部自动修复（框选区域后一键修复）"));
        connect(button, &QPushButton::clicked, this, &PaintingTools::toggleAiRestorationRequested);
        break;
      case ToolButtonId::ColorCalibration:
        colorCalibrationButton_ = button;
        button->setToolTip(
            QStringLiteral("PS 风格非破坏性手动校色（亮度/对比度、曲线、色相/饱和度、可选颜色）"));
        connect(
            button, &QPushButton::clicked, this, &PaintingTools::toggleColorCalibrationRequested);
        break;
      case ToolButtonId::Eyedropper:
        eyedropperButton_ = button;
        button->setToolTip(
            QStringLiteral("吸管与颜色取样器 (I)：读取 CMYK/HSB 并在画布色卡放置固定取样点 #1~#8"));
        connect(button, &QPushButton::clicked, this, &PaintingTools::toggleEyedropperRequested);
        break;
    }

    toolListLayout->addWidget(button);
  }
  toolListLayout->addStretch(1);

  toolScroll->setWidget(toolListContainer);
  rootLayout->addWidget(toolScroll, 1);
}

void PaintingTools::applyStyleSheet() {
  const QString qss = QStringLiteral(
      "QFrame#paintingTools {"
      "  background-color: %1;"
      "  border: 1px solid %2;"
      "}"
      "QWidget#colorWheelPanel, QWidget#colorWheelSwatchRow, QWidget#paintingToolList, QScrollArea#paintingToolScroll {"
      "  background: transparent;"
      "}"
      "QLabel#colorWheelHexLabel {"
      "  color: #dcdcdc;"
      "  font-size: 11px;"
      "  font-family: Consolas, 'Segoe UI', monospace;"
      "}"
      "QPushButton#paintingBackButton,"
      "QPushButton#paintingSaveProjectButton,"
      "QPushButton#paintingSaveAsProjectButton,"
      "QPushButton#paintingOpenButton,"
      "QPushButton#paintingToolButton {"
      "  padding: 6px 8px;"
      "  border: 1px solid #575757;"
      "  border-radius: 3px;"
      "  background-color: #404040;"
      "  color: #e0e0e0;"
      "  outline: none;"
      "}"
      "QPushButton#paintingSaveProjectButton,"
      "QPushButton#paintingSaveAsProjectButton {"
      "  padding: 5px 4px;"
      "}"
      "QPushButton#paintingBackButton:hover,"
      "QPushButton#paintingSaveProjectButton:hover,"
      "QPushButton#paintingSaveAsProjectButton:hover,"
      "QPushButton#paintingOpenButton:hover,"
      "QPushButton#paintingToolButton:hover {"
      "  background-color: #505050;"
      "}"
      "QPushButton#paintingBackButton:pressed,"
      "QPushButton#paintingSaveProjectButton:pressed,"
      "QPushButton#paintingSaveAsProjectButton:pressed,"
      "QPushButton#paintingOpenButton:pressed,"
      "QPushButton#paintingToolButton:pressed {"
      "  background-color: #363636;"
      "}"
      "QPushButton#paintingToolButton:disabled,"
      "QPushButton#paintingSaveProjectButton:disabled,"
      "QPushButton#paintingSaveAsProjectButton:disabled,"
      "QPushButton#paintingOpenButton:disabled {"
      "  color: #aaaaaa;"
      "  background-color: #383838;"
      "}"
      "QLabel#paintingImportError {"
      "  padding: 5px 7px;"
      "  border: 1px solid #9e4545;"
      "  border-radius: 3px;"
      "  background-color: #442424;"
      "  color: #f4c6c6;"
      "  font-size: 12px;"
      "}"
      "QPushButton#paintingToolButton[active=\"true\"] {"
      "  border: 1px solid #5aa9ff;"
      "  background-color: #2c5582;"
      "  color: #ffffff;"
      "  font-weight: 600;"
      "}"
      "QPushButton#paintingToolButton[active=\"true\"]:hover {"
      "  background-color: #35669b;"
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

void PaintingTools::setActiveTool(PaintingActiveTool tool) {
  if (activeTool_ == tool) {
    return;
  }
  activeTool_ = tool;
  updateToolButtonStates();
}

void PaintingTools::setCanDuplicateLayer(bool enabled) {
  if (!duplicateLayerButton_) {
    return;
  }
  duplicateLayerButton_->setEnabled(enabled);
  duplicateLayerButton_->setCursor(enabled ? Qt::PointingHandCursor : Qt::ArrowCursor);
}

void PaintingTools::setImporting(bool importing) {
  if (!openButton_) {
    return;
  }
  openButton_->setEnabled(!importing);
  openButton_->setText(importing ? QStringLiteral("正在打开…") : QStringLiteral("打开图片"));
  openButton_->setCursor(importing ? Qt::ArrowCursor : Qt::PointingHandCursor);
}

void PaintingTools::setImportError(const QString& errorMessage) {
  if (!importErrorLabel_) {
    return;
  }
  importErrorLabel_->setText(errorMessage);
  importErrorLabel_->setVisible(!errorMessage.isEmpty());
}

void PaintingTools::setSelectedColor(const QColor& color) {
  if (!color.isValid()) {
    return;
  }
  if (colorWheel_) {
    colorWheel_->setColor(color);
  }
  syncColorReadout(color);
}

QColor PaintingTools::selectedColor() const {
  return colorWheel_ ? colorWheel_->color() : QColor{};
}

void PaintingTools::syncColorReadout(const QColor& color) {
  if (!color.isValid()) {
    return;
  }
  const QString hex = color.name(QColor::HexRgb).toUpper();
  if (colorSwatch_) {
    colorSwatch_->setStyleSheet(QStringLiteral(
                                    "QFrame#colorWheelSwatch {"
                                    "  background-color: %1;"
                                    "  border: 1px solid #8a8a8a;"
                                    "  border-radius: 3px;"
                                    "}")
                                    .arg(hex));
    colorSwatch_->setToolTip(QStringLiteral("已吸取颜色：%1  RGB(%2, %3, %4)")
                                 .arg(hex)
                                 .arg(color.red())
                                 .arg(color.green())
                                 .arg(color.blue()));
  }
  if (colorHexLabel_) {
    colorHexLabel_->setText(hex);
  }
}

void PaintingTools::applyResponsiveMetrics(int panelWidth, int backButtonMinHeight) {
  setFixedWidth(panelWidth);
  if (backButton_) {
    backButton_->setMinimumHeight(backButtonMinHeight);
  }
  if (colorWheel_) {
    // Panel padding (16px) + wheel panel horizontal margins (8px) + border (2px)
    const int wheelSize = std::clamp(panelWidth - 26, 96, 150);
    colorWheel_->setFixedSize(wheelSize, wheelSize);
  }
}

void PaintingTools::updateToolButtonStates() {
  if (moveButton_) {
    moveButton_->setProperty("active", activeTool_ == PaintingActiveTool::Move);
    refreshWidgetStyle(moveButton_);
  }
  if (lassoButton_) {
    lassoButton_->setProperty("active", activeTool_ == PaintingActiveTool::Lasso);
    refreshWidgetStyle(lassoButton_);
  }
  if (cloneStampButton_) {
    cloneStampButton_->setProperty("active", activeTool_ == PaintingActiveTool::CloneStamp);
    refreshWidgetStyle(cloneStampButton_);
  }
  if (spotHealingButton_) {
    spotHealingButton_->setProperty("active", activeTool_ == PaintingActiveTool::SpotHealing);
    refreshWidgetStyle(spotHealingButton_);
  }
  if (aiRestorationButton_) {
    aiRestorationButton_->setProperty("active", activeTool_ == PaintingActiveTool::AiRestoration);
    refreshWidgetStyle(aiRestorationButton_);
  }
  if (colorCalibrationButton_) {
    colorCalibrationButton_->setProperty(
        "active", activeTool_ == PaintingActiveTool::ColorCalibration);
    refreshWidgetStyle(colorCalibrationButton_);
  }
  if (eyedropperButton_) {
    eyedropperButton_->setProperty("active", activeTool_ == PaintingActiveTool::Eyedropper);
    refreshWidgetStyle(eyedropperButton_);
  }
}

}  // namespace xuandu
