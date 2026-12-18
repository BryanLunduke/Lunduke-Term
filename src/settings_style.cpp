// SPDX-License-Identifier: GPL-3.0-or-later
#include "settings_style.hpp"

namespace lterm {

namespace {
// Modelled on Command Center's lcos-settings CSS (src/application.cpp): rounded group cards
// (box.lcos-group), bold small group titles, hairline row rules (separator.lcos-term-rule),
// bold row captions with faint help text, linked segmented buttons (.lcos-linked / .lcos-on),
// small row buttons (button.lcos-row-action) and link buttons (button.lcos-link-button).
const char* kCss = R"CSS(
dialog.lt-settings, dialog.lt-settings box { }
dialog.lt-settings scrolledwindow, dialog.lt-settings viewport { background-color: @theme_bg_color; background-image: none; }
.lt-title { font-size: 17px; font-weight: 700; color: @theme_fg_color; }
.lt-subtitle { font-size: 12px; color: alpha(@theme_fg_color, 0.72); }
box.lt-group {
  background-color: alpha(@theme_base_color, 0.7);
  background-image: none;
  border: 1px solid alpha(@theme_fg_color, 0.14);
  border-radius: 8px;
  padding: 10px 14px 12px 14px;
}
label.lt-group-title { font-weight: 700; font-size: 12.5px; color: @theme_fg_color; margin-left: 2px; margin-bottom: 2px; }
label.lt-strong { font-weight: 700; color: @theme_fg_color; }
label.lt-faint { color: alpha(@theme_fg_color, 0.64); font-size: 11.5px; }
label.lt-status { color: alpha(@theme_fg_color, 0.72); font-size: 11.5px; }
separator.lt-rule { background-color: alpha(@theme_fg_color, 0.10); background-image: none; border: none; min-height: 1px; margin: 3px 0; }
box.lt-linked button { border-radius: 0; margin-left: -1px; min-height: 26px; padding: 1px 12px; }
box.lt-linked button:first-child { border-radius: 4px 0 0 4px; margin-left: 0; }
box.lt-linked button:last-child { border-radius: 0 4px 4px 0; }
box.lt-linked button:checked { font-weight: 700; background-color: @theme_selected_bg_color; background-image: none;
  border-color: shade(@theme_selected_bg_color, 0.75); }
box.lt-linked button:checked label { color: @theme_selected_fg_color; }
button.lt-action { min-height: 26px; min-width: 0; padding: 0 12px; border-radius: 4px; border-image: none;
  border-style: solid; border-width: 1px; border-color: alpha(@theme_fg_color, 0.32);
  background-color: @theme_bg_color; background-image: none; }
button.lt-action:hover { background-color: shade(@theme_bg_color, 1.06); }
button.lt-action label { color: @theme_fg_color; }
button.lt-action:disabled label { color: alpha(@theme_fg_color, 0.4); }
button.lt-link { background-image: none; background-color: transparent; border: none; border-image: none;
  box-shadow: none; padding: 2px; min-width: 0; min-height: 0; }
button.lt-link label { color: @theme_selected_bg_color; }
button.lt-link:hover label { text-decoration-line: underline; }
dialog.lt-settings switch:focus, dialog.lt-settings combobox:focus { outline: 2px solid @theme_selected_bg_color; outline-offset: 2px; }
dialog.lt-settings notebook > header { background-color: transparent; }
)CSS";
}  // namespace

void installSettingsStyle() {
    static bool done = false;
    if (done) return;
    const auto screen = Gdk::Screen::get_default();
    if (!screen) return;
    auto css = Gtk::CssProvider::create();
    try {
        css->load_from_data(kCss);
    } catch (const Glib::Error& e) {
        std::fprintf(stderr, "lunduke-terminal: settings style: %s\n", e.what().c_str());
    }
    Gtk::StyleContext::add_provider_for_screen(screen, css, GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    done = true;
}

bool commandCenterInstalled() {
    return !Glib::find_program_in_path("lcos-settings").empty();
}

bool openCommandCenterTerminalPage(std::string* error) {
    try {
        Glib::spawn_async("", std::vector<std::string>{"lcos-settings", "--page", "terminal"},
                          Glib::SPAWN_SEARCH_PATH | Glib::SPAWN_STDOUT_TO_DEV_NULL | Glib::SPAWN_STDERR_TO_DEV_NULL);
        return true;
    } catch (const Glib::Error& e) {
        if (error) *error = e.what();
        return false;
    }
}

}  // namespace lterm
