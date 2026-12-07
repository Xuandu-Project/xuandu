#include "components/ImageProgressDialog.h"

#include <QCloseEvent>
#include <QFont>
#include <QKeyEvent>
#include <QLabel>
#include <QProgressBar>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "app/AppTheme.h"

namespace xuandu {

ImageProgressDialog::ImageProgressDialog(QWidget* parent) : QDialog(parent) {
  setObjectName(QStringLiteral("imageProgressDialog"));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setWindowModality(Qt::WindowModal);
  setAttribute(Qt::WA_StyledBackground, true);
  setFixedWidth(320);

  buildUi();
  applyStyleSheet();
}

void ImageProgressDialog::buildUi() {
  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(24, 20, 24, 20);
  layout->setSpacing(0);

  titleLabel_ = new QLabel(this);
  titleLabel_->setObjectName(QStringLiteral("progressTitle"));
  QFont titleFont(QString::fromLatin1(theme::kFontUi));
  titleFont.setPixelSize(16);
  titleFont.setWeight(QFont::DemiBold);
  titleLabel_->setFont(titleFont);

  itemLabel_ = new QLabel(this);
  itemLabel_->setObjectName(QStringLiteral("progressItem"));
  itemLabel_->setContentsMargins(0, 10, 0, 10);

  progressBar_ = new QProgressBar(this);
  progressBar_->setObjectName(QStringLiteral("progressBar"));
  progressBar_->setRange(0, 1000);
  progressBar_->setValue(0);
  progressBar_->setTextVisible(false);
  progressBar_->setFixedHeight(10);

  stageLabel_ = new QLabel(this);
  stageLabel_->setObjectName(QStringLiteral("progressStage"));
  stageLabel_->setContentsMargins(0, 8, 0, 0);
  stageLabel_->setWordWrap(true);

  layout->addWidget(titleLabel_);
  layout->addWidget(itemLabel_);
  layout->addWidget(progressBar_);
  layout->addWidget(stageLabel_);
}

void ImageProgressDialog::applyStyleSheet() {
  setStyleSheet(QStringLiteral(
      "QDialog#imageProgressDialog {"
      "  background-color: #333333;"
      "  border: 1px solid #626262;"
      "  border-radius: 5px;"
      "}"
      "QLabel#progressTitle {"
      "  color: #dddddd;"
      "}"
      "QLabel#progressItem {"
      "  color: #dddddd;"
      "  font-size: 13px;"
      "}"
      "QLabel#progressStage {"
      "  color: #bbbbbb;"
      "  font-size: 13px;"
      "}"
      "QProgressBar#progressBar {"
      "  border: none;"
      "  border-radius: 5px;"
      "  background-color: #4a4a4a;"
      "}"
      "QProgressBar#progressBar::chunk {"
      "  border-radius: 5px;"
      "  background-color: #c2c2c2;"
      "}"));
}

void ImageProgressDialog::setProgress(
    const QString& title,
    const QString& item,
    const QString& stage,
    double fraction) {
  if (titleLabel_) {
    titleLabel_->setText(title);
  }
  if (itemLabel_) {
    itemLabel_->setText(item);
    itemLabel_->setToolTip(item);
  }
  if (stageLabel_) {
    stageLabel_->setText(stage);
  }
  if (progressBar_) {
    const double clamped = std::clamp(fraction, 0.0, 1.0);
    progressBar_->setValue(static_cast<int>(std::lround(clamped * 1000.0)));
  }
}

void ImageProgressDialog::keyPressEvent(QKeyEvent* event) {
  if (event->key() == Qt::Key_Escape) {
    event->ignore();
    return;
  }
  QDialog::keyPressEvent(event);
}

void ImageProgressDialog::closeEvent(QCloseEvent* event) {
  event->ignore();
}

}  // namespace xuandu
