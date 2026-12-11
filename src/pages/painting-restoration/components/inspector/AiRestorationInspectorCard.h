#pragma once

#include <QFrame>

#include "core/imaging/AiRestorationEngine.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QSlider;

namespace xuandu {

class AiRestorationInspectorCard : public QFrame {
  Q_OBJECT

 public:
  explicit AiRestorationInspectorCard(QWidget* parent = nullptr);

  void setOptions(const AiRestorationOptions& options);
  AiRestorationOptions options() const { return options_; }

  void setSelectionEvaluation(const AiSelectionEvaluation& eval);
  void setApiKeyConfigured(bool configured);
  void setRunning(bool running);
  void setFeedbackMessage(const QString& message, bool isError);

 signals:
  void optionsChanged(const xuandu::AiRestorationOptions& options);
  void startRestorationRequested();
  void openSettingsRequested();
  void selectLassoRequested();

 private:
  void updateControlStates();

  AiRestorationOptions options_;
  AiSelectionEvaluation lastEval_;
  bool apiKeyConfigured_ = false;
  bool running_ = false;

  QComboBox* modelCombo_ = nullptr;
  QLabel* statusBox_ = nullptr;
  QLabel* noticeBox_ = nullptr;
  QLabel* apiKeyNoticeBox_ = nullptr;
  QPushButton* openSettingsButton_ = nullptr;
  QCheckBox* colorMatchCheck_ = nullptr;
  QCheckBox* poissonBlendCheck_ = nullptr;
  QSlider* featherSlider_ = nullptr;
  QPlainTextEdit* promptEdit_ = nullptr;
  QPushButton* fillDefaultPromptButton_ = nullptr;
  QPushButton* clearPromptButton_ = nullptr;
  QPushButton* startButton_ = nullptr;
  QPushButton* switchLassoButton_ = nullptr;
  QLabel* feedbackBox_ = nullptr;
};

}  // namespace xuandu
