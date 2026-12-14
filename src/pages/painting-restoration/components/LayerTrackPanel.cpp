#include "pages/painting-restoration/components/LayerTrackPanel.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QBrush>
#include <QContextMenuEvent>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QEnterEvent>
#include <QFont>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLinearGradient>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QScrollArea>
#include <QSizePolicy>
#include <QStyle>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <functional>

#include "app/AppTheme.h"
#include "core/imaging/ImageSurface.h"
#include "pages/painting-restoration/PaintingLayoutMetrics.h"

namespace xuandu {

namespace {

constexpr int kTrackLanePadding = 6;
constexpr int kTrackTileGap = 5;
constexpr double kLayerTileAspectRatio = 0.72;
constexpr char kLayerIdsMimeType[] = "application/x-xuandu-layer-ids";
constexpr char kGroupIdMimeType[] = "application/x-xuandu-group-id";

QString decodeGroupId(const QMimeData* mime) {
  if (!mime || !mime->hasFormat(QString::fromLatin1(kGroupIdMimeType))) {
    return {};
  }
  return QString::fromUtf8(mime->data(QString::fromLatin1(kGroupIdMimeType))).trimmed();
}

QString contextMenuStyleSheet() {
  return QStringLiteral(
      "QMenu {"
      "  background-color: #2b2b2b;"
      "  border: 1px solid #4d4d4d;"
      "  border-radius: 4px;"
      "  padding: 4px 0px;"
      "  color: #e8e8e8;"
      "  font-size: 12px;"
      "}"
      "QMenu::item {"
      "  padding: 5px 22px 5px 14px;"
      "}"
      "QMenu::item:selected {"
      "  background-color: #356296;"
      "  color: #ffffff;"
      "}"
      "QMenu::item:disabled {"
      "  color: #777777;"
      "}"
      "QMenu::separator {"
      "  height: 1px;"
      "  background: #424242;"
      "  margin: 4px 8px;"
      "}");
}

QString buildGroupTooltip(const TrackGroupUiItem& group) {
  QStringList parts;
  parts.push_back(QStringLiteral("%1（%2 个图层）").arg(group.label).arg(group.layers.size()));
  parts.push_back(QStringLiteral("混合：%1").arg(layerBlendModeName(group.blendMode)));
  parts.push_back(QStringLiteral("不透明度：%1%").arg(group.opacity));
  if (!group.visible) {
    parts.push_back(QStringLiteral("已隐藏"));
  }
  if (group.locked) {
    parts.push_back(QStringLiteral("已锁定"));
  }
  parts.push_back(QStringLiteral("双击重命名 | 拖动排序 | 右键更多"));
  return parts.join(QStringLiteral(" | "));
}

QByteArray encodeLayerIds(const std::vector<QString>& layerIds) {
  QStringList list;
  list.reserve(static_cast<qsizetype>(layerIds.size()));
  for (const QString& id : layerIds) {
    if (!id.isEmpty()) {
      list.push_back(id);
    }
  }
  return list.join(QLatin1Char('\n')).toUtf8();
}

std::vector<QString> decodeLayerIds(const QMimeData* mime) {
  std::vector<QString> ids;
  if (!mime || !mime->hasFormat(QString::fromLatin1(kLayerIdsMimeType))) {
    return ids;
  }
  const QString raw =
      QString::fromUtf8(mime->data(QString::fromLatin1(kLayerIdsMimeType)));
  const QStringList parts = raw.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
  ids.reserve(static_cast<std::size_t>(parts.size()));
  for (const QString& id : parts) {
    ids.push_back(id);
  }
  return ids;
}

void refreshWidgetStyle(QWidget* widget) {
  if (!widget) {
    return;
  }
  widget->style()->unpolish(widget);
  widget->style()->polish(widget);
  widget->update();
}

QBrush createTileCheckerBrush() {
  constexpr int kCell = 6;
  QPixmap tile(kCell * 2, kCell * 2);
  tile.fill(QColor(0x25, 0x25, 0x25));
  QPainter p(&tile);
  p.fillRect(0, 0, kCell, kCell, QColor(0x35, 0x35, 0x35));
  p.fillRect(kCell, kCell, kCell, kCell, QColor(0x35, 0x35, 0x35));
  return QBrush(tile);
}

QString buildLayerTooltip(const QString& groupLabel, const TrackLayerUiItem& layer) {
  QStringList parts;
  parts.push_back(QStringLiteral("%1 · %2").arg(groupLabel, layer.name));
  if (layer.kind == PaintingLayerKind::Blank) {
    parts.push_back(QStringLiteral("透明空白图层"));
  }
  if (layer.width > 0 && layer.height > 0) {
    parts.push_back(QStringLiteral("%1 × %2").arg(layer.width).arg(layer.height));
  }
  if (layer.fileSizeBytes > 0) {
    parts.push_back(formatByteSize(layer.fileSizeBytes));
  }
  if (layer.isProxy) {
    parts.push_back(QStringLiteral("高清代理显示"));
  }
  if (layer.blendMode != LayerBlendMode::Normal) {
    parts.push_back(QStringLiteral("混合：%1").arg(layerBlendModeName(layer.blendMode)));
  }
  if (layer.opacity < 100) {
    parts.push_back(QStringLiteral("不透明度：%1%").arg(layer.opacity));
  }
  if (!layer.effectivelyVisible) {
    parts.push_back(layer.visible ? QStringLiteral("所属组已隐藏") : QStringLiteral("已隐藏"));
  }
  if (layer.effectivelyLocked) {
    parts.push_back(layer.locked ? QStringLiteral("已锁定") : QStringLiteral("所属组已锁定"));
  }
  return parts.join(QStringLiteral(" | "));
}

class LayerTileButton : public QAbstractButton {
 public:
  explicit LayerTileButton(
      const TrackLayerUiItem& item,
      std::function<std::vector<QString>(const QString&)> resolveDragIds,
      std::function<void(const QString&, const QPoint&)> onContextMenu,
      std::function<void(const QString&)> onDoubleClick,
      QWidget* parent = nullptr)
      : QAbstractButton(parent),
        layerId_(item.id),
        thumbnail_(item.thumbnail),
        isBlank_(item.kind == PaintingLayerKind::Blank || item.thumbnail.isNull()),
        effectivelyVisible_(item.effectivelyVisible),
        effectivelyLocked_(item.effectivelyLocked),
        opacity_(item.opacity),
        blendMode_(item.blendMode),
        checkerBrush_(createTileCheckerBrush()),
        resolveDragIds_(std::move(resolveDragIds)),
        onContextMenu_(std::move(onContextMenu)),
        onDoubleClick_(std::move(onDoubleClick)) {
    setObjectName(QStringLiteral("layerTileButton"));
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::TabFocus);
    setAttribute(Qt::WA_Hover, true);
  }

