#include "core/config/AiSettings.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>

#include <optional>

namespace xuandu {

namespace {

QMutex& settingsMutex() {
  static QMutex sMutex;
  return sMutex;
}

QString& settingsOverridePath() {
  static QString sPath;
  return sPath;
}

std::optional<AiSettings>& settingsCache() {
  static std::optional<AiSettings> sCache;
  return sCache;
}

AiSettings sanitizeSettings(AiSettings settings) {
  settings.qwenImageEditApiKey = settings.qwenImageEditApiKey.trimmed();
  settings.endpointUrl = settings.endpointUrl.trimmed();
  if (settings.endpointUrl.isEmpty()) {
    settings.endpointUrl = defaultQwenImageEditEndpoint();
  }
  settings.seedreamApiKey = settings.seedreamApiKey.trimmed();
  settings.seedreamEndpointUrl = settings.seedreamEndpointUrl.trimmed();
  if (settings.seedreamEndpointUrl.isEmpty()) {
    settings.seedreamEndpointUrl = defaultSeedreamEndpoint();
  }
  settings.defaultModelId = settings.defaultModelId.trimmed();
  if (settings.defaultModelId.isEmpty() || findAiModelSpec(settings.defaultModelId) == nullptr) {
    settings.defaultModelId = defaultAiRestorationModelId();
  }
  return settings;
}

QString resolveSettingsFilePathLocked() {
  if (!settingsOverridePath().isEmpty()) {
    return settingsOverridePath();
  }
  QString baseDir = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
  if (baseDir.isEmpty()) {
    baseDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
  }
  if (baseDir.isEmpty()) {
    baseDir = QDir::homePath();
  }
  return QDir(baseDir).filePath(QStringLiteral("Xuandu/ai_settings.json"));
}

bool readSettingsFromJsonFile(const QString& filePath, AiSettings& outSettings) {
  QFile file(filePath);
  if (!file.exists() || !file.open(QIODevice::ReadOnly)) {
    return false;
  }
  QJsonParseError err{};
  const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &err);
  if (err.error != QJsonParseError::NoError || !doc.isObject()) {
    return false;
  }
  const QJsonObject obj = doc.object();
  outSettings.qwenImageEditApiKey =
      obj.value(QStringLiteral("qwen_image_edit_api_key")).toString();
  outSettings.endpointUrl = obj.value(QStringLiteral("qwen_image_edit_endpoint")).toString();
  outSettings.seedreamApiKey = obj.value(QStringLiteral("seedream_api_key")).toString();
  outSettings.seedreamEndpointUrl = obj.value(QStringLiteral("seedream_endpoint")).toString();
  outSettings.defaultModelId = obj.value(QStringLiteral("default_model_id")).toString();
  outSettings = sanitizeSettings(std::move(outSettings));
  return true;
}

bool readSettingsFromLegacyIniOrRegistry(const QString& filePath, bool isOverride, AiSettings& out) {
  if (isOverride) {
    QFile f(filePath);
    if (!f.exists()) {
      return false;
    }
    QSettings ini(filePath, QSettings::IniFormat);
    const QString key = ini.value(QStringLiteral("ai/qwen_image_edit_api_key")).toString().trimmed();
    const QString ep = ini.value(QStringLiteral("ai/qwen_image_edit_endpoint")).toString().trimmed();
    if (key.isEmpty() && ep.isEmpty()) {
      return false;
    }
    out.qwenImageEditApiKey = key;
    out.endpointUrl = ep;
    out.defaultModelId = ini.value(QStringLiteral("ai/default_model_id")).toString().trimmed();
    out = sanitizeSettings(std::move(out));
    return true;
  }

  QSettings reg(QStringLiteral("Xuandu"), QStringLiteral("XuanduQt"));
  const QString key = reg.value(QStringLiteral("ai/qwen_image_edit_api_key")).toString().trimmed();
  if (key.isEmpty()) {
    return false;
  }
  out.qwenImageEditApiKey = key;
  out.endpointUrl = reg.value(QStringLiteral("ai/qwen_image_edit_endpoint")).toString().trimmed();
  out.defaultModelId = reg.value(QStringLiteral("ai/default_model_id")).toString().trimmed();
  out = sanitizeSettings(std::move(out));
  return true;
}

bool writeSettingsToJsonFile(
    const QString& filePath,
    const AiSettings& settings,
    QString* outError) {
  const QFileInfo info(filePath);
  QDir dir = info.dir();
  if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) {
    if (outError) {
      *outError = QStringLiteral("无法创建配置目录：%1").arg(dir.absolutePath());
    }
    return false;
  }

  QJsonObject obj;
  obj.insert(QStringLiteral("qwen_image_edit_api_key"), settings.qwenImageEditApiKey);
  obj.insert(QStringLiteral("qwen_image_edit_endpoint"), settings.endpointUrl);
  obj.insert(QStringLiteral("seedream_api_key"), settings.seedreamApiKey);
  obj.insert(QStringLiteral("seedream_endpoint"), settings.seedreamEndpointUrl);
  obj.insert(QStringLiteral("default_model_id"), settings.defaultModelId);

