#include "components/AiSettingsDialog.h"

#include <QFont>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QVBoxLayout>

#include "app/AppTheme.h"

namespace xuandu {

AiSettingsDialog::AiSettingsDialog(QWidget* parent) : QDialog(parent) {
  setObjectName(QStringLiteral("aiSettingsDialog"));
  setWindowTitle(QStringLiteral("AI 模型设置"));
  setModal(true);
  setMinimumWidth(500);

  buildUi();
  applyStyleSheet();
  loadFromStore();
}

void AiSettingsDialog::buildUi() {
  auto* root = new QVBoxLayout(this);
  root->setContentsMargins(18, 16, 18, 16);
  root->setSpacing(10);

  QFont sectionFont(QString::fromLatin1(theme::kFontUi));
  sectionFont.setPixelSize(14);
  sectionFont.setWeight(QFont::DemiBold);

  // --- Section 1: Qwen Image Edit ---
  auto* qwenTitle = new QLabel(QStringLiteral("千问图像编辑（qwen-image-3.0-pro）"), this);
  qwenTitle->setObjectName(QStringLiteral("aiSettingsTitle"));
  qwenTitle->setFont(sectionFont);
  root->addWidget(qwenTitle);

  auto* keyLabel = new QLabel(QStringLiteral("千问 Image Edit API Key："), this);
  keyLabel->setObjectName(QStringLiteral("aiSettingsLabel"));
  root->addWidget(keyLabel);

  auto* keyRow = new QHBoxLayout();
  keyRow->setContentsMargins(0, 0, 0, 0);
  keyRow->setSpacing(6);

  apiKeyEdit_ = new QLineEdit(this);
  apiKeyEdit_->setObjectName(QStringLiteral("aiSettingsApiKeyEdit"));
  apiKeyEdit_->setEchoMode(QLineEdit::Password);
  apiKeyEdit_->setPlaceholderText(QStringLiteral("请输入千问 / 阿里云百炼 API Key（sk-...）"));
  apiKeyEdit_->setClearButtonEnabled(true);
  connect(apiKeyEdit_, &QLineEdit::returnPressed, this, &AiSettingsDialog::handleSaveAccepted);

  toggleVisibilityButton_ = new QPushButton(QStringLiteral("显示"), this);
  toggleVisibilityButton_->setObjectName(QStringLiteral("aiSettingsSecondaryButton"));
  toggleVisibilityButton_->setAutoDefault(false);
  toggleVisibilityButton_->setCursor(Qt::PointingHandCursor);
  toggleVisibilityButton_->setFixedWidth(56);
  connect(toggleVisibilityButton_, &QPushButton::clicked, this, [this]() {
    if (!apiKeyEdit_) {
      return;
    }
    const bool showing = (apiKeyEdit_->echoMode() == QLineEdit::Normal);
    apiKeyEdit_->setEchoMode(showing ? QLineEdit::Password : QLineEdit::Normal);
    toggleVisibilityButton_->setText(showing ? QStringLiteral("显示") : QStringLiteral("隐藏"));
  });

  keyRow->addWidget(apiKeyEdit_, 1);
  keyRow->addWidget(toggleVisibilityButton_, 0);
  root->addLayout(keyRow);

  auto* endpointLabel = new QLabel(QStringLiteral("千问 API 接口地址："), this);
  endpointLabel->setObjectName(QStringLiteral("aiSettingsLabel"));
  root->addWidget(endpointLabel);

  auto* endpointRow = new QHBoxLayout();
  endpointRow->setContentsMargins(0, 0, 0, 0);
  endpointRow->setSpacing(6);

  endpointEdit_ = new QLineEdit(this);
  endpointEdit_->setObjectName(QStringLiteral("aiSettingsEndpointEdit"));
  endpointEdit_->setPlaceholderText(defaultQwenImageEditEndpoint());
  connect(endpointEdit_, &QLineEdit::returnPressed, this, &AiSettingsDialog::handleSaveAccepted);

  resetEndpointButton_ = new QPushButton(QStringLiteral("默认"), this);
  resetEndpointButton_->setObjectName(QStringLiteral("aiSettingsSecondaryButton"));
  resetEndpointButton_->setAutoDefault(false);
  resetEndpointButton_->setCursor(Qt::PointingHandCursor);
  resetEndpointButton_->setFixedWidth(56);
  connect(resetEndpointButton_, &QPushButton::clicked, this, [this]() {
    if (endpointEdit_) {
      endpointEdit_->setText(defaultQwenImageEditEndpoint());
    }
  });

  endpointRow->addWidget(endpointEdit_, 1);
  endpointRow->addWidget(resetEndpointButton_, 0);
  root->addLayout(endpointRow);

  auto* divider = new QFrame(this);
  divider->setFrameShape(QFrame::HLine);
  divider->setObjectName(QStringLiteral("aiSettingsDivider"));
  root->addWidget(divider);

  // --- Section 2: Volcengine Ark Seedream 5.5 ---
  auto* seedreamTitle =
      new QLabel(QStringLiteral("火山方舟 Seedream 5.5（doubao-seedream-5-5-261028）"), this);
  seedreamTitle->setObjectName(QStringLiteral("aiSettingsTitle"));
  seedreamTitle->setFont(sectionFont);
  root->addWidget(seedreamTitle);

  auto* seedreamKeyLabel = new QLabel(QStringLiteral("火山方舟 Ark API Key："), this);
  seedreamKeyLabel->setObjectName(QStringLiteral("aiSettingsLabel"));
  root->addWidget(seedreamKeyLabel);

  auto* seedreamKeyRow = new QHBoxLayout();
  seedreamKeyRow->setContentsMargins(0, 0, 0, 0);
  seedreamKeyRow->setSpacing(6);

  seedreamApiKeyEdit_ = new QLineEdit(this);
  seedreamApiKeyEdit_->setObjectName(QStringLiteral("aiSettingsSeedreamApiKeyEdit"));
  seedreamApiKeyEdit_->setEchoMode(QLineEdit::Password);
  seedreamApiKeyEdit_->setPlaceholderText(QStringLiteral("请输入火山方舟 Ark API Key"));
  seedreamApiKeyEdit_->setClearButtonEnabled(true);
  connect(
      seedreamApiKeyEdit_, &QLineEdit::returnPressed, this, &AiSettingsDialog::handleSaveAccepted);

  seedreamToggleButton_ = new QPushButton(QStringLiteral("显示"), this);
  seedreamToggleButton_->setObjectName(QStringLiteral("aiSettingsSecondaryButton"));
  seedreamToggleButton_->setAutoDefault(false);
  seedreamToggleButton_->setCursor(Qt::PointingHandCursor);
  seedreamToggleButton_->setFixedWidth(56);
  connect(seedreamToggleButton_, &QPushButton::clicked, this, [this]() {
    if (!seedreamApiKeyEdit_) {
      return;
    }
    const bool showing = (seedreamApiKeyEdit_->echoMode() == QLineEdit::Normal);
    seedreamApiKeyEdit_->setEchoMode(showing ? QLineEdit::Password : QLineEdit::Normal);
    seedreamToggleButton_->setText(showing ? QStringLiteral("显示") : QStringLiteral("隐藏"));
  });

  seedreamKeyRow->addWidget(seedreamApiKeyEdit_, 1);
  seedreamKeyRow->addWidget(seedreamToggleButton_, 0);
  root->addLayout(seedreamKeyRow);

  auto* seedreamEndpointLabel = new QLabel(QStringLiteral("火山方舟 API 接口地址："), this);
  seedreamEndpointLabel->setObjectName(QStringLiteral("aiSettingsLabel"));
  root->addWidget(seedreamEndpointLabel);

  auto* seedreamEndpointRow = new QHBoxLayout();
  seedreamEndpointRow->setContentsMargins(0, 0, 0, 0);
  seedreamEndpointRow->setSpacing(6);

  seedreamEndpointEdit_ = new QLineEdit(this);
  seedreamEndpointEdit_->setObjectName(QStringLiteral("aiSettingsSeedreamEndpointEdit"));
  seedreamEndpointEdit_->setPlaceholderText(defaultSeedreamEndpoint());
  connect(
      seedreamEndpointEdit_,
      &QLineEdit::returnPressed,
      this,
      &AiSettingsDialog::handleSaveAccepted);

  seedreamResetEndpointButton_ = new QPushButton(QStringLiteral("默认"), this);
  seedreamResetEndpointButton_->setObjectName(QStringLiteral("aiSettingsSecondaryButton"));
  seedreamResetEndpointButton_->setAutoDefault(false);
  seedreamResetEndpointButton_->setCursor(Qt::PointingHandCursor);
  seedreamResetEndpointButton_->setFixedWidth(56);
  connect(seedreamResetEndpointButton_, &QPushButton::clicked, this, [this]() {
    if (seedreamEndpointEdit_) {
      seedreamEndpointEdit_->setText(defaultSeedreamEndpoint());
    }
  });

  seedreamEndpointRow->addWidget(seedreamEndpointEdit_, 1);
  seedreamEndpointRow->addWidget(seedreamResetEndpointButton_, 0);
  root->addLayout(seedreamEndpointRow);

  auto* hint = new QLabel(
      QStringLiteral(
          "说明：支持在右侧「AI 自动修复」面板下拉切换千问 qwen-image-3.0-pro 与火山方舟 Seedream 5.5。API Key 仅保存在本机用户配置目录。"),
      this);
  hint->setObjectName(QStringLiteral("aiSettingsHint"));
  hint->setWordWrap(true);
  root->addWidget(hint);

  auto* buttonRow = new QHBoxLayout();
  buttonRow->setContentsMargins(0, 6, 0, 0);
  buttonRow->setSpacing(8);
  buttonRow->addStretch(1);

  auto* cancelBtn = new QPushButton(QStringLiteral("取消"), this);
  cancelBtn->setObjectName(QStringLiteral("aiSettingsCancelButton"));
  cancelBtn->setAutoDefault(false);
  cancelBtn->setCursor(Qt::PointingHandCursor);
  connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);

