#include "core/ai/QwenImageEditClient.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>

namespace xuandu {

namespace {

QByteArray decodeDataUriPayload(const QString& dataUri) {
  const int commaIdx = dataUri.indexOf(QLatin1Char(','));
  if (commaIdx < 0) {
    return {};
  }
  const QString header = dataUri.left(commaIdx);
  const QByteArray encoded = dataUri.mid(commaIdx + 1).toLatin1();
  if (header.contains(QStringLiteral(";base64"), Qt::CaseInsensitive)) {
    return QByteArray::fromBase64(encoded);
  }
  return encoded;
}

QString formatFriendlyApiError(
    AiProvider provider,
    int httpStatus,
    const QString& errorCode,
    const QString& rawMessage) {
  const QString providerLabel = providerDisplayName(provider);
  if (httpStatus == 401 || httpStatus == 403 ||
      errorCode.compare(QStringLiteral("InvalidApiKey"), Qt::CaseInsensitive) == 0 ||
      errorCode.compare(QStringLiteral("AuthenticationError"), Qt::CaseInsensitive) == 0) {
    return QStringLiteral(
               "API Key 鉴权失败（HTTP %1），请检查「设置 → AI 模型设置」中的 %2 API Key 是否正确。")
        .arg(httpStatus)
        .arg(providerLabel);
  }
  if (httpStatus == 429) {
    return QStringLiteral("%1 API 请求过于频繁或额度不足（HTTP 429），请稍后重试。")
        .arg(providerLabel);
  }
  QString detail = rawMessage.trimmed();
  if (!errorCode.trimmed().isEmpty()) {
    detail = detail.isEmpty() ? errorCode.trimmed()
                              : QStringLiteral("[%1] %2").arg(errorCode.trimmed(), detail);
  }
  if (detail.isEmpty()) {
    return QStringLiteral("%1 API 调用失败（HTTP %2）。").arg(providerLabel).arg(httpStatus);
  }
  return QStringLiteral("%1 API 调用失败：%2").arg(providerLabel, detail);
}

}  // namespace

QwenImageEditClient::QwenImageEditClient(QObject* parent) : QObject(parent) {
  network_ = new QNetworkAccessManager(this);
  timeoutTimer_ = new QTimer(this);
  timeoutTimer_->setSingleShot(true);
  connect(timeoutTimer_, &QTimer::timeout, this, [this]() {
    if (activeReply_) {
      timedOut_ = true;
      activeReply_->abort();
    }
  });
}

QwenImageEditClient::~QwenImageEditClient() {
  cancel();
}

QByteArray QwenImageEditClient::buildRequestPayload(const QwenImageEditRequest& request) {
  if (request.provider == AiProvider::VolcengineArk) {
    // Volcengine Ark Seedream 5.5 (/api/v3/images/generations) - single-image precise prompt
    QJsonObject root;
    root.insert(QStringLiteral("model"), request.modelId.trimmed());
    root.insert(QStringLiteral("prompt"), request.prompt);
    if (!request.primaryImageDataUri.isEmpty()) {
      root.insert(QStringLiteral("image"), request.primaryImageDataUri);
    }
    if (!request.sizeParam.trimmed().isEmpty()) {
      root.insert(QStringLiteral("size"), request.sizeParam.trimmed());
    }
    root.insert(QStringLiteral("response_format"), QStringLiteral("url"));
    root.insert(QStringLiteral("output_format"), QStringLiteral("png"));
    root.insert(QStringLiteral("watermark"), false);
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
  }

  // Alibaba Cloud DashScope / Qwen Image Edit multimodal-generation protocol - single-image prompt
  QJsonArray content;
  if (!request.primaryImageDataUri.isEmpty()) {
    QJsonObject img1;
    img1.insert(QStringLiteral("image"), request.primaryImageDataUri);
    content.append(img1);
  }
  QJsonObject textObj;
  textObj.insert(QStringLiteral("text"), request.prompt);
  content.append(textObj);

  QJsonObject message;
  message.insert(QStringLiteral("role"), QStringLiteral("user"));
  message.insert(QStringLiteral("content"), content);

  QJsonArray messages;
  messages.append(message);

  QJsonObject input;
  input.insert(QStringLiteral("messages"), messages);

  QJsonObject parameters;
  if (!request.sizeParam.trimmed().isEmpty()) {
    parameters.insert(QStringLiteral("size"), request.sizeParam.trimmed());
  }
  parameters.insert(QStringLiteral("n"), 1);
  parameters.insert(QStringLiteral("prompt_extend"), false);
  parameters.insert(QStringLiteral("watermark"), false);

  QJsonObject root;
  root.insert(QStringLiteral("model"), request.modelId.trimmed());
  root.insert(QStringLiteral("input"), input);
  root.insert(QStringLiteral("parameters"), parameters);

  return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

QwenImageEditParsedResponse QwenImageEditClient::parseGenerationResponse(
    const QByteArray& body,
    int httpStatus,
    AiProvider provider) {
  QwenImageEditParsedResponse out;
  QJsonParseError parseErr{};
  const QJsonDocument doc = QJsonDocument::fromJson(body, &parseErr);
  if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
    out.errorMessage = formatFriendlyApiError(
        provider,
        httpStatus,
        {},
        body.isEmpty() ? QStringLiteral("服务端返回空响应")
                       : QString::fromUtf8(body.left(240)));
    return out;
  }

  const QJsonObject root = doc.object();
  out.requestId = root.value(QStringLiteral("request_id")).toString();

  // Check native DashScope / OpenAI-compatible / Volcengine Ark error fields
  if (root.contains(QStringLiteral("code")) && !root.value(QStringLiteral("code")).toString().isEmpty()) {
    out.errorCode = root.value(QStringLiteral("code")).toString();
    out.errorMessage = formatFriendlyApiError(
        provider, httpStatus, out.errorCode, root.value(QStringLiteral("message")).toString());
    return out;
  }
  if (root.value(QStringLiteral("error")).isObject()) {
    const QJsonObject errObj = root.value(QStringLiteral("error")).toObject();
    out.errorCode = errObj.value(QStringLiteral("code")).toString();
    out.errorMessage = formatFriendlyApiError(
        provider, httpStatus, out.errorCode, errObj.value(QStringLiteral("message")).toString());
    return out;
  }

  if (httpStatus > 0 && (httpStatus < 200 || httpStatus >= 300)) {
    out.errorMessage = formatFriendlyApiError(
        provider, httpStatus, {}, root.value(QStringLiteral("message")).toString());
    return out;
  }

  // 1. Native DashScope multimodal-generation response:
  // output.choices[0].message.content[*].image
  const QJsonObject outputObj = root.value(QStringLiteral("output")).toObject();
  const QJsonArray choices = outputObj.value(QStringLiteral("choices")).toArray();
  for (const QJsonValue& choiceVal : choices) {
    const QJsonObject msg = choiceVal.toObject().value(QStringLiteral("message")).toObject();
    const QJsonArray contentArr = msg.value(QStringLiteral("content")).toArray();
    for (const QJsonValue& itemVal : contentArr) {
      const QJsonObject item = itemVal.toObject();
      const QString imgRef = item.value(QStringLiteral("image")).toString().trimmed();
      if (!imgRef.isEmpty()) {
        if (imgRef.startsWith(QStringLiteral("data:"), Qt::CaseInsensitive)) {
          out.inlineImageBytes = decodeDataUriPayload(imgRef);
          out.ok = !out.inlineImageBytes.isEmpty();
        } else {
          out.imageUrl = imgRef;
          out.ok = true;
        }
        return out;
      }
    }
  }

  // 2. Fallback: DashScope results[].url or OpenAI-compatible data[].url / data[].b64_json
  const QJsonArray results = outputObj.value(QStringLiteral("results")).toArray();
  for (const QJsonValue& resVal : results) {
    const QString url = resVal.toObject().value(QStringLiteral("url")).toString().trimmed();
    if (!url.isEmpty()) {
      out.imageUrl = url;
      out.ok = true;
      return out;
    }
  }

  const QJsonArray dataArr = root.value(QStringLiteral("data")).toArray();
  for (const QJsonValue& dataVal : dataArr) {
    const QJsonObject obj = dataVal.toObject();
    const QString b64 = obj.value(QStringLiteral("b64_json")).toString().trimmed();
    if (!b64.isEmpty()) {
      out.inlineImageBytes = QByteArray::fromBase64(b64.toLatin1());
      out.ok = !out.inlineImageBytes.isEmpty();
      return out;
    }
    const QString url = obj.value(QStringLiteral("url")).toString().trimmed();
    if (!url.isEmpty()) {
      out.imageUrl = url;
      out.ok = true;
      return out;
    }
  }

  out.errorMessage =
      QStringLiteral("%1 API 返回成功但未包含生成图像结果。").arg(providerDisplayName(provider));
  return out;
}

void QwenImageEditClient::startEdit(const QwenImageEditRequest& request) {
  if (isRunning()) {
    cancel();
  }

  currentProvider_ = request.provider;
  const QString providerLabel = providerDisplayName(currentProvider_);

  if (request.apiKey.trimmed().isEmpty()) {
    emit failed(QStringLiteral("尚未配置 %1 API Key。").arg(providerLabel), false);
    return;
  }
  const QUrl url(request.endpointUrl.trimmed());
  if (!url.isValid() || (url.scheme() != QStringLiteral("https") && url.scheme() != QStringLiteral("http"))) {
    emit failed(QStringLiteral("%1 API 接口地址格式无效，请检查设置。").arg(providerLabel), false);
    return;
  }

  cancelRequested_ = false;
  timedOut_ = false;
  currentTimeoutMs_ = std::max(15000, request.timeoutMs);

  QNetworkRequest netReq(url);
  netReq.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
  netReq.setRawHeader(
      QByteArrayLiteral("Authorization"),
      QByteArrayLiteral("Bearer ") + request.apiKey.trimmed().toUtf8());
  netReq.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);