  void setSelected(bool selected) {
    if (selected_ == selected) {
      return;
    }
    selected_ = selected;
    update();
  }

 protected:
  void mousePressEvent(QMouseEvent* event) override {
    if (event->button() == Qt::LeftButton) {
      dragStartPos_ = event->position();
      dragCandidate_ = true;
    }
    QAbstractButton::mousePressEvent(event);
  }

  void mouseMoveEvent(QMouseEvent* event) override {
    if (dragCandidate_ && (event->buttons() & Qt::LeftButton)) {
      const QPointF delta = event->position() - dragStartPos_;
      if (delta.manhattanLength() >= QApplication::startDragDistance()) {
        dragCandidate_ = false;
        setDown(false);

        const std::vector<QString> dragIds =
            resolveDragIds_ ? resolveDragIds_(layerId_) : std::vector<QString>{layerId_};
        if (dragIds.empty()) {
          return;
        }

        auto* mime = new QMimeData();
        mime->setData(QString::fromLatin1(kLayerIdsMimeType), encodeLayerIds(dragIds));

        QPixmap basePix = grab();
        QPixmap preview(basePix.size());
        preview.setDevicePixelRatio(basePix.devicePixelRatio());
        preview.fill(Qt::transparent);
        {
          QPainter p(&preview);
          p.setOpacity(0.84);
          p.drawPixmap(0, 0, basePix);
          if (dragIds.size() > 1) {
            p.setOpacity(1.0);
            p.setRenderHint(QPainter::Antialiasing, true);
            const QRectF badge(width() - 22.0, 2.0, 20.0, 16.0);
            p.setBrush(QColor(0x3a, 0x86, 0xff));
            p.setPen(Qt::NoPen);
            p.drawRoundedRect(badge, 8.0, 8.0);
            p.setPen(Qt::white);
            QFont badgeFont(QString::fromLatin1(theme::kFontUi));
            badgeFont.setPixelSize(10);
            badgeFont.setBold(true);
            p.setFont(badgeFont);
            p.drawText(badge, Qt::AlignCenter, QString::number(dragIds.size()));
          }
        }

        auto* drag = new QDrag(this);
        drag->setMimeData(mime);
        drag->setPixmap(preview);
        drag->setHotSpot(QPoint(width() / 2, height() / 2));
        drag->exec(Qt::MoveAction);
        return;
      }
    }
    QAbstractButton::mouseMoveEvent(event);
  }

  void mouseReleaseEvent(QMouseEvent* event) override {
    dragCandidate_ = false;
    QAbstractButton::mouseReleaseEvent(event);
  }

  void mouseDoubleClickEvent(QMouseEvent* event) override {
    if (event->button() == Qt::LeftButton && onDoubleClick_) {
      dragCandidate_ = false;
      onDoubleClick_(layerId_);
      event->accept();
      return;
    }
    QAbstractButton::mouseDoubleClickEvent(event);
  }

  void contextMenuEvent(QContextMenuEvent* event) override {
    dragCandidate_ = false;
    setDown(false);
    if (onContextMenu_) {
      onContextMenu_(layerId_, event->globalPos());
    }
    event->accept();
  }

  void enterEvent(QEnterEvent* event) override {
    hovered_ = true;
    update();
    QAbstractButton::enterEvent(event);
  }

  void leaveEvent(QEvent* event) override {
    hovered_ = false;
    update();
    QAbstractButton::leaveEvent(event);
  }

  void paintEvent(QPaintEvent* /*event*/) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const QRectF bounds = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    if (selected_) {
      QLinearGradient grad(bounds.topLeft(), bounds.bottomLeft());
      grad.setColorAt(0.0, hovered_ ? QColor(0x3b, 0x69, 0x9d) : QColor(0x33, 0x5c, 0x8a));
      grad.setColorAt(1.0, hovered_ ? QColor(0x2c, 0x50, 0x78) : QColor(0x26, 0x45, 0x68));
      painter.setBrush(grad);
    } else {
      painter.setBrush(hovered_ ? QColor(0x2c, 0x31, 0x38) : QColor(0x22, 0x22, 0x22));
    }

    painter.setPen(Qt::NoPen);
    painter.drawRoundedRect(bounds, 2.0, 2.0);

    const qreal inset = selected_ ? 2.5 : 1.5;
    const QRectF contentRect = QRectF(rect()).adjusted(inset, inset, -inset, -inset);

    if (!contentRect.isEmpty()) {
      painter.save();
      painter.setClipRect(contentRect);

      if (!effectivelyVisible_) {
        painter.setOpacity(0.32);
      }

      if (isBlank_) {
        if (selected_ && effectivelyVisible_) {
          painter.setOpacity(0.72);
        }
        painter.fillRect(contentRect, checkerBrush_);
      } else {
        const QSizeF imgSize(thumbnail_.size());
        const QSizeF fitted = imgSize.scaled(contentRect.size(), Qt::KeepAspectRatio);
        const QRectF target(
            contentRect.center().x() - fitted.width() * 0.5,
            contentRect.center().y() - fitted.height() * 0.5,
            fitted.width(),
            fitted.height());
        painter.fillRect(target, checkerBrush_);
        painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
        painter.drawImage(target, thumbnail_);
      }
      painter.restore();
    }

    // Subtle PS status micro-badges (Hidden / Locked / Opacity / BlendMode) keeping track layout unchanged
    QFont badgeFont(QString::fromLatin1(theme::kFontUi));
    badgeFont.setPixelSize(9);
    badgeFont.setBold(true);
    painter.setFont(badgeFont);

    if (!effectivelyVisible_) {
      const QRectF pill(3.0, 3.0, 15.0, 13.0);
      painter.setPen(Qt::NoPen);
      painter.setBrush(QColor(22, 22, 24, 215));
      painter.drawRoundedRect(pill, 2.0, 2.0);
      painter.setPen(QColor(0xd0, 0xd0, 0xd0));
      painter.drawText(pill, Qt::AlignCenter, QStringLiteral("隐"));
    }
    if (effectivelyLocked_) {
      const QRectF pill(width() - 18.0, 3.0, 15.0, 13.0);
      painter.setPen(Qt::NoPen);
      painter.setBrush(QColor(156, 98, 28, 225));
      painter.drawRoundedRect(pill, 2.0, 2.0);
      painter.setPen(Qt::white);
      painter.drawText(pill, Qt::AlignCenter, QStringLiteral("锁"));
    }
    if (opacity_ < 100 || blendMode_ != LayerBlendMode::Normal) {
      QString tag = (opacity_ < 100) ? QStringLiteral("%1%").arg(opacity_)
                                     : layerBlendModeName(blendMode_).left(2);
      const qreal wPill = std::min<qreal>(width() - 6.0, 26.0);
      const QRectF pill(width() - wPill - 3.0, height() - 15.0, wPill, 12.0);
      painter.setPen(Qt::NoPen);
      painter.setBrush(QColor(24, 32, 44, 210));
      painter.drawRoundedRect(pill, 2.0, 2.0);
      painter.setPen(QColor(0x9b, 0xcb, 0xff));
      painter.drawText(pill, Qt::AlignCenter, tag);
    }