  auto* saveBtn = new QPushButton(QStringLiteral("保存"), this);
  saveBtn->setObjectName(QStringLiteral("aiSettingsSaveButton"));
  saveBtn->setCursor(Qt::PointingHandCursor);
  saveBtn->setAutoDefault(true);
  saveBtn->setDefault(true);
  connect(saveBtn, &QPushButton::clicked, this, &AiSettingsDialog::handleSaveAccepted);

  buttonRow->addWidget(cancelBtn);
  buttonRow->addWidget(saveBtn);
  root->addLayout(buttonRow);
}

void AiSettingsDialog::applyStyleSheet() {
  setStyleSheet(QStringLiteral(
      "QDialog#aiSettingsDialog {"
      "  background-color: #2f2f2f;"
      "  color: #e4e4e4;"
      "}"
      "QLabel#aiSettingsTitle {"
      "  color: #f0f0f0;"
      "}"
      "QLabel#aiSettingsLabel {"
      "  color: #d6d6d6;"
      "  font-size: 12px;"
      "}"
      "QFrame#aiSettingsDivider {"
      "  color: #464646;"
      "  background-color: #464646;"
      "  max-height: 1px;"
      "  margin: 4px 0px;"
      "}"
      "QLabel#aiSettingsHint {"
      "  color: #a6b2be;"
      "  font-size: 11px;"
      "  padding: 6px 8px;"
      "  border: 1px solid #444c56;"
      "  border-radius: 3px;"
      "  background-color: #262b31;"
      "}"
      "QLineEdit#aiSettingsApiKeyEdit, QLineEdit#aiSettingsEndpointEdit,"
      "QLineEdit#aiSettingsSeedreamApiKeyEdit, QLineEdit#aiSettingsSeedreamEndpointEdit {"
      "  padding: 6px 8px;"
      "  border: 1px solid #555555;"
      "  border-radius: 3px;"
      "  background-color: #222222;"
      "  color: #ececec;"
      "  font-size: 12px;"
      "}"
      "QLineEdit#aiSettingsApiKeyEdit:focus, QLineEdit#aiSettingsEndpointEdit:focus,"
      "QLineEdit#aiSettingsSeedreamApiKeyEdit:focus, QLineEdit#aiSettingsSeedreamEndpointEdit:focus {"
      "  border: 1px solid #5aa9ff;"
      "}"
      "QPushButton#aiSettingsSaveButton {"
      "  min-width: 84px; padding: 6px 12px;"
      "  border: 1px solid #5aa9ff; border-radius: 3px;"
      "  background-color: #2c5582; color: #ffffff; font-size: 12px; font-weight: 600;"
      "}"
      "QPushButton#aiSettingsSaveButton:hover { background-color: #36679d; }"
      "QPushButton#aiSettingsCancelButton, QPushButton#aiSettingsSecondaryButton {"
      "  min-width: 56px; padding: 6px 10px;"
      "  border: 1px solid #555555; border-radius: 3px;"
      "  background-color: #3d3d3d; color: #e0e0e0; font-size: 12px;"
      "}"
      "QPushButton#aiSettingsCancelButton:hover, QPushButton#aiSettingsSecondaryButton:hover {"
      "  background-color: #4d4d4d;"
      "}"));
}

