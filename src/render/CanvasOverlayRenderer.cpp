#include "render/CanvasOverlayRenderer.h"

#include <QFont>
#include <QFontMetrics>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPolygonF>

#include <algorithm>
#include <array>
#include <cmath>

#include "app/AppTheme.h"

namespace xuandu {

namespace {

QPointF mapImgToLocal(
    const QPointF& imgPos,
    const ArtboardRect& artboard,
    int imageWidth,
    int imageHeight) {
  if (imageWidth <= 0 || imageHeight <= 0) {
    return {};
  }
  return {
      artboard.x + (imgPos.x() / imageWidth) * artboard.width,
      artboard.y + (imgPos.y() / imageHeight) * artboard.height,
  };
}

void drawSourceCrosshair(QPainter& painter, const QPointF& center) {
  constexpr qreal kArm = 6.5;
  QPen casingPen(QColor(0, 0, 0, 195), 2.6, Qt::SolidLine, Qt::RoundCap);
  QPen innerPen(QColor(255, 255, 255, 240), 1.2, Qt::SolidLine, Qt::RoundCap);

  painter.setBrush(Qt::NoBrush);
  painter.setPen(casingPen);
  painter.drawLine(QPointF(center.x() - kArm, center.y()), QPointF(center.x() + kArm, center.y()));
  painter.drawLine(QPointF(center.x(), center.y() - kArm), QPointF(center.x(), center.y() + kArm));

  painter.setPen(innerPen);
  painter.drawLine(QPointF(center.x() - kArm, center.y()), QPointF(center.x() + kArm, center.y()));
  painter.drawLine(QPointF(center.x(), center.y() - kArm), QPointF(center.x(), center.y() + kArm));
}

void drawAltTargetCursor(QPainter& painter, const QPointF& center, qreal brushRadiusScreen) {
  const qreal r = std::clamp<qreal>(brushRadiusScreen, 8.0, 13.0);
  const qreal tickOut = r + 4.5;
  const qreal tickIn = r * 0.45;

  QPen casingPen(QColor(0, 0, 0, 200), 2.8, Qt::SolidLine, Qt::RoundCap);
  QPen ringPen(QColor(0x7b, 0xc2, 0xff), 1.4, Qt::SolidLine, Qt::RoundCap);

  auto strokeTarget = [&](const QPen& pen) {
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    painter.drawEllipse(center, r, r);
    painter.drawLine(
        QPointF(center.x() - tickOut, center.y()), QPointF(center.x() - tickIn, center.y()));
    painter.drawLine(
        QPointF(center.x() + tickIn, center.y()), QPointF(center.x() + tickOut, center.y()));
    painter.drawLine(
        QPointF(center.x(), center.y() - tickOut), QPointF(center.x(), center.y() - tickIn));
    painter.drawLine(
        QPointF(center.x(), center.y() + tickIn), QPointF(center.x(), center.y() + tickOut));
  };

  strokeTarget(casingPen);
  strokeTarget(ringPen);

  painter.setPen(QPen(Qt::black, 0.8));
  painter.setBrush(Qt::white);
  painter.drawEllipse(center, 1.4, 1.4);
}

}  // namespace

void CanvasOverlayRenderer::drawCloneShowOverlay(
    QPainter& painter,
    const ArtboardRect& artboard,
    double zoomScale,
    int /*imageWidth*/,
    int /*imageHeight*/,
    const CanvasOverlayState& overlay) {
  if (!overlay.cloneStampActive || !overlay.cursorInside || overlay.spaceOrPanning ||
      overlay.altHeld || overlay.strokeActive || !overlay.previewSourceImg.has_value() ||
      overlay.cloneSourceImage.isNull()) {
    return;
  }

  const double brushRadiusImg = overlay.brushSizePx * 0.5;
  const double brushRadiusScreen = brushRadiusImg * zoomScale;
  if (brushRadiusScreen < 3.0) {
    return;
  }

  painter.save();
  const QRectF artRect(artboard.x, artboard.y, artboard.width, artboard.height);
  painter.setClipRect(artRect);

  QPainterPath clipCircle;
  clipCircle.addEllipse(overlay.cursorPos, brushRadiusScreen, brushRadiusScreen);
  painter.setClipPath(clipCircle, Qt::IntersectClip);
  painter.setOpacity(0.62);
  painter.setRenderHint(QPainter::SmoothPixmapTransform, zoomScale < kPixelatedZoomThreshold);

  const QRectF destCircleRect(
      overlay.cursorPos.x() - brushRadiusScreen,
      overlay.cursorPos.y() - brushRadiusScreen,
      brushRadiusScreen * 2.0,
      brushRadiusScreen * 2.0);
  const QRectF srcCircleRect(
      overlay.previewSourceImg->x() - overlay.cloneSourceOriginImg.x() - brushRadiusImg,
      overlay.previewSourceImg->y() - overlay.cloneSourceOriginImg.y() - brushRadiusImg,
      brushRadiusImg * 2.0,
      brushRadiusImg * 2.0);
  painter.drawImage(destCircleRect, overlay.cloneSourceImage, srcCircleRect);
  painter.restore();
}

void CanvasOverlayRenderer::drawCloneCursorAndCrosshair(
    QPainter& painter,
    const ArtboardRect& artboard,
    double zoomScale,
    int imageWidth,
    int imageHeight,
    const CanvasOverlayState& overlay) {
  if (!overlay.cloneStampActive || overlay.spaceOrPanning) {
    return;
  }

  painter.save();
  painter.setRenderHint(QPainter::Antialiasing, true);
  const qreal brushRadiusScreen = overlay.brushSizePx * 0.5 * zoomScale;

  if (overlay.cursorInside) {
    if (overlay.altHeld) {
      drawAltTargetCursor(painter, overlay.cursorPos, brushRadiusScreen);
    } else {
      if (overlay.previewSourceImg.has_value()) {
        drawSourceCrosshair(
            painter, mapImgToLocal(*overlay.previewSourceImg, artboard, imageWidth, imageHeight));
      }

      const qreal ringR = std::max<qreal>(3.0, brushRadiusScreen);
      painter.setBrush(Qt::NoBrush);
      painter.setPen(QPen(QColor(0, 0, 0, 195), 2.2));
      painter.drawEllipse(overlay.cursorPos, ringR, ringR);
      painter.setPen(QPen(QColor(255, 255, 255, 235), 1.1));
      painter.drawEllipse(overlay.cursorPos, ringR, ringR);

      if (ringR >= 10.0) {
        painter.setPen(QPen(Qt::black, 0.7));
        painter.setBrush(Qt::white);
        painter.drawEllipse(overlay.cursorPos, 1.2, 1.2);
      }
    }
  } else if (overlay.samplePointImg.has_value()) {
    drawSourceCrosshair(
        painter, mapImgToLocal(*overlay.samplePointImg, artboard, imageWidth, imageHeight));
  }

  painter.restore();
}

void CanvasOverlayRenderer::drawSelectionAndLassoOverlay(
    QPainter& painter,
    const ArtboardRect& artboard,
    int imageWidth,
    int imageHeight,
    const CanvasOverlayState& overlay) {
  if (imageWidth <= 0 || imageHeight <= 0 || artboard.width <= 0.0 || artboard.height <= 0.0) {
    return;
  }

  const double scaleX = artboard.width / imageWidth;
  const double scaleY = artboard.height / imageHeight;

  // 1. Live freehand Lasso polyline + subtle closing preview line while dragging
  if (overlay.lassoDrawing && overlay.lassoLivePoints.size() >= 2) {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);

    QPolygonF liveVp;
    liveVp.reserve(static_cast<int>(overlay.lassoLivePoints.size()));
    for (const QPointF& pt : overlay.lassoLivePoints) {
      liveVp.append(QPointF(artboard.x + pt.x() * scaleX, artboard.y + pt.y() * scaleY));
    }

    // Subtle preview line closing back to the starting point
    if (liveVp.size() >= 3) {
      QPen closeDark(QColor(0, 0, 0, 120), 1.6, Qt::DotLine);
      closeDark.setCosmetic(true);
      QPen closeLight(QColor(255, 255, 255, 165), 1.0, Qt::DotLine);
      closeLight.setCosmetic(true);
      painter.setPen(closeDark);
      painter.drawLine(liveVp.last(), liveVp.first());
      painter.setPen(closeLight);
      painter.drawLine(liveVp.last(), liveVp.first());
    }

    QPen trailCasing(QColor(0, 0, 0, 215), 2.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    trailCasing.setCosmetic(true);
    QPen trailInner(QColor(255, 255, 255, 245), 1.1, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    trailInner.setCosmetic(true);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(trailCasing);
    painter.drawPolyline(liveVp);
    painter.setPen(trailInner);
    painter.drawPolyline(liveVp);
    painter.restore();
  }

  // 3. Photoshop-style Lasso crosshair & mode badge (+, -, x, or move-selection icon)
  if (overlay.lassoActive && overlay.cursorInside && !overlay.spaceOrPanning) {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QPointF c = overlay.cursorPos;

    // Crisp precision crosshair
    constexpr qreal kGap = 2.5;
    constexpr qreal kArm = 8.0;
    auto drawCross = [&](const QPen& pen) {
      painter.setPen(pen);
      painter.drawLine(QPointF(c.x() - kArm, c.y()), QPointF(c.x() - kGap, c.y()));
      painter.drawLine(QPointF(c.x() + kGap, c.y()), QPointF(c.x() + kArm, c.y()));
      painter.drawLine(QPointF(c.x(), c.y() - kArm), QPointF(c.x(), c.y() - kGap));
      painter.drawLine(QPointF(c.x(), c.y() + kGap), QPointF(c.x(), c.y() + kArm));
    };
    drawCross(QPen(QColor(0, 0, 0, 200), 2.6, Qt::SolidLine, Qt::RoundCap));
    drawCross(QPen(QColor(255, 255, 255, 240), 1.2, Qt::SolidLine, Qt::RoundCap));

    // Mode badge at bottom-right of cursor
    const QPointF b(c.x() + 9.0, c.y() + 9.0);
    const bool showMoveBadge =
        overlay.lassoMoving ||
        (overlay.effectiveLassoMode == LassoSelectionMode::Replace &&
         overlay.lassoHoverInsideSelection && !overlay.lassoDrawing);

    auto strokeBadge = [&](auto drawFn) {
      painter.setPen(QPen(QColor(0, 0, 0, 210), 2.4, Qt::SolidLine, Qt::RoundCap));
      drawFn();
      painter.setPen(QPen(QColor(255, 255, 255, 245), 1.2, Qt::SolidLine, Qt::RoundCap));
      drawFn();
    };

    if (showMoveBadge) {
      // Tiny dashed selection rectangle badge indicating "Move Selection Marquee"
      painter.setBrush(Qt::NoBrush);
      painter.setPen(QPen(QColor(0, 0, 0, 210), 2.2));
      painter.drawRect(QRectF(b.x() - 3.5, b.y() - 3.5, 7.0, 7.0));
      QPen dashBadge(QColor(255, 255, 255, 245), 1.0, Qt::DotLine);
      painter.setPen(dashBadge);
      painter.drawRect(QRectF(b.x() - 3.5, b.y() - 3.5, 7.0, 7.0));
    } else if (overlay.effectiveLassoMode == LassoSelectionMode::Add) {
      strokeBadge([&]() {
        painter.drawLine(QPointF(b.x() - 3.5, b.y()), QPointF(b.x() + 3.5, b.y()));
        painter.drawLine(QPointF(b.x(), b.y() - 3.5), QPointF(b.x(), b.y() + 3.5));
      });
    } else if (overlay.effectiveLassoMode == LassoSelectionMode::Subtract) {
      strokeBadge([&]() {
        painter.drawLine(QPointF(b.x() - 3.5, b.y()), QPointF(b.x() + 3.5, b.y()));
      });
    } else if (overlay.effectiveLassoMode == LassoSelectionMode::Intersect) {
      strokeBadge([&]() {
        painter.drawLine(QPointF(b.x() - 3.0, b.y() - 3.0), QPointF(b.x() + 3.0, b.y() + 3.0));
        painter.drawLine(QPointF(b.x() + 3.0, b.y() - 3.0), QPointF(b.x() - 3.0, b.y() + 3.0));
      });
    }

    painter.restore();
  }
}

void CanvasOverlayRenderer::drawSpotHealingOverlay(
    QPainter& painter,
    const ArtboardRect& artboard,
    double zoomScale,
    int imageWidth,
    int imageHeight,
    const CanvasOverlayState& overlay) {
  if (!overlay.spotHealingActive || overlay.spaceOrPanning || imageWidth <= 0 || imageHeight <= 0 ||
      artboard.width <= 0.0 || artboard.height <= 0.0) {
    return;
  }

  const double scaleX = artboard.width / imageWidth;
  const double scaleY = artboard.height / imageHeight;
  const qreal brushDiameterScreen = std::max<qreal>(2.0, overlay.spotBrushSizePx * zoomScale);

  // 1. Live Photoshop dark translucent stroke mask while dragging
  if (overlay.spotHealingDrawing && !overlay.spotStrokePoints.empty()) {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setClipRect(QRectF(artboard.x, artboard.y, artboard.width, artboard.height));

    const QColor maskColor(24, 24, 24, 165);
    if (overlay.spotStrokePoints.size() == 1) {
      const QPointF p(
          artboard.x + overlay.spotStrokePoints[0].x() * scaleX,
          artboard.y + overlay.spotStrokePoints[0].y() * scaleY);
      painter.setPen(Qt::NoPen);
      painter.setBrush(maskColor);
      painter.drawEllipse(p, brushDiameterScreen * 0.5, brushDiameterScreen * 0.5);
    } else {
      QPainterPath strokePath;
      strokePath.moveTo(
          artboard.x + overlay.spotStrokePoints[0].x() * scaleX,
          artboard.y + overlay.spotStrokePoints[0].y() * scaleY);
      for (std::size_t i = 1; i < overlay.spotStrokePoints.size(); ++i) {
        strokePath.lineTo(
            artboard.x + overlay.spotStrokePoints[i].x() * scaleX,
            artboard.y + overlay.spotStrokePoints[i].y() * scaleY);
      }
      QPen maskPen(maskColor, brushDiameterScreen, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
      painter.setPen(maskPen);
      painter.setBrush(Qt::NoBrush);
      painter.drawPath(strokePath);
    }
    painter.restore();
  }

  // 2. Dual-contrast Photoshop brush outline ring at cursor
  if (overlay.cursorInside) {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    const qreal ringR = std::max<qreal>(3.0, brushDiameterScreen * 0.5);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(0, 0, 0, 195), 2.2));
    painter.drawEllipse(overlay.cursorPos, ringR, ringR);
    painter.setPen(QPen(QColor(255, 255, 255, 235), 1.1));
    painter.drawEllipse(overlay.cursorPos, ringR, ringR);

    if (ringR >= 10.0) {
      painter.setPen(QPen(Qt::black, 0.7));
      painter.setBrush(Qt::white);
      painter.drawEllipse(overlay.cursorPos, 1.2, 1.2);
    }
    painter.restore();
  }
}

void CanvasOverlayRenderer::drawColorRangeOverlay(
    QPainter& painter,
    const ArtboardRect& artboard,
    const CanvasOverlayState& overlay) {
  if (!overlay.colorRangePreviewImage.isNull() && artboard.width > 0.0 && artboard.height > 0.0) {
    painter.save();
    const QRectF artRect(artboard.x, artboard.y, artboard.width, artboard.height);
    painter.setClipRect(artRect);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter.drawImage(artRect, overlay.colorRangePreviewImage);
    painter.restore();
  }

  if (overlay.colorRangeSamplingActive && overlay.cursorInside && !overlay.spaceOrPanning) {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QPointF c = overlay.cursorPos;

    // Eyedropper precision target ring + crosshair
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(0, 0, 0, 210), 2.4));
    painter.drawEllipse(c, 5.5, 5.5);
    painter.setPen(QPen(QColor(0x7b, 0xc2, 0xff), 1.3));
    painter.drawEllipse(c, 5.5, 5.5);
    painter.setPen(QPen(Qt::black, 0.8));
    painter.setBrush(Qt::white);
    painter.drawEllipse(c, 1.3, 1.3);

