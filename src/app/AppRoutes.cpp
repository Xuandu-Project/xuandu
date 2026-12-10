#include "app/AppRoutes.h"

namespace xuandu {

QString appTitle() {
  return QStringLiteral("云画");
}

bool isWorkspaceView(AppView view) {
  return view != AppView::Home;
}

AppView toAppView(WorkspaceId id) {
  switch (id) {
    case WorkspaceId::BookRestoration:
      return AppView::BookRestoration;
    case WorkspaceId::PaintingRestoration:
      return AppView::PaintingRestoration;
  }
  return AppView::Home;
}

QString workspaceLabel(WorkspaceId id) {
  for (const auto& meta : kWorkspaceMetadata) {
    if (meta.id == id) {
      return QString::fromUtf16(meta.label);
    }
  }
  return {};
}

QString viewTitle(AppView view) {
  switch (view) {
    case AppView::Home:
      return appTitle();
    case AppView::BookRestoration:
      return QStringLiteral("%1 - %2").arg(appTitle(), workspaceLabel(WorkspaceId::BookRestoration));
    case AppView::PaintingRestoration:
      return QStringLiteral("%1 - %2")
          .arg(appTitle(), workspaceLabel(WorkspaceId::PaintingRestoration));
  }
  return appTitle();
}

}  // namespace xuandu
