// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The CG editor window and the cg.* actions: a library of graphics (one
// .ppcg file each), ready-made kinds and a generator from a short brief,
// per-element animations in, out and loops, and the on-air CG channel (load,
// take in, take out, change a field). The window and the actions edit the
// same graphic, so the assistant can build one and the operator can finish
// it, or the other way round.
#include "cg_edit.hpp"
#include "desktop_parts.hpp"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <system_error>

namespace playplay::console {

using namespace desk;
namespace fs = std::filesystem;

namespace detail {

const char* const kCgStyles[3] = {"snappy", "smooth", "calm"};

const std::vector<CgAccent>& cg_accents() {
    static const std::vector<CgAccent> a = {
        {"red", {200, 30, 40, 255}},    {"blue", {20, 90, 200, 255}},  {"gold", {230, 170, 30, 255}},
        {"green", {20, 140, 70, 255}},  {"purple", {110, 50, 160, 255}}, {"orange", {240, 120, 20, 255}},
        {"teal", {20, 150, 150, 255}},  {"grey", {90, 95, 105, 255}},
    };
    return a;
}

CgEdit::CgEdit(std::string folder) : folder_(std::move(folder)) {
    g = *cg::preset("lower_third");
    rescan();
}

std::string CgEdit::clean(const std::string& name) {
    std::string out;
    for (char c : name) {
        const auto u = static_cast<unsigned char>(c);
        if (std::isalnum(u) || c == ' ' || c == '-' || c == '_')
            out += c;
        else if (c == ':' || c == '/' || c == '.')
            out += ' ';
    }
    while (!out.empty() && out.back() == ' ')
        out.pop_back();
    while (!out.empty() && out.front() == ' ')
        out.erase(out.begin());
    if (out.size() > 60)
        out.resize(60);
    return out.empty() ? "Graphic" : out;
}

std::string CgEdit::path_for(const std::string& name) const { return folder_ + "/" + clean(name) + ".ppcg"; }

void CgEdit::rescan() {
    names_.clear();
    std::error_code ec;
    if (folder_.empty())
        return;
    for (const auto& e : fs::directory_iterator(folder_, ec)) {
        if (!e.is_regular_file(ec) || e.path().extension() != ".ppcg")
            continue;
        names_.push_back(e.path().stem().string());
    }
    std::sort(names_.begin(), names_.end());
}

bool CgEdit::open(const std::string& name, std::string* error) {
    auto loaded = cg::load(path_for(name), error);
    if (!loaded)
        return false;
    g = std::move(*loaded);
    file = clean(name);
    unsaved = false;
    sel = 0;
    preview.reset();
    return true;
}

bool CgEdit::save(std::string* error) {
    if (folder_.empty()) {
        if (error)
            *error = "there is no graphics folder to save in";
        return false;
    }
    std::error_code ec;
    fs::create_directories(folder_, ec);
    std::string name = clean(g.name);
    // A new graphic never writes over another one of the same name.
    if (name != file) {
        const std::string base = name;
        for (int n = 2; fs::exists(path_for(name), ec) && n < 1000; ++n)
            name = base + " " + std::to_string(n);
    }
    if (!cg::save(g, path_for(name), error))
        return false;
    file = name;
    unsaved = false;
    rescan();
    return true;
}

bool CgEdit::trash(const std::string& name, std::string* error) {
    std::error_code ec;
    const fs::path from = path_for(name);
    if (!fs::exists(from, ec)) {
        if (error)
            *error = "no graphic called " + name;
        return false;
    }
    const fs::path bin = fs::path(folder_) / ".trash";
    fs::create_directories(bin, ec);
    fs::path to = bin / from.filename();
    for (int n = 2; fs::exists(to, ec) && n < 1000; ++n)
        to = bin / (from.stem().string() + " " + std::to_string(n) + ".ppcg");
    fs::rename(from, to, ec);
    if (ec) {
        if (error)
            *error = "couldn't move it to the trash: " + ec.message();
        return false;
    }
    if (file == clean(name))
        file.clear();
    rescan();
    return true;
}

void CgEdit::start(cg::Graphic graphic, std::string from) {
    g = std::move(graphic);
    file = std::move(from);
    unsaved = true;
    sel = 0;
    preview.reset();
}

cg::Phase CgEdit::preview_at(std::int64_t now_ms, double& t_ms, double& clock_ms) const {
    const double t = double(now_ms - preview_start_ms);
    clock_ms = t;
    if (!preview_loop) {
        t_ms = 0;
        return cg::Phase::On;
    }
    const double in = cg::in_ms(g), hold = 2000, out = cg::out_ms(g), rest = 700;
    double at = std::fmod(std::max(t, 0.0), in + hold + out + rest);
    if (at < in) {
        t_ms = at;
        return cg::Phase::In;
    }
    at -= in;
    if (at < hold) {
        t_ms = at;
        return cg::Phase::On;
    }
    at -= hold;
    if (at < out) {
        t_ms = at;
        return cg::Phase::Out;
    }
    t_ms = at - out;
    return cg::Phase::Off;
}

} // namespace detail

namespace {

std::int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

ActionParam P(std::string name, std::string type, std::string help, bool required = false,
              std::vector<std::string> choices = {}) {
    return ActionParam{std::move(name), std::move(type), std::move(help), required, std::move(choices)};
}

const gfx::Colour kSwatches[] = {
    {255, 255, 255, 255}, {20, 20, 20, 255}, {10, 25, 70, 235},  {200, 30, 40, 255}, {20, 90, 200, 255},
    {20, 140, 70, 255},   {230, 170, 30, 255}, {90, 95, 105, 255}, {0, 0, 0, 160},    {0, 0, 0, 0},
};

gfx::Colour next_swatch(gfx::Colour c) {
    const std::size_t n = sizeof kSwatches / sizeof kSwatches[0];
    for (std::size_t i = 0; i < n; ++i) {
        const auto& s = kSwatches[i];
        if (s.r == c.r && s.g == c.g && s.b == c.b && s.a == c.a)
            return kSwatches[(i + 1) % n];
    }
    return kSwatches[0];
}

int step(int v, int by, int lo, int hi) { return std::clamp(v + by, lo, hi); }

} // namespace

void Desktop::cg_fields() {
    auto& E = *cg_;
    fields_[CgName] = E.g.name;
    fields_[CgText] = E.sel < E.g.elements.size() ? E.g.elements[E.sel].text : std::string();
    edited_[CgName] = edited_[CgText] = false;
}

void Desktop::cg_click(std::uint32_t what) {
    auto& E = *cg_;
    auto& els = E.g.elements;
    cg::Element* el = E.sel < els.size() ? &els[E.sel] : nullptr;
    std::string err;
    const auto kinds = cg::presets();
    auto anim_step = [&](cg::Anim& a, std::uint32_t k) {
        switch (k) {
        case 0: a.move = cg::next(a.move); break;
        case 1: a.ease = cg::next(a.ease); break;
        case 2: a.duration_ms = step(a.duration_ms, -100, 0, 10000); break;
        case 3: a.duration_ms = step(a.duration_ms, 100, 0, 10000); break;
        case 4: a.delay_ms = step(a.delay_ms, -100, 0, 10000); break;
        case 5: a.delay_ms = step(a.delay_ms, 100, 0, 10000); break;
        default: return;
        }
        E.changed();
    };
    if (what >= 100 && what < 200) {
        const std::size_t i = what - 100;
        if (i < E.names().size()) {
            if (E.open(E.names()[i], &err)) {
                E.status = "Opened " + E.g.name;
                E.preview_start_ms = now_ms();
                cg_fields();
            } else {
                E.status = err;
            }
        }
        return;
    }
    if (what >= 200 && what < 300) {
        if (what - 200 < els.size()) {
            E.sel = what - 200;
            cg_fields();
        }
        return;
    }
    if (what >= 300 && what < 306 && el) {
        anim_step(el->in, what - 300);
        E.preview_start_ms = now_ms();
        E.preview_loop = true;
        return;
    }
    if (what >= 310 && what < 316 && el) {
        anim_step(el->out, what - 310);
        E.preview_start_ms = now_ms();
        E.preview_loop = true;
        return;
    }
    switch (what) {
    case 1: { // New, from the picked kind
        E.start(*cg::preset(kinds[E.kind % kinds.size()]));
        E.preview_start_ms = now_ms();
        E.status = "New " + E.g.name + ". Change it, then Save.";
        cg_fields();
        break;
    }
    case 2:
        E.kind = (E.kind + 1) % kinds.size();
        break;
    case 3: { // Generate from the brief
        cg::Brief b;
        b.kind = kinds[E.kind % kinds.size()];
        b.title = fields_[CgTitle];
        b.subtitle = fields_[CgSubtitle];
        b.accent = detail::cg_accents()[E.accent % detail::cg_accents().size()].c;
        b.style = detail::kCgStyles[E.style % 3];
        E.start(cg::generate(b));
        E.preview_start_ms = now_ms();
        E.status = "Made " + E.g.name + ". Change it, then Save.";
        cg_fields();
        break;
    }
    case 4:
        E.style = (E.style + 1) % 3;
        break;
    case 5:
        E.accent = (E.accent + 1) % detail::cg_accents().size();
        break;
    case 6:
        if (edited_[CgName] && !fields_[CgName].empty())
            E.g.name = fields_[CgName].substr(0, 80);
        E.status = E.save(&err) ? "Saved as " + E.file : err;
        cg_fields();
        break;
    case 7: { // Duplicate
        cg::Graphic copy = E.g;
        copy.name = E.g.name.substr(0, 70) + " copy";
        E.start(std::move(copy));
        E.status = "A copy. Save it to keep it.";
        cg_fields();
        break;
    }
    case 8:
        if (E.file.empty()) {
            E.status = "This graphic isn't saved, so there is nothing to put in the trash";
        } else {
            const std::string n = E.file;
            E.status = E.trash(n, &err) ? n + " is in the graphics trash" : err;
        }
        break;
    case 9:
        E.preview_loop = !E.preview_loop;
        E.preview_start_ms = now_ms();
        break;
    case 10:
        out_.push_back({Op::CgLoad, 0, json::dump(cg::to_json(E.g)), {}});
        E.status = "Sent " + E.g.name + " to the CG channel. Take it in when ready.";
        break;
    case 11:
        if (st_.cg_name != E.g.name)
            out_.push_back({Op::CgLoad, 0, json::dump(cg::to_json(E.g)), {}});
        out_.push_back({Op::CgIn, 0, {}, {}});
        E.status = E.g.name + " going in";
        break;
    case 12:
        out_.push_back({Op::CgOut, 0, {}, {}});
        E.status = "Going out";
        break;
    case 320:
        if (el) {
            el->loop.kind = cg::next(el->loop.kind);
            E.changed();
            E.preview_loop = false;
            E.preview_start_ms = now_ms();
        }
        break;
    case 321:
    case 322:
        if (el) {
            el->loop.period_ms = step(el->loop.period_ms, what == 321 ? -500 : 500, 200, 120000);
            E.changed();
        }
        break;
    case 323:
    case 324:
        if (el) {
            el->loop.amount = std::clamp(el->loop.amount + (what == 323 ? -0.05 : 0.05), 0.0, 1.0);
            E.changed();
        }
        break;
    case 330: case 331: case 332: case 333: case 334: case 335: case 336: case 337:
        if (el) {
            const int by = (what % 2) ? 10 : -10;
            switch (what) {
            case 330: case 331: el->x = step(el->x, by, -20000, 20000); break;
            case 332: case 333: el->y = step(el->y, by, -20000, 20000); break;
            case 334: case 335: el->w = step(el->w, by, 0, 20000); break;
            default: el->h = step(el->h, by, 0, 20000); break;
            }
            E.changed();
        }
        break;
    case 338:
        if (el) {
            el->fill = next_swatch(el->fill);
            E.changed();
        }
        break;
    case 339:
        if (el) {
            el->colour = next_swatch(el->colour);
            E.changed();
        }
        break;
    case 340:
    case 341:
        if (el) {
            el->size = step(el->size, what == 340 ? -4 : 4, 4, 1000);
            E.changed();
        }
        break;
    case 342:
        if (el) {
            el->align = static_cast<cg::Element::Align>((static_cast<int>(el->align) + 1) % 3);
            E.changed();
        }
        break;
    case 350:
    case 351:
        E.g.hold_ms = step(E.g.hold_ms, what == 350 ? -1000 : 1000, 0, 3600000);
        E.changed();
        break;
    case 352: {
        static const int kCounts[] = {0, 1, 2, 3, 5, -1};
        std::size_t i = 0;
        while (i < 6 && kCounts[i] != E.g.repeat.count)
            ++i;
        E.g.repeat.count = kCounts[(i + 1) % 6];
        E.changed();
        break;
    }
    case 353:
    case 354:
        E.g.repeat.gap_ms = step(E.g.repeat.gap_ms, what == 353 ? -1000 : 1000, 0, 3600000);
        E.changed();
        break;
    case 360: { // set a field (and on air, if this graphic is there)
        const std::string k = fields_[CgFieldName];
        if (k.empty()) {
            E.status = "Type the field's name first, such as name or title";
            break;
        }
        E.g.fields[k] = fields_[CgFieldValue];
        E.changed();
        if (st_.cg_name == E.g.name)
            out_.push_back({Op::CgField, 0, k, fields_[CgFieldValue]});
        E.status = "Set " + k;
        edited_[CgFieldName] = edited_[CgFieldValue] = false;
        break;
    }
    case 370:
        E.top = E.top >= 5 ? E.top - 5 : 0;
        break;
    case 371:
        if (E.top + 5 < E.names().size())
            E.top += 5;
        break;
    case 380:
        if (el && E.sel > 0) {
            std::swap(els[E.sel], els[E.sel - 1]);
            --E.sel;
            E.changed();
        }
        break;
    case 381:
        if (el && E.sel + 1 < els.size()) {
            std::swap(els[E.sel], els[E.sel + 1]);
            ++E.sel;
            E.changed();
        }
        break;
    case 382:
        if (el) {
            els.erase(els.begin() + std::ptrdiff_t(E.sel));
            if (E.sel > 0 && E.sel >= els.size())
                --E.sel;
            E.changed();
            cg_fields();
        }
        break;
    case 383:
    case 384:
        if (els.size() < 64) {
            cg::Element e;
            e.kind = what == 383 ? cg::Element::Kind::Box : cg::Element::Kind::Text;
            e.name = what == 383 ? "box" : "text";
            e.x = E.g.width / 4;
            e.y = E.g.height / 2;
            e.w = E.g.width / 2;
            e.h = E.g.height / 10;
            e.fill = what == 383 ? gfx::Colour{10, 25, 70, 235} : gfx::Colour{0, 0, 0, 0};
            e.text = what == 384 ? "New text" : "";
            e.size = E.g.height / 20;
            e.in = {cg::Move::Fade, 0, 300, cg::Ease::Out, 0};
            e.out = {cg::Move::Fade, 0, 200, cg::Ease::In, 0};
            els.push_back(e);
            E.sel = els.size() - 1;
            E.changed();
            cg_fields();
        }
        break;
    default:
        break;
    }
}

void Desktop::cg_submit(int field) {
    auto& E = *cg_;
    switch (field) {
    case CgName:
        if (!fields_[CgName].empty()) {
            E.g.name = fields_[CgName].substr(0, 80);
            E.changed();
        }
        break;
    case CgText:
        if (E.sel < E.g.elements.size()) {
            E.g.elements[E.sel].text = fields_[CgText].substr(0, 2000);
            E.changed();
        }
        break;
    case CgFieldName:
    case CgFieldValue:
        cg_click(360);
        break;
    case CgTitle:
    case CgSubtitle:
        cg_click(3);
        break;
    default:
        break;
    }
    edited_[std::size_t(field)] = false;
}

void Desktop::register_cg_actions() {
    Actions& A = *act_;
    using R = ActionResult;
    auto kinds_text = [] {
        std::string s;
        for (const auto& k : cg::presets())
            s += (s.empty() ? "" : ", ") + k;
        return s;
    };
    auto graphic_from = [this](const json::Value& a, std::string& err) -> std::optional<cg::Graphic> {
        if (const auto* gv = a.find("graphic"))
            return cg::from_json(*gv, &err);
        const std::string name = a["name"].str();
        if (name.empty())
            return cg_->g;
        auto g = cg::load(cg_->path_for(name), &err);
        if (!g)
            err = "no graphic called " + name + " in the library";
        return g;
    };

    A.add({"cg.presets", "The ready-made graphic kinds (" + kinds_text() + "), the moves, eases and loops.",
           Risk::Read, {}},
          [](const json::Value&) {
              json::Value o = json::Value::object();
              auto& k = o["kinds"] = json::Value::array();
              for (const auto& s : cg::presets())
                  k.push(json::Value(s));
              auto& m = o["moves"] = json::Value::array();
              for (int i = 0; i < 12; ++i)
                  m.push(json::Value(cg::name_of(static_cast<cg::Move>(i))));
              auto& e = o["eases"] = json::Value::array();
              for (int i = 0; i < 5; ++i)
                  e.push(json::Value(cg::name_of(static_cast<cg::Ease>(i))));
              auto& l = o["loops"] = json::Value::array();
              for (int i = 0; i < 6; ++i)
                  l.push(json::Value(cg::name_of(static_cast<cg::LoopKind>(i))));
              return R::done(std::move(o));
          });

    A.add({"cg.list", "The graphics library, the graphic open in the CG editor and what is on the CG channel.",
           Risk::Read, {}},
          [this](const json::Value&) {
              cg_->rescan();
              json::Value o = json::Value::object();
              auto& lib = o["library"] = json::Value::array();
              for (const auto& n : cg_->names())
                  lib.push(json::Value(n));
              o["editing"] = cg_->g.name;
              o["unsaved"] = cg_->unsaved;
              o["on_air"] = st_.cg_name;
              o["phase"] = st_.cg_phase.empty() ? std::string("off") : st_.cg_phase;
              return R::done(std::move(o));
          });

    A.add({"cg.get", "A graphic as JSON: from the library by name, or the one open in the CG editor.", Risk::Read,
           {P("name", "string", "a library graphic; leave out for the one being edited")}},
          [graphic_from](const json::Value& a) {
              std::string err;
              auto g = graphic_from(a, err);
              if (!g)
                  return R::fail(err);
              return R::done(cg::to_json(*g));
          });

    A.add({"cg.generate",
           "Make a graphic from a brief and open it in the CG editor. Kinds: " + kinds_text() +
               ". It is not saved until cg.save.",
           Risk::Change,
           {P("kind", "string", "the ready-made kind to start from", true, cg::presets()),
            P("title", "string", "the main words (a name, a headline)"),
            P("subtitle", "string", "the second line (a title, a place)"),
            P("accent", "string", "a colour: #rrggbb or a name such as red, blue, gold"),
            P("position", "string", "where it goes", false, {"bottom", "top", "left", "right"}),
            P("style", "string", "how fast it moves", false, {"snappy", "smooth", "calm"}),
            P("loop", "boolean", "give it a gentle loop while on air")}},
          [this](const json::Value& a) {
              cg::Brief b;
              b.kind = a["kind"].str("lower_third");
              if (!cg::preset(b.kind))
                  return R::fail("no kind called " + b.kind);
              b.title = a["title"].str().substr(0, 200);
              b.subtitle = a["subtitle"].str().substr(0, 200);
              if (a.find("accent")) {
                  auto c = cg::colour_named(a["accent"].str());
                  if (!c)
                      return R::fail("not a colour: " + a["accent"].str());
                  b.accent = *c;
              }
              b.position = a["position"].str();
              b.style = a["style"].str("smooth");
              b.loop = a["loop"].as_bool(false);
              cg_->start(cg::generate(b));
              cg_->preview_start_ms = now_ms();
              cg_->status = "Made " + cg_->g.name + " (asked for by the command layer)";
              cg_fields();
              return R::done(cg::to_json(cg_->g));
          });

    A.add({"cg.save",
           "Save a graphic to the library: the one open in the CG editor, or one given as JSON (the shape cg.get "
           "returns), which then opens in the editor. A new name never writes over another graphic.",
           Risk::Change, {P("graphic", "object", "a whole graphic; leave out to save the one being edited")}},
          [this](const json::Value& a) {
              if (const auto* gv = a.find("graphic")) {
                  std::string err;
                  auto g = cg::from_json(*gv, &err);
                  if (!g)
                      return R::fail(err);
                  cg_->start(std::move(*g));
              }
              std::string err;
              if (!cg_->save(&err))
                  return R::fail(err);
              cg_->status = "Saved as " + cg_->file;
              cg_fields();
              json::Value o = json::Value::object();
              o["saved_as"] = cg_->file;
              return R::done(std::move(o));
          });

    A.add({"cg.take_in",
           "Put a graphic on the CG channel and take it in (its in animations play). Name a library graphic, give "
           "one as JSON, or leave both out for the one open in the editor.",
           Risk::OnAir,
           {P("name", "string", "a library graphic"), P("graphic", "object", "a whole graphic")}},
          [this, graphic_from](const json::Value& a) {
              std::string err;
              auto g = graphic_from(a, err);
              if (!g)
                  return R::fail(err);
              out_.push_back({Op::CgLoad, 0, json::dump(cg::to_json(*g)), {}});
              out_.push_back({Op::CgIn, 0, {}, {}});
              return R::done();
          });

    A.add({"cg.take_out", "Take the CG channel's graphic out (its out animations play).", Risk::OnAir, {}},
          [this](const json::Value&) {
              out_.push_back({Op::CgOut, 0, {}, {}});
              return R::done();
          });

    A.add({"cg.set_field", "Change a field of the graphic on the CG channel, such as name, title or headline.",
           Risk::OnAir,
           {P("field", "string", "the field's name", true), P("value", "string", "what it now says", true)}},
          [this](const json::Value& a) {
              const std::string f = a["field"].str();
              if (f.empty() || f.size() > 60)
                  return R::fail("a field needs a name");
              out_.push_back({Op::CgField, 0, f, a["value"].str().substr(0, 2000)});
              return R::done();
          });
}

} // namespace playplay::console