    // + / - badge when in Add or Subtract eyedropper mode
    if (overlay.effectiveEyedropperMode != ColorRangeEyedropperMode::Sample) {
      const QPointF b(c.x() + 9.5, c.y() + 9.5);
      auto strokeBadge = [&](auto drawFn) {
        painter.setPen(QPen(QColor(0, 0, 0, 210), 2.4, Qt::SolidLine, Qt::RoundCap));
        drawFn();
        painter.setPen(QPen(QColor(255, 255, 255, 245), 1.2, Qt::SolidLine, Qt::RoundCap));
        drawFn();
      };
      if (overlay.effectiveEyedropperMode == ColorRangeEyedropperMode::Add) {
        strokeBadge([&]() {
          painter.drawLine(QPointF(b.x() - 3.5, b.y()), QPointF(b.x() + 3.5, b.y()));
          painter.drawLine(QPointF(b.x(), b.y() - 3.5), QPointF(b.x(), b.y() + 3.5));
        });
      } else {
        strokeBadge([&]() {
          painter.drawLine(QPointF(b.x() - 3.5, b.y()), QPointF(b.x() + 3.5, b.y()));
        });
      }
    }
    painter.restore();
  }
}

void CanvasOverlayRenderer::drawMoveOverlay(
    QPainter& painter,
    const ArtboardRect& artboard,
    double zoomScale,
    int imageWidth,
    int imageHeight,
    const CanvasOverlayState& overlay) {
  if (imageWidth <= 0 || imageHeight <= 0 || artboard.width <= 0.0 || artboard.height <= 0.0) {
    return;
  }

  const double scaleX = artboard.width / imageWidth;
  const double scaleY = artboard.height / imageHeight;
  const QRectF artRect(artboard.x, artboard.y, artboard.width, artboard.height);

  // 1. Live floating pixels (moving active layer, selected pixels, or Alt+Drag copy)
  if (!overlay.moveFloatingImage.isNull() && !overlay.moveFloatingRectImg.isEmpty()) {
    painter.save();
    painter.setClipRect(artRect);
    painter.setOpacity(std::clamp(overlay.moveFloatingOpacity, 0.0, 1.0));
    painter.setRenderHint(QPainter::SmoothPixmapTransform, zoomScale < kPixelatedZoomThreshold);
    const QRectF dstRect(
        artboard.x + (overlay.moveFloatingRectImg.x() + overlay.moveDragOffsetImg.x()) * scaleX,
        artboard.y + (overlay.moveFloatingRectImg.y() + overlay.moveDragOffsetImg.y()) * scaleY,
        overlay.moveFloatingRectImg.width() * scaleX,
        overlay.moveFloatingRectImg.height() * scaleY);
    painter.drawImage(dstRect, overlay.moveFloatingImage);
    painter.restore();
  }

  // 1b. Stationary upper layers above the active layer (so lower layers slide beneath upper layers)
  if (!overlay.moveAboveImage.isNull() && !overlay.moveAboveRectImg.isEmpty()) {
    painter.save();
    painter.setClipRect(artRect);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, zoomScale < kPixelatedZoomThreshold);
    const QRectF dstRect(
        artboard.x + overlay.moveAboveRectImg.x() * scaleX,
        artboard.y + overlay.moveAboveRectImg.y() * scaleY,
        overlay.moveAboveRectImg.width() * scaleX,
        overlay.moveAboveRectImg.height() * scaleY);
    painter.drawImage(dstRect, overlay.moveAboveImage);
    painter.restore();
  }

  if (!overlay.moveActive) {
    return;
  }

  // 2. Photoshop-style Transform Bounding Box & 8 handles
  if (overlay.showTransformControls && !overlay.moveContentBoundsImg.isEmpty()) {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, false);
    const QRectF boxVp(
        artboard.x + (overlay.moveContentBoundsImg.x() + overlay.moveDragOffsetImg.x()) * scaleX,
        artboard.y + (overlay.moveContentBoundsImg.y() + overlay.moveDragOffsetImg.y()) * scaleY,
        overlay.moveContentBoundsImg.width() * scaleX,
        overlay.moveContentBoundsImg.height() * scaleY);

    QPen boxPen(QColor(0x4b, 0xa3, 0xff), 1.0);
    boxPen.setCosmetic(true);
    painter.setPen(boxPen);
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(boxVp);

    // 8 crisp 6x6 corner & edge handles
    constexpr qreal kHalf = 3.0;
    const std::array<QPointF, 8> handles = {{
        boxVp.topLeft(),
        QPointF(boxVp.center().x(), boxVp.top()),
        boxVp.topRight(),
        QPointF(boxVp.right(), boxVp.center().y()),
        boxVp.bottomRight(),
        QPointF(boxVp.center().x(), boxVp.bottom()),
        boxVp.bottomLeft(),
        QPointF(boxVp.left(), boxVp.center().y()),
    }};
    painter.setBrush(Qt::white);
    for (const QPointF& h : handles) {
      painter.drawRect(QRectF(h.x() - kHalf, h.y() - kHalf, kHalf * 2.0, kHalf * 2.0));
    }
    painter.restore();
  }

  // 3. Smart-guide style ΔX / ΔY HUD readout near cursor during active drag
  if (overlay.moveDragging) {
    const int dx = static_cast<int>(std::lround(overlay.moveDragOffsetImg.x()));
    const int dy = static_cast<int>(std::lround(overlay.moveDragOffsetImg.y()));
    QString text = QStringLiteral("ΔX: %1%2 px  ΔY: %3%4 px")
                       .arg(dx >= 0 ? QStringLiteral("+") : QString{})
                       .arg(dx)
                       .arg(dy >= 0 ? QStringLiteral("+") : QString{})
                       .arg(dy);
    if (overlay.moveDuplicateDrag) {
      text = QStringLiteral("复制  ") + text;
    }

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    QFont font = painter.font();
    font.setPixelSize(11);
    painter.setFont(font);
    const QFontMetrics fm(font);
    const QSize textSize = fm.size(Qt::TextSingleLine, text);
    const QRectF pill(
        overlay.cursorPos.x() + 14.0,
        overlay.cursorPos.y() + 14.0,
        textSize.width() + 12.0,
        textSize.height() + 8.0);
    painter.setPen(QPen(QColor(0x5a, 0xa9, 0xff), 1.0));
    painter.setBrush(QColor(25, 29, 34, 228));
    painter.drawRoundedRect(pill, 3.0, 3.0);
    painter.setPen(QColor(238, 244, 252));
    painter.drawText(pill, Qt::AlignCenter, text);
    painter.restore();
  }
}

