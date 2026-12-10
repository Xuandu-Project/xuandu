#include "components/TaskProgressRunner.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QMetaObject>
#include <QPointer>
#include <QTimer>
#include <QWidget>

#include <atomic>
#include <exception>
#include <memory>
#include <mutex>
#include <thread>

#include "components/ImageProgressDialog.h"
#include "core/config/MemoryBudget.h"

namespace xuandu {

bool runTaskWithProgress(
    QWidget* parent,
    const TaskProgressConfig& config,
    const std::function<void(const TaskProgressCallback& report)>& task) {
  if (!task) {
    return false;
  }

  // Fallback if called without an active QCoreApplication (e.g., pure non-Qt console test).
  if (!QCoreApplication::instance()) {
    task([](const QString&, double) {});
    return false;
  }

  QWidget* modalHost = parent ? parent->window() : nullptr;
  const bool canShowUi = (modalHost != nullptr && modalHost->isVisible());

  struct SharedState {
    std::mutex mutex;
    QString stage;
    double fraction = -1.0;
    std::atomic<bool> updatePending{false};
    std::atomic<bool> finished{false};
    std::exception_ptr error;
  };
  auto state = std::make_shared<SharedState>();
  state->stage = config.initialStage;
  state->fraction = config.initialFraction;

  std::unique_ptr<ImageProgressDialog> dialog;
  bool dialogShown = false;
  QEventLoop loop;

  auto flushProgressToDialog = [&]() {
    state->updatePending.store(false, std::memory_order_release);
    if (!dialog || !dialog->isVisible()) {
      return;
    }
    QString stageCopy;
    double fractionCopy = -1.0;
    {
      std::lock_guard<std::mutex> lk(state->mutex);
      stageCopy = state->stage;
      fractionCopy = state->fraction;
    }
    dialog->setProgress(config.title, config.item, stageCopy, fractionCopy);
  };

  auto ensureDialogShown = [&]() {
    if (!canShowUi || dialogShown || state->finished.load(std::memory_order_acquire)) {
      return;
    }
    dialog = std::make_unique<ImageProgressDialog>(modalHost);
    QString stageCopy;
    double fractionCopy = -1.0;
    {
      std::lock_guard<std::mutex> lk(state->mutex);
      stageCopy = state->stage;
      fractionCopy = state->fraction;
    }
    dialog->setProgress(config.title, config.item, stageCopy, fractionCopy);
    dialog->show();
    dialog->raise();
    dialogShown = true;
  };

  QTimer showTimer;
  showTimer.setSingleShot(true);
  if (canShowUi) {
    QObject::connect(&showTimer, &QTimer::timeout, &loop, [&]() { ensureDialogShown(); });
    const int effectiveDelayMs =
        (config.showDelayMs < 0) ? memoryBudget().progressDialogDelayMs : config.showDelayMs;
    if (effectiveDelayMs <= 0) {
      ensureDialogShown();
    } else {
      showTimer.start(effectiveDelayMs);
    }
  }

  // Dedicated worker thread avoids starving QThreadPool (used by TiledImagePyramid tile streaming).
  std::thread worker([state, &task, &loop, &flushProgressToDialog]() {
    auto report = [state, &loop, &flushProgressToDialog](const QString& stage, double fraction) {
      {
        std::lock_guard<std::mutex> lk(state->mutex);
        state->stage = stage;
        state->fraction = fraction;
      }
      if (!state->updatePending.exchange(true, std::memory_order_acq_rel)) {
        QMetaObject::invokeMethod(
            &loop, [&flushProgressToDialog]() { flushProgressToDialog(); }, Qt::QueuedConnection);
      }
    };

    try {
      task(report);
    } catch (...) {
      state->error = std::current_exception();
    }

    state->finished.store(true, std::memory_order_release);
    QMetaObject::invokeMethod(&loop, &QEventLoop::quit, Qt::QueuedConnection);
  });

  if (!state->finished.load(std::memory_order_acquire)) {
    // ExcludeUserInputEvents prevents re-entrant mouse/keyboard events while still pumping
    // paint, timer, progress bar animation, and OS window responsiveness messages!
    loop.exec(QEventLoop::ExcludeUserInputEvents);
  }

  showTimer.stop();
  if (worker.joinable()) {
    worker.join();
  }
  if (dialog) {
    dialog->hide();
    dialog.reset();
  }

  if (state->error) {
    std::rethrow_exception(state->error);
  }
  return dialogShown;
}

}  // namespace xuandu
