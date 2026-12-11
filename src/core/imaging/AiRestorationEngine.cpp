#include "core/imaging/AiRestorationEngine.h"

#include <QBuffer>
#include <QByteArray>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <vector>

#include "core/imaging/PoissonBlender.h"

namespace xuandu {

namespace {

int roundToMultipleOf16(double value, int minVal, int maxVal) {
  int rounded = static_cast<int>(std::lround(value / 16.0)) * 16;
  rounded = std::clamp(rounded, minVal, maxVal);
  rounded = (rounded / 16) * 16;
  return std::max(16, rounded);
}

QImage ensurePremulArgb32(const QImage& img) {
  if (img.isNull() || img.format() == QImage::Format_ARGB32_Premultiplied) {
    return img;
  }
  return img.convertToFormat(QImage::Format_ARGB32_Premultiplied);
}

std::array<int, 3> computeBoxBlurRadii(int featherPx) {
  const double sigma = static_cast<double>(std::max(1, featherPx));
  const double wIdeal = std::sqrt((12.0 * sigma * sigma) / 3.0 + 1.0);
  int wl = static_cast<int>(std::floor(wIdeal));
  if ((wl & 1) == 0) {
    --wl;
  }
  wl = std::max(1, wl);
  const int wu = wl + 2;
  const double mIdeal =
      (12.0 * sigma * sigma - 3.0 * wl * wl - 12.0 * wl - 9.0) / (-4.0 * wl - 4.0);
  const int m = std::clamp(static_cast<int>(std::lround(mIdeal)), 0, 3);
  std::array<int, 3> radii{};
  for (int i = 0; i < 3; ++i) {
    const int width = (i < m) ? wl : wu;
    radii[static_cast<std::size_t>(i)] = (width - 1) / 2;
  }
  return radii;
}

void boxBlurH(
    const std::vector<std::uint8_t>& src,
    std::vector<std::uint8_t>& dst,
    int w,
    int h,
    int radius) {
  if (radius <= 0) {
    dst = src;
    return;
  }
  const int window = radius * 2 + 1;
  const int half = window / 2;
  for (int y = 0; y < h; ++y) {
    const std::uint8_t* row = src.data() + static_cast<std::size_t>(y) * w;
    std::uint8_t* out = dst.data() + static_cast<std::size_t>(y) * w;
    int sum = 0;
    const int initEnd = std::min(w - 1, radius);
    for (int x = 0; x <= initEnd; ++x) {
      sum += row[x];
    }
    for (int x = 0; x < w; ++x) {
      out[x] = static_cast<std::uint8_t>((sum + half) / window);
      const int addX = x + radius + 1;
      const int remX = x - radius;
      if (addX < w) {
        sum += row[addX];
      }
      if (remX >= 0) {
        sum -= row[remX];
      }
    }
  }
}

void boxBlurV(
    const std::vector<std::uint8_t>& src,
    std::vector<std::uint8_t>& dst,
    int w,
    int h,
    int radius) {
  if (radius <= 0) {
    dst = src;
    return;
  }
  const int window = radius * 2 + 1;
  const int half = window / 2;
  std::vector<int> colSums(static_cast<std::size_t>(w), 0);
  const int initEnd = std::min(h - 1, radius);
  for (int y = 0; y <= initEnd; ++y) {
    const std::uint8_t* row = src.data() + static_cast<std::size_t>(y) * w;
    for (int x = 0; x < w; ++x) {
      colSums[static_cast<std::size_t>(x)] += row[x];
    }
  }
  for (int y = 0; y < h; ++y) {
    std::uint8_t* out = dst.data() + static_cast<std::size_t>(y) * w;
    for (int x = 0; x < w; ++x) {
      out[x] = static_cast<std::uint8_t>((colSums[static_cast<std::size_t>(x)] + half) / window);
    }
    const int addY = y + radius + 1;
    const int remY = y - radius;
    if (addY < h) {
      const std::uint8_t* addRow = src.data() + static_cast<std::size_t>(addY) * w;
      for (int x = 0; x < w; ++x) {
        colSums[static_cast<std::size_t>(x)] += addRow[x];
      }
    }
    if (remY >= 0) {
      const std::uint8_t* remRow = src.data() + static_cast<std::size_t>(remY) * w;
      for (int x = 0; x < w; ++x) {
        colSums[static_cast<std::size_t>(x)] -= remRow[x];
      }
    }
  }
}

QImage featherGrayscaleMask(const QImage& mask, int featherPx) {
  const int clamped = std::clamp(featherPx, 0, 32);
  if (clamped <= 0 || mask.isNull()) {
    return mask;
  }
  const int w = mask.width();
  const int h = mask.height();
  std::vector<std::uint8_t> bufA(static_cast<std::size_t>(w) * h);
  std::vector<std::uint8_t> bufB(static_cast<std::size_t>(w) * h);
  for (int y = 0; y < h; ++y) {
    std::memcpy(bufA.data() + static_cast<std::size_t>(y) * w, mask.constScanLine(y), w);
  }
  for (int radius : computeBoxBlurRadii(clamped)) {
    if (radius > 0) {
      boxBlurH(bufA, bufB, w, h, radius);
      boxBlurV(bufB, bufA, w, h, radius);
    }
  }
  QImage out(w, h, QImage::Format_Grayscale8);
  for (int y = 0; y < h; ++y) {
    std::memcpy(out.scanLine(y), bufA.data() + static_cast<std::size_t>(y) * w, w);
  }
  return out;
}

QString encodeImageToDataUri(const QImage& image) {
  if (image.isNull()) {
    return {};
  }
  // Flatten alpha onto warm neutral paper tone before encoding RGB formats if needed,
  // preserving full fidelity for opaque paintings while keeping payload <= 10 MB.
  QImage rgb = image.convertToFormat(QImage::Format_RGB888);

  QByteArray pngBytes;
  {
    QBuffer buf(&pngBytes);
    buf.open(QIODevice::WriteOnly);
    rgb.save(&buf, "PNG");
  }
  if (!pngBytes.isEmpty() && pngBytes.size() <= kAiPngFallbackThresholdBytes) {
    return QStringLiteral("data:image/png;base64,") + QString::fromLatin1(pngBytes.toBase64());
  }

  for (int quality : {95, 90, 84}) {
    QByteArray jpgBytes;
    {
      QBuffer buf(&jpgBytes);
      buf.open(QIODevice::WriteOnly);
      rgb.save(&buf, "JPEG", quality);
    }
    if (!jpgBytes.isEmpty() && jpgBytes.size() <= 9LL * 1024 * 1024) {
      return QStringLiteral("data:image/jpeg;base64,") + QString::fromLatin1(jpgBytes.toBase64());
    }
  }
  if (!pngBytes.isEmpty()) {
    return QStringLiteral("data:image/png;base64,") + QString::fromLatin1(pngBytes.toBase64());
  }
  return {};
}

// Aligns low-frequency brightness and color cast of `aiImage` to match `origContext`
// using the unmasked context ring outside `localMask`.
QImage alignColorToContextRing(
    const QImage& origContext,
    const QImage& aiImage,
    const QImage& localMask,
    const QRect& localSelectionBounds) {
  if (origContext.isNull() || aiImage.isNull() || localMask.isNull() ||
      origContext.size() != aiImage.size() || origContext.size() != localMask.size()) {
    return aiImage;
  }

  const int w = origContext.width();
  const int h = origContext.height();
  const QRect ringRect =
      localSelectionBounds.adjusted(-64, -64, 64, 64).intersected(QRect(0, 0, w, h));

  auto accumulateStats = [&](const QRect& region,
                             double origSum[3],
                             double origSq[3],
                             double aiSum[3],
                             double aiSq[3]) -> std::int64_t {
    std::int64_t count = 0;
    for (int y = region.top(); y <= region.bottom(); ++y) {
      const auto* oRow = reinterpret_cast<const QRgb*>(origContext.constScanLine(y));
      const auto* aRow = reinterpret_cast<const QRgb*>(aiImage.constScanLine(y));
      const std::uint8_t* mRow = localMask.constScanLine(y);
      for (int x = region.left(); x <= region.right(); ++x) {
        if (mRow[x] > 8) {
          continue;
        }
        const QRgb op = oRow[x];
        const int oa = qAlpha(op);
        if (oa < 245) {
          continue;
        }
        const QRgb ap = aRow[x];
        const double orv = static_cast<double>(qRed(op));
        const double ogv = static_cast<double>(qGreen(op));
        const double obv = static_cast<double>(qBlue(op));
        const double arv = static_cast<double>(qRed(ap));
        const double agv = static_cast<double>(qGreen(ap));
        const double abv = static_cast<double>(qBlue(ap));
        origSum[0] += orv;
        origSum[1] += ogv;
        origSum[2] += obv;
        origSq[0] += orv * orv;
        origSq[1] += ogv * ogv;
        origSq[2] += obv * obv;
        aiSum[0] += arv;
        aiSum[1] += agv;
        aiSum[2] += abv;
        aiSq[0] += arv * arv;
        aiSq[1] += agv * agv;
        aiSq[2] += abv * abv;
        ++count;
      }
    }
    return count;
  };

  double origSum[3] = {0.0, 0.0, 0.0};
  double origSq[3] = {0.0, 0.0, 0.0};
  double aiSum[3] = {0.0, 0.0, 0.0};
  double aiSq[3] = {0.0, 0.0, 0.0};
  std::int64_t count = accumulateStats(ringRect, origSum, origSq, aiSum, aiSq);
  if (count < 128) {
    std::memset(origSum, 0, sizeof(origSum));
    std::memset(origSq, 0, sizeof(origSq));
    std::memset(aiSum, 0, sizeof(aiSum));
    std::memset(aiSq, 0, sizeof(aiSq));
    count = accumulateStats(QRect(0, 0, w, h), origSum, origSq, aiSum, aiSq);
  }
  if (count < 32) {
    return aiImage;
  }

  double gain[3] = {1.0, 1.0, 1.0};
  double bias[3] = {0.0, 0.0, 0.0};
  for (int c = 0; c < 3; ++c) {
    const double oMean = origSum[c] / static_cast<double>(count);
    const double aMean = aiSum[c] / static_cast<double>(count);
    const double oVar = std::max(0.0, origSq[c] / static_cast<double>(count) - oMean * oMean);
    const double aVar = std::max(0.0, aiSq[c] / static_cast<double>(count) - aMean * aMean);
    const double oStd = std::sqrt(oVar);
    const double aStd = std::sqrt(aVar);

    // Damped contrast match + exact mean match eliminates global tint/exposure drift cleanly
    double g = 1.0;
    if (aStd >= 6.0 && oStd >= 6.0) {
      g = std::clamp(oStd / aStd, 0.88, 1.14);
      g = 1.0 + (g - 1.0) * 0.65;
    }
    gain[c] = g;
    bias[c] = std::clamp(oMean - aMean * g, -36.0, 36.0);
  }

  QImage aligned(w, h, QImage::Format_ARGB32_Premultiplied);
  for (int y = 0; y < h; ++y) {
    const auto* srcRow = reinterpret_cast<const QRgb*>(aiImage.constScanLine(y));
    auto* dstRow = reinterpret_cast<QRgb*>(aligned.scanLine(y));
    for (int x = 0; x < w; ++x) {
      const QRgb px = srcRow[x];
      const int a = qAlpha(px);
      if (a == 0) {
        dstRow[x] = 0;
        continue;
      }
      int r = qRed(px);
      int g = qGreen(px);
      int b = qBlue(px);
      if (a < 255) {
        r = std::min(255, (r * 255 + a / 2) / a);
        g = std::min(255, (g * 255 + a / 2) / a);
        b = std::min(255, (b * 255 + a / 2) / a);
      }
      const int nr = std::clamp(static_cast<int>(std::lround(r * gain[0] + bias[0])), 0, 255);
      const int ng = std::clamp(static_cast<int>(std::lround(g * gain[1] + bias[1])), 0, 255);
      const int nb = std::clamp(static_cast<int>(std::lround(b * gain[2] + bias[2])), 0, 255);
      if (a == 255) {
        dstRow[x] = qRgba(nr, ng, nb, 255);
      } else {
        dstRow[x] = qRgba(
            (nr * a + 127) / 255, (ng * a + 127) / 255, (nb * a + 127) / 255, a);
      }
    }
  }
  return aligned;
}

QImage applyOptionalPoissonBlend(
    const QImage& origContext,
    const QImage& aiAligned,
    const QImage& localMask) {
  const int w = origContext.width();
  const int h = origContext.height();
  if (w <= 4 || h <= 4 || static_cast<std::int64_t>(w) * h > 4'000'000LL) {
    return aiAligned;
  }

  const std::size_t n = static_cast<std::size_t>(w) * h;
  RoiRgb synth;
  synth.w = w;
  synth.h = h;
  synth.r.resize(n);
  synth.g.resize(n);
  synth.b.resize(n);
  synth.hole.assign(n, 0);
  synth.validSrc.assign(n, 0);

  std::vector<float> origR(n);
  std::vector<float> origG(n);
  std::vector<float> origB(n);
  bool hasHole = false;
  bool hasBoundary = false;

  for (int y = 0; y < h; ++y) {
    const auto* oRow = reinterpret_cast<const QRgb*>(origContext.constScanLine(y));
    const auto* aRow = reinterpret_cast<const QRgb*>(aiAligned.constScanLine(y));
    const std::uint8_t* mRow = localMask.constScanLine(y);
    for (int x = 0; x < w; ++x) {
      const std::size_t idx = static_cast<std::size_t>(y) * w + x;
      const QRgb op = oRow[x];
      const QRgb ap = aRow[x];
      origR[idx] = static_cast<float>(qRed(op));
      origG[idx] = static_cast<float>(qGreen(op));
      origB[idx] = static_cast<float>(qBlue(op));
      synth.r[idx] = static_cast<float>(qRed(ap));
      synth.g[idx] = static_cast<float>(qGreen(ap));
      synth.b[idx] = static_cast<float>(qBlue(ap));
      if (mRow[x] >= 128) {
        synth.hole[idx] = 1;
        hasHole = true;
      } else if (qAlpha(op) >= 240) {
        synth.validSrc[idx] = 1;
        hasBoundary = true;
      }
    }
  }
  if (!hasHole || !hasBoundary) {
    return aiAligned;
  }

  applyPoissonSeamlessBlendMultigrid(synth, origR, origG, origB);

  QImage blended(w, h, QImage::Format_ARGB32_Premultiplied);
  for (int y = 0; y < h; ++y) {
    const auto* aRow = reinterpret_cast<const QRgb*>(aiAligned.constScanLine(y));
    auto* dstRow = reinterpret_cast<QRgb*>(blended.scanLine(y));
    for (int x = 0; x < w; ++x) {
      const std::size_t idx = static_cast<std::size_t>(y) * w + x;
      if (synth.hole[idx]) {
        const int r = std::clamp(static_cast<int>(std::lround(synth.r[idx])), 0, 255);
        const int g = std::clamp(static_cast<int>(std::lround(synth.g[idx])), 0, 255);
        const int b = std::clamp(static_cast<int>(std::lround(synth.b[idx])), 0, 255);
        dstRow[x] = qRgba(r, g, b, 255);
      } else {
        dstRow[x] = aRow[x];
      }
    }
  }
  return blended;
}

}  // namespace

QString defaultAiRestorationPrompt() {
  /*return QStringLiteral(
      "请以博物馆级中国传统古书画修复标准，对标示区域内的破损、缺失、虫蛀、折痕、水渍或褪色进行自然修复；"
      "严格延续周边原有的笔墨走势、线条质感、设色风格与宣纸/绢本老化肌理，修旧如旧，不添加无关元素。");*/
  return QStringLiteral("将图片中的残缺部分进行修复");
}

QString buildEffectiveAiRestorationPrompt(const QString& userPrompt) {
  const QString coreTask =
      userPrompt.trimmed().isEmpty() ? defaultAiRestorationPrompt() : userPrompt.trimmed();
  return QStringLiteral(
             "这是一幅中国传统书画的局部高清图像。请仅对其中的破损、缺失、虫蛀、折痕或污渍区域进行精准自然修复，"
             "严格保持周围完好区域的构图、比例、笔墨、题跋、印章与宣纸/绢本肌理完全不变。"
             "具体修复要求：%1")
      .arg(coreTask);
}

QRect computeAiContextRect(
    const QRect& selectionClipped,
    const QRect& layerRect,
    int contextPaddingPct) {
  const QRect clipped = selectionClipped.intersected(layerRect);
  if (clipped.isEmpty() || layerRect.isEmpty()) {
    return {};
  }

  const int pct = std::clamp(contextPaddingPct, 15, 100);
  const int maxSelEdge = std::max(clipped.width(), clipped.height());
  const int pad = std::max(64, static_cast<int>(std::lround(maxSelEdge * (pct / 100.0))));

  int left = clipped.left() - pad;
  int top = clipped.top() - pad;
  int right = clipped.left() + clipped.width() + pad;
  int bottom = clipped.top() + clipped.height() + pad;

  auto clampRange = [](int& a, int& b, int minBound, int maxBound) {
    const int span = b - a;
    const int avail = maxBound - minBound;
    if (span >= avail) {
      a = minBound;
      b = maxBound;
      return;
    }
    if (a < minBound) {
      b += (minBound - a);
      a = minBound;
    }
    if (b > maxBound) {
      a -= (b - maxBound);
      b = maxBound;
    }
    a = std::max(minBound, a);
    b = std::min(maxBound, b);
  };

  // Guarantee minimum context edge (>= 384 px when layer permits) for optimal Qwen context comprehension
  const int minW = std::min(layerRect.width(), kAiMinApiEdge);
  const int minH = std::min(layerRect.height(), kAiMinApiEdge);
  if ((right - left) < minW) {
    const int extra = minW - (right - left);
    left -= extra / 2;
    right += extra - extra / 2;
  }
  if ((bottom - top) < minH) {
    const int extra = minH - (bottom - top);
    top -= extra / 2;
    bottom += extra - extra / 2;
  }

  clampRange(left, right, layerRect.left(), layerRect.left() + layerRect.width());
  clampRange(top, bottom, layerRect.top(), layerRect.top() + layerRect.height());

  // Soften extreme aspect ratios (e.g. long narrow creases) by expanding the shorter axis
  int curW = right - left;
  int curH = bottom - top;
  if (curW > 0 && curH > 0) {
    if (static_cast<double>(curW) / curH > kAiTargetMaxAspectRatio) {
      const int targetH = std::min(
          layerRect.height(), static_cast<int>(std::ceil(curW / kAiTargetMaxAspectRatio)));
      if (targetH > curH) {
        const int extra = targetH - curH;
        top -= extra / 2;
        bottom += extra - extra / 2;
        clampRange(top, bottom, layerRect.top(), layerRect.top() + layerRect.height());
      }
    } else if (static_cast<double>(curH) / curW > kAiTargetMaxAspectRatio) {
      const int targetW = std::min(
          layerRect.width(), static_cast<int>(std::ceil(curH / kAiTargetMaxAspectRatio)));
      if (targetW > curW) {
        const int extra = targetW - curW;
        left -= extra / 2;
        right += extra - extra / 2;
        clampRange(left, right, layerRect.left(), layerRect.left() + layerRect.width());
      }
    }
  }

  return QRect(left, top, std::max(1, right - left), std::max(1, bottom - top));
}

QSize computeAiApiSize(const QSize& contextSize, const QString& modelId) {
  if (contextSize.width() <= 0 || contextSize.height() <= 0) {
    return {1024, 1024};
  }
  const AiModelSpec* spec = findAiModelSpec(modelId);
  const int maxApiEdge = spec ? spec->maxOutputEdge : kAiMaxApiEdge;
  const std::int64_t minApiPixels = spec ? spec->minOutputPixels : kAiMinApiPixels;
  const std::int64_t maxApiPixels = spec ? spec->maxOutputPixels : kAiMaxApiPixels;

  double w = static_cast<double>(contextSize.width());
  double h = static_cast<double>(contextSize.height());

  // Scale down if exceeding max edge or max total pixels
  const double maxEdge = std::max(w, h);
  if (maxEdge > maxApiEdge) {
    const double s = static_cast<double>(maxApiEdge) / maxEdge;
    w *= s;
    h *= s;
  }
  if (w * h > static_cast<double>(maxApiPixels)) {
    const double s = std::sqrt(static_cast<double>(maxApiPixels) / (w * h));
    w *= s;
    h *= s;
  }

  // Scale up gently if total pixels fall below model's minimum output pixel budget
  if (w * h < static_cast<double>(minApiPixels)) {
    const double s = std::sqrt(static_cast<double>(minApiPixels) / std::max(1.0, w * h));
    w *= s;
    h *= s;
    const double postMax = std::max(w, h);
    if (postMax > maxApiEdge) {
      const double clampS = static_cast<double>(maxApiEdge) / postMax;
      w *= clampS;
      h *= clampS;
    }
  }

  int outW = roundToMultipleOf16(w, 256, maxApiEdge);
  int outH = roundToMultipleOf16(h, 256, maxApiEdge);
  while (static_cast<std::int64_t>(outW) * outH > maxApiPixels) {
    if (outW >= outH && outW > 256) {
      outW -= 16;
    } else if (outH > 256) {
      outH -= 16;
    } else {
      break;
    }
  }
  while (static_cast<std::int64_t>(outW) * outH < minApiPixels) {
    if (outW <= outH && outW + 16 <= maxApiEdge) {
      outW += 16;
    } else if (outH + 16 <= maxApiEdge) {
      outH += 16;
    } else {
      break;
    }
  }
  return {outW, outH};
}

AiSelectionEvaluation evaluateAiSelectionEligibility(
    bool hasValidCanvas,
    const QRect& layerRect,
    const SelectionMask* mask,
    int contextPaddingPct,
    const QString& modelId) {
  AiSelectionEvaluation eval;
  if (!hasValidCanvas || layerRect.isEmpty()) {
    eval.status = AiSelectionStatus::NoCanvas;
    eval.statusText = QStringLiteral("请先打开一幅书画图像。");
    return eval;
  }
  if (!mask || mask->isEmpty()) {
    eval.status = AiSelectionStatus::NoSelection;
    eval.statusText = QStringLiteral("请先使用套索工具框选需要修复的局部破损区域。");
    return eval;
  }

  const QRect clipped = mask->bounds().intersected(layerRect);
  if (clipped.isEmpty()) {
    eval.status = AiSelectionStatus::BlockedEmptyOverlap;
    eval.statusText = QStringLiteral("当前选区未覆盖图层有效像素，请重新框选。");
    return eval;
  }

  eval.selectionBounds = clipped;
  const std::int64_t selPixels = static_cast<std::int64_t>(clipped.width()) * clipped.height();
  if (clipped.width() > kAiHardMaxSelectionEdge || clipped.height() > kAiHardMaxSelectionEdge ||
      selPixels > kAiHardMaxSelectionPixels) {
    eval.status = AiSelectionStatus::BlockedTooLarge;
    eval.statusText =
        QStringLiteral(
            "当前选区过大（%1 × %2 px），超出 AI 局部高清修复上限（%3 px）。"
            "请使用套索工具缩小选区或分块修复，以保证古画 1:1 清晰度。")
            .arg(clipped.width())
            .arg(clipped.height())
            .arg(kAiHardMaxSelectionEdge);
    return eval;
  }

  const AiModelSpec* spec = findAiModelSpec(modelId);
  const int recMaxEdge = spec ? spec->maxOutputEdge : kAiRecommendedMaxSelectionEdge;

  eval.contextRect = computeAiContextRect(clipped, layerRect, contextPaddingPct);
  eval.apiSize = computeAiApiSize(eval.contextRect.size(), modelId);

  if (clipped.width() > recMaxEdge || clipped.height() > recMaxEdge) {
    eval.status = AiSelectionStatus::WarningOversized;
    eval.statusText =
        QStringLiteral(
            "选区（%1 × %2 px）超过 %3 px，将缩放至 %4 × %5 处理，清晰度可能略低于原图；"
            "建议缩小选区以获得 1:1 无损画质。")
            .arg(clipped.width())
            .arg(clipped.height())
            .arg(recMaxEdge)
            .arg(eval.apiSize.width())
            .arg(eval.apiSize.height());
    return eval;
  }

  eval.status = AiSelectionStatus::Ready;
  eval.statusText = QStringLiteral("选区：%1 × %2 px\n上下文 %3 × %4 → 模型 %5 × %6")
                        .arg(clipped.width())
                        .arg(clipped.height())
                        .arg(eval.contextRect.width())
                        .arg(eval.contextRect.height())
                        .arg(eval.apiSize.width())
                        .arg(eval.apiSize.height());
  return eval;
}

PreparedAiRestorationJob prepareAiRestorationJob(
    const QRect& layerRect,
    const SelectionMask& mask,
    const std::function<QImage(const QRect& canvasRect)>& readRegion,
    const AiRestorationOptions& options,
    QString* outError) {
  PreparedAiRestorationJob job;
  const AiModelSpec* spec = findAiModelSpec(options.modelId);
  const QString resolvedModelId = spec ? spec->id : defaultAiRestorationModelId();
  const AiProvider resolvedProvider = spec ? spec->provider : AiProvider::VolcengineArk;

  const AiSelectionEvaluation eval = evaluateAiSelectionEligibility(
      true, layerRect, &mask, options.contextPaddingPct, resolvedModelId);
  if (!eval.canRun()) {
    if (outError) {
      *outError = eval.statusText;
    }
    return job;
  }
  if (!readRegion) {
    if (outError) {
      *outError = QStringLiteral("无法读取图层局部像素数据。");
    }
    return job;
  }

  QImage origContext = ensurePremulArgb32(readRegion(eval.contextRect));
  if (origContext.isNull() || origContext.size() != eval.contextRect.size()) {
    if (outError) {
      *outError = QStringLiteral("读取选区上下文图像失败。");
    }
    return job;
  }

  // Extract local 1:1 grayscale selection mask aligned to contextRect
  const int cw = eval.contextRect.width();
  const int ch = eval.contextRect.height();
  QImage localMask(cw, ch, QImage::Format_Grayscale8);
  localMask.fill(0);
  for (int row = 0; row < ch; ++row) {
    const int cy = eval.contextRect.top() + row;
    auto* mRow = localMask.scanLine(row);
    for (int col = 0; col < cw; ++col) {
      mRow[col] = mask.alphaAt(eval.contextRect.left() + col, cy);
    }
  }

  QImage apiPrimary =
      (origContext.size() == eval.apiSize)
          ? origContext
          : origContext.scaled(eval.apiSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);

  const QString primaryUri = encodeImageToDataUri(apiPrimary);
  if (primaryUri.isEmpty()) {
    if (outError) {
      *outError = QStringLiteral("编码 AI 待修复图像失败。");
    }
    return job;
  }

  job.modelId = resolvedModelId;
  job.provider = resolvedProvider;
  job.selectionBounds = eval.selectionBounds;
  job.contextRect = eval.contextRect;
  job.apiSize = eval.apiSize;
  job.originalContextImage = std::move(origContext);
  job.localMask = std::move(localMask);
  job.apiPrimaryImage = std::move(apiPrimary);
  job.primaryDataUri = primaryUri;
  job.effectivePrompt = buildEffectiveAiRestorationPrompt(options.userPrompt);
  // Qwen DashScope expects "W*H", Volcengine Ark Seedream expects "WxH"
  job.sizeParam = (resolvedProvider == AiProvider::VolcengineArk)
                      ? QStringLiteral("%1x%2").arg(eval.apiSize.width()).arg(eval.apiSize.height())
                      : QStringLiteral("%1*%2").arg(eval.apiSize.width()).arg(eval.apiSize.height());
  job.options = options;
  return job;
}

ComposedAiRestorationPatch composeAiRestorationPatch(
    const PreparedAiRestorationJob& job,
    const QImage& aiReturnedImage,
    QString* outError) {
  ComposedAiRestorationPatch result;
  if (!job.isValid() || aiReturnedImage.isNull()) {
    if (outError) {
      *outError = QStringLiteral("AI 返回的图像数据无效。");
    }
    return result;
  }

  QImage aiResized = ensurePremulArgb32(aiReturnedImage);
  if (aiResized.size() != job.contextRect.size()) {
    aiResized = aiResized.scaled(
        job.contextRect.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    aiResized = ensurePremulArgb32(aiResized);
  }

  const QRect localSelBounds = job.selectionBounds.translated(-job.contextRect.topLeft());
  QImage processed = job.options.colorMatchBoundary
                         ? alignColorToContextRing(
                               job.originalContextImage, aiResized, job.localMask, localSelBounds)
                         : aiResized;

  if (job.options.poissonBlend) {
    processed = applyOptionalPoissonBlend(job.originalContextImage, processed, job.localMask);
  }

  const QImage featheredMask = featherGrayscaleMask(job.localMask, job.options.edgeFeatherPx);
  const int w = featheredMask.width();
  const int h = featheredMask.height();

  int minX = w;
  int minY = h;
  int maxX = -1;
  int maxY = -1;
  for (int y = 0; y < h; ++y) {
    const std::uint8_t* mRow = featheredMask.constScanLine(y);
    for (int x = 0; x < w; ++x) {
      if (mRow[x] > 0) {
        minX = std::min(minX, x);
        maxX = std::max(maxX, x);
        minY = std::min(minY, y);
        maxY = std::max(maxY, y);
      }
    }
  }
  if (maxX < minX || maxY < minY) {
    if (outError) {
      *outError = QStringLiteral("选区蒙版为空，无法合成修复图层。");
    }
    return result;
  }

  const QRect localCrop(minX, minY, maxX - minX + 1, maxY - minY + 1);
  QImage patch(localCrop.size(), QImage::Format_ARGB32_Premultiplied);
  patch.fill(Qt::transparent);

  for (int row = 0; row < localCrop.height(); ++row) {
    const int sy = localCrop.top() + row;
    const auto* pRow = reinterpret_cast<const QRgb*>(processed.constScanLine(sy)) + localCrop.left();
    const std::uint8_t* mRow = featheredMask.constScanLine(sy) + localCrop.left();
    auto* dRow = reinterpret_cast<QRgb*>(patch.scanLine(row));
    for (int col = 0; col < localCrop.width(); ++col) {
      const int m = static_cast<int>(mRow[col]);
      if (m == 0) {
        dRow[col] = 0;
      } else if (m == 255) {
        dRow[col] = pRow[col];
      } else {
        const QRgb px = pRow[col];
        dRow[col] = qRgba(
            (qRed(px) * m + 127) / 255,
            (qGreen(px) * m + 127) / 255,
            (qBlue(px) * m + 127) / 255,
            (qAlpha(px) * m + 127) / 255);
      }
    }
  }

  result.canvasRect = localCrop.translated(job.contextRect.topLeft());
  result.premulPatchImage = std::move(patch);
  result.alignedFullContext = std::move(processed);
  return result;
}

}  // namespace xuandu
