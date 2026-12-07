#pragma once

class QApplication;

namespace xuandu {

namespace theme {

// Core design tokens mirroring the original Electron tokens.css & home.css
inline constexpr const char* kColorBgApp = "#282828";
inline constexpr const char* kColorBgWorkspace = "#191919";
inline constexpr const char* kColorBgCanvas = "#242424";
inline constexpr const char* kColorPanel = "#303030";
inline constexpr const char* kColorLine = "#454545";
inline constexpr const char* kColorTextPrimary = "#d6d6d6";
inline constexpr const char* kColorWordmark = "#e0ddd8";

inline constexpr const char* kColorButtonBg = "#353535";
inline constexpr const char* kColorButtonHover = "#414141";
inline constexpr const char* kColorButtonActive = "#303030";
inline constexpr const char* kColorButtonBorder = "#555555";
inline constexpr const char* kColorFocusOutline = "#cccccc";

inline constexpr const char* kFontUi = "Microsoft YaHei UI";
inline constexpr const char* kFontWordmarkPrimary = "Songti SC";
inline constexpr const char* kFontWordmarkFallback = "SimSun";

}  // namespace theme

void applyDarkTheme(QApplication& app);

}  // namespace xuandu