void CanvasOverlayRenderer::drawSelectionTransformOverlay(
    QPainter& painter,
    const ArtboardRect& artboard,
    int imageWidth,
    int imageHeight,
    const CanvasOverlayState& overlay) {
  if (!overlay.selTransformActive || imageWidth <= 0 || imageHeight <= 0 ||
      artboard.width <= 0.0 || artboard.height <= 0.0) {
    return;
  }

  std::array<QPointF, 4> cornersVp;
  for (std::size_t i = 0; i < 4; ++i) {
    cornersVp[i] = mapImgToLocal(overlay.selTransformQuadImg[i], artboard, imageWidth, imageHeight);
  }
  const std::array<QPointF, 8> handlesVp = {
      cornersVp[0],
      cornersVp[1],
      cornersVp[2],
      cornersVp[3],
      (cornersVp[0] + cornersVp[1]) * 0.5,
      (cornersVp[1] + cornersVp[2]) * 0.5,
      (cornersVp[2] + cornersVp[3]) * 0.5,
      (cornersVp[3] + cornersVp[0]) * 0.5,
  };
  const QPointF pivotVp =
      mapImgToLocal(overlay.selTransformPivotImg, artboard, imageWidth, imageHeight);

  painter.save();
  painter.setRenderHint(QPainter::Antialiasing, true);

  // 1. Subtle Photoshop-style perspective diagonals in Distort mode or during drag
  if (overlay.selTransformMode == SelectionTransformMode::Distort || overlay.selTransformDragging) {
    QPen diagPen(QColor(0x5a, 0xa9, 0xff, 96), 1.0, Qt::DashLine);
    painter.setPen(diagPen);
    painter.drawLine(cornersVp[0], cornersVp[2]);
    painter.drawLine(cornersVp[1], cornersVp[3]);
  }

  // 2. Crisp dual-contrast quad border (visible on both light Xuan paper and dark ink)
  QPolygonF quadPoly;
  quadPoly.reserve(4);
  for (const QPointF& pt : cornersVp) {
    quadPoly.push_back(pt);
  }
  painter.setBrush(Qt::NoBrush);
  painter.setPen(QPen(QColor(0, 0, 0, 145), 2.4));
  painter.drawPolygon(quadPoly);
  painter.setPen(QPen(QColor(0x4a, 0xa3, 0xff), 1.25));
  painter.drawPolygon(quadPoly);

  // 3. Center reference pivot crosshair (projective center of transformed quad)
  {
    constexpr qreal kPivotR = 4.5;
    painter.setPen(QPen(QColor(0, 0, 0, 175), 2.2));
    painter.setBrush(Qt::NoBrush);
    painter.drawEllipse(pivotVp, kPivotR, kPivotR);
    painter.drawLine(QPointF(pivotVp.x() - 7.0, pivotVp.y()), QPointF(pivotVp.x() + 7.0, pivotVp.y()));
    painter.drawLine(QPointF(pivotVp.x(), pivotVp.y() - 7.0), QPointF(pivotVp.x(), pivotVp.y() + 7.0));

    painter.setPen(QPen(QColor(0x74, 0xbd, 0xff), 1.1));
    painter.drawEllipse(pivotVp, kPivotR, kPivotR);
    painter.drawLine(QPointF(pivotVp.x() - 7.0, pivotVp.y()), QPointF(pivotVp.x() + 7.0, pivotVp.y()));
    painter.drawLine(QPointF(pivotVp.x(), pivotVp.y() - 7.0), QPointF(pivotVp.x(), pivotVp.y() + 7.0));
  }

  // 4. Eight crisp square Photoshop transform handles (4 corners + 4 edge midpoints)
  for (int i = 0; i < 8; ++i) {
    const bool isActive = (overlay.selTransformActiveHandle == i);
    const bool isHover = (overlay.selTransformHoverHandle == i);
    const qreal half = (isActive || isHover) ? 4.5 : 3.5;
    const QRectF hRect(
        handlesVp[static_cast<std::size_t>(i)].x() - half,
        handlesVp[static_cast<std::size_t>(i)].y() - half,
        half * 2.0,
        half * 2.0);
    painter.setPen(QPen(isActive ? QColor(0x16, 0x5c, 0xb8) : QColor(0x28, 0x74, 0xd1), 1.3));
    painter.setBrush(isActive ? QColor(0x7b, 0xc2, 0xff)
                              : (isHover ? QColor(0xd8, 0xec, 0xff) : Qt::white));
    painter.drawRect(hRect);
  }

  // 5. Live compact Photoshop HUD pill while dragging
  if (overlay.selTransformDragging && !overlay.selTransformHudText.isEmpty() &&
      overlay.cursorInside) {
    QFont font(QString::fromLatin1(theme::kFontUi));
    font.setPixelSize(11);
    painter.setFont(font);
    const QFontMetrics fm(font);
    const QSize textSize = fm.size(Qt::TextSingleLine, overlay.selTransformHudText);
    const QRectF pill(
        overlay.cursorPos.x() + 14.0,
        overlay.cursorPos.y() + 14.0,
        textSize.width() + 12.0,
        textSize.height() + 8.0);
    painter.setPen(QPen(QColor(0x5a, 0xa9, 0xff), 1.0));
    painter.setBrush(QColor(25, 29, 34, 228));
    painter.drawRoundedRect(pill, 3.0, 3.0);
    painter.setPen(QColor(238, 244, 252));
    painter.drawText(pill, Qt::AlignCenter, overlay.selTransformHudText);
  }

  painter.restore();
}

