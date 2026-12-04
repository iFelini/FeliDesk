// The "shared folder" permission: the other side may list, download and upload inside one
// folder chosen by the owner, and nowhere else. It never learns where that folder is: paths
// inside it travel as "share:sub/folder/file".
#pragma once
#include <optional>
#include <string>
#include <string_view>

#include "core/fileio.h"
#include "core/util.h"

namespace fd::files {

inline constexpr std::string_view kShareScheme = "share:";

inline bool isSharedPath(std::string_view path) { return path.starts_with(kShareScheme); }

// A junction or symbolic link, which may lead anywhere. Other reparse points, such as files
// of a synchronised cloud folder, are ordinary files.
bool isLink(const fs::path& path);

// Picture formats that the chat shows inside the conversation.
bool isPicture(const fs::path& file);
// Whether the file starts like one of those formats: a name alone must not hand a file to
// any of the picture decoders Windows happens to have.
bool pictureContent(const fs::path& file);

// Whether a folder may be shared: an existing folder on a local disk that is not a whole
// drive (or the root), and neither lies in nor contains the folders of the system, of installed
// programs or of application data (FeliDesk's own, `ownData`, included). The temporary folder
// is the one exception inside application data.
bool shareableFolder(const fs::path& folder, const fs::path& ownData);

// Turns "share:a/b" into the real path, only if it exists and really lies inside `folder`,
// wherever links and junctions on the way may point.
std::optional<fs::path> resolveShared(const fs::path& folder, std::string_view sharedPath);

// Whether an open file or folder, or an existing path, really lies inside `folder`.
bool handleInside(NativeHandle handle, const fs::path& folder);
bool pathInside(const fs::path& existing, const fs::path& folder);

}  // namespace fd::files