    // Crisp outer border
    if (selected_) {
      QPen borderPen(hovered_ ? QColor(0x78, 0xbc, 0xff) : QColor(0x5a, 0xa9, 0xff), 2.0);
      painter.setPen(borderPen);
      painter.setBrush(Qt::NoBrush);
      painter.drawRoundedRect(QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0), 2.0, 2.0);
    } else {
      QPen borderPen(hovered_ ? QColor(0x7c, 0x8a, 0x99) : QColor(0x50, 0x50, 0x50), 1.0);
      painter.setPen(borderPen);
      painter.setBrush(Qt::NoBrush);
      painter.drawRoundedRect(bounds, 2.0, 2.0);
    }
  }

 private:
  QString layerId_;
  QImage thumbnail_;
  bool isBlank_ = true;
  bool effectivelyVisible_ = true;
  bool effectivelyLocked_ = false;
  int opacity_ = 100;
  LayerBlendMode blendMode_ = LayerBlendMode::Normal;
  QBrush checkerBrush_;
  std::function<std::vector<QString>(const QString&)> resolveDragIds_;
  std::function<void(const QString&, const QPoint&)> onContextMenu_;
  std::function<void(const QString&)> onDoubleClick_;
  QPointF dragStartPos_;
  bool dragCandidate_ = false;
  bool selected_ = false;
  bool hovered_ = false;
};

class TrackHeaderButton : public QPushButton {
 public:
  explicit TrackHeaderButton(
      const TrackGroupUiItem& group,
      std::function<void(const QString&, const QPoint&)> onContextMenu,
      std::function<void(const QString&)> onDoubleClick,
      QWidget* parent = nullptr)
      : QPushButton(group.label, parent),
        groupId_(group.id),
        visible_(group.visible),
        locked_(group.locked),
        opacity_(group.opacity),
        blendMode_(group.blendMode),
        onContextMenu_(std::move(onContextMenu)),
        onDoubleClick_(std::move(onDoubleClick)) {
    setObjectName(QStringLiteral("trackHeaderButton"));
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::TabFocus);
  }

 protected:
  void mousePressEvent(QMouseEvent* event) override {
    if (event->button() == Qt::LeftButton) {
      dragStartPos_ = event->position();
      dragCandidate_ = true;
    }
    QPushButton::mousePressEvent(event);
  }

  void mouseMoveEvent(QMouseEvent* event) override {
    if (dragCandidate_ && (event->buttons() & Qt::LeftButton)) {
      if ((event->position() - dragStartPos_).manhattanLength() >=
          QApplication::startDragDistance()) {
        dragCandidate_ = false;
        setDown(false);
        auto* mime = new QMimeData();
        mime->setData(QString::fromLatin1(kGroupIdMimeType), groupId_.toUtf8());
        auto* drag = new QDrag(this);
        drag->setMimeData(mime);
        drag->setPixmap(grab());
        drag->setHotSpot(QPoint(width() / 2, height() / 2));
        drag->exec(Qt::MoveAction);
        return;
      }
    }
    QPushButton::mouseMoveEvent(event);
  }

  void mouseReleaseEvent(QMouseEvent* event) override {
    dragCandidate_ = false;
    QPushButton::mouseReleaseEvent(event);
  }

  void mouseDoubleClickEvent(QMouseEvent* event) override {
    if (event->button() == Qt::LeftButton && onDoubleClick_) {
      dragCandidate_ = false;
      onDoubleClick_(groupId_);
      event->accept();
      return;
    }
    QPushButton::mouseDoubleClickEvent(event);
  }

  void contextMenuEvent(QContextMenuEvent* event) override {
    dragCandidate_ = false;
    setDown(false);
    if (onContextMenu_) {
      onContextMenu_(groupId_, event->globalPos());
    }
    event->accept();
  }

  void paintEvent(QPaintEvent* event) override {
    QPushButton::paintEvent(event);
    if (visible_ && !locked_ && opacity_ == 100 && blendMode_ == LayerBlendMode::PassThrough) {
      return;
    }
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    QFont f(QString::fromLatin1(theme::kFontUi));
    f.setPixelSize(9);
    f.setBold(true);
    p.setFont(f);

    QStringList tags;
    if (!visible_) {
      tags.push_back(QStringLiteral("隐"));
    }
    if (locked_) {
      tags.push_back(QStringLiteral("锁"));
    }
    if (opacity_ < 100) {
      tags.push_back(QStringLiteral("%1%").arg(opacity_));
    } else if (blendMode_ != LayerBlendMode::PassThrough) {
      tags.push_back(layerBlendModeName(blendMode_).left(2));
    }
    const QString text = tags.join(QLatin1Char(' '));
    const QRectF bar(4.0, height() - 16.0, width() - 8.0, 13.0);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(22, 24, 28, 196));
    p.drawRoundedRect(bar, 2.0, 2.0);
    p.setPen(!visible_ ? QColor(0xaa, 0xaa, 0xaa)
                       : (locked_ ? QColor(0xff, 0xc4, 0x4d) : QColor(0x8c, 0xc2, 0xff)));
    p.drawText(bar, Qt::AlignCenter, text);
  }

 private:
  QString groupId_;
  bool visible_ = true;
  bool locked_ = false;
  int opacity_ = 100;
  LayerBlendMode blendMode_ = LayerBlendMode::PassThrough;
  std::function<void(const QString&, const QPoint&)> onContextMenu_;
  std::function<void(const QString&)> onDoubleClick_;
  QPointF dragStartPos_;
  bool dragCandidate_ = false;
};

class TrackRowWidget : public QFrame {
 public:
  explicit TrackRowWidget(
      const QString& groupId,
      int rowIndex,
      std::function<void(const std::vector<QString>&, const QString&, int)> onDrop,
      std::function<void(const QString&, int)> onGroupDrop,
      QWidget* parent = nullptr)
      : QFrame(parent),
        groupId_(groupId),
        rowIndex_(rowIndex),
        onDrop_(std::move(onDrop)),
        onGroupDrop_(std::move(onGroupDrop)) {
    setAcceptDrops(true);
  }

  void bindDropTargets(QWidget* lane, std::vector<QWidget*> tiles) {
    lane_ = lane;
    tiles_ = std::move(tiles);
    if (lane_ && !dropIndicator_) {
      dropIndicator_ = new QWidget(lane_);
      dropIndicator_->setObjectName(QStringLiteral("layerDropIndicator"));
      dropIndicator_->setAttribute(Qt::WA_TransparentForMouseEvents, true);
      dropIndicator_->setStyleSheet(
          QStringLiteral("background-color: #5aa9ff; border-radius: 1px;"));
      dropIndicator_->hide();
    }
  }

