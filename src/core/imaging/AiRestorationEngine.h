#pragma once

#include <QImage>
#include <QRect>
#include <QSize>
#include <QString>

#include <cstdint>
#include <functional>

#include "core/config/AiSettings.h"
#include "core/imaging/SelectionMask.h"

namespace xuandu {

inline constexpr int kAiRecommendedMaxSelectionEdge = 2048;
inline constexpr int kAiHardMaxSelectionEdge = 4096;
inline constexpr std::int64_t kAiHardMaxSelectionPixels = 16LL * 1024 * 1024;
inline constexpr int kAiMinApiEdge = 384;
inline constexpr int kAiMaxApiEdge = 2048;
inline constexpr std::int64_t kAiMinApiPixels = 512LL * 512;
inline constexpr std::int64_t kAiMaxApiPixels = 2048LL * 2048;
inline constexpr double kAiTargetMaxAspectRatio = 4.0;
inline constexpr std::int64_t kAiPngFallbackThresholdBytes = 6LL * 1024 * 1024;

struct AiRestorationOptions {
  QString modelId = QStringLiteral("doubao-seedream-5-5-261028");
  QString userPrompt;
  bool colorMatchBoundary = true;
  bool poissonBlend = false;
  int edgeFeatherPx = 6;
  int contextPaddingPct = 40;
};

enum class AiSelectionStatus {
  NoCanvas,
  NoSelection,
  BlockedEmptyOverlap,
  BlockedTooLarge,
  WarningOversized,
  Ready,
};

struct AiSelectionEvaluation {
  AiSelectionStatus status = AiSelectionStatus::NoCanvas;
  QRect selectionBounds;
  QRect contextRect;
  QSize apiSize;
  QString statusText;

  bool canRun() const {
    return status == AiSelectionStatus::Ready || status == AiSelectionStatus::WarningOversized;
  }
  bool isWarning() const { return status == AiSelectionStatus::WarningOversized; }
  bool isBlocked() const {
    return status == AiSelectionStatus::BlockedTooLarge ||
           status == AiSelectionStatus::BlockedEmptyOverlap;
  }
};

struct PreparedAiRestorationJob {
  QString modelId;
  AiProvider provider = AiProvider::VolcengineArk;
  QRect selectionBounds;         // Canvas coordinates (clipped to layer)
  QRect contextRect;             // Canvas coordinates (expanded context crop sent to AI)
  QSize apiSize;                 // 16-aligned output/input size sent to AI API
  QImage originalContextImage;   // 1:1 native resolution Format_ARGB32_Premultiplied
  QImage localMask;              // 1:1 native resolution Format_Grayscale8 aligned to contextRect
  QImage apiPrimaryImage;        // Scaled clean context image sent to AI
  QString primaryDataUri;        // data:image/{png|jpeg};base64,...
  QString effectivePrompt;
  QString sizeParam;             // "W*H" for Qwen DashScope, "WxH" for Volcengine Ark Seedream
  AiRestorationOptions options;

  bool isValid() const {
    return !contextRect.isEmpty() && !originalContextImage.isNull() && !localMask.isNull() &&
           !primaryDataUri.isEmpty() && !effectivePrompt.isEmpty();
  }
};

struct ComposedAiRestorationPatch {
  QRect canvasRect;          // Tight canvas-space bounds of the restored patch
  QImage premulPatchImage;   // Format_ARGB32_Premultiplied with strict masked alpha
  QImage alignedFullContext; // Diagnostic/preview full context after color alignment

  bool isValid() const { return !canvasRect.isEmpty() && !premulPatchImage.isNull(); }
};

QString defaultAiRestorationPrompt();
QString buildEffectiveAiRestorationPrompt(const QString& userPrompt);

QRect computeAiContextRect(
    const QRect& selectionClipped,
    const QRect& layerRect,
    int contextPaddingPct = 40);

QSize computeAiApiSize(const QSize& contextSize, const QString& modelId = {});

AiSelectionEvaluation evaluateAiSelectionEligibility(
    bool hasValidCanvas,
    const QRect& layerRect,
    const SelectionMask* mask,
    int contextPaddingPct = 40,
    const QString& modelId = {});

// Prepares a complete local-context AI restoration payload using an on-demand region reader
// (O(ROI) memory on 10 GB+ tiled BigTIFFs).
PreparedAiRestorationJob prepareAiRestorationJob(
    const QRect& layerRect,
    const SelectionMask& mask,
    const std::function<QImage(const QRect& canvasRect)>& readRegion,
    const AiRestorationOptions& options,
    QString* outError = nullptr);

// Color-aligns, optionally Poisson-blends, and strictly clips `aiReturnedImage` to the original
// selection mask with soft edge feathering so unmasked pixels remain 100% untouched.
ComposedAiRestorationPatch composeAiRestorationPatch(
    const PreparedAiRestorationJob& job,
    const QImage& aiReturnedImage,
    QString* outError = nullptr);

}  // namespace xuandu
