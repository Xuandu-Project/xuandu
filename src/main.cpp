#include <QApplication>
#include <QImageReader>

#include "app/AppRoutes.h"
#include "app/AppTheme.h"
#include "app/MainWindow.h"

int main(int argc, char* argv[]) {
  QApplication app(argc, argv);
  QCoreApplication::setOrganizationName(QStringLiteral("Xuandu"));
  QCoreApplication::setApplicationName(xuandu::appTitle());
  QCoreApplication::setApplicationVersion(QStringLiteral("0.1.0"));

  // Allow high-resolution ancient painting & calligraphy scans (> 128 MB decoded) to load natively.
  QImageReader::setAllocationLimit(0);

  xuandu::applyDarkTheme(app);

  xuandu::MainWindow window;
  window.show();

  return app.exec();
}