 protected:
  void dragEnterEvent(QDragEnterEvent* event) override {
    if (!decodeGroupId(event->mimeData()).isEmpty()) {
      setDropHighlight(true);
      event->acceptProposedAction();
      return;
    }
    if (!decodeLayerIds(event->mimeData()).empty()) {
      setDropHighlight(true);
      updateDropIndicator(event->position().toPoint());
      event->acceptProposedAction();
      return;
    }
    event->ignore();
  }

  void dragMoveEvent(QDragMoveEvent* event) override {
    if (!decodeGroupId(event->mimeData()).isEmpty()) {
      event->acceptProposedAction();
      return;
    }
    if (!decodeLayerIds(event->mimeData()).empty()) {
      updateDropIndicator(event->position().toPoint());
      event->acceptProposedAction();
      return;
    }
    event->ignore();
  }

  void dragLeaveEvent(QDragLeaveEvent* event) override {
    clearDropVisuals();
    event->accept();
  }

  void dropEvent(QDropEvent* event) override {
    const QString draggedGroupId = decodeGroupId(event->mimeData());
    if (!draggedGroupId.isEmpty()) {
      clearDropVisuals();
      if (draggedGroupId != groupId_ && onGroupDrop_) {
        onGroupDrop_(draggedGroupId, rowIndex_);
      }
      event->acceptProposedAction();
      return;
    }
    const std::vector<QString> ids = decodeLayerIds(event->mimeData());
    const int slot = computeDropSlot(event->position().toPoint());
    clearDropVisuals();
    if (!ids.empty() && onDrop_) {
      onDrop_(ids, groupId_, slot);
      event->acceptProposedAction();
      return;
    }
    event->ignore();
  }

 private:
  int computeDropSlot(const QPoint& rowPos) const {
    if (!lane_ || tiles_.empty()) {
      return 0;
    }
    const QPoint lanePos = lane_->mapFrom(this, rowPos);
    if (lanePos.x() < 0) {
      // Hovering over the group header drops at the end of this group
      return static_cast<int>(tiles_.size());
    }
    for (std::size_t i = 0; i < tiles_.size(); ++i) {
      if (tiles_[i] && lanePos.x() < tiles_[i]->geometry().center().x()) {
        return static_cast<int>(i);
      }
    }
    return static_cast<int>(tiles_.size());
  }

  void updateDropIndicator(const QPoint& rowPos) {
    if (!lane_ || !dropIndicator_) {
      return;
    }
    const int slot = computeDropSlot(rowPos);
    int indicatorX = kTrackLanePadding;
    if (!tiles_.empty()) {
      if (slot <= 0) {
        indicatorX = std::max(1, tiles_.front()->geometry().left() - (kTrackTileGap / 2) - 1);
      } else if (slot >= static_cast<int>(tiles_.size())) {
        indicatorX = tiles_.back()->geometry().right() + (kTrackTileGap / 2);
      } else {
        const int leftRight = tiles_[static_cast<std::size_t>(slot - 1)]->geometry().right();
        const int rightLeft = tiles_[static_cast<std::size_t>(slot)]->geometry().left();
        indicatorX = (leftRight + rightLeft) / 2 - 1;
      }
    }
    const int topPad = std::max(2, kTrackLanePadding - 2);
    const int indH = std::max(16, lane_->height() - 2 * topPad);
    dropIndicator_->setGeometry(indicatorX, topPad, 3, indH);
    dropIndicator_->raise();
    dropIndicator_->show();
  }

  void setDropHighlight(bool active) {
    if (property("dropTarget").toBool() == active) {
      return;
    }
    setProperty("dropTarget", active);
    refreshWidgetStyle(this);
  }

  void clearDropVisuals() {
    setDropHighlight(false);
    if (dropIndicator_) {
      dropIndicator_->hide();
    }
  }

  QString groupId_;
  int rowIndex_ = 0;
  std::function<void(const std::vector<QString>&, const QString&, int)> onDrop_;
  std::function<void(const QString&, int)> onGroupDrop_;
  QWidget* lane_ = nullptr;
  std::vector<QWidget*> tiles_;
  QWidget* dropIndicator_ = nullptr;
};

}  // namespace

LayerTrackPanel::LayerTrackPanel(QWidget* parent) : QFrame(parent) {
  setObjectName(QStringLiteral("layerTrackPanel"));
  setAccessibleName(QStringLiteral("图层组轨道面板"));
  setAttribute(Qt::WA_StyledBackground, true);
  setMinimumHeight(kMinTrackPanelHeight);

  buildUi();
  applyStyleSheet();

  setGroups({{QStringLiteral("group-1"),
              QStringLiteral("组 1"),
              true,
              false,
              100,
              LayerBlendMode::PassThrough,
              {}}});
}

void LayerTrackPanel::buildUi() {
  auto* rootLayout = new QHBoxLayout(this);
  rootLayout->setContentsMargins(0, 0, 0, 0);
  rootLayout->setSpacing(0);

  auto* scrollArea = new QScrollArea(this);
  scrollArea->setObjectName(QStringLiteral("layerTracksViewport"));
  scrollArea->setAccessibleName(QStringLiteral("图层组轨道列表"));
  scrollArea->setFrameShape(QFrame::NoFrame);
  scrollArea->setWidgetResizable(true);

  tracksContent_ = new QWidget(scrollArea);
  tracksContent_->setObjectName(QStringLiteral("layerTracksContent"));
  tracksLayout_ = new QVBoxLayout(tracksContent_);
  tracksLayout_->setContentsMargins(0, 0, 0, 0);
  tracksLayout_->setSpacing(0);
  tracksLayout_->addStretch(1);

  scrollArea->setWidget(tracksContent_);
  rootLayout->addWidget(scrollArea, 1);

  auto* previewControls = new QFrame(this);
  previewControls->setObjectName(QStringLiteral("trackPreviewControls"));
  previewControls->setAccessibleName(QStringLiteral("轨道缩放"));
  previewControls->setFixedWidth(kTrackPreviewControlsWidth);

  auto* controlsLayout = new QVBoxLayout(previewControls);
  controlsLayout->setContentsMargins(4, 5, 4, 5);
  controlsLayout->setSpacing(3);

  QFont symbolFont(QString::fromLatin1(theme::kFontUi));
  symbolFont.setPixelSize(18);

  auto* zoomInBtn = new QPushButton(QStringLiteral("＋"), previewControls);
  zoomInBtn->setObjectName(QStringLiteral("trackPreviewButton"));
  zoomInBtn->setToolTip(QStringLiteral("放大轨道预览"));
  zoomInBtn->setAccessibleName(QStringLiteral("放大轨道预览"));
  zoomInBtn->setFont(symbolFont);
  zoomInBtn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
  zoomInBtn->setCursor(Qt::PointingHandCursor);
  zoomInBtn->setFocusPolicy(Qt::TabFocus);
  connect(zoomInBtn, &QPushButton::clicked, this, &LayerTrackPanel::zoomInRequested);

  auto* zoomOutBtn = new QPushButton(QStringLiteral("－"), previewControls);
  zoomOutBtn->setObjectName(QStringLiteral("trackPreviewButton"));
  zoomOutBtn->setToolTip(QStringLiteral("缩小轨道预览"));
  zoomOutBtn->setAccessibleName(QStringLiteral("缩小轨道预览"));
  zoomOutBtn->setFont(symbolFont);
  zoomOutBtn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
  zoomOutBtn->setCursor(Qt::PointingHandCursor);
  zoomOutBtn->setFocusPolicy(Qt::TabFocus);
  connect(zoomOutBtn, &QPushButton::clicked, this, &LayerTrackPanel::zoomOutRequested);

  controlsLayout->addWidget(zoomInBtn, 1);
  controlsLayout->addWidget(zoomOutBtn, 1);

  rootLayout->addWidget(previewControls);
}

