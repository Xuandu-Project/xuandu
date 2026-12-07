#pragma once

#include <QDialog>

class QCloseEvent;
class QKeyEvent;
class QLabel;
class QProgressBar;

namespace xuandu {

class ImageProgressDialog : public QDialog {
  Q_OBJECT

 public:
  explicit ImageProgressDialog(QWidget* parent = nullptr);

  void setProgress(
      const QString& title,
      const QString& item,
      const QString& stage,
      double fraction);

 protected:
  void keyPressEvent(QKeyEvent* event) override;
  void closeEvent(QCloseEvent* event) override;

 private:
  void buildUi();
  void applyStyleSheet();

  QLabel* titleLabel_ = nullptr;
  QLabel* itemLabel_ = nullptr;
  QProgressBar* progressBar_ = nullptr;
  QLabel* stageLabel_ = nullptr;
};

}  // namespace xuandu
