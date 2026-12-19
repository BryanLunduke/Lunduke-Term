// SPDX-License-Identifier: GPL-3.0-or-later
#include "profile_gallery.hpp"

#include "font_resolve.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace lterm {

Glib::RefPtr<Gdk::Pixbuf> renderProfilePreview(const Profile& p, int width, int height) {
    width = std::max(80, width);
    height = std::max(48, height);
    cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
    cairo_t* cr = cairo_create(surf);

    const bool paper = p.id == "teletype" || (!p.effects && p.bg.r > 180);
    const Color8 bg = p.bg;
    const Color8 fg = p.effects ? Color8{static_cast<uint8_t>(std::lround(p.fx.fontColor.r * 255)),
                                         static_cast<uint8_t>(std::lround(p.fx.fontColor.g * 255)),
                                         static_cast<uint8_t>(std::lround(p.fx.fontColor.b * 255))}
                                : p.fg;
    cairo_set_source_rgb(cr, bg.r / 255.0, bg.g / 255.0, bg.b / 255.0);
    cairo_paint(cr);

    if (paper) {
        // Tractor-feed green-bar paper.
        for (int y = 0; y < height; y += 10) {
            if ((y / 10) % 2 == 0) {
                cairo_set_source_rgba(cr, 0.55, 0.72, 0.42, 0.18);
                cairo_rectangle(cr, 0, y, width, 10);
                cairo_fill(cr);
            }
        }
    } else if (p.effects) {
        // Soft tube vignette.
        cairo_pattern_t* vig = cairo_pattern_create_radial(width / 2.0, height / 2.0, height * 0.2, width / 2.0,
                                                           height / 2.0, height * 0.75);
        cairo_pattern_add_color_stop_rgba(vig, 0.0, 0, 0, 0, 0);
        cairo_pattern_add_color_stop_rgba(vig, 1.0, 0, 0, 0, 0.45);
        cairo_set_source(cr, vig);
        cairo_paint(cr);
        cairo_pattern_destroy(vig);
        if (p.fx.rasterization) {
            cairo_set_source_rgba(cr, 0, 0, 0, 0.22);
            for (int y = 0; y < height; y += 3) {
                cairo_rectangle(cr, 0, y, width, 1);
                cairo_fill(cr);
            }
        }
    }

    const FontPick face = profileFont(p);
    cairo_select_font_face(cr, face.family.c_str(), CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, 11);
    cairo_set_source_rgb(cr, fg.r / 255.0, fg.g / 255.0, fg.b / 255.0);
    cairo_move_to(cr, 8, 18);
    cairo_show_text(cr, "lunduke@crt:~$");
    cairo_move_to(cr, 8, 34);
    cairo_show_text(cr, "ls  src  tests");
    cairo_move_to(cr, 8, 50);
    cairo_show_text(cr, "The quick brown fox");
    // Block cursor.
    cairo_rectangle(cr, 8 + 11 * 7.2, 40, 7, 12);
    cairo_fill(cr);

    cairo_destroy(cr);
    cairo_surface_flush(surf);
    auto pix = Gdk::Pixbuf::create(Gdk::COLORSPACE_RGB, true, 8, width, height);
    const int srcStride = cairo_image_surface_get_stride(surf);
    const int dstStride = pix->get_rowstride();
    const uint8_t* src = cairo_image_surface_get_data(surf);
    uint8_t* dst = pix->get_pixels();
    for (int y = 0; y < height; ++y) {
        const uint8_t* srow = src + y * srcStride;
        uint8_t* drow = dst + y * dstStride;
        for (int x = 0; x < width; ++x) {
            // Cairo ARGB32 is native-endian 0xAARRGGBB; pixbuf wants RGBA.
            const uint32_t p = reinterpret_cast<const uint32_t*>(srow)[x];
            drow[x * 4 + 0] = static_cast<uint8_t>((p >> 16) & 0xff);
            drow[x * 4 + 1] = static_cast<uint8_t>((p >> 8) & 0xff);
            drow[x * 4 + 2] = static_cast<uint8_t>(p & 0xff);
            drow[x * 4 + 3] = static_cast<uint8_t>((p >> 24) & 0xff);
        }
    }
    cairo_surface_destroy(surf);
    return pix;
}