void LayerTrackPanel::setGroups(const std::vector<TrackGroupUiItem>& groups) {
  groups_ = groups;
  rebuildRows();
}

void LayerTrackPanel::setSelection(
    const std::vector<QString>& selectedLayerIds,
    const QString& selectedGroupId) {
  selectedLayerIds_.clear();
  for (const QString& id : selectedLayerIds) {
    selectedLayerIds_.insert(id);
  }
  selectedGroupId_ = selectedGroupId;
  updateSelectionStyles();
}

void LayerTrackPanel::applyResponsiveMetrics(int rowHeight, int headerWidth) {
  rowHeight_ = rowHeight;
  headerWidth_ = headerWidth;
  for (const auto& refs : rowRefs_) {
    if (refs.rowWidget) {
      refs.rowWidget->setFixedHeight(rowHeight_);
    }
    if (refs.headerButton) {
      refs.headerButton->setFixedWidth(headerWidth_);
    }
  }
  updateTileSizes();
}

void LayerTrackPanel::rebuildRows() {
  for (const auto& refs : rowRefs_) {
    if (refs.rowWidget) {
      tracksLayout_->removeWidget(refs.rowWidget);
      refs.rowWidget->hide();
      refs.rowWidget->setParent(nullptr);
      refs.rowWidget->deleteLater();
    }
  }
  rowRefs_.clear();

  QFont headerFont(QString::fromLatin1(theme::kFontUi));
  headerFont.setPixelSize(16);
  headerFont.setWeight(QFont::Medium);

  for (std::size_t i = 0; i < groups_.size(); ++i) {
    const auto& group = groups_[i];

    const QString groupId = group.id;
    auto* row = new TrackRowWidget(
        groupId,
        static_cast<int>(i),
        [this](const std::vector<QString>& ids, const QString& targetGid, int slot) {
          emit layersMoveRequested(ids, targetGid, slot);
        },
        [this](const QString& draggedGid, int targetRow) {
          emit groupMoveRequested(draggedGid, targetRow);
        },
        tracksContent_);
    row->setObjectName(QStringLiteral("layerTrackRow"));
    row->setProperty("groupId", groupId);
    row->setFixedHeight(rowHeight_);
    row->setProperty("even", (i % 2) == 1);
    row->setProperty("last", i + 1 == groups_.size());
    row->setProperty("hiddenGroup", !group.visible);

    auto* rowLayout = new QHBoxLayout(row);
    rowLayout->setContentsMargins(0, 0, 0, 0);
    rowLayout->setSpacing(0);

    auto* headerBtn = new TrackHeaderButton(
        group,
        [this](const QString& gid, const QPoint& globalPos) {
          showGroupContextMenu(gid, globalPos);
        },
        [this](const QString& gid) { emit groupRenameRequested(gid); },
        row);
    headerBtn->setAccessibleName(QStringLiteral("选择%1").arg(group.label));
    headerBtn->setToolTip(buildGroupTooltip(group));
    headerBtn->setFont(headerFont);
    headerBtn->setFixedWidth(headerWidth_);
    headerBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
    headerBtn->setProperty("hiddenGroup", !group.visible);

    connect(headerBtn, &QPushButton::clicked, this, [this, groupId]() {
      emit groupSelected(groupId);
    });

    auto* lane = new QWidget(row);
    lane->setObjectName(QStringLiteral("trackLane"));
    lane->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    auto* laneLayout = new QHBoxLayout(lane);
    laneLayout->setContentsMargins(
        kTrackLanePadding, kTrackLanePadding, kTrackLanePadding, kTrackLanePadding);
    laneLayout->setSpacing(kTrackTileGap);

    RowRefs rowRef;
    rowRef.groupId = group.id;
    rowRef.rowWidget = row;
    rowRef.headerButton = headerBtn;
    rowRef.tiles.reserve(group.layers.size());
    std::vector<QWidget*> tileWidgets;
    tileWidgets.reserve(group.layers.size());

    for (const auto& layer : group.layers) {
      auto* tile = new LayerTileButton(
          layer,
          [this](const QString& lid) { return resolveDragLayerIds(lid); },
          [this](const QString& lid, const QPoint& globalPos) {
            showLayerContextMenu(lid, globalPos);
          },
          [this](const QString& lid) { emit layerRenameRequested(lid); },
          lane);
      tile->setProperty("layerId", layer.id);
      tile->setAccessibleName(QStringLiteral("%1 %2").arg(group.label, layer.name));
      tile->setToolTip(buildLayerTooltip(group.label, layer));

      const QString layerId = layer.id;
      connect(tile, &QAbstractButton::clicked, this, [this, layerId]() {
        const Qt::KeyboardModifiers mods = QApplication::keyboardModifiers();
        const bool additive = mods.testFlag(Qt::ControlModifier);
        const bool range = mods.testFlag(Qt::ShiftModifier);
        emit layerSelected(layerId, additive, range);
      });

      laneLayout->addWidget(tile);
      rowRef.tiles.push_back({layer.id, tile});
      tileWidgets.push_back(tile);
    }
    laneLayout->addStretch(1);
    row->bindDropTargets(lane, std::move(tileWidgets));

    rowLayout->addWidget(headerBtn);
    rowLayout->addWidget(lane, 1);

    const int insertPos = std::max(0, tracksLayout_->count() - 1);
    tracksLayout_->insertWidget(insertPos, row);

    rowRefs_.push_back(std::move(rowRef));
  }

  updateTileSizes();
  updateSelectionStyles();
}