  const QByteArray payload = buildRequestPayload(request);
  emit progressChanged(QStringLiteral("正在进行自动修复…"), -1.0);

  activeReply_ = network_->post(netReq, payload);
  connect(activeReply_, &QNetworkReply::finished, this, &QwenImageEditClient::handleGenerationReply);
  timeoutTimer_->start(currentTimeoutMs_);
}

void QwenImageEditClient::cancel() {
  if (!activeReply_) {
    return;
  }
  cancelRequested_ = true;
  timeoutTimer_->stop();
  activeReply_->abort();
}

void QwenImageEditClient::handleGenerationReply() {
  QNetworkReply* reply = activeReply_;
  if (!reply) {
    return;
  }
  timeoutTimer_->stop();

  const bool wasCancelled = cancelRequested_;
  const bool wasTimedOut = timedOut_;
  const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
  const QNetworkReply::NetworkError netErr = reply->error();
  const QString netErrText = reply->errorString();
  const QByteArray body = reply->readAll();

  activeReply_ = nullptr;
  reply->deleteLater();

  if (wasCancelled) {
    emit failed(QStringLiteral("已取消 AI 修复任务。"), true);
    return;
  }
  if (wasTimedOut) {
    emit failed(
        QStringLiteral("%1 响应超时，请稍后重试或适当缩小选区。")
            .arg(providerDisplayName(currentProvider_)),
        false);
    return;
  }

  // Parse JSON body even on HTTP 4xx/5xx so detailed provider error messages are surfaced
  if (!body.isEmpty()) {
    const QwenImageEditParsedResponse parsed =
        parseGenerationResponse(body, httpStatus, currentProvider_);
    if (!parsed.ok) {
      emit failed(parsed.errorMessage, false);
      return;
    }
    if (!parsed.inlineImageBytes.isEmpty()) {
      QImage img;
      if (!img.loadFromData(parsed.inlineImageBytes)) {
        emit failed(QStringLiteral("无法解码 AI 返回的图像数据。"), false);
        return;
      }
      emit progressChanged(QStringLiteral("正在处理修复结果…"), -1.0);
      emit finished(img, parsed.requestId);
      return;
    }
    if (!parsed.imageUrl.isEmpty()) {
      startImageDownload(parsed.imageUrl, parsed.requestId);
      return;
    }
  }

  if (netErr != QNetworkReply::NoError) {
    emit failed(QStringLiteral("网络请求失败：%1").arg(netErrText), false);
    return;
  }

  emit failed(
      QStringLiteral("%1 API 返回结果为空。").arg(providerDisplayName(currentProvider_)), false);
}

