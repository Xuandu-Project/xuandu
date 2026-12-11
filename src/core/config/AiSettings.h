#pragma once

#include <QString>

#include <cstdint>
#include <vector>

namespace xuandu {

enum class AiProvider {
  QwenDashScope,
  VolcengineArk,
};

struct AiModelSpec {
  QString id;
  QString displayName;
  QString providerName;
  AiProvider provider = AiProvider::QwenDashScope;
  int minInputEdge = 384;
  int maxInputEdge = 3072;
  int maxOutputEdge = 2048;
  std::int64_t minOutputPixels = 512LL * 512;
  std::int64_t maxOutputPixels = 2048LL * 2048;
  double maxAspectRatio = 8.0;
  std::int64_t maxSingleImageBytes = 10LL * 1024 * 1024;
  bool supportsMultiImage = true;
};

struct AiSettings {
  QString qwenImageEditApiKey;
  QString endpointUrl;
  QString seedreamApiKey;
  QString seedreamEndpointUrl;
  QString defaultModelId;
};

// Hardcoded catalog of supported AI restoration models (extensible by appending specs).
const std::vector<AiModelSpec>& availableAiRestorationModels();
const AiModelSpec* findAiModelSpec(const QString& modelId);

QString defaultAiRestorationModelId();
QString defaultQwenImageEditEndpoint();
QString defaultSeedreamEndpoint();
QString aiSettingsFilePath();

QString providerDisplayName(AiProvider provider);
QString apiKeyForProvider(const AiSettings& settings, AiProvider provider);
QString endpointForProvider(const AiSettings& settings, AiProvider provider);

// Persistent user settings stored atomically as JSON in user config dir + synchronized in-memory cache.
// API keys are never logged.
AiSettings loadAiSettings();
bool saveAiSettings(const AiSettings& settings, QString* outError = nullptr);
bool hasQwenImageEditApiKey();
bool hasApiKeyForModel(const QString& modelId);

// Test-only storage file override so automated tests never touch the user's real settings.
void setAiSettingsStoragePathOverride(const QString& settingsFilePath);

}  // namespace xuandu