void AiSettingsDialog::loadFromStore() {
  const AiSettings s = loadAiSettings();
  if (apiKeyEdit_) {
    apiKeyEdit_->setText(s.qwenImageEditApiKey);
  }
  if (endpointEdit_) {
    endpointEdit_->setText(s.endpointUrl);
  }
  if (seedreamApiKeyEdit_) {
    seedreamApiKeyEdit_->setText(s.seedreamApiKey);
  }
  if (seedreamEndpointEdit_) {
    seedreamEndpointEdit_->setText(s.seedreamEndpointUrl);
  }
}

AiSettings AiSettingsDialog::currentSettings() const {
  AiSettings s = loadAiSettings();
  if (apiKeyEdit_) {
    s.qwenImageEditApiKey = apiKeyEdit_->text().trimmed();
  }
  if (endpointEdit_) {
    s.endpointUrl = endpointEdit_->text().trimmed();
    if (s.endpointUrl.isEmpty()) {
      s.endpointUrl = defaultQwenImageEditEndpoint();
    }
  }
  if (seedreamApiKeyEdit_) {
    s.seedreamApiKey = seedreamApiKeyEdit_->text().trimmed();
  }
  if (seedreamEndpointEdit_) {
    s.seedreamEndpointUrl = seedreamEndpointEdit_->text().trimmed();
    if (s.seedreamEndpointUrl.isEmpty()) {
      s.seedreamEndpointUrl = defaultSeedreamEndpoint();
    }
  }
  return s;
}

void AiSettingsDialog::handleSaveAccepted() {
  QString saveError;
  const bool ok = saveAiSettings(currentSettings(), &saveError);
  if (!ok && !saveError.isEmpty() && isVisible()) {
    QMessageBox::warning(
        this,
        QStringLiteral("保存配置提示"),
        QStringLiteral("%1\n（当前会话内已生效，但下次重启可能需要重新填写。）").arg(saveError));
  }
  accept();
}

}  // namespace xuandu
