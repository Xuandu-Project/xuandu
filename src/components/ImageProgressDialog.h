#pragma once

#include <QDialog>

class QCloseEvent;
class QKeyEvent;
class QLabel;
class QProgressBar;
class QPushButton;
class QShowEvent;

namespace xuandu {

class ImageProgressDialog : public QDialog {
  Q_OBJECT

 public:
  explicit ImageProgressDialog(QWidget* parent = nullptr);

  // `fraction` in [0.0, 1.0] displays determinate percentage progress;
  // `fraction < 0.0` displays an indeterminate animated busy bar.
  void setProgress(
      const QString& title,
      const QString& item,
      const QString& stage,
      double fraction);
  void setCancellable(bool cancellable);

 signals:
  void cancelRequested();

 protected:
  void keyPressEvent(QKeyEvent* event) override;
  void closeEvent(QCloseEvent* event) override;
  void showEvent(QShowEvent* event) override;

 private:
  void buildUi();
  void applyStyleSheet();
  void centerOnParent();

  QLabel* titleLabel_ = nullptr;
  QLabel* itemLabel_ = nullptr;
  QProgressBar* progressBar_ = nullptr;
  QLabel* stageLabel_ = nullptr;
  QLabel* percentLabel_ = nullptr;
  QPushButton* cancelButton_ = nullptr;
  bool cancellable_ = false;
};

}  // namespace xuandu