void CanvasOverlayRenderer::drawColorCalibrationOverlay(
    QPainter& painter,
    const ArtboardRect& artboard,
    int imageWidth,
    int imageHeight,
    const CanvasOverlayState& overlay) {
  if (imageWidth <= 0 || imageHeight <= 0 || artboard.width <= 0.0 || artboard.height <= 0.0) {
    return;
  }
  if (overlay.colorSamplerPins.empty() && !overlay.eyedropperActive) {
    return;
  }

  painter.save();
  painter.setRenderHint(QPainter::Antialiasing, true);

  QFont badgeFont(QString::fromLatin1(theme::kFontUi));
  badgeFont.setPixelSize(10);
  badgeFont.setBold(true);
  painter.setFont(badgeFont);

  // 1. Draw all fixed Color Sampler pins (#1, #2, #3, #4 ...)
  for (const auto& pin : overlay.colorSamplerPins) {
    const QPointF pt = mapImgToLocal(pin.imagePos, artboard, imageWidth, imageHeight);
    const qreal arm = 8.0;
    const qreal r = 3.5;

    // Outer dark halo for contrast on bright paper
    painter.setPen(QPen(QColor(0, 0, 0, 210), 2.4));
    painter.setBrush(Qt::NoBrush);
    painter.drawEllipse(pt, r, r);
    painter.drawLine(QPointF(pt.x() - arm, pt.y()), QPointF(pt.x() - r, pt.y()));
    painter.drawLine(QPointF(pt.x() + r, pt.y()), QPointF(pt.x() + arm, pt.y()));
    painter.drawLine(QPointF(pt.x(), pt.y() - arm), QPointF(pt.x(), pt.y() - r));
    painter.drawLine(QPointF(pt.x(), pt.y() + r), QPointF(pt.x(), pt.y() + arm));

    // Inner crisp white / accent crosshair
    const QColor accent = pin.hasTarget
                              ? (pin.withinTolerance ? QColor(0x4c, 0xd9, 0x7b)
                                                     : QColor(0xff, 0xc4, 0x4d))
                              : (pin.selected ? QColor(0x5a, 0xa9, 0xff) : Qt::white);
    painter.setPen(QPen(accent, 1.2));
    painter.drawEllipse(pt, r, r);
    painter.drawLine(QPointF(pt.x() - arm, pt.y()), QPointF(pt.x() - r, pt.y()));
    painter.drawLine(QPointF(pt.x() + r, pt.y()), QPointF(pt.x() + arm, pt.y()));
    painter.drawLine(QPointF(pt.x(), pt.y() - arm), QPointF(pt.x(), pt.y() - r));
    painter.drawLine(QPointF(pt.x(), pt.y() + r), QPointF(pt.x(), pt.y() + arm));

    // Compact numbered badge (#1 .. #8)
    const QString tag = QStringLiteral("#%1").arg(pin.index);
    const QRectF pill(pt.x() + 7.0, pt.y() + 5.0, 20.0, 14.0);
    painter.setPen(QPen(accent, 1.0));
    painter.setBrush(QColor(22, 24, 28, 224));
    painter.drawRoundedRect(pill, 3.0, 3.0);
    painter.setPen(Qt::white);
    painter.drawText(pill, Qt::AlignCenter, tag);
  }

  // 2. Photoshop-style dual-ring Eyedropper preview around cursor while sampling
  if (overlay.eyedropperActive && overlay.cursorInside && !overlay.spaceOrPanning &&
      overlay.eyedropperHoverValid && overlay.eyedropperAfterColor.isValid()) {
    const QPointF c = overlay.cursorPos;
    const qreal outerR = 26.0;
    const qreal innerR = 18.0;
    const QRectF outerRect(c.x() - outerR, c.y() - outerR, outerR * 2.0, outerR * 2.0);

    // Draw hollow ring: top half = after color, bottom half = before color (transparent center!)
    QPainterPath innerHole;
    innerHole.addEllipse(c, innerR, innerR);

    QPainterPath topHalf;
    topHalf.moveTo(c);
    topHalf.arcTo(outerRect, 0.0, 180.0);
    topHalf.closeSubpath();
    topHalf = topHalf.subtracted(innerHole);

    QPainterPath botHalf;
    botHalf.moveTo(c);
    botHalf.arcTo(outerRect, 180.0, 180.0);
    botHalf.closeSubpath();
    botHalf = botHalf.subtracted(innerHole);

    painter.setPen(Qt::NoPen);
    painter.setBrush(overlay.eyedropperAfterColor);
    painter.drawPath(topHalf);
    painter.setBrush(overlay.eyedropperBeforeColor.isValid() ? overlay.eyedropperBeforeColor
                                                             : overlay.eyedropperAfterColor);
    painter.drawPath(botHalf);

    // Cut out center transparency ring cleanly via clip ring or redraw thin concentric strokes
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(20, 20, 20, 220), 2.0));
    painter.drawEllipse(c, outerR, outerR);
    painter.setPen(QPen(QColor(240, 240, 240, 220), 1.0));
    painter.drawEllipse(c, outerR - 1.0, outerR - 1.0);
    painter.setPen(QPen(QColor(25, 25, 25, 210), 1.4));
    painter.drawEllipse(c, innerR, innerR);

    // Center crosshair
    painter.setPen(QPen(QColor(0, 0, 0, 200), 2.0));
    painter.drawLine(QPointF(c.x() - 6.0, c.y()), QPointF(c.x() + 6.0, c.y()));
    painter.drawLine(QPointF(c.x(), c.y() - 6.0), QPointF(c.x(), c.y() + 6.0));
    painter.setPen(QPen(Qt::white, 1.0));
    painter.drawLine(QPointF(c.x() - 6.0, c.y()), QPointF(c.x() + 6.0, c.y()));
    painter.drawLine(QPointF(c.x(), c.y() - 6.0), QPointF(c.x(), c.y() + 6.0));
  }

  painter.restore();
}

}  // namespace xuandu
