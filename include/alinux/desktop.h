#ifndef ALINUX_DESKTOP_H
#define ALINUX_DESKTOP_H

#include "alinux/package.h"
#include "alinux/registry.h"

#include <string>

// ---------------------------------------------------------------------------
// Freedesktop (.desktop) launcher and icon integration
//
// Creates per-app desktop entries in $XDG_DATA_HOME/applications/ and extracts
// icons into $XDG_DATA_HOME/icons/alinux/ so installed Android apps show up in
// the GNOME/KDE/Wayland application menu like native Linux programs.
// ---------------------------------------------------------------------------

namespace alinux {
namespace desktop {

std::string ApplicationsDir();
std::string IconsDir();
std::string DesktopFilePath(const std::string& package_name);

// Create or update a .desktop entry for an installed app. When apk_path is
// non-empty and info.icon_entry is set, the icon is extracted from the APK.
bool InstallShortcut(const package::ApkInfo& info, const std::string& apk_path,
                     std::string* out_desktop_path = nullptr,
                     std::string* out_error = nullptr);

// Create or update a .desktop entry from a registry entry (used by sync).
bool InstallShortcutFromEntry(const registry::Entry& entry,
                              std::string* out_desktop_path = nullptr,
                              std::string* out_error = nullptr);

// Remove the .desktop entry and any extracted icon for package_name.
bool RemoveShortcut(const std::string& package_name);

}  // namespace desktop
}  // namespace alinux

#endif  // ALINUX_DESKTOP_H
