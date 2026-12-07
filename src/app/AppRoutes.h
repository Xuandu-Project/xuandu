#pragma once

#include <QString>

#include <array>

namespace xuandu {

enum class WorkspaceId {
  BookRestoration,
  PaintingRestoration,
};

enum class AppView {
  Home,
  BookRestoration,
  PaintingRestoration,
};

struct WorkspaceMeta {
  WorkspaceId id;
  const char16_t* label;
};

inline constexpr std::array<WorkspaceMeta, 2> kWorkspaceMetadata = {{
    {WorkspaceId::BookRestoration, u"古籍修复"},
    {WorkspaceId::PaintingRestoration, u"书画修复"},
}};

QString appTitle();
bool isWorkspaceView(AppView view);
AppView toAppView(WorkspaceId id);
QString workspaceLabel(WorkspaceId id);
QString viewTitle(AppView view);

}  // namespace xuandu
