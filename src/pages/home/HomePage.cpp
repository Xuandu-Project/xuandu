#include "pages/home/HomePage.h"

#include <QFont>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QResizeEvent>
#include <QSizePolicy>
#include <QVBoxLayout>

#include <array>
#include <optional>

#include "app/AppTheme.h"
#include "pages/home/HomeLayoutMetrics.h"

namespace xuandu {

namespace {

struct HomeActionSpec {
  const char16_t* label;
  std::optional<WorkspaceId> workspace;
};

constexpr std::array<std::array<HomeActionSpec, 2>, 2> kHomeActionGroups = {{
    {{{u"古籍修复", WorkspaceId::BookRestoration}, {u"古籍修复教程", std::nullopt}}},
    {{{u"书画修复", WorkspaceId::PaintingRestoration}, {u"书画修复教程", std::nullopt}}},
}};

constexpr int kActionButtonFontPx = 15;

}  // namespace

HomePage::HomePage(QWidget* parent) : QWidget(parent) {
  setObjectName(QStringLiteral("homePage"));
  setAttribute(Qt::WA_StyledBackground, true);
  setMinimumSize(kHomeMinimumWidth, kHomeMinimumHeight);

  buildUi();
  applyStyleSheet();
  updateResponsiveMetrics(kHomeDefaultWidth, kHomeDefaultHeight);
}

void HomePage::buildUi() {
  rootLayout_ = new QVBoxLayout(this);
  rootLayout_->setSpacing(0);

  // Top & bottom balance slots mirror CSS Grid `grid-template-rows: 1fr auto 1fr`.
  // Both use Ignored vertical policy + identical minimum height and stretch=1 so
  // the wordmark stays strictly centered while action groups stay pinned to bottom.
  topBalanceSlot_ = new QWidget(this);
  topBalanceSlot_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Ignored);

  wordmarkLabel_ = new QLabel(QStringLiteral("古籍书画修复"), this);
  wordmarkLabel_->setObjectName(QStringLiteral("homeWordmark"));
  wordmarkLabel_->setAlignment(Qt::AlignCenter);
  wordmarkLabel_->setWordWrap(false);
  wordmarkLabel_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);

  bottomBalanceSlot_ = new QWidget(this);
  bottomBalanceSlot_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Ignored);
  auto* bottomSlotLayout = new QVBoxLayout(bottomBalanceSlot_);
  bottomSlotLayout->setContentsMargins(0, 0, 0, 0);
  bottomSlotLayout->setSpacing(0);
  bottomSlotLayout->addStretch(1);

  auto* actionsRow = new QWidget(bottomBalanceSlot_);
  actionsRow->setObjectName(QStringLiteral("homeActions"));
  actionsRow->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

  auto* actionsLayout = new QHBoxLayout(actionsRow);
  actionsLayout->setContentsMargins(0, kHomeActionsTopPadding, 0, 0);
  actionsLayout->setSpacing(kHomeActionGroupGap);

  QFont buttonFont(QString::fromLatin1(theme::kFontUi));
  buttonFont.setPixelSize(kActionButtonFontPx);

  actionGroupWidgets_.reserve(kHomeActionGroups.size());
  for (std::size_t groupIndex = 0; groupIndex < kHomeActionGroups.size(); ++groupIndex) {
    if (groupIndex > 0) {
      actionsLayout->addStretch(1);
    }

    auto* groupWidget = new QWidget(actionsRow);
    groupWidget->setObjectName(QStringLiteral("homeActionGroup"));
    groupWidget->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

    auto* groupLayout = new QVBoxLayout(groupWidget);
    groupLayout->setContentsMargins(0, 0, 0, 0);
    groupLayout->setSpacing(kHomeActionButtonGap);

    for (const auto& action : kHomeActionGroups[groupIndex]) {
      const QString label = QString::fromUtf16(action.label);
      auto* button = new QPushButton(label, groupWidget);
      button->setObjectName(QStringLiteral("homeActionButton"));
      button->setFont(buttonFont);
      button->setFixedHeight(kHomeActionButtonHeight);
      button->setCursor(Qt::PointingHandCursor);
      button->setFocusPolicy(Qt::TabFocus);

      if (action.workspace.has_value()) {
        const WorkspaceId targetWorkspace = *action.workspace;
        connect(button, &QPushButton::clicked, this, [this, targetWorkspace]() {
          emit openWorkspaceRequested(targetWorkspace);
        });
      } else {
        connect(button, &QPushButton::clicked, this, [this, label]() {
          emit tutorialRequested(label);
        });
      }

      groupLayout->addWidget(button);
    }

    actionGroupWidgets_.push_back(groupWidget);
    actionsLayout->addWidget(groupWidget);
  }

  bottomSlotLayout->addWidget(actionsRow);

  rootLayout_->addWidget(topBalanceSlot_, 1);
  rootLayout_->addWidget(wordmarkLabel_, 0, Qt::AlignHCenter);
  rootLayout_->addWidget(bottomBalanceSlot_, 1);
}