void LayerTrackPanel::updateTileSizes() {
  const int tileHeight = std::max(32, rowHeight_ - 2 * kTrackLanePadding);
  const int tileWidth =
      std::max(24, static_cast<int>(std::lround(tileHeight * kLayerTileAspectRatio)));
  for (const auto& refs : rowRefs_) {
    for (const auto& tileRef : refs.tiles) {
      if (tileRef.button) {
        tileRef.button->setFixedSize(tileWidth, tileHeight);
      }
    }
  }
}

void LayerTrackPanel::updateSelectionStyles() {
  for (const auto& refs : rowRefs_) {
    const bool groupSelected = !selectedGroupId_.isEmpty() && refs.groupId == selectedGroupId_;
    bool hasSelectedLayer = false;

    for (const auto& tileRef : refs.tiles) {
      const bool tileSelected = selectedLayerIds_.contains(tileRef.layerId);
      if (tileSelected) {
        hasSelectedLayer = true;
      }
      if (auto* tileBtn = dynamic_cast<LayerTileButton*>(tileRef.button)) {
        tileBtn->setSelected(tileSelected);
      }
    }

    if (refs.rowWidget) {
      refs.rowWidget->setProperty("selected", groupSelected);
      refs.rowWidget->setProperty("hasSelectedLayer", hasSelectedLayer);
      refreshWidgetStyle(refs.rowWidget);
    }
    if (refs.headerButton) {
      refs.headerButton->setProperty("selected", groupSelected);
      refs.headerButton->setProperty("hasSelectedLayer", hasSelectedLayer);
      refreshWidgetStyle(refs.headerButton);
    }
  }
}

std::vector<QString> LayerTrackPanel::resolveDragLayerIds(const QString& draggedLayerId) const {
  if (draggedLayerId.isEmpty()) {
    return {};
  }
  if (!selectedLayerIds_.contains(draggedLayerId) || selectedLayerIds_.size() <= 1) {
    return {draggedLayerId};
  }
  // Preserve current document ordering when dragging multiple selected layers together
  std::vector<QString> ordered;
  ordered.reserve(selectedLayerIds_.size());
  for (const auto& group : groups_) {
    for (const auto& layer : group.layers) {
      if (selectedLayerIds_.contains(layer.id)) {
        ordered.push_back(layer.id);
      }
    }
  }
  return ordered.empty() ? std::vector<QString>{draggedLayerId} : ordered;
}

const TrackLayerUiItem* LayerTrackPanel::findLayerUi(const QString& layerId) const {
  for (const auto& g : groups_) {
    for (const auto& l : g.layers) {
      if (l.id == layerId) {
        return &l;
      }
    }
  }
  return nullptr;
}

const TrackGroupUiItem* LayerTrackPanel::findGroupUi(const QString& groupId) const {
  for (const auto& g : groups_) {
    if (g.id == groupId) {
      return &g;
    }
  }
  return nullptr;
}

void LayerTrackPanel::showLayerContextMenu(const QString& layerId, const QPoint& globalPos) {
  if (layerId.isEmpty()) {
    return;
  }

  // Right-clicking an unselected layer selects it first (Photoshop standard)
  if (!selectedLayerIds_.contains(layerId)) {
    emit layerSelected(layerId, false, false);
  }

  const std::vector<QString> targetIds = resolveDragLayerIds(layerId);
  if (targetIds.empty()) {
    return;
  }
  const TrackLayerUiItem* layerUi = findLayerUi(layerId);

  QMenu menu(this);
  menu.setObjectName(QStringLiteral("layerContextMenu"));
  menu.setStyleSheet(contextMenuStyleSheet());

  const bool isVis = layerUi ? layerUi->visible : true;
  const bool isLocked = layerUi ? layerUi->locked : false;
  const bool effLocked = layerUi ? layerUi->effectivelyLocked : false;
  const int curOpacity = layerUi ? layerUi->opacity : 100;
  const LayerBlendMode curBlend = layerUi ? layerUi->blendMode : LayerBlendMode::Normal;

  QAction* toggleVisAct =
      menu.addAction(isVis ? QStringLiteral("隐藏图层") : QStringLiteral("显示图层"));
  QAction* soloAct = menu.addAction(QStringLiteral("仅显示此图层（独奏）"));
  QAction* toggleLockAct =
      menu.addAction(isLocked ? QStringLiteral("解锁图层") : QStringLiteral("锁定图层"));
  QAction* renameAct = menu.addAction(QStringLiteral("重命名图层…"));
  menu.addSeparator();

  // Blend mode submenu
  QMenu* blendMenu = menu.addMenu(QStringLiteral("混合模式（%1）").arg(layerBlendModeName(curBlend)));
  blendMenu->setStyleSheet(contextMenuStyleSheet());
  static constexpr std::array<LayerBlendMode, 8> kLayerBlends = {
      LayerBlendMode::Normal,
      LayerBlendMode::Multiply,
      LayerBlendMode::Screen,
      LayerBlendMode::Overlay,
      LayerBlendMode::SoftLight,
      LayerBlendMode::Darken,
      LayerBlendMode::Lighten,
      LayerBlendMode::Difference,
  };
  std::vector<std::pair<QAction*, LayerBlendMode>> blendActions;
  for (LayerBlendMode bm : kLayerBlends) {
    QAction* act = blendMenu->addAction(layerBlendModeName(bm));
    act->setCheckable(true);
    act->setChecked(bm == curBlend);
    blendActions.push_back({act, bm});
  }

  // Opacity submenu
  QMenu* opacityMenu = menu.addMenu(QStringLiteral("不透明度（%1%）").arg(curOpacity));
  opacityMenu->setStyleSheet(contextMenuStyleSheet());
  static constexpr std::array<int, 5> kOpPresets = {100, 80, 60, 40, 20};
  std::vector<std::pair<QAction*, int>> opActions;
  for (int pct : kOpPresets) {
    QAction* act = opacityMenu->addAction(QStringLiteral("%1%").arg(pct));
    act->setCheckable(true);
    act->setChecked(pct == curOpacity);
    opActions.push_back({act, pct});
  }
  opacityMenu->addSeparator();
  QAction* customOpAct = opacityMenu->addAction(QStringLiteral("自定义不透明度…"));

  // Arrange submenu
  QMenu* arrangeMenu = menu.addMenu(QStringLiteral("排列顺序"));
  arrangeMenu->setStyleSheet(contextMenuStyleSheet());
  QAction* frontAct = arrangeMenu->addAction(QStringLiteral("置为顶层\tCtrl+Shift+]"));
  QAction* forwardAct = arrangeMenu->addAction(QStringLiteral("上移一层\tCtrl+]"));
  QAction* backwardAct = arrangeMenu->addAction(QStringLiteral("下移一层\tCtrl+["));
  QAction* backAct = arrangeMenu->addAction(QStringLiteral("置为底层\tCtrl+Shift+["));
  menu.addSeparator();

  QAction* duplicateAct = menu.addAction(QStringLiteral("复制图层\tCtrl+J"));
  QAction* groupSelAct = menu.addAction(QStringLiteral("将选中图层编组\tCtrl+G"));
  menu.addSeparator();

  const QString mergeLabel = (targetIds.size() > 1)
                                 ? QStringLiteral("合并选中图层\tCtrl+E")
                                 : QStringLiteral("向下合并图层\tCtrl+E");
  QAction* mergeDownAct = menu.addAction(mergeLabel);
  QAction* mergeVisAct = menu.addAction(QStringLiteral("合并可见图层\tCtrl+Shift+E"));
  QAction* stampVisAct = menu.addAction(QStringLiteral("盖印可见图层\tCtrl+Alt+Shift+E"));
  QAction* flattenAct = menu.addAction(QStringLiteral("拼合图像"));
  menu.addSeparator();

  const QString deleteLabel =
      effLocked ? QStringLiteral("删除图层（已锁定）")
                : ((targetIds.size() > 1)
                       ? QStringLiteral("删除选中的 %1 个图层").arg(targetIds.size())
                       : QStringLiteral("删除图层"));
  QAction* deleteAct = menu.addAction(deleteLabel);
  deleteAct->setEnabled(!effLocked);

  QAction* chosen = menu.exec(globalPos);
  if (!chosen) {
    return;
  }
  if (chosen == toggleVisAct) {
    emit layerVisibilityToggled(layerId, !isVis);
  } else if (chosen == soloAct) {
    emit layerSoloRequested(layerId);
  } else if (chosen == toggleLockAct) {
    emit layerLockToggled(layerId, !isLocked);
  } else if (chosen == renameAct) {
    emit layerRenameRequested(layerId);
  } else if (chosen == customOpAct) {
    bool ok = false;
    const int val = QInputDialog::getInt(
        this, QStringLiteral("图层不透明度"), QStringLiteral("不透明度 (0% - 100%)："), curOpacity, 0, 100, 5, &ok);
    if (ok) {
      emit layerOpacityChanged(layerId, val);
    }
  } else if (chosen == frontAct) {
    emit layersArrangeRequested(LayerArrangeAction::BringToFront);
  } else if (chosen == forwardAct) {
    emit layersArrangeRequested(LayerArrangeAction::StepForward);
  } else if (chosen == backwardAct) {
    emit layersArrangeRequested(LayerArrangeAction::StepBackward);
  } else if (chosen == backAct) {
    emit layersArrangeRequested(LayerArrangeAction::SendToBack);
  } else if (chosen == duplicateAct) {
    emit duplicateLayersRequested();
  } else if (chosen == groupSelAct) {
    emit groupSelectedLayersRequested();
  } else if (chosen == mergeDownAct) {
    emit mergeDownOrSelectedRequested();
  } else if (chosen == mergeVisAct) {
    emit mergeVisibleRequested();
  } else if (chosen == stampVisAct) {
    emit stampVisibleRequested();
  } else if (chosen == flattenAct) {
    emit flattenImageRequested();
  } else if (chosen == deleteAct) {
    emit layersDeleteRequested(targetIds);
  } else {
    for (const auto& [act, bm] : blendActions) {
      if (chosen == act) {
        emit layerBlendModeChanged(layerId, bm);
        return;
      }
    }
    for (const auto& [act, pct] : opActions) {
      if (chosen == act) {
        emit layerOpacityChanged(layerId, pct);
        return;
      }
    }
  }
}

