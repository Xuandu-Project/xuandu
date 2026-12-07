#include "pages/painting-restoration/components/ColorRangeDialog.h"

#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QRadioButton>
#include <QSlider>
#include <QStyle>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <functional>

#include "app/AppTheme.h"

namespace xuandu {

namespace {

void refreshWidgetStyle(QWidget* w) {
  if (!w) {
    return;
  }
  w->style()->unpolish(w);
  w->style()->polish(w);
  w->update();
}

}  // namespace

// Interactive thumbnail widget inside the Color Range dialog supporting direct eyedropper sampling.
class ColorRangeDialog::PreviewCanvasWidget : public QFrame {
 public:
  explicit PreviewCanvasWidget(QWidget* parent) : QFrame(parent) {
    setObjectName(QStringLiteral("colorRangePreviewBox"));
    setMinimumSize(320, 200);
    setFixedHeight(210);
    setCursor(Qt::CrossCursor);
    setMouseTracking(true);
  }

  std::function<void(const QPointF& normPos, Qt::KeyboardModifiers mods)> onSampled;

  void setDisplayData(
      const QImage& image,
      const std::vector<ColorRangeSample>& samples,
      bool showMarkers) {
    displayImage_ = image;
    samples_ = samples;
    showMarkers_ = showMarkers;
    update();
  }

 protected:
  void paintEvent(QPaintEvent* /*event*/) override {
    QPainter p(this);
    p.fillRect(rect(), QColor(0x1b, 0x1b, 0x1b));

    const QRect inner = rect().adjusted(2, 2, -2, -2);
    if (!displayImage_.isNull() && inner.width() > 0 && inner.height() > 0) {
      const QSize scaled = displayImage_.size().scaled(inner.size(), Qt::KeepAspectRatio);
      imageRect_ = QRect(
          inner.x() + (inner.width() - scaled.width()) / 2,
          inner.y() + (inner.height() - scaled.height()) / 2,
          scaled.width(),
          scaled.height());
      p.setRenderHint(QPainter::SmoothPixmapTransform, true);
      p.drawImage(imageRect_, displayImage_);

      if (showMarkers_ && !samples_.empty()) {
        p.setRenderHint(QPainter::Antialiasing, true);
        for (const auto& s : samples_) {
          const QPointF pt(
              imageRect_.x() + s.normalizedPos.x() * imageRect_.width(),
              imageRect_.y() + s.normalizedPos.y() * imageRect_.height());
          p.setPen(QPen(Qt::black, 2.0));
          p.setBrush(Qt::NoBrush);
          p.drawEllipse(pt, 4.0, 4.0);
          p.setPen(QPen(Qt::white, 1.0));
          p.drawEllipse(pt, 4.0, 4.0);
        }
      }
    } else {
      imageRect_ = QRect();
    }

    p.setPen(QPen(QColor(0x4a, 0x4a, 0x4a), 1));
    p.setBrush(Qt::NoBrush);
    p.drawRect(rect().adjusted(0, 0, -1, -1));
  }

  void mousePressEvent(QMouseEvent* event) override {
    if (event->button() == Qt::LeftButton) {
      dragging_ = true;
      emitAt(event->position(), event->modifiers());
      event->accept();
      return;
    }
    QFrame::mousePressEvent(event);
  }

  void mouseMoveEvent(QMouseEvent* event) override {
    if (dragging_ && (event->buttons() & Qt::LeftButton)) {
      emitAt(event->position(), event->modifiers());
      event->accept();
      return;
    }
    QFrame::mouseMoveEvent(event);
  }

  void mouseReleaseEvent(QMouseEvent* event) override {
    if (event->button() == Qt::LeftButton) {
      dragging_ = false;
      event->accept();
      return;
    }
    QFrame::mouseReleaseEvent(event);
  }

 private:
  void emitAt(const QPointF& pos, Qt::KeyboardModifiers mods) {
    if (!onSampled || imageRect_.width() <= 0 || imageRect_.height() <= 0) {
      return;
    }
    if (!imageRect_.contains(pos.toPoint())) {
      return;
    }
    const double nx =
        std::clamp((pos.x() - imageRect_.x()) / std::max(1, imageRect_.width()), 0.0, 1.0);
    const double ny =
        std::clamp((pos.y() - imageRect_.y()) / std::max(1, imageRect_.height()), 0.0, 1.0);
    onSampled(QPointF(nx, ny), mods);
  }