void HomePage::applyStyleSheet() {
  const QString qss = QStringLiteral(
      "QWidget#homePage {"
      "  background-color: %1;"
      "  color: %2;"
      "}"
      "QLabel#homeWordmark {"
      "  color: %3;"
      "  background: transparent;"
      "}"
      "QPushButton#homeActionButton {"
      "  background-color: %4;"
      "  color: %2;"
      "  border: 1px solid %5;"
      "  border-radius: 5px;"
      "  padding: 6px 8px;"
      "  outline: none;"
      "}"
      "QPushButton#homeActionButton:hover {"
      "  background-color: %6;"
      "}"
      "QPushButton#homeActionButton:pressed {"
      "  background-color: %7;"
      "}"
      "QPushButton#homeActionButton:focus {"
      "  border: 2px solid %8;"
      "  padding: 5px 7px;"
      "}")
                          .arg(QString::fromLatin1(theme::kColorBgApp))
                          .arg(QString::fromLatin1(theme::kColorTextPrimary))
                          .arg(QString::fromLatin1(theme::kColorWordmark))
                          .arg(QString::fromLatin1(theme::kColorButtonBg))
                          .arg(QString::fromLatin1(theme::kColorButtonBorder))
                          .arg(QString::fromLatin1(theme::kColorButtonHover))
                          .arg(QString::fromLatin1(theme::kColorButtonActive))
                          .arg(QString::fromLatin1(theme::kColorFocusOutline));
  setStyleSheet(qss);
}

void HomePage::resizeEvent(QResizeEvent* event) {
  QWidget::resizeEvent(event);
  updateResponsiveMetrics(event->size().width(), event->size().height());
}

void HomePage::updateResponsiveMetrics(int viewportWidth, int viewportHeight) {
  const HomeLayoutMetrics metrics = computeHomeLayoutMetrics(viewportWidth, viewportHeight);

  rootLayout_->setContentsMargins(
      metrics.edgePadding, metrics.edgePadding, metrics.edgePadding, metrics.edgePadding);

  topBalanceSlot_->setMinimumHeight(metrics.actionsRowHeight);
  bottomBalanceSlot_->setMinimumHeight(metrics.actionsRowHeight);

  QFont wordmarkFont;
  wordmarkFont.setFamilies({
      QString::fromLatin1(theme::kFontWordmarkPrimary),
      QString::fromLatin1(theme::kFontWordmarkFallback),
      QStringLiteral("NSimSun"),
      QStringLiteral("Serif"),
  });
  wordmarkFont.setWeight(QFont::Medium);
  wordmarkFont.setPixelSize(metrics.wordmarkPixelSize);
  wordmarkFont.setLetterSpacing(QFont::AbsoluteSpacing, metrics.wordmarkLetterSpacingPx);
  wordmarkFont.setStyleStrategy(QFont::PreferAntialias);

  wordmarkLabel_->setFont(wordmarkFont);
  wordmarkLabel_->setContentsMargins(metrics.wordmarkOpticalLeftPadding, 0, 0, 0);

  for (QWidget* groupWidget : actionGroupWidgets_) {
    groupWidget->setFixedWidth(metrics.actionGroupWidth);
  }
}

}  // namespace xuandu