void QwenImageEditClient::startImageDownload(const QString& imageUrl, const QString& requestId) {
  const QUrl url(imageUrl);
  if (!url.isValid()) {
    emit failed(QStringLiteral("AI 返回的图像下载地址无效。"), false);
    return;
  }

  emit progressChanged(QStringLiteral("正在获取修复结果…"), -1.0);
  QNetworkRequest dlReq(url);
  dlReq.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);

  timedOut_ = false;
  activeReply_ = network_->get(dlReq);
  connect(activeReply_, &QNetworkReply::finished, this, [this, requestId]() {
    handleDownloadReply(requestId);
  });
  timeoutTimer_->start(std::min(currentTimeoutMs_, 90000));
}

void QwenImageEditClient::handleDownloadReply(const QString& requestId) {
  QNetworkReply* reply = activeReply_;
  if (!reply) {
    return;
  }
  timeoutTimer_->stop();

  const bool wasCancelled = cancelRequested_;
  const bool wasTimedOut = timedOut_;
  const QNetworkReply::NetworkError netErr = reply->error();
  const QString netErrText = reply->errorString();
  const QByteArray imgBytes = reply->readAll();

  activeReply_ = nullptr;
  reply->deleteLater();

  if (wasCancelled) {
    emit failed(QStringLiteral("已取消 AI 修复任务。"), true);
    return;
  }
  if (wasTimedOut) {
    emit failed(QStringLiteral("下载 AI 修复结果图像超时，请重试。"), false);
    return;
  }
  if (netErr != QNetworkReply::NoError) {
    emit failed(QStringLiteral("下载 AI 修复结果失败：%1").arg(netErrText), false);
    return;
  }

  QImage img;
  if (!img.loadFromData(imgBytes)) {
    emit failed(QStringLiteral("无法解析下载的 AI 修复图像。"), false);
    return;
  }

  emit progressChanged(QStringLiteral("正在处理修复结果…"), -1.0);
  emit finished(img, requestId);
}

void QwenImageEditClient::cleanupActiveRequest() {
  timeoutTimer_->stop();
  if (activeReply_) {
    activeReply_->disconnect(this);
    activeReply_->abort();
    activeReply_->deleteLater();
    activeReply_ = nullptr;
  }
}

}  // namespace xuandu