  QImage displayImage_;
  QRect imageRect_;
  std::vector<ColorRangeSample> samples_;
  bool showMarkers_ = false;
  bool dragging_ = false;
};

ColorRangeDialog::ColorRangeDialog(QWidget* parent) : QDialog(parent) {
  setObjectName(QStringLiteral("colorRangeDialog"));
  setWindowTitle(QStringLiteral("色彩范围"));
  setWindowFlags(Qt::Tool | Qt::WindowTitleHint | Qt::WindowCloseButtonHint);
  setModal(false);
  setFixedWidth(488);

  buildUi();
  applyStyleSheet();
  updateControlVisibility();
  updateEyedropperButtons();
  updateSampleSummary();
}

void ColorRangeDialog::buildUi() {
  auto* rootLayout = new QHBoxLayout(this);
  rootLayout->setContentsMargins(12, 12, 12, 12);
  rootLayout->setSpacing(12);

  // Left main controls & interactive preview column
  auto* leftCol = new QVBoxLayout();
  leftCol->setSpacing(8);

  auto* modeRow = new QHBoxLayout();
  modeRow->setSpacing(8);
  auto* modeLabel = new QLabel(QStringLiteral("选择："), this);
  modeCombo_ = new QComboBox(this);
  modeCombo_->setObjectName(QStringLiteral("colorRangeModeCombo"));
  modeCombo_->addItem(QStringLiteral("取样颜色"), static_cast<int>(ColorRangeMode::SampledColors));
  modeCombo_->addItem(QStringLiteral("红色"), static_cast<int>(ColorRangeMode::Reds));
  modeCombo_->addItem(QStringLiteral("黄色"), static_cast<int>(ColorRangeMode::Yellows));
  modeCombo_->addItem(QStringLiteral("绿色"), static_cast<int>(ColorRangeMode::Greens));
  modeCombo_->addItem(QStringLiteral("青色"), static_cast<int>(ColorRangeMode::Cyans));
  modeCombo_->addItem(QStringLiteral("蓝色"), static_cast<int>(ColorRangeMode::Blues));
  modeCombo_->addItem(QStringLiteral("洋红"), static_cast<int>(ColorRangeMode::Magentas));
  modeCombo_->addItem(QStringLiteral("高光"), static_cast<int>(ColorRangeMode::Highlights));
  modeCombo_->addItem(QStringLiteral("中间调"), static_cast<int>(ColorRangeMode::Midtones));
  modeCombo_->addItem(QStringLiteral("阴影"), static_cast<int>(ColorRangeMode::Shadows));
  connect(modeCombo_, &QComboBox::currentIndexChanged, this, [this](int idx) {
    params_.mode = static_cast<ColorRangeMode>(modeCombo_->itemData(idx).toInt());
    updateControlVisibility();
    recomputePreview();
  });
  modeRow->addWidget(modeLabel);
  modeRow->addWidget(modeCombo_, 1);
  leftCol->addLayout(modeRow);

  localizedCheck_ = new QCheckBox(QStringLiteral("本地化颜色簇"), this);
  localizedCheck_->setObjectName(QStringLiteral("colorRangeLocalizedCheck"));
  localizedCheck_->setCursor(Qt::PointingHandCursor);
  connect(localizedCheck_, &QCheckBox::toggled, this, [this](bool checked) {
    params_.localizedClusters = checked;
    updateControlVisibility();
    recomputePreview();
  });
  leftCol->addWidget(localizedCheck_);

  // Fuzziness slider
  fuzzinessRow_ = new QWidget(this);
  auto* fuzzLayout = new QVBoxLayout(fuzzinessRow_);
  fuzzLayout->setContentsMargins(0, 0, 0, 0);
  fuzzLayout->setSpacing(3);
  auto* fuzzHdr = new QHBoxLayout();
  fuzzHdr->setContentsMargins(0, 0, 0, 0);
  fuzzHdr->addWidget(new QLabel(QStringLiteral("颜色容差："), fuzzinessRow_));
  fuzzHdr->addStretch(1);
  fuzzinessValueLabel_ = new QLabel(QStringLiteral("40"), fuzzinessRow_);
  fuzzHdr->addWidget(fuzzinessValueLabel_);
  fuzzinessSlider_ = new QSlider(Qt::Horizontal, fuzzinessRow_);
  fuzzinessSlider_->setObjectName(QStringLiteral("colorRangeFuzzinessSlider"));
  fuzzinessSlider_->setRange(0, 200);
  fuzzinessSlider_->setValue(params_.fuzziness);
  fuzzinessSlider_->setCursor(Qt::PointingHandCursor);
  connect(fuzzinessSlider_, &QSlider::valueChanged, this, [this](int val) {
    params_.fuzziness = val;
    fuzzinessValueLabel_->setText(QString::number(val));
    recomputePreview();
  });
  fuzzLayout->addLayout(fuzzHdr);
  fuzzLayout->addWidget(fuzzinessSlider_);
  leftCol->addWidget(fuzzinessRow_);

  // Range slider (used by Localized Color Clusters, Highlights, Shadows, Midtones Min)
  rangeRow_ = new QWidget(this);
  auto* rangeLayout = new QVBoxLayout(rangeRow_);
  rangeLayout->setContentsMargins(0, 0, 0, 0);
  rangeLayout->setSpacing(3);
  auto* rangeHdr = new QHBoxLayout();
  rangeHdr->setContentsMargins(0, 0, 0, 0);
  rangeNameLabel_ = new QLabel(QStringLiteral("范围："), rangeRow_);
  rangeHdr->addWidget(rangeNameLabel_);
  rangeHdr->addStretch(1);
  rangeValueLabel_ = new QLabel(QStringLiteral("100%"), rangeRow_);
  rangeHdr->addWidget(rangeValueLabel_);
  rangeSlider_ = new QSlider(Qt::Horizontal, rangeRow_);
  rangeSlider_->setObjectName(QStringLiteral("colorRangeRangeSlider"));
  rangeSlider_->setRange(0, 100);
  rangeSlider_->setValue(params_.clusterRangePct);
  rangeSlider_->setCursor(Qt::PointingHandCursor);
  connect(rangeSlider_, &QSlider::valueChanged, this, [this](int val) {
    if (params_.mode == ColorRangeMode::SampledColors) {
      params_.clusterRangePct = val;
      rangeValueLabel_->setText(QStringLiteral("%1%").arg(val));
    } else if (params_.mode == ColorRangeMode::Highlights) {
      params_.highlightRangeMin = val;
      rangeValueLabel_->setText(QString::number(val));
    } else if (params_.mode == ColorRangeMode::Shadows) {
      params_.shadowRangeMax = val;
      rangeValueLabel_->setText(QString::number(val));
    } else if (params_.mode == ColorRangeMode::Midtones) {
      params_.midtoneRangeMin = val;
      rangeValueLabel_->setText(QString::number(val));
    }
    recomputePreview();
  });
  rangeLayout->addLayout(rangeHdr);
  rangeLayout->addWidget(rangeSlider_);
  leftCol->addWidget(rangeRow_);

  // Midtones upper range slider
  midtoneMaxRow_ = new QWidget(this);
  auto* midLayout = new QVBoxLayout(midtoneMaxRow_);
  midLayout->setContentsMargins(0, 0, 0, 0);
  midLayout->setSpacing(3);
  auto* midHdr = new QHBoxLayout();
  midHdr->setContentsMargins(0, 0, 0, 0);
  midHdr->addWidget(new QLabel(QStringLiteral("中间调上限："), midtoneMaxRow_));
  midHdr->addStretch(1);
  midtoneMaxValueLabel_ = new QLabel(QString::number(params_.midtoneRangeMax), midtoneMaxRow_);
  midHdr->addWidget(midtoneMaxValueLabel_);
  midtoneMaxSlider_ = new QSlider(Qt::Horizontal, midtoneMaxRow_);
  midtoneMaxSlider_->setRange(0, 255);
  midtoneMaxSlider_->setValue(params_.midtoneRangeMax);
  midtoneMaxSlider_->setCursor(Qt::PointingHandCursor);
  connect(midtoneMaxSlider_, &QSlider::valueChanged, this, [this](int val) {
    params_.midtoneRangeMax = val;
    midtoneMaxValueLabel_->setText(QString::number(val));
    recomputePreview();
  });
  midLayout->addLayout(midHdr);
  midLayout->addWidget(midtoneMaxSlider_);
  leftCol->addWidget(midtoneMaxRow_);

  // Interactive Preview Box
  previewBox_ = new PreviewCanvasWidget(this);
  previewBox_->onSampled = [this](const QPointF& normPos, Qt::KeyboardModifiers mods) {
    if (fullSourceImage_.isNull()) {
      return;
    }
    ColorRangeEyedropperMode mode = eyedropperMode_;
    if (mods.testFlag(Qt::ShiftModifier)) {
      mode = ColorRangeEyedropperMode::Add;
    } else if (mods.testFlag(Qt::AltModifier)) {
      mode = ColorRangeEyedropperMode::Subtract;
    }
    const QPointF imgPt(
        normPos.x() * std::max(1, fullSourceImage_.width() - 1),
        normPos.y() * std::max(1, fullSourceImage_.height() - 1));
    applySampleFromImage(imgPt, mode);
  };
  leftCol->addWidget(previewBox_);

  // Selection vs Image radio buttons
  auto* radioRow = new QHBoxLayout();
  radioRow->setSpacing(12);
  selectionRadio_ = new QRadioButton(QStringLiteral("选区"), this);
  imageRadio_ = new QRadioButton(QStringLiteral("图像"), this);
  selectionRadio_->setChecked(true);
  selectionRadio_->setCursor(Qt::PointingHandCursor);
  imageRadio_->setCursor(Qt::PointingHandCursor);
  connect(selectionRadio_, &QRadioButton::toggled, this, [this](bool checked) {
    if (checked) {
      showImageInBox_ = false;
      recomputePreview();
    }
  });
  connect(imageRadio_, &QRadioButton::toggled, this, [this](bool checked) {
    if (checked) {
      showImageInBox_ = true;
      recomputePreview();
    }
  });
  radioRow->addWidget(selectionRadio_);
  radioRow->addWidget(imageRadio_);
  radioRow->addStretch(1);
  leftCol->addLayout(radioRow);

  // Canvas live preview selector
  auto* previewModeRow = new QHBoxLayout();
  previewModeRow->setSpacing(8);
  previewModeRow->addWidget(new QLabel(QStringLiteral("选区预览："), this));
  canvasPreviewCombo_ = new QComboBox(this);
  canvasPreviewCombo_->setObjectName(QStringLiteral("colorRangePreviewCombo"));
  canvasPreviewCombo_->addItem(QStringLiteral("无"), static_cast<int>(ColorRangePreviewMode::None));
  canvasPreviewCombo_->addItem(
      QStringLiteral("灰度"), static_cast<int>(ColorRangePreviewMode::Grayscale));
  canvasPreviewCombo_->addItem(
      QStringLiteral("黑色杂边"), static_cast<int>(ColorRangePreviewMode::BlackMatte));
  canvasPreviewCombo_->addItem(
      QStringLiteral("白色杂边"), static_cast<int>(ColorRangePreviewMode::WhiteMatte));
  canvasPreviewCombo_->addItem(
      QStringLiteral("快速蒙版"), static_cast<int>(ColorRangePreviewMode::QuickMask));
  connect(canvasPreviewCombo_, &QComboBox::currentIndexChanged, this, [this](int idx) {
    canvasPreviewMode_ = static_cast<ColorRangePreviewMode>(canvasPreviewCombo_->itemData(idx).toInt());
    recomputePreview();
  });
  previewModeRow->addWidget(canvasPreviewCombo_, 1);
  leftCol->addLayout(previewModeRow);

  rootLayout->addLayout(leftCol, 1);

  // Right action & eyedropper column
  auto* rightCol = new QVBoxLayout();
  rightCol->setSpacing(8);

  auto* okBtn = new QPushButton(QStringLiteral("确定"), this);
  okBtn->setObjectName(QStringLiteral("colorRangeOkButton"));
  okBtn->setCursor(Qt::PointingHandCursor);
  okBtn->setDefault(true);
  connect(okBtn, &QPushButton::clicked, this, [this]() {
    accepted_ = true;
    emit colorRangeAccepted(params_);
    hide();
  });
  rightCol->addWidget(okBtn);

  auto* cancelBtn = new QPushButton(QStringLiteral("取消"), this);
  cancelBtn->setObjectName(QStringLiteral("colorRangeCancelButton"));
  cancelBtn->setCursor(Qt::PointingHandCursor);
  connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
  rightCol->addWidget(cancelBtn);

  rightCol->addSpacing(6);

  invertCheck_ = new QCheckBox(QStringLiteral("反相"), this);
  invertCheck_->setObjectName(QStringLiteral("colorRangeInvertCheck"));
  invertCheck_->setCursor(Qt::PointingHandCursor);
  connect(invertCheck_, &QCheckBox::toggled, this, [this](bool checked) {
    params_.invert = checked;
    recomputePreview();
  });
  rightCol->addWidget(invertCheck_);

  rightCol->addSpacing(6);

  auto* dropLabel = new QLabel(QStringLiteral("吸管取样"), this);
  dropLabel->setObjectName(QStringLiteral("colorRangeSubLabel"));
  rightCol->addWidget(dropLabel);

  struct DropSpec {
    ColorRangeEyedropperMode mode;
    const char16_t* text;
    const char16_t* tip;
  };
  constexpr std::array<DropSpec, 3> kDrops = {{
      {ColorRangeEyedropperMode::Sample, u"吸管", u"点击画布或预览图取样颜色"},
      {ColorRangeEyedropperMode::Add, u"吸管 +", u"添加到取样（可按住 Shift）"},
      {ColorRangeEyedropperMode::Subtract, u"吸管 -", u"从取样中减去（可按住 Alt）"},
  }};
  for (std::size_t i = 0; i < kDrops.size(); ++i) {
    auto* btn = new QPushButton(QString::fromUtf16(kDrops[i].text), this);
    btn->setObjectName(QStringLiteral("colorRangeDropperButton"));
    btn->setToolTip(QString::fromUtf16(kDrops[i].tip));
    btn->setCursor(Qt::PointingHandCursor);
    connect(btn, &QPushButton::clicked, this, [this, mode = kDrops[i].mode]() {
      eyedropperMode_ = mode;
      updateEyedropperButtons();
      emit eyedropperModeChanged(mode);
    });
    eyedropperButtons_[i] = btn;
    rightCol->addWidget(btn);
  }

  resetSamplesBtn_ = new QPushButton(QStringLiteral("重置取样"), this);
  resetSamplesBtn_->setObjectName(QStringLiteral("colorRangeCancelButton"));
  resetSamplesBtn_->setCursor(Qt::PointingHandCursor);
  connect(resetSamplesBtn_, &QPushButton::clicked, this, [this]() {
    params_.samples.clear();
    params_.excludedSamples.clear();
    updateSampleSummary();
    recomputePreview();
  });
  rightCol->addWidget(resetSamplesBtn_);

  sampleSummaryLabel_ = new QLabel(this);
  sampleSummaryLabel_->setObjectName(QStringLiteral("colorRangeSummaryBox"));
  sampleSummaryLabel_->setWordWrap(true);
  rightCol->addWidget(sampleSummaryLabel_);

  auto* tipLabel = new QLabel(
      QStringLiteral("可直接点击主画布取样，Shift 加色，Alt 减色。"), this);
  tipLabel->setObjectName(QStringLiteral("colorRangeHintLabel"));
  tipLabel->setWordWrap(true);
  rightCol->addWidget(tipLabel);

  rightCol->addStretch(1);
  rootLayout->addLayout(rightCol);
}

void ColorRangeDialog::applyStyleSheet() {
  const QString qss = QStringLiteral(
      "QDialog#colorRangeDialog {"
      "  background-color: %1;"
      "  color: %2;"
      "}"
      "QLabel { color: #dcdcdc; font-size: 12px; }"
      "QLabel#colorRangeSubLabel { color: #b8cde3; font-weight: 600; font-size: 12px; }"
      "QLabel#colorRangeSummaryBox {"
      "  padding: 5px 6px;"
      "  border: 1px solid #445364;"
      "  border-radius: 3px;"
      "  background-color: #1f262e;"
      "  color: #b8cde3;"
      "  font-size: 11px;"
      "}"
      "QLabel#colorRangeHintLabel { color: #9ea9b5; font-size: 11px; }"
      "QComboBox {"
      "  padding: 4px 8px;"
      "  border: 1px solid #525252;"
      "  border-radius: 3px;"
      "  background-color: #2b2b2b;"
      "  color: #ececec;"
      "  font-size: 12px;"
      "}"
      "QComboBox QAbstractItemView {"
      "  background-color: #2b2b2b;"
      "  color: #ececec;"
      "  selection-background-color: #2c5582;"
      "}"
      "QCheckBox, QRadioButton { color: #dcdcdc; font-size: 12px; spacing: 6px; }"
      "QPushButton#colorRangeOkButton {"
      "  min-width: 92px; padding: 6px 10px;"
      "  border: 1px solid #5aa9ff; border-radius: 3px;"
      "  background-color: #2c5582; color: #ffffff; font-size: 12px; font-weight: 600;"
      "}"
      "QPushButton#colorRangeOkButton:hover { background-color: #36679d; }"
      "QPushButton#colorRangeCancelButton, QPushButton#colorRangeDropperButton {"
      "  min-width: 92px; padding: 5px 8px;"
      "  border: 1px solid #555555; border-radius: 3px;"
      "  background-color: #3a3a3a; color: #e0e0e0; font-size: 12px;"
      "}"
      "QPushButton#colorRangeCancelButton:hover, QPushButton#colorRangeDropperButton:hover {"
      "  background-color: #4b4b4b;"
      "}"
      "QPushButton#colorRangeDropperButton[active=\"true\"] {"
      "  border: 1px solid #5aa9ff; background-color: #2c5582; color: #ffffff; font-weight: 600;"
      "}"
      "QSlider::groove:horizontal { height: 4px; border-radius: 2px; background: #525252; }"
      "QSlider::handle:horizontal {"
      "  width: 10px; height: 10px; margin: -3px 0px;"
      "  border: 1px solid #1f1f1f; border-radius: 5px; background: #d8d8d8;"
      "}")
                          .arg(QString::fromLatin1(theme::kColorPanel))
                          .arg(QString::fromLatin1(theme::kColorTextPrimary));
  setStyleSheet(qss);
}

void ColorRangeDialog::setSourceImage(const QImage& fullImage) {
  accepted_ = false;
  fullSourceImage_ = fullImage;
  prepared_ = ColorRangePreparedImage::build(fullImage, 640);

  // Seed initial sample from image center if no sample exists yet in SampledColors mode
  if (params_.mode == ColorRangeMode::SampledColors && params_.samples.empty() &&
      !fullSourceImage_.isNull()) {
    const QPointF center(fullSourceImage_.width() * 0.5, fullSourceImage_.height() * 0.5);
    params_.samples.push_back(makeColorRangeSample(fullSourceImage_, center));
  }

  updateControlVisibility();
  if (!params_.samples.empty() && params_.samples.back().color.isValid()) {
    emit sampledColorChanged(params_.samples.back().color);
  }
  updateSampleSummary();
  recomputePreview();
}

void ColorRangeDialog::applySampleFromImage(
    const QPointF& imagePoint,
    ColorRangeEyedropperMode effectiveMode) {
  if (fullSourceImage_.isNull()) {
    return;
  }

  // Clicking with eyedropper automatically switches back to SampledColors if on a preset
  if (params_.mode != ColorRangeMode::SampledColors) {
    params_.mode = ColorRangeMode::SampledColors;
    modeCombo_->blockSignals(true);
    modeCombo_->setCurrentIndex(0);
    modeCombo_->blockSignals(false);
    updateControlVisibility();
  }

  const ColorRangeSample sample = makeColorRangeSample(fullSourceImage_, imagePoint);
  switch (effectiveMode) {
    case ColorRangeEyedropperMode::Sample:
      params_.samples = {sample};
      params_.excludedSamples.clear();
      break;
    case ColorRangeEyedropperMode::Add: {
      // Avoid flooding identical nearby samples during drag
      bool duplicate = false;
      for (const auto& existing : params_.samples) {
        const float dl = existing.lab.l - sample.lab.l;
        const float da = existing.lab.a - sample.lab.a;
        const float db = existing.lab.b - sample.lab.b;
        const double dp = std::hypot(
            existing.normalizedPos.x() - sample.normalizedPos.x(),
            existing.normalizedPos.y() - sample.normalizedPos.y());
        if ((dl * dl + da * da + db * db) < 4.0f && (!params_.localizedClusters || dp < 0.03)) {
          duplicate = true;
          break;
        }
      }
      if (!duplicate) {
        params_.samples.push_back(sample);
      }
      // Remove conflicting excluded samples close to this newly added color
      std::erase_if(params_.excludedSamples, [&](const ColorRangeSample& ex) {
        const float dl = ex.lab.l - sample.lab.l;
        const float da = ex.lab.a - sample.lab.a;
        const float db = ex.lab.b - sample.lab.b;
        return (dl * dl + da * da + db * db) < 16.0f;
      });
      break;
    }
    case ColorRangeEyedropperMode::Subtract: {
      // If multiple positive samples exist and one matches closely, drop it; also add exclusion color
      if (params_.samples.size() > 1) {
        std::erase_if(params_.samples, [&](const ColorRangeSample& pos) {
          const float dl = pos.lab.l - sample.lab.l;
          const float da = pos.lab.a - sample.lab.a;
          const float db = pos.lab.b - sample.lab.b;
          return (dl * dl + da * da + db * db) < 16.0f;
        });
      }
      bool duplicateEx = false;
      for (const auto& ex : params_.excludedSamples) {
        const float dl = ex.lab.l - sample.lab.l;
        const float da = ex.lab.a - sample.lab.a;
        const float db = ex.lab.b - sample.lab.b;
        if ((dl * dl + da * da + db * db) < 4.0f) {
          duplicateEx = true;
          break;
        }
      }
      if (!duplicateEx) {
        params_.excludedSamples.push_back(sample);
      }
      break;
    }
  }

  const QColor wheelColor =
      (effectiveMode == ColorRangeEyedropperMode::Subtract && !params_.samples.empty())
          ? params_.samples.back().color
          : sample.color;
  if (wheelColor.isValid()) {
    emit sampledColorChanged(wheelColor);
  }

  updateSampleSummary();
  recomputePreview();
}

void ColorRangeDialog::updateControlVisibility() {
  const bool isSampled = (params_.mode == ColorRangeMode::SampledColors);
  const bool isTonal = (params_.mode == ColorRangeMode::Highlights ||
                        params_.mode == ColorRangeMode::Midtones ||
                        params_.mode == ColorRangeMode::Shadows);

  localizedCheck_->setVisible(isSampled);
  fuzzinessRow_->setVisible(isSampled || isTonal);

  fuzzinessSlider_->blockSignals(true);
  if (isSampled) {
    fuzzinessSlider_->setRange(0, 200);
    fuzzinessSlider_->setValue(std::clamp(params_.fuzziness, 0, 200));
  } else if (isTonal) {
    fuzzinessSlider_->setRange(0, 100);
    params_.fuzziness = std::clamp(params_.fuzziness, 0, 100);
    fuzzinessSlider_->setValue(params_.fuzziness);
  }
  fuzzinessValueLabel_->setText(QString::number(fuzzinessSlider_->value()));
  fuzzinessSlider_->blockSignals(false);

  const bool showRange = (isSampled && params_.localizedClusters) || isTonal;
  rangeRow_->setVisible(showRange);
  midtoneMaxRow_->setVisible(params_.mode == ColorRangeMode::Midtones);

  rangeSlider_->blockSignals(true);
  if (isSampled) {
    rangeNameLabel_->setText(QStringLiteral("范围："));
    rangeSlider_->setRange(0, 100);
    rangeSlider_->setValue(params_.clusterRangePct);
    rangeValueLabel_->setText(QStringLiteral("%1%").arg(params_.clusterRangePct));
  } else if (params_.mode == ColorRangeMode::Highlights) {
    rangeNameLabel_->setText(QStringLiteral("高光范围："));
    rangeSlider_->setRange(0, 255);
    rangeSlider_->setValue(params_.highlightRangeMin);
    rangeValueLabel_->setText(QString::number(params_.highlightRangeMin));
  } else if (params_.mode == ColorRangeMode::Shadows) {
    rangeNameLabel_->setText(QStringLiteral("阴影范围："));
    rangeSlider_->setRange(0, 255);
    rangeSlider_->setValue(params_.shadowRangeMax);
    rangeValueLabel_->setText(QString::number(params_.shadowRangeMax));
  } else if (params_.mode == ColorRangeMode::Midtones) {
    rangeNameLabel_->setText(QStringLiteral("中间调下限："));
    rangeSlider_->setRange(0, 255);
    rangeSlider_->setValue(params_.midtoneRangeMin);
    rangeValueLabel_->setText(QString::number(params_.midtoneRangeMin));
  }
  rangeSlider_->blockSignals(false);

  for (auto* btn : eyedropperButtons_) {
    if (btn) {
      btn->setEnabled(isSampled);
    }
  }
  if (resetSamplesBtn_) {
    resetSamplesBtn_->setEnabled(isSampled);
  }
}

void ColorRangeDialog::updateEyedropperButtons() {
  constexpr std::array<ColorRangeEyedropperMode, 3> kModes = {
      ColorRangeEyedropperMode::Sample,
      ColorRangeEyedropperMode::Add,
      ColorRangeEyedropperMode::Subtract,
  };
  for (std::size_t i = 0; i < eyedropperButtons_.size(); ++i) {
    if (eyedropperButtons_[i]) {
      eyedropperButtons_[i]->setProperty("active", eyedropperMode_ == kModes[i]);
      refreshWidgetStyle(eyedropperButtons_[i]);
    }
  }
}

void ColorRangeDialog::updateSampleSummary() {
  if (!sampleSummaryLabel_) {
    return;
  }
  if (params_.mode != ColorRangeMode::SampledColors) {
    sampleSummaryLabel_->setText(QStringLiteral("预设模式：%1").arg(modeCombo_->currentText()));
    return;
  }
  if (params_.samples.empty()) {
    sampleSummaryLabel_->setText(QStringLiteral("未取样（点击画布或预览图）"));
  } else {
    QString text = QStringLiteral("已取样 %1 色").arg(params_.samples.size());
    if (!params_.excludedSamples.empty()) {
      text += QStringLiteral(" · 排除 %1 色").arg(params_.excludedSamples.size());
    }
    sampleSummaryLabel_->setText(text);
  }
}

void ColorRangeDialog::recomputePreview() {
  if (!prepared_.isValid()) {
    return;
  }

  const QImage mask = prepared_.computeMask(params_);
  if (previewBox_) {
    if (showImageInBox_) {
      previewBox_->setDisplayData(
          prepared_.previewRgbImage(),
          params_.samples,
          params_.mode == ColorRangeMode::SampledColors);
    } else {
      previewBox_->setDisplayData(
          prepared_.renderPreview(mask, ColorRangePreviewMode::Grayscale),
          params_.samples,
          false);
    }
  }

  if (canvasPreviewMode_ == ColorRangePreviewMode::None) {
    emit previewImageUpdated({});
  } else {
    emit previewImageUpdated(prepared_.renderPreview(mask, canvasPreviewMode_));
  }
}

void ColorRangeDialog::reject() {
  if (!accepted_) {
    emit colorRangeCancelled();
  }
  QDialog::reject();
}

void ColorRangeDialog::closeEvent(QCloseEvent* event) {
  if (!accepted_) {
    emit colorRangeCancelled();
  }
  QDialog::closeEvent(event);
}

}  // namespace xuandu
