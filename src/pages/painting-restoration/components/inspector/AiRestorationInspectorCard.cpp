#include "pages/painting-restoration/components/inspector/AiRestorationInspectorCard.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSizePolicy>
#include <QSlider>
#include <QVBoxLayout>

#include "core/config/AiSettings.h"
#include "pages/painting-restoration/components/inspector/InspectorCardUtils.h"

namespace xuandu {

AiRestorationInspectorCard::AiRestorationInspectorCard(QWidget* parent) : QFrame(parent) {
  setObjectName(QStringLiteral("toolPropsCard"));
  setAccessibleName(QStringLiteral("AI 自动修复选项"));
  setMinimumWidth(0);
  setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(7, 7, 7, 7);
  layout->setSpacing(6);

  layout->addWidget(
      inspector_ui::createCardTitleRow(QStringLiteral("AI 自动修复"), QStringLiteral("AI"), this));

  // Model selector (hardcoded catalog -> compact QComboBox that never overflows the inspector)
  auto* modelLabel = new QLabel(QStringLiteral("修复模型"), this);
  modelLabel->setObjectName(QStringLiteral("inspectorFieldLabel"));
  modelLabel->setMinimumWidth(0);
  layout->addWidget(modelLabel);

  modelCombo_ = new QComboBox(this);
  modelCombo_->setObjectName(QStringLiteral("inspectorComboBox"));
  modelCombo_->setCursor(Qt::PointingHandCursor);
  modelCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  modelCombo_->setMinimumContentsLength(6);
  modelCombo_->setMinimumWidth(0);
  modelCombo_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  if (auto* view = modelCombo_->view()) {
    view->setTextElideMode(Qt::ElideRight);
  }
  for (const AiModelSpec& spec : availableAiRestorationModels()) {
    const int idx = modelCombo_->count();
    modelCombo_->addItem(spec.displayName, spec.id);
    modelCombo_->setItemData(
        idx, QStringLiteral("%1 (%2)").arg(spec.providerName, spec.id), Qt::ToolTipRole);
  }
  if (modelCombo_->count() > 0) {
    modelCombo_->setToolTip(modelCombo_->itemData(0, Qt::ToolTipRole).toString());
  }
  connect(modelCombo_, &QComboBox::currentIndexChanged, this, [this](int index) {
    if (index < 0 || !modelCombo_) {
      return;
    }
    options_.modelId = modelCombo_->itemData(index).toString();
    modelCombo_->setToolTip(modelCombo_->itemData(index, Qt::ToolTipRole).toString());
    emit optionsChanged(options_);
  });
  layout->addWidget(modelCombo_);

  // Selection status & API resolution readout
  statusBox_ = new QLabel(QStringLiteral("请先框选需要修复的局部区域"), this);
  statusBox_->setObjectName(QStringLiteral("aiStatusBox"));
  statusBox_->setWordWrap(true);
  statusBox_->setMinimumWidth(0);
  statusBox_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  layout->addWidget(statusBox_);

  // Oversized warning / blocked guidance box
  noticeBox_ = new QLabel(this);
  noticeBox_->setObjectName(QStringLiteral("cloneNoticeBox"));
  noticeBox_->setWordWrap(true);
  noticeBox_->setMinimumWidth(0);
  noticeBox_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  noticeBox_->hide();
  layout->addWidget(noticeBox_);

  // Missing API key reminder + quick Settings link
  apiKeyNoticeBox_ = new QLabel(
      QStringLiteral("未配置千问 API Key，请先在「设置 → AI 模型设置」中填写。"), this);
  apiKeyNoticeBox_->setObjectName(QStringLiteral("cloneNoticeBox"));
  apiKeyNoticeBox_->setWordWrap(true);
  apiKeyNoticeBox_->setMinimumWidth(0);
  apiKeyNoticeBox_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  apiKeyNoticeBox_->hide();
  layout->addWidget(apiKeyNoticeBox_);

  openSettingsButton_ = new QPushButton(QStringLiteral("配置 API Key…"), this);
  openSettingsButton_->setObjectName(QStringLiteral("inspectorAiActionButton"));
  openSettingsButton_->setCursor(Qt::PointingHandCursor);
  openSettingsButton_->setMinimumWidth(0);
  openSettingsButton_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  openSettingsButton_->hide();
  connect(
      openSettingsButton_,
      &QPushButton::clicked,
      this,
      &AiRestorationInspectorCard::openSettingsRequested);
  layout->addWidget(openSettingsButton_);

  // Seamless compositing controls
  colorMatchCheck_ = new QCheckBox(QStringLiteral("边缘色彩亮度校准"), this);
  colorMatchCheck_->setObjectName(QStringLiteral("inspectorCheckBox"));
  colorMatchCheck_->setChecked(options_.colorMatchBoundary);
  colorMatchCheck_->setCursor(Qt::PointingHandCursor);
  colorMatchCheck_->setMinimumWidth(0);
  colorMatchCheck_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  colorMatchCheck_->setToolTip(
      QStringLiteral("依据外扩上下文自动对齐 AI 返回图的宣纸底色与明暗，消除贴片色差。"));
  connect(colorMatchCheck_, &QCheckBox::toggled, this, [this](bool checked) {
    options_.colorMatchBoundary = checked;
    emit optionsChanged(options_);
  });
  layout->addWidget(colorMatchCheck_);

  poissonBlendCheck_ = new QCheckBox(QStringLiteral("泊松无缝融合"), this);
  poissonBlendCheck_->setObjectName(QStringLiteral("inspectorCheckBox"));
  poissonBlendCheck_->setChecked(options_.poissonBlend);
  poissonBlendCheck_->setCursor(Qt::PointingHandCursor);
  poissonBlendCheck_->setMinimumWidth(0);
  poissonBlendCheck_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  poissonBlendCheck_->setToolTip(
      QStringLiteral("适合大面积纯纸底或均匀底色；复杂浓墨笔触建议关闭以防拉偏墨色。"));
  connect(poissonBlendCheck_, &QCheckBox::toggled, this, [this](bool checked) {
    options_.poissonBlend = checked;
    emit optionsChanged(options_);
  });
  layout->addWidget(poissonBlendCheck_);

  layout->addWidget(inspector_ui::createSliderField(
      QStringLiteral("融合羽化"),
      0,
      32,
      options_.edgeFeatherPx,
      QStringLiteral(" px"),
      this,
      [this](int value) {
        options_.edgeFeatherPx = value;
        emit optionsChanged(options_);
      },
      &featherSlider_));

  // Optional custom prompt with built-in default fallback (stacked cleanly for narrow inspector)
  auto* promptLabel = new QLabel(QStringLiteral("修复提示词（可留空）"), this);
  promptLabel->setObjectName(QStringLiteral("inspectorFieldLabel"));
  promptLabel->setMinimumWidth(0);
  layout->addWidget(promptLabel);

  promptEdit_ = new QPlainTextEdit(this);
  promptEdit_->setObjectName(QStringLiteral("inspectorPromptEdit"));
  promptEdit_->setPlaceholderText(
      QStringLiteral("留空将直接使用内置古书画修复提示词；也可输入具体要求…"));
  promptEdit_->setFixedHeight(74);
  promptEdit_->setMinimumWidth(0);
  promptEdit_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  promptEdit_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  promptEdit_->setLineWrapMode(QPlainTextEdit::WidgetWidth);
  connect(promptEdit_, &QPlainTextEdit::textChanged, this, [this]() {
    if (promptEdit_) {
      options_.userPrompt = promptEdit_->toPlainText();
      emit optionsChanged(options_);
    }
  });
  layout->addWidget(promptEdit_);

  auto* promptBtnRow = new QHBoxLayout();
  promptBtnRow->setContentsMargins(0, 0, 0, 0);
  promptBtnRow->setSpacing(4);

  fillDefaultPromptButton_ = new QPushButton(QStringLiteral("填入默认"), this);
  fillDefaultPromptButton_->setObjectName(QStringLiteral("inspectorAiActionButton"));
  fillDefaultPromptButton_->setToolTip(QStringLiteral("将内置古书画修复提示词填入上方以便微调"));
  fillDefaultPromptButton_->setCursor(Qt::PointingHandCursor);
  fillDefaultPromptButton_->setMinimumWidth(0);
  fillDefaultPromptButton_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  connect(fillDefaultPromptButton_, &QPushButton::clicked, this, [this]() {
    if (promptEdit_) {
      promptEdit_->setPlainText(defaultAiRestorationPrompt());
    }
  });

  clearPromptButton_ = new QPushButton(QStringLiteral("清空"), this);
  clearPromptButton_->setObjectName(QStringLiteral("inspectorAiActionButton"));
  clearPromptButton_->setToolTip(QStringLiteral("清空后将直接使用内置古书画修复提示词"));
  clearPromptButton_->setCursor(Qt::PointingHandCursor);
  clearPromptButton_->setMinimumWidth(0);
  clearPromptButton_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  connect(clearPromptButton_, &QPushButton::clicked, this, [this]() {
    if (promptEdit_) {
      promptEdit_->clear();
    }
  });
  promptBtnRow->addWidget(fillDefaultPromptButton_, 1);
  promptBtnRow->addWidget(clearPromptButton_, 1);
  layout->addLayout(promptBtnRow);

  // Primary CTA button
  startButton_ = new QPushButton(QStringLiteral("开始 AI 自动修复"), this);
  startButton_->setObjectName(QStringLiteral("inspectorAiStartButton"));
  startButton_->setCursor(Qt::PointingHandCursor);
  startButton_->setFocusPolicy(Qt::TabFocus);
  startButton_->setMinimumWidth(0);
  startButton_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  connect(
      startButton_,
      &QPushButton::clicked,
      this,
      &AiRestorationInspectorCard::startRestorationRequested);
  layout->addWidget(startButton_);

  switchLassoButton_ = new QPushButton(QStringLiteral("套索调整选区"), this);
  switchLassoButton_->setObjectName(QStringLiteral("inspectorAiActionButton"));
  switchLassoButton_->setCursor(Qt::PointingHandCursor);
  switchLassoButton_->setFocusPolicy(Qt::TabFocus);
  switchLassoButton_->setMinimumWidth(0);
  switchLassoButton_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  connect(
      switchLassoButton_,
      &QPushButton::clicked,
      this,
      &AiRestorationInspectorCard::selectLassoRequested);
  layout->addWidget(switchLassoButton_);

  feedbackBox_ = new QLabel(this);
  feedbackBox_->setObjectName(QStringLiteral("aiFeedbackBox"));
  feedbackBox_->setWordWrap(true);
  feedbackBox_->setMinimumWidth(0);
  feedbackBox_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  feedbackBox_->hide();
  layout->addWidget(feedbackBox_);

  auto* hint = new QLabel(
      QStringLiteral(
          "在画布拖动即可框选待修复区域；修复结果会直接融合应用到当前图层，支持 Ctrl+Z 撤销。"),
      this);
  hint->setObjectName(QStringLiteral("inspectorHintLabel"));
  hint->setWordWrap(true);
  hint->setMinimumWidth(0);
  hint->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  layout->addWidget(hint);

  updateControlStates();
}

void AiRestorationInspectorCard::setOptions(const AiRestorationOptions& options) {
  options_ = options;
  if (modelCombo_) {
    const int idx = modelCombo_->findData(options.modelId);
    if (idx >= 0 && modelCombo_->currentIndex() != idx) {
      modelCombo_->setCurrentIndex(idx);
    }
  }
  if (colorMatchCheck_ && colorMatchCheck_->isChecked() != options.colorMatchBoundary) {
    colorMatchCheck_->setChecked(options.colorMatchBoundary);
  }
  if (poissonBlendCheck_ && poissonBlendCheck_->isChecked() != options.poissonBlend) {
    poissonBlendCheck_->setChecked(options.poissonBlend);
  }
  if (featherSlider_ && featherSlider_->value() != options.edgeFeatherPx) {
    featherSlider_->setValue(options.edgeFeatherPx);
  }
  if (promptEdit_ && promptEdit_->toPlainText() != options.userPrompt) {
    promptEdit_->setPlainText(options.userPrompt);
  }
}

void AiRestorationInspectorCard::setSelectionEvaluation(const AiSelectionEvaluation& eval) {
  lastEval_ = eval;
  updateControlStates();
}

void AiRestorationInspectorCard::setApiKeyConfigured(bool configured) {
  apiKeyConfigured_ = configured;
  updateControlStates();
}

void AiRestorationInspectorCard::setRunning(bool running) {
  running_ = running;
  updateControlStates();
}

void AiRestorationInspectorCard::setFeedbackMessage(const QString& message, bool isError) {
  if (!feedbackBox_) {
    return;
  }
  if (message.trimmed().isEmpty()) {
    feedbackBox_->clear();
    feedbackBox_->hide();
    return;
  }
  feedbackBox_->setProperty("error", isError);
  feedbackBox_->setText(message);
  feedbackBox_->show();
  inspector_ui::refreshWidgetStyle(feedbackBox_);
}

void AiRestorationInspectorCard::updateControlStates() {
  if (statusBox_) {
    if (lastEval_.status == AiSelectionStatus::Ready ||
        lastEval_.status == AiSelectionStatus::NoCanvas ||
        lastEval_.status == AiSelectionStatus::NoSelection) {
      statusBox_->setText(lastEval_.statusText);
      statusBox_->show();
    } else {
      statusBox_->setText(QStringLiteral("选区：%1 × %2 px")
                              .arg(lastEval_.selectionBounds.width())
                              .arg(lastEval_.selectionBounds.height()));
      statusBox_->setVisible(!lastEval_.selectionBounds.isEmpty());
    }
  }

  if (noticeBox_) {
    if (lastEval_.isWarning() || lastEval_.isBlocked()) {
      noticeBox_->setText(lastEval_.statusText);
      noticeBox_->show();
    } else {
      noticeBox_->clear();
      noticeBox_->hide();
    }
  }

  if (apiKeyNoticeBox_) {
    const AiModelSpec* spec = findAiModelSpec(options_.modelId);
    const QString providerName =
        providerDisplayName(spec ? spec->provider : AiProvider::QwenDashScope);
    apiKeyNoticeBox_->setText(
        QStringLiteral("未配置 %1 API Key，请先在「设置 → AI 模型设置」中填写。")
            .arg(providerName));
    apiKeyNoticeBox_->setVisible(!apiKeyConfigured_);
  }
  if (openSettingsButton_) {
    openSettingsButton_->setVisible(!apiKeyConfigured_);
  }

  if (startButton_) {
    const bool enabled = !running_ && lastEval_.canRun();
    startButton_->setEnabled(enabled);
    startButton_->setText(
        running_ ? QStringLiteral("AI 正在修复…") : QStringLiteral("开始 AI 自动修复"));
  }
  if (switchLassoButton_) {
    switchLassoButton_->setEnabled(!running_);
  }
}

}  // namespace xuandu
