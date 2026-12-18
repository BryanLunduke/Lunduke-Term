// SPDX-License-Identifier: GPL-3.0-or-later
// Restyled settings dialog (Option 3): the Command Center look for Lunduke Terminal's own
// settings dialog, the "More settings in Command Center..." link, and live reload of
// settings.ini / profiles/ changed by another program (Command Center, another window).
#pragma once

#include <gtkmm.h>

#include <string>

namespace lterm {

// Installs the settings dialog CSS for the default screen (once). Every colour comes from the
// GTK theme (@theme_*), so it follows LCOS's theme and plain light or dark themes.
void installSettingsStyle();

// True when lcos-settings (Command Center) is installed, i.e. found on PATH.
bool commandCenterInstalled();
// Starts "lcos-settings --page terminal" without waiting for it. False if it could not start.
bool openCommandCenterTerminalPage(std::string* error = nullptr);

}  // namespace lterm