void LayerTrackPanel::showGroupContextMenu(const QString& groupId, const QPoint& globalPos) {
  if (groupId.isEmpty()) {
    return;
  }
  emit groupSelected(groupId);
  const TrackGroupUiItem* grp = findGroupUi(groupId);
  if (!grp) {
    return;
  }

  int groupIdx = -1;
  for (int i = 0; i < static_cast<int>(groups_.size()); ++i) {
    if (groups_[static_cast<std::size_t>(i)].id == groupId) {
      groupIdx = i;
      break;
    }
  }

  QMenu menu(this);
  menu.setObjectName(QStringLiteral("groupContextMenu"));
  menu.setStyleSheet(contextMenuStyleSheet());

  QAction* toggleVisAct =
      menu.addAction(grp->visible ? QStringLiteral("隐藏图层组") : QStringLiteral("显示图层组"));
  QAction* toggleLockAct =
      menu.addAction(grp->locked ? QStringLiteral("解锁图层组") : QStringLiteral("锁定图层组"));
  QAction* renameAct = menu.addAction(QStringLiteral("重命名图层组…"));
  menu.addSeparator();

  QMenu* blendMenu = menu.addMenu(QStringLiteral("组混合模式（%1）").arg(layerBlendModeName(grp->blendMode)));
  blendMenu->setStyleSheet(contextMenuStyleSheet());
  static constexpr std::array<LayerBlendMode, 9> kGroupBlends = {
      LayerBlendMode::PassThrough,
      LayerBlendMode::Normal,
      LayerBlendMode::Multiply,
      LayerBlendMode::Screen,
      LayerBlendMode::Overlay,
      LayerBlendMode::SoftLight,
      LayerBlendMode::Darken,
      LayerBlendMode::Lighten,
      LayerBlendMode::Difference,
  };
  std::vector<std::pair<QAction*, LayerBlendMode>> blendActions;
  for (LayerBlendMode bm : kGroupBlends) {
    QAction* act = blendMenu->addAction(layerBlendModeName(bm));
    act->setCheckable(true);
    act->setChecked(bm == grp->blendMode);
    blendActions.push_back({act, bm});
  }

  QMenu* opMenu = menu.addMenu(QStringLiteral("组不透明度（%1%）").arg(grp->opacity));
  opMenu->setStyleSheet(contextMenuStyleSheet());
  static constexpr std::array<int, 5> kOpPresets = {100, 80, 60, 40, 20};
  std::vector<std::pair<QAction*, int>> opActions;
  for (int pct : kOpPresets) {
    QAction* act = opMenu->addAction(QStringLiteral("%1%").arg(pct));
    act->setCheckable(true);
    act->setChecked(pct == grp->opacity);
    opActions.push_back({act, pct});
  }
  opMenu->addSeparator();
  QAction* customOpAct = opMenu->addAction(QStringLiteral("自定义不透明度…"));
  menu.addSeparator();

  QAction* addLayerAct = menu.addAction(QStringLiteral("在组内新建图层"));
  QAction* dupGroupAct = menu.addAction(QStringLiteral("复制图层组\tCtrl+J"));
  QAction* mergeGroupAct = menu.addAction(QStringLiteral("合并图层组\tCtrl+E"));
  mergeGroupAct->setEnabled(!grp->locked && !grp->layers.empty());
  QAction* ungroupAct = menu.addAction(QStringLiteral("取消图层编组\tCtrl+Shift+G"));
  ungroupAct->setEnabled(!grp->locked && groups_.size() > 1);
  menu.addSeparator();

  QAction* moveUpAct = menu.addAction(QStringLiteral("上移轨道组"));
  moveUpAct->setEnabled(groupIdx > 0);
  QAction* moveDownAct = menu.addAction(QStringLiteral("下移轨道组"));
  moveDownAct->setEnabled(groupIdx >= 0 && groupIdx + 1 < static_cast<int>(groups_.size()));
  menu.addSeparator();

  QAction* delOnlyGrpAct = menu.addAction(QStringLiteral("仅删除组（保留图层）"));
  delOnlyGrpAct->setEnabled(!grp->locked && groups_.size() > 1);
  QAction* delWithContentsAct = menu.addAction(
      grp->locked ? QStringLiteral("删除组和内容（已锁定）") : QStringLiteral("删除组和内容"));
  delWithContentsAct->setEnabled(!grp->locked);

  QAction* chosen = menu.exec(globalPos);
  if (!chosen) {
    return;
  }
  if (chosen == toggleVisAct) {
    emit groupVisibilityToggled(groupId, !grp->visible);
  } else if (chosen == toggleLockAct) {
    emit groupLockToggled(groupId, !grp->locked);
  } else if (chosen == renameAct) {
    emit groupRenameRequested(groupId);
  } else if (chosen == customOpAct) {
    bool ok = false;
    const int val = QInputDialog::getInt(
        this, QStringLiteral("组不透明度"), QStringLiteral("不透明度 (0% - 100%)："), grp->opacity, 0, 100, 5, &ok);
    if (ok) {
      emit groupOpacityChanged(groupId, val);
    }
  } else if (chosen == addLayerAct) {
    emit groupCreateLayerRequested(groupId);
  } else if (chosen == dupGroupAct) {
    emit groupDuplicateRequested(groupId);
  } else if (chosen == mergeGroupAct) {
    emit groupMergeRequested(groupId);
  } else if (chosen == ungroupAct) {
    emit groupUngroupRequested(groupId);
  } else if (chosen == moveUpAct && groupIdx > 0) {
    emit groupMoveRequested(groupId, groupIdx - 1);
  } else if (chosen == moveDownAct && groupIdx >= 0) {
    emit groupMoveRequested(groupId, groupIdx + 1);
  } else if (chosen == delOnlyGrpAct) {
    emit groupDeleteRequested(groupId, false);
  } else if (chosen == delWithContentsAct) {
    emit groupDeleteRequested(groupId, true);
  } else {
    for (const auto& [act, bm] : blendActions) {
      if (chosen == act) {
        emit groupBlendModeChanged(groupId, bm);
        return;
      }
    }
    for (const auto& [act, pct] : opActions) {
      if (chosen == act) {
        emit groupOpacityChanged(groupId, pct);
        return;
      }
    }
  }
}

