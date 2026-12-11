#pragma once

#include <QDialog>

#include "core/config/AiSettings.h"

class QLineEdit;
class QPushButton;

namespace xuandu {

class AiSettingsDialog : public QDialog {
  Q_OBJECT

 public:
  explicit AiSettingsDialog(QWidget* parent = nullptr);

  AiSettings currentSettings() const;

 private:
  void buildUi();
  void applyStyleSheet();
  void loadFromStore();
  void handleSaveAccepted();

  QLineEdit* apiKeyEdit_ = nullptr;
  QPushButton* toggleVisibilityButton_ = nullptr;
  QLineEdit* endpointEdit_ = nullptr;
  QPushButton* resetEndpointButton_ = nullptr;
  QLineEdit* seedreamApiKeyEdit_ = nullptr;
  QPushButton* seedreamToggleButton_ = nullptr;
  QLineEdit* seedreamEndpointEdit_ = nullptr;
  QPushButton* seedreamResetEndpointButton_ = nullptr;
};

}  // namespace xuandu
