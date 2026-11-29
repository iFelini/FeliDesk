// Original line icons on a 24x24 grid (SVG path syntax understood by Canvas::path).
#pragma once

namespace fd::ui::icon {

inline constexpr const char* kHome = "M4 10.5L12 4l8 6.5M6 9.5V19a1 1 0 0 0 1 1h10a1 1 0 0 0 1-1V9.5M10 20v-5h4v5";
inline constexpr const char* kMonitor = "M5 5h14a2 2 0 0 1 2 2v8a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2V7a2 2 0 0 1 2-2zM9 21h6M12 17v4";
inline constexpr const char* kSliders = "M4 7h9M17 7h3M13 7a2 2 0 1 0 4 0a2 2 0 1 0-4 0M4 17h3M11 17h9M7 17a2 2 0 1 0 4 0a2 2 0 1 0-4 0";
inline constexpr const char* kCopy = "M10 9h8a1 1 0 0 1 1 1v9a1 1 0 0 1-1 1h-8a1 1 0 0 1-1-1v-9a1 1 0 0 1 1-1zM15 9V5a1 1 0 0 0-1-1H6a1 1 0 0 0-1 1v9a1 1 0 0 0 1 1h3";
inline constexpr const char* kRefresh = "M19 12a7 7 0 1 1-2.1-5M17.5 3.5V7.2H13.8";
inline constexpr const char* kStar = "M12 3.8l2.4 5 5.5.7-4 3.8 1 5.4-4.9-2.7-4.9 2.7 1-5.4-4-3.8 5.5-.7z";
inline constexpr const char* kArrowRight = "M5 12h14M13 6l6 6-6 6";
inline constexpr const char* kArrowUpRight = "M7 17L17 7M9 7h8v8";
inline constexpr const char* kArrowUp = "M12 19V5M6 11l6-6 6 6";
inline constexpr const char* kArrowLeft = "M19 12H5M11 6l-6 6 6 6";
inline constexpr const char* kClose = "M6 6l12 12M18 6L6 18";
inline constexpr const char* kMinimize = "M5 12h14";
inline constexpr const char* kMaximize = "M7 6h10a1 1 0 0 1 1 1v10a1 1 0 0 1-1 1H7a1 1 0 0 1-1-1V7a1 1 0 0 1 1-1z";
inline constexpr const char* kRestore = "M6 9h8a1 1 0 0 1 1 1v8a1 1 0 0 1-1 1H6a1 1 0 0 1-1-1v-8a1 1 0 0 1 1-1zM9 9V6a1 1 0 0 1 1-1h8a1 1 0 0 1 1 1v8a1 1 0 0 1-1 1h-3";
inline constexpr const char* kEdit = "M5 19l1-4L15.5 5.5a2.1 2.1 0 0 1 3 3L9 18zM13.5 7.5l3 3";
inline constexpr const char* kTrash = "M5 7h14M10 7V5h4v2M7 7l1 12a1 1 0 0 0 1 1h6a1 1 0 0 0 1-1l1-12M10 11v5M14 11v5";
inline constexpr const char* kCheck = "M5 12.5l4.5 4.5L19 7.5";
inline constexpr const char* kShield = "M12 3.5l7 2.8v5.2c0 4.6-3 7.7-7 9-4-1.3-7-4.4-7-9V6.3zM9 12l2.2 2.2L15.5 10";
inline constexpr const char* kGlobe = "M3.5 12a8.5 8.5 0 1 0 17 0a8.5 8.5 0 1 0-17 0M3.5 12h17M12 3.5c3 3 3 14 0 17M12 3.5c-3 3-3 14 0 17";
inline constexpr const char* kFilm = "M4 8a2 2 0 0 1 2-2h8a2 2 0 0 1 2 2v8a2 2 0 0 1-2 2H6a2 2 0 0 1-2-2zM16 10.5l4-2.5v8l-4-2.5";
inline constexpr const char* kInfo = "M3.5 12a8.5 8.5 0 1 0 17 0a8.5 8.5 0 1 0-17 0M12 11v5M12 7.8v.2";
inline constexpr const char* kEye = "M2.8 12C5 7.8 8.2 6 12 6s7 1.8 9.2 6c-2.2 4.2-5.4 6-9.2 6s-7-1.8-9.2-6zM9.2 12a2.8 2.8 0 1 0 5.6 0a2.8 2.8 0 1 0-5.6 0";
inline constexpr const char* kCursor = "M6.5 4l12 8.2-5.6.9 3 5.5-2.6 1.4-3-5.5-3.8 4z";
inline constexpr const char* kVolume = "M5 9.5h3l4-3.5v12l-4-3.5H5zM15.5 9a4.2 4.2 0 0 1 0 6M18 6.5a8 8 0 0 1 0 11";
inline constexpr const char* kVolumeOff = "M5 9.5h3l4-3.5v12l-4-3.5H5zM16 9.5l5 5M21 9.5l-5 5";
inline constexpr const char* kClipboard = "M8 5H7a1.5 1.5 0 0 0-1.5 1.5v12A1.5 1.5 0 0 0 7 20h10a1.5 1.5 0 0 0 1.5-1.5v-12A1.5 1.5 0 0 0 17 5h-1M9 4h6a1 1 0 0 1 1 1v1a1 1 0 0 1-1 1H9a1 1 0 0 1-1-1V5a1 1 0 0 1 1-1zM9 12h6M9 15.5h4";
inline constexpr const char* kChat = "M5 5h14a1.5 1.5 0 0 1 1.5 1.5v8A1.5 1.5 0 0 1 19 16h-8l-5 4v-4H5a1.5 1.5 0 0 1-1.5-1.5v-8A1.5 1.5 0 0 1 5 5z";
inline constexpr const char* kFolder = "M3.5 7a1.5 1.5 0 0 1 1.5-1.5h4.5l2 2.5H19a1.5 1.5 0 0 1 1.5 1.5v8A1.5 1.5 0 0 1 19 19H5a1.5 1.5 0 0 1-1.5-1.5z";
inline constexpr const char* kFile = "M7 3.5h7l4 4V19a1.5 1.5 0 0 1-1.5 1.5h-9.5A1.5 1.5 0 0 1 5.5 19V5A1.5 1.5 0 0 1 7 3.5zM13.5 4v4h4";
inline constexpr const char* kCamera = "M4 8.5A1.5 1.5 0 0 1 5.5 7H8l1.5-2h5L16 7h2.500A1.500 1.500 0 0 1 20 8.500V17a1.500 1.500 0 0 1-1.500 1.500h-13A1.500 1.500 0 0 1 4 17zM8.800 12.500a3.200 3.200 0 1 0 6.400 0a3.200 3.200 0 1 0-6.400 0";
inline constexpr const char* kKeyboard = "M4 7h16a1 1 0 0 1 1 1v8a1 1 0 0 1-1 1H4a1 1 0 0 1-1-1V8a1 1 0 0 1 1-1zM6.5 10.5h.1M10 10.5h.1M13.5 10.5h.1M17 10.5h.1M8 14h8";
inline constexpr const char* kStats = "M5 20v-7M10 20V9M15 20v-5M20 20V4";
inline constexpr const char* kFullscreen = "M4 9V4h5M15 4h5v5M20 15v5h-5M9 20H4v-5";
inline constexpr const char* kExitFullscreen = "M9 4v5H4M20 9h-5V4M15 20v-5h5M4 15h5v5";
inline constexpr const char* kDisconnect = "M12 3.5v8M7 6.2a8 8 0 1 0 10 0";
inline constexpr const char* kChevronUp = "M6 14.5l6-6 6 6";
inline constexpr const char* kChevronDown = "M6 9.5l6 6 6-6";
inline constexpr const char* kDownload = "M12 4v11M7 10.5l5 5 5-5M5 20h14";
inline constexpr const char* kUpload = "M12 16V5M7 9.5l5-5 5 5M5 20h14";
inline constexpr const char* kLink = "M10 14a4 4 0 0 0 5.7 0l3-3a4 4 0 0 0-5.7-5.7l-1 1M14 10a4 4 0 0 0-5.7 0l-3 3a4 4 0 0 0 5.700 5.700l1-1";
inline constexpr const char* kLock = "M7 11h10a1.500 1.500 0 0 1 1.500 1.500v6A1.500 1.500 0 0 1 17 20H7a1.500 1.500 0 0 1-1.500-1.500v-6A1.500 1.500 0 0 1 7 11zM8.500 11V8a3.500 3.500 0 0 1 7 0v3";

// FeliDesk mark: a screen shaped like a cat's head (original artwork).
inline constexpr const char* kLogo = "M4.2 3.2L8.9 6.4Q12 5.5 15.1 6.4L19.8 3.2Q20.9 2.6 21 3.9L21.4 13.4C21.4 18.4 17.2 21.4 12 21.4C6.8 21.4 2.6 18.4 2.600 13.400L3 3.900Q3.100 2.600 4.200 3.200Z";
inline constexpr const char* kLogoCursor = "M9 9.800L16.800 13.600L13.300 14.500L12.100 18Z";

}  // namespace fd::ui::icon
