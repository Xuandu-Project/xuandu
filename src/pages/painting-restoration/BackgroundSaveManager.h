#pragma once

#include <QObject>
#include <QString>

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "core/imaging/ColorAdjustmentEngine.h"
#include "pages/painting-restoration/PaintingDocumentModel.h"
#include "pages/painting-restoration/YunhuaProjectSerializer.h"

namespace xuandu {

struct BackgroundSaveRequest {
  PaintingDocumentSnapshot snapshot;
  std::vector<ColorSamplerPoint> colorSamplers;
  QString filePath;
  std::uint64_t documentRevision = 0;
};

// Photoshop-style non-blocking background project save coordinator.
// The UI thread enqueues an immutable PaintingDocumentSnapshot in < 1 ms and immediately
// resumes editing; a dedicated worker thread performs incremental .yunhua v2 commits while
// streaming throttled progress updates back to the UI thread.
class BackgroundSaveManager : public QObject {
  Q_OBJECT

 public:
  explicit BackgroundSaveManager(QObject* parent = nullptr);
  ~BackgroundSaveManager() override;

  BackgroundSaveManager(const BackgroundSaveManager&) = delete;
  BackgroundSaveManager& operator=(const BackgroundSaveManager&) = delete;

  // Enqueues a background save. If a save to the same path is already pending in the queue
  // (not yet started), it is coalesced with this newer snapshot to avoid redundant writes.
  void enqueueSave(BackgroundSaveRequest request);

  // Replaces the incremental baseline session (e.g., right after opening a .yunhua file).
  // Waits for any in-flight save to finish first so session ownership stays race-free.
  void resetSession(std::shared_ptr<YunhuaSaveSession> session);

  bool isSaving() const;
  double currentProgress() const;
  QString currentStage() const;
  QString activeFilePath() const;

  // Pumps the current thread's Qt event loop until all queued & in-flight saves finish
  // and their completion signals have been delivered. Returns true if the final save succeeded.
  bool waitForIdle();

 signals:
  void saveStarted(const QString& filePath, std::uint64_t documentRevision);
  void saveProgress(const QString& filePath, const QString& stage, double fraction);
  void saveSucceeded(
      const QString& filePath,
      std::uint64_t documentRevision,
      bool incrementalAppend,
      std::uint64_t generation);
  void saveFailed(
      const QString& filePath,
      std::uint64_t documentRevision,
      const QString& errorMessage);
  void idleReached();

 private:
  void workerLoop();

  mutable std::mutex mutex_;
  std::condition_variable cv_;
  std::deque<BackgroundSaveRequest> queue_;
  bool stopping_ = false;
  bool working_ = false;
  bool lastSaveOk_ = true;
  double currentProgress_ = 0.0;
  QString currentStage_;
  QString activeFilePath_;

  // Owned exclusively by workerLoop() while running
  std::shared_ptr<YunhuaSaveSession> session_;
  std::thread worker_;
};

}  // namespace xuandu
