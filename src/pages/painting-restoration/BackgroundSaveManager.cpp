#include "pages/painting-restoration/BackgroundSaveManager.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QFileInfo>
#include <QMetaObject>

#include <algorithm>
#include <chrono>

namespace xuandu {

BackgroundSaveManager::BackgroundSaveManager(QObject* parent) : QObject(parent) {
  session_ = std::make_shared<YunhuaSaveSession>();
  worker_ = std::thread([this]() { workerLoop(); });
}

BackgroundSaveManager::~BackgroundSaveManager() {
  {
    std::lock_guard<std::mutex> lk(mutex_);
    stopping_ = true;
    queue_.clear();
  }
  cv_.notify_all();
  if (worker_.joinable()) {
    worker_.join();
  }
}

void BackgroundSaveManager::enqueueSave(BackgroundSaveRequest request) {
  if (request.filePath.trimmed().isEmpty()) {
    return;
  }
  request.filePath = QFileInfo(request.filePath).absoluteFilePath();

  {
    std::lock_guard<std::mutex> lk(mutex_);
    // Coalesce with an unstarted queued save to the exact same target path
    if (!queue_.empty() &&
        QString::compare(queue_.back().filePath, request.filePath, Qt::CaseInsensitive) == 0) {
      queue_.back() = std::move(request);
    } else {
      queue_.push_back(std::move(request));
    }
  }
  cv_.notify_one();
}

void BackgroundSaveManager::resetSession(std::shared_ptr<YunhuaSaveSession> session) {
  waitForIdle();
  std::lock_guard<std::mutex> lk(mutex_);
  session_ = session ? std::move(session) : std::make_shared<YunhuaSaveSession>();
}

bool BackgroundSaveManager::isSaving() const {
  std::lock_guard<std::mutex> lk(mutex_);
  return working_ || !queue_.empty();
}

double BackgroundSaveManager::currentProgress() const {
  std::lock_guard<std::mutex> lk(mutex_);
  return currentProgress_;
}

QString BackgroundSaveManager::currentStage() const {
  std::lock_guard<std::mutex> lk(mutex_);
  return currentStage_;
}

QString BackgroundSaveManager::activeFilePath() const {
  std::lock_guard<std::mutex> lk(mutex_);
  return activeFilePath_;
}

bool BackgroundSaveManager::waitForIdle() {
  if (!isSaving()) {
    if (QCoreApplication::instance()) {
      QCoreApplication::processEvents(QEventLoop::AllEvents);
    }
    std::lock_guard<std::mutex> lk(mutex_);
    return lastSaveOk_;
  }

  if (QCoreApplication::instance()) {
    QEventLoop loop;
    QObject::connect(this, &BackgroundSaveManager::idleReached, &loop, &QEventLoop::quit);
    while (isSaving()) {
      loop.exec(QEventLoop::AllEvents);
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents);
  } else {
    std::unique_lock<std::mutex> lk(mutex_);
    cv_.wait(lk, [this]() { return !working_ && queue_.empty(); });
  }

  std::lock_guard<std::mutex> lk(mutex_);
  return lastSaveOk_;
}

void BackgroundSaveManager::workerLoop() {
  while (true) {
    BackgroundSaveRequest req;
    std::shared_ptr<YunhuaSaveSession> localSession;
    {
      std::unique_lock<std::mutex> lk(mutex_);
      cv_.wait(lk, [this]() { return stopping_ || !queue_.empty(); });
      if (stopping_ && queue_.empty()) {
        return;
      }
      req = std::move(queue_.front());
      queue_.pop_front();
      working_ = true;
      currentProgress_ = 0.0;
      currentStage_ = QStringLiteral("正在后台保存项目…");
      activeFilePath_ = req.filePath;
      if (!session_) {
        session_ = std::make_shared<YunhuaSaveSession>();
      }
      localSession = session_;
    }

    const QString pathCopy = req.filePath;
    const std::uint64_t rev = req.documentRevision;

    QMetaObject::invokeMethod(
        this,
        [this, pathCopy, rev]() { emit saveStarted(pathCopy, rev); },
        Qt::QueuedConnection);

    auto lastEmitTime = std::chrono::steady_clock::now() - std::chrono::milliseconds(100);
    auto onProgress = [this, pathCopy, &lastEmitTime](const QString& stage, double frac) {
      const double clamped = std::clamp(frac, 0.0, 1.0);
      {
        std::lock_guard<std::mutex> lk(mutex_);
        currentStage_ = stage;
        currentProgress_ = clamped;
      }
      const auto now = std::chrono::steady_clock::now();
      if (clamped >= 0.999 ||
          std::chrono::duration_cast<std::chrono::milliseconds>(now - lastEmitTime).count() >= 50) {
        lastEmitTime = now;
        QMetaObject::invokeMethod(
            this,
            [this, pathCopy, stage, clamped]() { emit saveProgress(pathCopy, stage, clamped); },
            Qt::QueuedConnection);
      }
    };

    QString saveErr;
    YunhuaSaveStats stats;
    const bool ok = saveYunhuaProject(
        req.snapshot,
        req.colorSamplers,
        req.filePath,
        onProgress,
        &saveErr,
        localSession.get(),
        &stats);

    if (ok) {
      const bool incremental = stats.incrementalAppend;
      const std::uint64_t gen = stats.generation;
      QMetaObject::invokeMethod(
          this,
          [this, pathCopy, rev, incremental, gen]() {
            emit saveSucceeded(pathCopy, rev, incremental, gen);
          },
          Qt::QueuedConnection);
    } else {
      const QString errCopy = saveErr.isEmpty() ? QStringLiteral("无法保存该项目文件。") : saveErr;
      QMetaObject::invokeMethod(
          this,
          [this, pathCopy, rev, errCopy]() { emit saveFailed(pathCopy, rev, errCopy); },
          Qt::QueuedConnection);
    }

    bool becameIdle = false;
    {
      std::lock_guard<std::mutex> lk(mutex_);
      lastSaveOk_ = ok;
      working_ = false;
      if (queue_.empty()) {
        activeFilePath_.clear();
        currentStage_.clear();
        currentProgress_ = ok ? 1.0 : 0.0;
        becameIdle = true;
      }
    }
    if (becameIdle) {
      QMetaObject::invokeMethod(
          this,
          [this]() {
            if (!isSaving()) {
              emit idleReached();
            }
          },
          Qt::QueuedConnection);
    }
    cv_.notify_all();
  }
}

}  // namespace xuandu
