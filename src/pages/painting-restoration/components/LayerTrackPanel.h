#pragma once

#include <QFrame>

#include <unordered_set>
#include <vector>

#include "pages/painting-restoration/PaintingTypes.h"

class QAbstractButton;
class QPushButton;
class QVBoxLayout;
class QWidget;

namespace xuandu {

class LayerTrackPanel : public QFrame {
  Q_OBJECT

 public:
  explicit LayerTrackPanel(QWidget* parent = nullptr);

  void setGroups(const std::vector<TrackGroupUiItem>& groups);
  void setSelection(const std::vector<QString>& selectedLayerIds, const QString& selectedGroupId);
  void applyResponsiveMetrics(int rowHeight, int headerWidth);

 signals:
  void groupSelected(const QString& groupId);
  void layerSelected(const QString& layerId, bool additive, bool range);
  void layersMoveRequested(
      const std::vector<QString>& layerIds,
      const QString& targetGroupId,
      int targetIndex);
  void layersDeleteRequested(const std::vector<QString>& layerIds);
  void duplicateLayersRequested();
  void zoomInRequested();
  void zoomOutRequested();

 private:
  struct TileRef {
    QString layerId;
    QAbstractButton* button = nullptr;
  };

  struct RowRefs {
    QString groupId;
    QFrame* rowWidget = nullptr;
    QPushButton* headerButton = nullptr;
    std::vector<TileRef> tiles;
  };

  void buildUi();
  void rebuildRows();
  void applyStyleSheet();
  void updateSelectionStyles();
  void updateTileSizes();
  std::vector<QString> resolveDragLayerIds(const QString& draggedLayerId) const;
  void showLayerContextMenu(const QString& layerId, const QPoint& globalPos);

  std::vector<TrackGroupUiItem> groups_;
  std::vector<RowRefs> rowRefs_;
  std::unordered_set<QString> selectedLayerIds_;
  QString selectedGroupId_;
  int rowHeight_ = 84;
  int headerWidth_ = 92;

  QWidget* tracksContent_ = nullptr;
  QVBoxLayout* tracksLayout_ = nullptr;
};

}  // namespace xuandu
