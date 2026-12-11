#include "components/ImageProgressDialog.h"

#include <QCloseEvent>
#include <QFont>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QShowEvent>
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
  setFixedWidth(348);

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
  itemLabel_->setContentsMargins(0, 8, 0, 10);
  itemLabel_->setWordWrap(true);

  progressBar_ = new QProgressBar(this);
  progressBar_->setObjectName(QStringLiteral("progressBar"));
  progressBar_->setRange(0, 1000);
  progressBar_->setValue(0);
  progressBar_->setTextVisible(false);
  progressBar_->setFixedHeight(10);

  auto* footerRow = new QHBoxLayout();
  footerRow->setContentsMargins(0, 9, 0, 0);
  footerRow->setSpacing(8);

  stageLabel_ = new QLabel(this);
  stageLabel_->setObjectName(QStringLiteral("progressStage"));
  stageLabel_->setWordWrap(true);

  percentLabel_ = new QLabel(this);
  percentLabel_->setObjectName(QStringLiteral("progressPercent"));
  percentLabel_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  percentLabel_->setMinimumWidth(42);

  footerRow->addWidget(stageLabel_, 1);
  footerRow->addWidget(percentLabel_, 0);

  layout->addWidget(titleLabel_);
  layout->addWidget(itemLabel_);
  layout->addWidget(progressBar_);
  layout->addLayout(footerRow);

  auto* cancelRow = new QHBoxLayout();
  cancelRow->setContentsMargins(0, 12, 0, 0);
  cancelRow->addStretch(1);
  cancelButton_ = new QPushButton(QStringLiteral("取消"), this);
  cancelButton_->setObjectName(QStringLiteral("progressCancelButton"));
  cancelButton_->setCursor(Qt::PointingHandCursor);
  cancelButton_->hide();
  connect(cancelButton_, &QPushButton::clicked, this, [this]() {
    if (cancelButton_) {
      cancelButton_->setEnabled(false);
      cancelButton_->setText(QStringLiteral("正在取消…"));
    }
    emit cancelRequested();
  });
  cancelRow->addWidget(cancelButton_);
  layout->addLayout(cancelRow);
}

void ImageProgressDialog::applyStyleSheet() {
  setStyleSheet(QStringLiteral(
      "QDialog#imageProgressDialog {"
      "  background-color: #333333;"
      "  border: 1px solid #626262;"
      "  border-radius: 6px;"
      "}"
      "QLabel#progressTitle {"
      "  color: #e6e6e6;"
      "}"
      "QLabel#progressItem {"
      "  color: #d0d0d0;"
      "  font-size: 13px;"
      "}"
      "QLabel#progressStage {"
      "  color: #b8b8b8;"
      "  font-size: 12px;"
      "}"
      "QLabel#progressPercent {"
      "  color: #cccccc;"
      "  font-size: 12px;"
      "  font-weight: 600;"
      "}"
      "QProgressBar#progressBar {"
      "  border: none;"
      "  border-radius: 5px;"
      "  background-color: #4a4a4a;"
      "}"
      "QProgressBar#progressBar::chunk {"
      "  border-radius: 5px;"
      "  background-color: #5aa9ff;"
      "}"
      "QPushButton#progressCancelButton {"
      "  min-width: 72px; padding: 5px 12px;"
      "  border: 1px solid #5c5c5c; border-radius: 3px;"
      "  background-color: #424242; color: #e2e2e2; font-size: 12px;"
      "}"
      "QPushButton#progressCancelButton:hover:enabled { background-color: #525252; }"
      "QPushButton#progressCancelButton:disabled { color: #909090; background-color: #3a3a3a; }"));
}

void ImageProgressDialog::setCancellable(bool cancellable) {
  cancellable_ = cancellable;
  if (cancelButton_) {
    cancelButton_->setEnabled(true);
    cancelButton_->setText(QStringLiteral("取消"));
    cancelButton_->setVisible(cancellable);
  }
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
    itemLabel_->setVisible(!item.isEmpty());
    itemLabel_->setText(item);
    itemLabel_->setToolTip(item);
  }
  if (stageLabel_) {
    stageLabel_->setText(stage);
  }
  if (progressBar_) {
    if (fraction < 0.0) {
      if (progressBar_->minimum() != 0 || progressBar_->maximum() != 0) {
        progressBar_->setRange(0, 0);
      }
      if (percentLabel_) {
        percentLabel_->setText(QStringLiteral("处理中"));
      }
    } else {
      if (progressBar_->minimum() != 0 || progressBar_->maximum() != 1000) {
        progressBar_->setRange(0, 1000);
      }
      const double clamped = std::clamp(fraction, 0.0, 1.0);
      progressBar_->setValue(static_cast<int>(std::lround(clamped * 1000.0)));
      if (percentLabel_) {
        percentLabel_->setText(
            QStringLiteral("%1%").arg(static_cast<int>(std::lround(clamped * 100.0))));
      }
    }
  }
}

void ImageProgressDialog::centerOnParent() {
  QWidget* anchor = parentWidget() ? parentWidget()->window() : nullptr;
  if (!anchor || !anchor->isVisible()) {
    return;
  }
  adjustSize();
  const QRect hostRect = anchor->frameGeometry();
  const QPoint topLeft(
      hostRect.x() + (hostRect.width() - width()) / 2,
      hostRect.y() + (hostRect.height() - height()) / 2);
  move(topLeft);
}

void ImageProgressDialog::showEvent(QShowEvent* event) {
  QDialog::showEvent(event);
  centerOnParent();
}

void ImageProgressDialog::keyPressEvent(QKeyEvent* event) {
  if (event->key() == Qt::Key_Escape) {
    if (cancellable_) {
      if (cancelButton_ && cancelButton_->isEnabled()) {
        cancelButton_->click();
      }
      event->accept();
      return;
    }
    event->ignore();
    return;
  }
  QDialog::keyPressEvent(event);
}

void ImageProgressDialog::closeEvent(QCloseEvent* event) {
  event->ignore();
}

}  // namespace xuandu
