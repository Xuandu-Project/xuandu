#include "app/AppTheme.h"

#include <QApplication>
#include <QColor>
#include <QFont>
#include <QPalette>
#include <QStyleFactory>
#include <QStyleHints>

namespace xuandu {

void applyDarkTheme(QApplication& app) {
  app.setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
  if (auto* hints = app.styleHints()) {
    hints->setColorScheme(Qt::ColorScheme::Dark);
  }

  QPalette palette;
  palette.setColor(QPalette::Window, QColor(theme::kColorBgApp));
  palette.setColor(QPalette::WindowText, QColor(theme::kColorTextPrimary));
  palette.setColor(QPalette::Base, QColor(theme::kColorBgWorkspace));
  palette.setColor(QPalette::AlternateBase, QColor(theme::kColorPanel));
  palette.setColor(QPalette::ToolTipBase, QColor(0x2b, 0x2b, 0x2b));
  palette.setColor(QPalette::ToolTipText, QColor(0xe0, 0xe0, 0xe0));
  palette.setColor(QPalette::Text, QColor(theme::kColorTextPrimary));
  palette.setColor(QPalette::Button, QColor(theme::kColorButtonBg));
  palette.setColor(QPalette::ButtonText, QColor(theme::kColorTextPrimary));
  palette.setColor(QPalette::BrightText, QColor(0xff, 0xff, 0xff));
  palette.setColor(QPalette::Highlight, QColor(0x2e, 0x52, 0x7a));
  palette.setColor(QPalette::HighlightedText, QColor(0xff, 0xff, 0xff));
  palette.setColor(QPalette::Disabled, QPalette::Text, QColor(0x7a, 0x7a, 0x7a));
  palette.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(0x7a, 0x7a, 0x7a));
  app.setPalette(palette);

  QFont uiFont(QString::fromLatin1(theme::kFontUi), 9);
  app.setFont(uiFont);
}

}  // namespace xuandu
