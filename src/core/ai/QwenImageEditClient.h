#pragma once

#include <QByteArray>
#include <QImage>
#include <QObject>
#include <QString>

#include "core/config/AiSettings.h"

class QNetworkAccessManager;
class QNetworkReply;
class QTimer;

namespace xuandu {

struct QwenImageEditRequest {
  AiProvider provider = AiProvider::VolcengineArk;
  QString endpointUrl;
  QString apiKey;
  QString modelId;
  QString primaryImageDataUri;
  QString prompt;
  QString sizeParam;  // "W*H" for Qwen DashScope, "WxH" for Volcengine Ark Seedream
  int timeoutMs = 150000;
};

struct QwenImageEditParsedResponse {
  bool ok = false;
  QString imageUrl;
  QByteArray inlineImageBytes;
  QString requestId;
  QString errorCode;
  QString errorMessage;
};

// Async HTTP client for Alibaba Cloud DashScope / Qwen Image Editing (qwen-image-3.0-pro).
class QwenImageEditClient : public QObject {
  Q_OBJECT

 public:
  explicit QwenImageEditClient(QObject* parent = nullptr);
  ~QwenImageEditClient() override;

  // Pure serialization & response-parsing helpers (unit-tested offline without live network).
  static QByteArray buildRequestPayload(const QwenImageEditRequest& request);
  static QwenImageEditParsedResponse parseGenerationResponse(
      const QByteArray& body,
      int httpStatus,
      AiProvider provider = AiProvider::QwenDashScope);

  bool isRunning() const { return activeReply_ != nullptr; }
  void startEdit(const QwenImageEditRequest& request);
  void cancel();

 signals:
  void progressChanged(const QString& stage, double fraction);
  void finished(const QImage& restoredImage, const QString& requestId);
  void failed(const QString& errorMessage, bool cancelled);

 private:
  void handleGenerationReply();
  void startImageDownload(const QString& imageUrl, const QString& requestId);
  void handleDownloadReply(const QString& requestId);
  void cleanupActiveRequest();

  QNetworkAccessManager* network_ = nullptr;
  QNetworkReply* activeReply_ = nullptr;
  QTimer* timeoutTimer_ = nullptr;
  AiProvider currentProvider_ = AiProvider::QwenDashScope;
  bool cancelRequested_ = false;
  bool timedOut_ = false;
  int currentTimeoutMs_ = 150000;
};

}  // namespace xuandu