  QSaveFile file(filePath);
  if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    if (outError) {
      *outError = QStringLiteral("无法写入配置文件（%1）：%2").arg(filePath, file.errorString());
    }
    return false;
  }
  const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Indented);
  if (file.write(bytes) != bytes.size() || !file.commit()) {
    if (outError) {
      *outError = QStringLiteral("保存配置文件失败（%1）：%2").arg(filePath, file.errorString());
    }
    return false;
  }
  return true;
}

}  // namespace

const std::vector<AiModelSpec>& availableAiRestorationModels() {
  static const std::vector<AiModelSpec> kModels = {
      AiModelSpec{
          QStringLiteral("doubao-seedream-5-5-261028"),
          QStringLiteral("seedream-5.5"),
          QStringLiteral("火山方舟 Seedream 5.5"),
          AiProvider::VolcengineArk,
          384,
          4096,
          2880,
          1024LL * 1024,
          2880LL * 2880,
          8.0,
          10LL * 1024 * 1024,
          true,
      },
      AiModelSpec{
          QStringLiteral("qwen-image-3.0-pro"),
          QStringLiteral("qwen-image-3.0-pro"),
          QStringLiteral("千问 Qwen"),
          AiProvider::QwenDashScope,
          384,
          3072,
          2048,
          512LL * 512,
          2048LL * 2048,
          8.0,
          10LL * 1024 * 1024,
          true,
      },
  };
  return kModels;
}

const AiModelSpec* findAiModelSpec(const QString& modelId) {
  const auto& models = availableAiRestorationModels();
  for (const auto& spec : models) {
    if (spec.id == modelId) {
      return &spec;
    }
  }
  return models.empty() ? nullptr : &models.front();
}

QString defaultAiRestorationModelId() {
  return QStringLiteral("doubao-seedream-5-5-261028");
}

QString defaultQwenImageEditEndpoint() {
  return QStringLiteral(
      "https://dashscope.aliyuncs.com/api/v1/services/aigc/multimodal-generation/generation");
}

QString defaultSeedreamEndpoint() {
  return QStringLiteral("https://ark.cn-beijing.volces.com/api/v3/images/generations");
}

QString aiSettingsFilePath() {
  QMutexLocker lock(&settingsMutex());
  return resolveSettingsFilePathLocked();
}

QString providerDisplayName(AiProvider provider) {
  switch (provider) {
    case AiProvider::VolcengineArk:
      return QStringLiteral("火山方舟 Seedream");
    case AiProvider::QwenDashScope:
    default:
      return QStringLiteral("千问 Image Edit");
  }
}

QString apiKeyForProvider(const AiSettings& settings, AiProvider provider) {
  switch (provider) {
    case AiProvider::VolcengineArk:
      return settings.seedreamApiKey.trimmed();
    case AiProvider::QwenDashScope:
    default:
      return settings.qwenImageEditApiKey.trimmed();
  }
}

QString endpointForProvider(const AiSettings& settings, AiProvider provider) {
  switch (provider) {
    case AiProvider::VolcengineArk:
      return settings.seedreamEndpointUrl.trimmed().isEmpty()
                 ? defaultSeedreamEndpoint()
                 : settings.seedreamEndpointUrl.trimmed();
    case AiProvider::QwenDashScope:
    default:
      return settings.endpointUrl.trimmed().isEmpty()
                 ? defaultQwenImageEditEndpoint()
                 : settings.endpointUrl.trimmed();
  }
}

AiSettings loadAiSettings() {
  QMutexLocker lock(&settingsMutex());
  if (settingsCache().has_value()) {
    return *settingsCache();
  }

  const QString path = resolveSettingsFilePathLocked();
  const bool isOverride = !settingsOverridePath().isEmpty();
  AiSettings loaded;
  if (!readSettingsFromJsonFile(path, loaded)) {
    if (!readSettingsFromLegacyIniOrRegistry(path, isOverride, loaded)) {
      loaded = sanitizeSettings(AiSettings{});
    }
  }
  settingsCache() = loaded;
  return loaded;
}

bool saveAiSettings(const AiSettings& rawSettings, QString* outError) {
  QMutexLocker lock(&settingsMutex());
  const AiSettings clean = sanitizeSettings(rawSettings);
  // Always update in-memory cache first so the running session immediately sees the saved key!
  settingsCache() = clean;
  const QString path = resolveSettingsFilePathLocked();
  return writeSettingsToJsonFile(path, clean, outError);
}

bool hasQwenImageEditApiKey() {
  return !loadAiSettings().qwenImageEditApiKey.isEmpty();
}

bool hasApiKeyForModel(const QString& modelId) {
  const AiModelSpec* spec = findAiModelSpec(modelId);
  const AiProvider provider = spec ? spec->provider : AiProvider::QwenDashScope;
  return !apiKeyForProvider(loadAiSettings(), provider).isEmpty();
}

void setAiSettingsStoragePathOverride(const QString& settingsFilePath) {
  QMutexLocker lock(&settingsMutex());
  settingsOverridePath() = settingsFilePath;
  settingsCache().reset();
}

}  // namespace xuandu
