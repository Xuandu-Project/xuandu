#pragma once

#include <QString>

#include <functional>

class QWidget;

namespace xuandu {

using TaskProgressCallback = std::function<void(const QString& stage, double fraction)>;

struct TaskProgressConfig {
  QString title;
  QString item;
  QString initialStage = QStringLiteral("正在处理，请稍候...");
  double initialFraction = -1.0;  // < 0.0 => indeterminate animated progress bar
  int showDelayMs = 120;          // Anti-flicker delay (0 => show immediately when parent visible)
};

// Runs a potentially slow CPU/disk task on a dedicated worker thread while pumping the Qt UI
// event loop (preventing Windows "Not Responding") and showing a modal ImageProgressDialog if
// execution exceeds `config.showDelayMs`.
// Returns true if the progress dialog was actually displayed.
bool runTaskWithProgress(
    QWidget* parent,
    const TaskProgressConfig& config,
    const std::function<void(const TaskProgressCallback& report)>& task);

}  // namespace xuandu
