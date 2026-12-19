// SPDX-License-Identifier: GPL-3.0-or-later
// In-app live profile gallery: a scrollable grid of preview cards. Clicking a
// card applies that look immediately.
#pragma once

#include "profiles.hpp"

#include <gtkmm.h>

#include <functional>
#include <string>
#include <vector>

namespace lterm {

// A small Cairo preview of a profile: paper/phosphor colours, sample text, scanlines.
Glib::RefPtr<Gdk::Pixbuf> renderProfilePreview(const Profile& p, int width, int height);

class ProfileGallery : public Gtk::Dialog {
public:
    ProfileGallery(Gtk::Window& parent, const std::string& currentId);
    void setCurrent(const std::string& id);
    void rebuild();
    const std::string& selectedId() const { return selected_; }
    int cardCount() const { return static_cast<int>(cards_.size()); }
    Gtk::Widget* cardForTest(const std::string& id);
    std::function<void(const std::string& id)> onPick;

private:
    void pick(const std::string& id);
    std::string selected_;
    Gtk::ScrolledWindow scroll_;
    Gtk::FlowBox flow_;
    std::vector<Gtk::Widget*> cards_;
};

}  // namespace lterm