void LayerTrackPanel::applyStyleSheet() {
  const QString qss = QStringLiteral(
      "QFrame#layerTrackPanel {"
      "  background-color: %1;"
      "  border: 1px solid %2;"
      "}"
      "QScrollArea#layerTracksViewport, QWidget#layerTracksContent {"
      "  background-color: #272727;"
      "}"
      "QFrame#layerTrackRow {"
      "  background-color: #2b2b2b;"
      "  border-bottom: 1px solid %2;"
      "}"
      "QFrame#layerTrackRow[even=\"true\"] {"
      "  background-color: #262626;"
      "}"
      "QFrame#layerTrackRow[last=\"true\"] {"
      "  border-bottom: none;"
      "}"
      "QFrame#layerTrackRow[hasSelectedLayer=\"true\"] {"
      "  background-color: #2b333d;"
      "}"
      "QFrame#layerTrackRow[selected=\"true\"] {"
      "  background-color: #27384d;"
      "}"
      "QFrame#layerTrackRow[dropTarget=\"true\"] {"
      "  background-color: #2c435c;"
      "  border-top: 1px solid #5aa9ff;"
      "  border-bottom: 1px solid #5aa9ff;"
      "}"
      "QPushButton#trackHeaderButton {"
      "  padding: 0px 8px;"
      "  border: none;"
      "  border-right: 1px solid %2;"
      "  background-color: #363636;"
      "  color: #e4e4e4;"
      "  outline: none;"
      "}"
      "QPushButton#trackHeaderButton:hover {"
      "  background-color: #444444;"
      "}"
      "QPushButton#trackHeaderButton:pressed {"
      "  background-color: #2f2f2f;"
      "}"
      "QPushButton#trackHeaderButton[hasSelectedLayer=\"true\"] {"
      "  background-color: #3b444f;"
      "  color: #f0f4f8;"
      "  border-left: 3px solid #4a9eff;"
      "}"
      "QPushButton#trackHeaderButton[selected=\"true\"] {"
      "  background-color: #2e527a;"
      "  color: #ffffff;"
      "  border-left: 3px solid #5aa9ff;"
      "}"
      "QPushButton#trackHeaderButton[hiddenGroup=\"true\"] {"
      "  color: #848484;"
      "}"
      "QPushButton#trackHeaderButton[selected=\"true\"]:hover {"
      "  background-color: #355e8c;"
      "}"
      "QWidget#trackLane {"
      "  background: transparent;"
      "}"
      "QFrame#trackPreviewControls {"
      "  background-color: %1;"
      "  border-left: 1px solid %2;"
      "}"
      "QPushButton#trackPreviewButton {"
      "  padding: 0px;"
      "  border: 1px solid #575757;"
      "  border-radius: 3px;"
      "  background-color: #404040;"
      "  color: #eeeeee;"
      "  outline: none;"
      "}"
      "QPushButton#trackPreviewButton:hover {"
      "  background-color: #505050;"
      "}"
      "QPushButton#trackPreviewButton:pressed {"
      "  background-color: #363636;"
      "}"
      "QScrollBar:horizontal {"
      "  height: 10px;"
      "  background: %1;"
      "}"
      "QScrollBar:vertical {"
      "  width: 10px;"
      "  background: %1;"
      "}"
      "QScrollBar::handle:horizontal, QScrollBar::handle:vertical {"
      "  background: #4a4a4a;"
      "  border: 2px solid %1;"
      "  border-radius: 5px;"
      "}"
      "QScrollBar::handle:horizontal:hover, QScrollBar::handle:vertical:hover {"
      "  background: #626262;"
      "}"
      "QScrollBar::add-line, QScrollBar::sub-line {"
      "  width: 0px;"
      "  height: 0px;"
      "}")
                          .arg(QString::fromLatin1(theme::kColorPanel))
                          .arg(QString::fromLatin1(theme::kColorLine));
  setStyleSheet(qss);
}

}  // namespace xuandu