ProfileGallery::ProfileGallery(Gtk::Window& parent, const std::string& currentId)
    : Gtk::Dialog("Profile Gallery", parent, false), selected_(currentId) {
    set_default_size(760, 560);
    set_resizable(true);
    signal_response().connect([this](int) { hide(); });
    flow_.set_selection_mode(Gtk::SELECTION_NONE);
    flow_.set_homogeneous(true);
    flow_.set_min_children_per_line(1);
    flow_.set_max_children_per_line(4);
    flow_.set_row_spacing(10);
    flow_.set_column_spacing(10);
    flow_.set_border_width(12);
    scroll_.set_policy(Gtk::POLICY_AUTOMATIC, Gtk::POLICY_AUTOMATIC);
    scroll_.set_hexpand(true);
    scroll_.set_vexpand(true);
    scroll_.set_min_content_width(160);
    scroll_.set_min_content_height(80);
    scroll_.add(flow_);
    auto* content = get_content_area();
    content->pack_start(scroll_, Gtk::PACK_EXPAND_WIDGET);
    // Close lives in a dedicated bar under the scrolled grid so it never covers a card.
    auto* bar = Gtk::manage(new Gtk::ButtonBox(Gtk::ORIENTATION_HORIZONTAL));
    bar->set_layout(Gtk::BUTTONBOX_END);
    bar->set_border_width(8);
    auto* close = Gtk::manage(new Gtk::Button("_Close", true));
    close->signal_clicked().connect([this] { response(Gtk::RESPONSE_CLOSE); });
    bar->pack_end(*close, Gtk::PACK_SHRINK);
    content->pack_start(*bar, Gtk::PACK_SHRINK);
    if (Gtk::Widget* actions = get_action_area()) actions->hide();
    rebuild();
    show_all();
    if (Gtk::Widget* actions = get_action_area()) actions->hide();
}

void ProfileGallery::setCurrent(const std::string& id) {
    selected_ = id;
    rebuild();
}

Gtk::Widget* ProfileGallery::cardForTest(const std::string& id) {
    for (Gtk::Widget* w : cards_)
        if (w && w->get_name() == id) return w;
    return nullptr;
}

void ProfileGallery::pick(const std::string& id) {
    selected_ = id;
    if (onPick) onPick(id);
    rebuild();
}

void ProfileGallery::rebuild() {
    for (auto* c : flow_.get_children()) flow_.remove(*c);
    cards_.clear();
    auto add = [&](const Profile& p) {
        auto* card = Gtk::manage(new Gtk::EventBox);
        card->set_name(p.id);
        card->set_visible_window(true);
        auto* box = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_VERTICAL, 4));
        box->set_border_width(6);
        auto* img = Gtk::manage(new Gtk::Image(renderProfilePreview(p, 168, 96)));
        auto* name = Gtk::manage(new Gtk::Label(p.label));
        name->set_line_wrap(true);
        name->set_max_width_chars(18);
        if (p.id == selected_) {
            auto ctx = card->get_style_context();
            ctx->add_class("lt-gallery-current");
            name->set_markup("<b>" + Glib::Markup::escape_text(p.label) + "</b>");
        }
        box->pack_start(*img, Gtk::PACK_SHRINK);
        box->pack_start(*name, Gtk::PACK_SHRINK);
        card->add(*box);
        const std::string id = p.id;
        card->signal_button_press_event().connect([this, id](GdkEventButton* ev) {
            if (ev->button == 1) pick(id);
            return true;
        });
        flow_.add(*card);
        cards_.push_back(card);
    };
    for (const auto& p : builtinProfiles()) add(p);
    for (const auto& p : customProfiles()) add(p);
    flow_.show_all();
}

}  // namespace lterm
