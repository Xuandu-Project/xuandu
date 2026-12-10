#include "pages/painting-restoration/tools/SelectionTransformTool.h"

#include "app/AppStyleSheets.h"

#include <QAction>
#include <QContextMenuEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPolygonF>
#include <QWidget>

#include <cmath>
#include <utility>

#include "pages/painting-restoration/components/PaintingGpuSurface.h"

namespace xuandu {

SelectionTransformTool::SelectionTransformTool(ICanvasToolHost& host) : host_(host) {}

void SelectionTransformTool::begin(SelectionTransformMode mode) {
  const auto sel = host_.selectionMask();
  if (!host_.hasContent() || !sel || sel->isEmpty()) {
    return;
  }

  if (!active_) {
    const QRect b = sel->bounds();
    if (b.isEmpty()) {
      return;
    }
    srcQuadImg_ = {
        QPointF(b.left(), b.top()),
        QPointF(b.left() + b.width(), b.top()),
        QPointF(b.left() + b.width(), b.top() + b.height()),
        QPointF(b.left(), b.top() + b.height()),
    };
    quadImg_ = srcQuadImg_;
    active_ = true;
  }

  mode_ = mode;
  dragging_ = false;
  activeHandle_ = -1;
  hoverHandle_ = -1;
  hudText_.clear();
  recomputeHomography();
  host_.canvasWidget()->setFocus(Qt::OtherFocusReason);
  host_.updateCursorShape();
  host_.syncCursorOverlayOnly();
}

void SelectionTransformTool::setMode(SelectionTransformMode mode) {
  if (mode_ == mode) {
    return;
  }
  mode_ = mode;
  if (active_) {
    host_.updateCursorShape();
    host_.syncCursorOverlayOnly();
  }
}

void SelectionTransformTool::flipHorizontal() {
  if (!active_) {
    return;
  }
  std::swap(quadImg_[0], quadImg_[1]);
  std::swap(quadImg_[3], quadImg_[2]);
  recomputeHomography();
  host_.syncCursorOverlayOnly();
}

void SelectionTransformTool::flipVertical() {
  if (!active_) {
    return;
  }
  std::swap(quadImg_[0], quadImg_[3]);
  std::swap(quadImg_[1], quadImg_[2]);
  recomputeHomography();
  host_.syncCursorOverlayOnly();
}

void SelectionTransformTool::rotate90(bool clockwise) {
  if (!active_) {
    return;
  }
  const QPointF pivot = pivotImg_;
  for (QPointF& pt : quadImg_) {
    const QPointF rel = pt - pivot;
    pt = clockwise ? QPointF(pivot.x() - rel.y(), pivot.y() + rel.x())
                   : QPointF(pivot.x() + rel.y(), pivot.y() - rel.x());
  }
  recomputeHomography();
  host_.syncCursorOverlayOnly();
}

void SelectionTransformTool::reset() {
  if (!active_) {
    return;
  }
  quadImg_ = srcQuadImg_;
  dragging_ = false;
  activeHandle_ = -1;
  hudText_.clear();
  recomputeHomography();
  host_.updateCursorShape();
  host_.syncCursorOverlayOnly();
}

void SelectionTransformTool::commit() {
  if (!active_) {
    return;
  }
  const std::array<QPointF, 4> finalQuad = quadImg_;
  active_ = false;
  dragging_ = false;
  activeHandle_ = -1;
  hoverHandle_ = -1;
  hudText_.clear();
  if (host_.gpuSurface()) {
    host_.gpuSurface()->setSelectionTransformInverse(false, QTransform{}, 1.0);
  }
  host_.invalidateCpuAntsCache();
  host_.updateCursorShape();
  host_.emitSelectionTransformCommitted(finalQuad);
  host_.syncCursorOverlayOnly();
}

void SelectionTransformTool::cancel() {
  if (!active_) {
    return;
  }
  active_ = false;
  dragging_ = false;
  activeHandle_ = -1;
  hoverHandle_ = -1;
  hudText_.clear();
  if (host_.gpuSurface()) {
    host_.gpuSurface()->setSelectionTransformInverse(false, QTransform{}, 1.0);
  }
  host_.invalidateCpuAntsCache();
  host_.updateCursorShape();
  host_.emitSelectionTransformCancelled();
  host_.syncCursorOverlayOnly();
}

void SelectionTransformTool::recomputeHomography() {
  QPolygonF srcPoly;
  QPolygonF dstPoly;
  srcPoly.reserve(4);
  dstPoly.reserve(4);
  for (std::size_t i = 0; i < 4; ++i) {
    srcPoly.push_back(srcQuadImg_[i]);
    dstPoly.push_back(quadImg_[i]);
  }

  QTransform invH;
  if (QTransform::quadToQuad(dstPoly, srcPoly, invH)) {
    invH_ = invH;
  } else {
    invH_ = QTransform();
  }

  const QPointF centroid = (quadImg_[0] + quadImg_[1] + quadImg_[2] + quadImg_[3]) * 0.25;
  QTransform fwdH;
  if (QTransform::quadToQuad(srcPoly, dstPoly, fwdH)) {
    const QPointF srcCenter =
        (srcQuadImg_[0] + srcQuadImg_[1] + srcQuadImg_[2] + srcQuadImg_[3]) * 0.25;
    pivotImg_ = fwdH.map(srcCenter);
  } else {
    pivotImg_ = centroid;
  }

  const double wC =
      invH_.m13() * centroid.x() + invH_.m23() * centroid.y() + invH_.m33();
  wSign_ = (wC < 0.0) ? -1.0 : 1.0;
  ++revision_;

  if (host_.gpuSurface()) {
    host_.gpuSurface()->setSelectionTransformInverse(active_, invH_, wSign_);
  }
  host_.invalidateCpuAntsCache();
}

int SelectionTransformTool::hitTest(const QPointF& vpPos, const ArtboardRect& artboard) const {
  if (!active_ || artboard.width <= 0.0 || artboard.height <= 0.0) {
    return -1;
  }
  const int w = std::max(1, host_.displayWidth());
  const int h = std::max(1, host_.displayHeight());
  auto imgToVp = [&](const QPointF& pt) {
    return QPointF(
        artboard.x + (pt.x() / w) * artboard.width, artboard.y + (pt.y() / h) * artboard.height);
  };

  std::array<QPointF, 4> c;
  for (std::size_t i = 0; i < 4; ++i) {
    c[i] = imgToVp(quadImg_[i]);
  }
  const std::array<QPointF, 8> handles = {
      c[0],
      c[1],
      c[2],
      c[3],
      (c[0] + c[1]) * 0.5,
      (c[1] + c[2]) * 0.5,
      (c[2] + c[3]) * 0.5,
      (c[3] + c[0]) * 0.5,
  };

  constexpr double kHandleHitRadius = 9.5;
  double bestDist = kHandleHitRadius;
  int bestHandle = -1;
  for (int i = 0; i < 8; ++i) {
    const double d = std::hypot(
        vpPos.x() - handles[static_cast<std::size_t>(i)].x(),
        vpPos.y() - handles[static_cast<std::size_t>(i)].y());
    if (d <= bestDist) {
      bestDist = d;
      bestHandle = i;
    }
  }
  if (bestHandle >= 0) {
    return bestHandle;
  }

  QPolygonF quadPoly;
  quadPoly.reserve(4);
  for (const QPointF& pt : c) {
    quadPoly.push_back(pt);
  }
  if (quadPoly.containsPoint(vpPos, Qt::OddEvenFill)) {
    return 8;
  }
  return 9;
}

void SelectionTransformTool::applyDrag(const QPointF& curImg) {
  const int h = activeHandle_;
  if (h < 0) {
    return;
  }

  std::array<QPointF, 4> candidate = dragStartQuad_;
  QPointF delta = curImg - pressImg_;
  const bool useDistort = (mode_ == SelectionTransformMode::Distort) || host_.ctrlHeld();

  if (h >= 0 && h <= 3) {
    if (useDistort) {
      if (host_.shiftHeld()) {
        delta = snapDelta45(delta);
      }
      candidate[static_cast<std::size_t>(h)] += delta;
      if (host_.altHeld()) {
        candidate[static_cast<std::size_t>((h + 2) % 4)] -= delta;
      }
      hudText_ = QStringLiteral("扭曲  ΔX %1  ΔY %2")
                     .arg(static_cast<int>(std::lround(delta.x())))
                     .arg(static_cast<int>(std::lround(delta.y())));
    } else {
      const QPointF anchor =
          host_.altHeld() ? dragStartPivot_ : dragStartQuad_[static_cast<std::size_t>((h + 2) % 4)];
      const QPointF startVec = dragStartQuad_[static_cast<std::size_t>(h)] - anchor;
      const QPointF curVec = curImg - anchor;
      double sx = (std::abs(startVec.x()) > 1e-4) ? (curVec.x() / startVec.x()) : 1.0;
      double sy = (std::abs(startVec.y()) > 1e-4) ? (curVec.y() / startVec.y()) : 1.0;
      if (!host_.shiftHeld()) {
        const double uniform = (std::abs(sx - 1.0) >= std::abs(sy - 1.0)) ? sx : sy;
        sx = uniform;
        sy = uniform;
      }
      if (std::abs(sx) < 0.02) sx = (sx < 0.0) ? -0.02 : 0.02;
      if (std::abs(sy) < 0.02) sy = (sy < 0.0) ? -0.02 : 0.02;
      for (std::size_t i = 0; i < 4; ++i) {
        const QPointF rel = dragStartQuad_[i] - anchor;
        candidate[i] = QPointF(anchor.x() + rel.x() * sx, anchor.y() + rel.y() * sy);
      }
      hudText_ = QStringLiteral("缩放  %1% × %2%")
                     .arg(static_cast<int>(std::lround(std::abs(sx) * 100.0)))
                     .arg(static_cast<int>(std::lround(std::abs(sy) * 100.0)));
    }
  } else if (h >= 4 && h <= 7) {
    static constexpr std::array<std::pair<int, int>, 4> kEdgeCorners = {
        {{0, 1}, {1, 2}, {2, 3}, {3, 0}},
    };
    const auto [cA, cB] = kEdgeCorners[static_cast<std::size_t>(h - 4)];
    const int oppA = (cA + 2) % 4;
    const int oppB = (cB + 2) % 4;
    if (useDistort) {
      if (host_.shiftHeld()) {
        delta = snapDelta45(delta);
      }
      candidate[static_cast<std::size_t>(cA)] += delta;
      candidate[static_cast<std::size_t>(cB)] += delta;
      if (host_.altHeld()) {
        candidate[static_cast<std::size_t>(oppA)] -= delta;
        candidate[static_cast<std::size_t>(oppB)] -= delta;
      }
      hudText_ = QStringLiteral("扭曲  ΔX %1  ΔY %2")
                     .arg(static_cast<int>(std::lround(delta.x())))
                     .arg(static_cast<int>(std::lround(delta.y())));
    } else {
      const QPointF midCur =
          (dragStartQuad_[static_cast<std::size_t>(cA)] +
           dragStartQuad_[static_cast<std::size_t>(cB)]) *
          0.5;
      const QPointF midOpp =
          (dragStartQuad_[static_cast<std::size_t>(oppA)] +
           dragStartQuad_[static_cast<std::size_t>(oppB)]) *
          0.5;
      const QPointF anchor = host_.altHeld() ? dragStartPivot_ : midOpp;
      const QPointF axis = midCur - anchor;
      const double axisLenSq = axis.x() * axis.x() + axis.y() * axis.y();
      if (axisLenSq > 1e-4) {
        const double proj =
            ((curImg.x() - anchor.x()) * axis.x() + (curImg.y() - anchor.y()) * axis.y()) /
            axisLenSq;
        const double factor = (std::abs(proj) < 0.02) ? ((proj < 0.0) ? -0.02 : 0.02) : proj;
        const double invLen = 1.0 / std::sqrt(axisLenSq);
        const QPointF unitAxis(axis.x() * invLen, axis.y() * invLen);
        for (std::size_t i = 0; i < 4; ++i) {
          const QPointF rel = dragStartQuad_[i] - anchor;
          const double comp = rel.x() * unitAxis.x() + rel.y() * unitAxis.y();
          candidate[i] = dragStartQuad_[i] + unitAxis * (comp * (factor - 1.0));
        }
        hudText_ = QStringLiteral("缩放  %1%")
                       .arg(static_cast<int>(std::lround(std::abs(factor) * 100.0)));
      }
    }
  } else if (h == 8) {
    if (host_.shiftHeld()) {
      delta = snapDelta45(delta);
    }
    for (QPointF& pt : candidate) {
      pt += delta;
    }
    hudText_ = QStringLiteral("移动  ΔX %1  ΔY %2")
                   .arg(static_cast<int>(std::lround(delta.x())))
                   .arg(static_cast<int>(std::lround(delta.y())));
  } else if (h == 9) {
    const QPointF pivot = dragStartPivot_;
    const QPointF v0 = pressImg_ - pivot;
    const QPointF v1 = curImg - pivot;
    double angle = std::atan2(v1.y(), v1.x()) - std::atan2(v0.y(), v0.x());
    if (host_.shiftHeld()) {
      constexpr double kStep = 3.14159265358979323846 / 12.0;
      angle = std::round(angle / kStep) * kStep;
    }
    const double cosA = std::cos(angle);
    const double sinA = std::sin(angle);
    for (std::size_t i = 0; i < 4; ++i) {
      const QPointF rel = dragStartQuad_[i] - pivot;
      candidate[i] = QPointF(
          pivot.x() + rel.x() * cosA - rel.y() * sinA,
          pivot.y() + rel.x() * sinA + rel.y() * cosA);
    }
    double deg = angle * (180.0 / 3.14159265358979323846);
    while (deg > 180.0) deg -= 360.0;
    while (deg < -180.0) deg += 360.0;
    hudText_ = QStringLiteral("旋转  %1°").arg(deg, 0, 'f', 1);
  }

  QPolygonF srcPoly;
  QPolygonF dstPoly;
  srcPoly.reserve(4);
  dstPoly.reserve(4);
  for (std::size_t i = 0; i < 4; ++i) {
    srcPoly.push_back(srcQuadImg_[i]);
    dstPoly.push_back(candidate[i]);
  }
  QTransform testInv;
  if (!QTransform::quadToQuad(dstPoly, srcPoly, testInv)) {
    return;
  }

  quadImg_ = candidate;
  recomputeHomography();
}

void SelectionTransformTool::fillOverlayState(
    CanvasOverlayState& state,
    const ArtboardRect& /*artboard*/,
    const QPointF& /*origin*/) const {
  state.selTransformActive = active_;
  state.selTransformMode = mode_;
  state.selTransformQuadImg = quadImg_;
  state.selTransformPivotImg = pivotImg_;
  state.selTransformHoverHandle = hoverHandle_;
  state.selTransformActiveHandle = activeHandle_;
  state.selTransformDragging = dragging_;
  state.selTransformHudText = hudText_;
}

std::optional<Qt::CursorShape> SelectionTransformTool::cursorShape(
    const ArtboardRect& /*artboard*/) const {
  if (!active_) {
    return std::nullopt;
  }
  const int h = dragging_ ? activeHandle_ : hoverHandle_;
  if (h == 8) {
    return dragging_ ? Qt::ClosedHandCursor : Qt::SizeAllCursor;
  }
  if (h >= 0 && h <= 7) {
    if (mode_ == SelectionTransformMode::Distort || host_.ctrlHeld()) {
      return Qt::CrossCursor;
    }
    if (h == 0 || h == 2) return Qt::SizeFDiagCursor;
    if (h == 1 || h == 3) return Qt::SizeBDiagCursor;
    if (h == 4 || h == 6) return Qt::SizeVerCursor;
    return Qt::SizeHorCursor;
  }
  return Qt::CrossCursor;
}

bool SelectionTransformTool::onMousePress(QMouseEvent* event, const ArtboardRect& artboard) {
  if (!active_ || event->button() != Qt::LeftButton) {
    return false;
  }
  host_.canvasWidget()->setFocus(Qt::MouseFocusReason);
  const int hit = hitTest(event->position(), artboard);
  if (hit >= 0) {
    activeHandle_ = hit;
    hoverHandle_ = hit;
    dragging_ = true;
    pressImg_ = host_.viewportToImage(event->position(), artboard);
    dragStartQuad_ = quadImg_;
    dragStartPivot_ = pivotImg_;
    hudText_.clear();
    host_.updateCursorShape();
    host_.syncCursorOverlayOnly();
  }
  event->accept();
  return true;
}

bool SelectionTransformTool::onMouseMove(QMouseEvent* event, const ArtboardRect& artboard) {
  if (!active_) {
    return false;
  }
  if (dragging_) {
    applyDrag(host_.viewportToImage(event->position(), artboard));
    if (host_.gpuSurface()) {
      host_.syncCursorOverlayOnly();
    } else {
      host_.requestCanvasRepaint();
    }
  } else {
    const int hit = hitTest(event->position(), artboard);
    if (hit != hoverHandle_) {
      hoverHandle_ = hit;
      host_.updateCursorShape();
      host_.syncCursorOverlayOnly();
    }
  }
  event->accept();
  return true;
}

bool SelectionTransformTool::onMouseRelease(QMouseEvent* event, const ArtboardRect& artboard) {
  if (!active_ || event->button() != Qt::LeftButton) {
    return false;
  }
  if (dragging_) {
    dragging_ = false;
    activeHandle_ = -1;
    hudText_.clear();
    hoverHandle_ = hitTest(event->position(), artboard);
    host_.updateCursorShape();
    host_.syncCursorOverlayOnly();
  }
  event->accept();
  return true;
}

bool SelectionTransformTool::onMouseDoubleClick(QMouseEvent* event, const ArtboardRect& artboard) {
  if (!active_ || event->button() != Qt::LeftButton) {
    return false;
  }
  const int hit = hitTest(event->position(), artboard);
  if (hit == 8 || (hit >= 0 && hit <= 7)) {
    commit();
    event->accept();
    return true;
  }
  return false;
}

bool SelectionTransformTool::onContextMenu(QContextMenuEvent* event) {
  if (!active_) {
    return false;
  }
  QMenu menu(host_.canvasWidget());
  menu.setObjectName(QStringLiteral("selectionTransformContextMenu"));
  menu.setStyleSheet(styles::darkMenuStyleSheet());

  QAction* freeAct = menu.addAction(QStringLiteral("自由变换"));
  freeAct->setCheckable(true);
  freeAct->setChecked(mode_ == SelectionTransformMode::FreeTransform);

  QAction* distortAct = menu.addAction(QStringLiteral("扭曲"));
  distortAct->setCheckable(true);
  distortAct->setChecked(mode_ == SelectionTransformMode::Distort);

  menu.addSeparator();
  QAction* flipHAct = menu.addAction(QStringLiteral("水平翻转"));
  QAction* flipVAct = menu.addAction(QStringLiteral("垂直翻转"));
  QAction* rotCwAct = menu.addAction(QStringLiteral("顺时针旋转 90°"));
  QAction* rotCcwAct = menu.addAction(QStringLiteral("逆时针旋转 90°"));

  menu.addSeparator();
  QAction* resetAct = menu.addAction(QStringLiteral("重置变换"));
  QAction* commitAct = menu.addAction(QStringLiteral("应用变换 (Enter)"));
  QAction* cancelAct = menu.addAction(QStringLiteral("取消变换 (Esc)"));

  QAction* chosen = menu.exec(event->globalPos());
  if (chosen == freeAct) {
    setMode(SelectionTransformMode::FreeTransform);
    host_.emitSelectionTransformModeChanged(SelectionTransformMode::FreeTransform);
  } else if (chosen == distortAct) {
    setMode(SelectionTransformMode::Distort);
    host_.emitSelectionTransformModeChanged(SelectionTransformMode::Distort);
  } else if (chosen == flipHAct) {
    flipHorizontal();
  } else if (chosen == flipVAct) {
    flipVertical();
  } else if (chosen == rotCwAct) {
    rotate90(true);
  } else if (chosen == rotCcwAct) {
    rotate90(false);
  } else if (chosen == resetAct) {
    reset();
  } else if (chosen == commitAct) {
    commit();
  } else if (chosen == cancelAct) {
    cancel();
  }
  event->accept();
  return true;
}

bool SelectionTransformTool::onKeyPress(QKeyEvent* event) {
  if (!active_) {
    return false;
  }
  if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
    commit();
    event->accept();
    return true;
  }
  if (event->key() == Qt::Key_Escape) {
    cancel();
    event->accept();
    return true;
  }
  if (!dragging_) {
    const double step = event->modifiers().testFlag(Qt::ShiftModifier) ? 10.0 : 1.0;
    QPointF nudge;
    switch (event->key()) {
      case Qt::Key_Left:
        nudge = QPointF(-step, 0.0);
        break;
      case Qt::Key_Right:
        nudge = QPointF(step, 0.0);
        break;
      case Qt::Key_Up:
        nudge = QPointF(0.0, -step);
        break;
      case Qt::Key_Down:
        nudge = QPointF(0.0, step);
        break;
      default:
        break;
    }
    if (!nudge.isNull()) {
      for (QPointF& pt : quadImg_) {
        pt += nudge;
      }
      recomputeHomography();
      if (host_.gpuSurface()) {
        host_.syncCursorOverlayOnly();
      } else {
        host_.requestCanvasRepaint();
      }
      event->accept();
      return true;
    }
  }
  return false;
}

}  // namespace xuandu
