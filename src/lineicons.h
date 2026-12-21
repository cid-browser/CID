#pragma once

#include <QIcon>

// CID's interface icons: thin outlines drawn in the text colour of the current palette
// (white on dark themes, black on light ones), the same on every desktop and on Windows,
// instead of the system theme's icons, which mix colours and styles.
namespace LineIcons {

enum class Kind {
    Add,
    ChevronDown,
    Back,
    Forward,
    Reload,
    Close,
    Download,
    Menu,
    Lock,
    Unlock,
    Globe,
    Puzzle,
    History,
    Bookmarks,
    Settings,
    Code,
    Incognito,
    Pause,
    Play,
    Folder,
    Trash,
    List,
    Key,
};

QIcon icon(Kind kind);

// A file type's icon, from its name: a page with a symbol (picture, film, music, archive…),
// both in the type's colour, which reads on light and dark backgrounds alike. The same on
// every system: it doesn't depend on the desktop's icon theme.
QIcon fileIcon(const QString &fileName);

} // namespace LineIcons
