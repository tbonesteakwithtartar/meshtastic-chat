#include "meshtastic_chat.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <cstring>
#include <string>

namespace esphome {
namespace meshtastic_chat {

using tessera::Font;
using tessera::Tone;
namespace tui = tessera::ui;

static const char *const QUICK_IDS[QUICK] = {"q1", "q2", "q3"};
static const char *const PARTS[] = {"p1", "p2", "p3", "p4", "p5"};

// Copies a text into a fixed place, and never cuts a character in half.
template <size_t N> static void copy(char (&to)[N], const std::string &from) {
  size_t n = from.size() < N - 1 ? from.size() : N - 1;
  if (n < from.size()) {
    while (n > 0 && (static_cast<unsigned char>(from[n]) & 0xC0) == 0x80)
      n--;
  }
  memcpy(to, from.data(), n);
  to[n] = 0;
}

// Home Assistant may hand a template result such as "73" over as a number.
static std::string as_text(JsonVariantConst value) {
  if (value.isNull())
    return "";
  if (value.is<const char *>())
    return value.as<const char *>();
  std::string out;
  serializeJson(value, out);
  return out;
}

// ---- What the screen knows ----------------------------------------------------------------------------------

static bool valid_key(const std::string &key) {
  if (key.size() < 2 || key.size() > 11 || (key[0] != 'c' && key[0] != 'n'))
    return false;
  for (size_t i = 1; i < key.size(); i++) {
    if (key[i] < '0' || key[i] > '9')
      return false;
  }
  return true;
}

// "n1127918844" as the mesh writes a node: "!4338d2fc".
static std::string node_label(const char *key) {
  char out[16];
  snprintf(out, sizeof out, "!%08lx", strtoul(key + 1, nullptr, 10));
  return out;
}

static Conversation *find(Store &s, const char *key) {
  for (Conversation &c : s.conversations) {
    if (c.used && strcmp(c.key, key) == 0)
      return &c;
  }
  return nullptr;
}

static const Entry *entry_of(const Store &s, const char *key) {
  for (int i = 0; i < s.directory_count; i++) {
    if (strcmp(s.directory[i].key, key) == 0)
      return &s.directory[i];
  }
  return nullptr;
}

// The chat with this key; a new one when there is none yet, which makes the quietest chat make way when all are in
// use. Never the chat that is open on the card.
static Conversation *obtain(Store &s, const char *key, const std::string &name) {
  Conversation *found = find(s, key);
  if (found != nullptr)
    return found;
  Conversation *pick = nullptr;
  for (Conversation &c : s.conversations) {
    if (!c.used) {
      pick = &c;
      break;
    }
    if (strcmp(c.key, s.viewing) == 0)
      continue;
    if (pick == nullptr || c.last < pick->last)
      pick = &c;
  }
  if (pick == nullptr)
    return nullptr;
  memset(pick, 0, sizeof *pick);
  pick->used = true;
  snprintf(pick->key, sizeof pick->key, "%s", key);
  copy(pick->name, name);
  pick->last = ++s.clock;
  return pick;
}

static void add_message(Store &s, const std::string &key, const std::string &sender, const std::string &text) {
  const bool mine = sender.empty();  // Home Assistant leaves the sender empty for what you sent yourself
  const bool direct = key[0] == 'n';
  Conversation *c = obtain(s, key.c_str(), (direct && !mine) ? sender : std::string());
  if (c == nullptr)
    return;
  if (direct && !mine)
    copy(c->name, sender);
  if (c->count == HISTORY) {
    memmove(&c->history[0], &c->history[1], sizeof(Message) * (HISTORY - 1));
    c->count--;
  }
  Message &m = c->history[c->count++];
  copy(m.sender, sender);
  copy(m.text, text);
  m.at = tessera::epoch();
  m.mine = mine;
  c->last = ++s.clock;
  if (!mine && strcmp(s.viewing, c->key) != 0 && c->unread < 99)
    c->unread++;
}

static void read_message(Store &s, JsonObjectConst e) {
  s.saw_messages = true;
  s.too_large = as_text(e["wait"]) == "too_large";
  if (s.too_large)
    return;
  const std::string stamp = as_text(e["state"]);
  if (stamp.empty() || stamp == "unknown" || stamp == "unavailable" || stamp == s.stamp)
    return;
  JsonObjectConst attributes = e["attributes"];
  const std::string key = as_text(attributes["key"]);
  if (!valid_key(key))
    return;
  std::string text;
  for (const char *part_key : PARTS) {
    const std::string part = as_text(attributes[part_key]);
    if (part.empty())
      continue;
    if (!text.empty())
      text += ' ';
    text += part;
  }
  if (text.empty())
    return;
  copy(s.stamp, stamp);
  add_message(s, key, as_text(attributes["sender"]), text);
}

static void read_directory(Store &s, JsonObjectConst e) {
  s.saw_nodes = true;
  if (as_text(e["wait"]) == "too_large")
    return;  // keep the list it has
  JsonArrayConst entries = e["attributes"]["entries"].as<JsonArrayConst>();
  if (entries.isNull())
    return;
  int n = 0;
  for (JsonVariantConst item : entries) {
    if (n == DIRECTORY)
      break;
    const std::string line = as_text(item);
    const size_t bar = line.find('|');
    if (bar == std::string::npos || bar == 0)
      continue;
    const std::string key = line.substr(0, bar);
    if (!valid_key(key))
      continue;
    Entry &d = s.directory[n++];
    copy(d.key, key);
    copy(d.label, line.substr(bar + 1));
  }
  s.directory_count = n;
}

static void ingest(Store &s, JsonObjectConst data) {
  JsonObjectConst entities = data["entities"];
  if (entities.isNull())
    return;
  JsonObjectConst nodes = entities["nodes"];
  if (!nodes.isNull())
    read_directory(s, nodes);
  JsonObjectConst messages = entities["messages"];
  if (!messages.isNull())
    read_message(s, messages);
}

static std::string who_of(MeshtasticChat *plugin, const Message &m) {
  return m.mine ? std::string(plugin->text("me")) : std::string(m.sender);
}

static std::string line_of(MeshtasticChat *plugin, const Message &m) { return who_of(plugin, m) + ": " + m.text; }

static std::string name_of(MeshtasticChat *plugin, const Store &s, const Conversation &c) {
  const Entry *e = entry_of(s, c.key);
  if (e != nullptr && e->label[0])
    return e->label;
  if (c.name[0])
    return c.name;
  if (c.key[0] == 'c')
    return tessera::format(plugin->text("channel"), atol(c.key + 1));
  return node_label(c.key);
}

static std::string describe(MeshtasticChat *plugin, const Entry &e) {
  if (e.key[0] == 'c')
    return tessera::format(plugin->text("channel"), atol(e.key + 1));
  return node_label(e.key);
}

// The time of a message as a chat app writes it: the clock today, the day before that.
static std::string when(uint32_t at) {
  if (at == 0)
    return "";
  return tessera::days_from_today(at) == 0 ? tessera::clock_text(at) : tessera::date_text(at);
}

// How wide and how many lines a text takes in Font::BODY when it wraps at `limit` pixels, as a label wraps it:
// at spaces, and a word longer than a line over several.
static void measure(const char *text, int limit, int &width, int &lines, int &last) {
  const std::string s = text;
  const int space = tui::text_width(" ", Font::BODY);
  width = 0;
  lines = 1;
  int cur = 0;
  size_t i = 0;
  while (i <= s.size()) {
    size_t j = s.find(' ', i);
    if (j == std::string::npos)
      j = s.size();
    if (j > i) {
      int ww = tui::text_width(s.substr(i, j - i), Font::BODY);
      if (cur > 0 && cur + space + ww <= limit) {
        cur += space + ww;
      } else {
        if (cur > 0) {
          width = std::max(width, cur);
          lines++;
        }
        while (ww > limit) {
          lines++;
          width = limit;
          ww -= limit;
        }
        cur = ww;
      }
    }
    i = j + 1;
  }
  width = std::min(limit, std::max(width, cur));
  last = std::min(limit, cur);
}

// ---- The look -----------------------------------------------------------------------------------------------
// The look of a phone's messages app: blue bubbles for you, grey for the others, on the plain card; grey avatars
// with white initials; a segmented control for the tabs; a keyboard of white keys on a grey tray. Every colour is a
// role of the screen's look, or two of them mixed, so it follows light and dark.

static bool light_look() {
  const lv_color_t c = tui::card_color();
  return c.red + c.green + c.blue > 384;
}

// The ink of the look mixed into the card: `share` of 255 is ink. Greys that stay greys in light and dark.
static lv_color_t grey(uint8_t light_share, uint8_t dark_share) {
  return lv_color_mix(tui::color(theme::INK), tui::card_color(), light_look() ? light_share : dark_share);
}

static void flat(lv_obj_t *o, lv_color_t c) {
  lv_obj_set_style_bg_color(o, c, 0);
  lv_obj_set_style_bg_grad_dir(o, LV_GRAD_DIR_NONE, 0);
}

static void sheen(lv_obj_t *o, lv_color_t top, lv_color_t bottom) {
  lv_obj_set_style_bg_color(o, top, 0);
  lv_obj_set_style_bg_grad_color(o, bottom, 0);
  lv_obj_set_style_bg_grad_dir(o, LV_GRAD_DIR_VER, 0);
}

static void edge(lv_obj_t *o, int width, lv_color_t c, lv_border_side_t side = LV_BORDER_SIDE_FULL) {
  lv_obj_set_style_border_width(o, width, 0);
  lv_obj_set_style_border_color(o, c, 0);
  lv_obj_set_style_border_opa(o, LV_OPA_COVER, 0);
  lv_obj_set_style_border_side(o, side, 0);
}

static void round(lv_obj_t *o) { lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0); }

// A contact's avatar: a grey disc, lighter at the top, with white initials, as a phone draws one without a photo.
static void paint_avatar(lv_obj_t *disc) { sheen(disc, grey(84, 150), grey(132, 96)); }

// "Anna" A, "Harbour master" HM, "!3b9ac9ff" 3B, a channel #.
static std::string initials(const std::string &name, bool channel) {
  if (channel)
    return "#";
  if (name.empty())
    return "?";
  if (name[0] == '!') {
    std::string s = name.substr(1, 2);
    for (char &c : s)
      c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
    return s;
  }
  std::string out;
  int letters = 0;
  bool start = true;
  for (size_t i = 0; i < name.size() && letters < 2;) {
    const unsigned char c = name[i];
    const size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : 4;
    if (c == ' ') {
      start = true;
    } else if (start) {
      out += c < 0x80 ? std::string(1, static_cast<char>(toupper(c))) : name.substr(i, len);
      letters++;
      start = false;
    }
    i += len;
  }
  return out.empty() ? "?" : out;
}

// ---- The tile -----------------------------------------------------------------------------------------------
// The newest chat as a phone's notification: its avatar and name, a blue badge with what is unread, the last
// message, and its time.

class InboxTile : public tessera::Tile {
 public:
  explicit InboxTile(MeshtasticChat *plugin) : plugin_(plugin) {}

  void create(const tessera::TileContext &c) override {
    tile_ = c.tile;
    copy(name_, c.name);
    store_ = plugin_->store(c.tile);
    for (int i = 0; i < QUICK; i++)
      copy(store_->quick[i], std::string(c.options[QUICK_IDS[i]] | ""));

    const int gap = tui::mm(1);
    const int title_h = tui::line_height(Font::TITLE);
    const int body_h = tui::line_height(Font::BODY);
    const int av = std::min(title_h + gap * 3, c.height / 3);
    const int badge_w = tui::text_width("99", Font::BODY) + gap * 4;

    avatar_ = tui::block(c.parent, theme::CARD);
    lv_obj_set_pos(avatar_, 0, 0);
    lv_obj_set_size(avatar_, av, av);
    round(avatar_);
    letters_ = tui::label(c.parent, Font::TITLE, theme::INSTRUMENT_INK);
    lv_obj_set_pos(letters_, 0, (av - title_h) / 2);
    lv_obj_set_width(letters_, av);
    lv_obj_set_style_text_align(letters_, LV_TEXT_ALIGN_CENTER, 0);

    title_ = tui::label(c.parent, Font::TITLE, theme::INK);
    lv_obj_set_pos(title_, av + gap * 2, (av - title_h) / 2);
    lv_obj_set_width(title_, c.width - av - gap * 3 - badge_w);

    badge_ = tui::block(c.parent, theme::ACCENT);
    lv_obj_set_pos(badge_, c.width - badge_w, (av - body_h) / 2);
    lv_obj_set_size(badge_, badge_w, body_h);
    round(badge_);
    count_ = tui::label(c.parent, Font::BODY, theme::ON_ACCENT);
    lv_obj_set_pos(count_, c.width - badge_w, (av - body_h) / 2);
    lv_obj_set_width(count_, badge_w);
    lv_obj_set_style_text_align(count_, LV_TEXT_ALIGN_CENTER, 0);

    body_ = tui::text(c.parent, Font::BODY, theme::INK_SOFT);
    lv_obj_set_pos(body_, 0, av + gap * 2);
    lv_obj_set_size(body_, c.width, std::max(body_h, c.height - av - gap * 2 - body_h));
    hint_ = tui::label(c.parent, Font::BODY, theme::MUTED);
    lv_obj_set_pos(hint_, 0, c.height - body_h);
    lv_obj_set_width(hint_, c.width);
    lv_obj_set_style_text_align(hint_, LV_TEXT_ALIGN_RIGHT, 0);
    paint_avatar(avatar_);
    refresh();
  }

  void on_state(JsonObjectConst data) override {
    ingest(*store_, data);
    refresh();
  }

  void on_tick(uint32_t) override { refresh(); }

  void on_theme() override {
    tui::set_color(title_, theme::INK);
    tui::set_color(body_, theme::INK_SOFT);
    tui::set_color(hint_, theme::MUTED);
    tui::set_color(letters_, theme::INSTRUMENT_INK);
    tui::set_color(count_, theme::ON_ACCENT);
    tui::set_fill(badge_, Tone::NORMAL, theme::ACCENT);
    paint_avatar(avatar_);
  }

  void on_tap() override {
    tessera::open_card(plugin_->plugin_id(), "chat", "", tile_, name_[0] ? name_ : plugin_->text("title"));
  }

 private:
  void refresh() {
    const Conversation *latest = nullptr;
    int unread = 0;
    for (const Conversation &c : store_->conversations) {
      if (!c.used)
        continue;
      unread += c.unread;
      if (c.count > 0 && (latest == nullptr || c.last > latest->last))
        latest = &c;
    }
    std::string title = name_[0] ? name_ : plugin_->text("title");
    std::string body = plugin_->text(store_->saw_messages ? "empty" : "none");
    std::string hint = plugin_->text("open");
    std::string letters = "M";
    if (store_->too_large)
      body = plugin_->text("too_large");
    if (latest != nullptr) {
      title = name_of(plugin_, *store_, *latest);
      const Message &m = latest->history[latest->count - 1];
      body = line_of(plugin_, m);
      letters = initials(title, latest->key[0] == 'c');
      const std::string time = when(m.at);
      if (!time.empty())
        hint = time;
    }
    tui::set_text(title_, title);
    tui::set_text(body_, body);
    tui::set_text(hint_, hint);
    tui::set_text(letters_, letters);
    tui::set_text(count_, unread > 0 ? std::to_string(unread) : std::string());
    for (lv_obj_t *o : {badge_, count_}) {
      if (unread > 0)
        lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
      else
        lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    }
  }

  MeshtasticChat *plugin_;
  Store *store_{nullptr};
  char name_[48]{};
  int tile_{-1};
  lv_obj_t *avatar_{nullptr}, *letters_{nullptr}, *title_{nullptr}, *badge_{nullptr}, *count_{nullptr};
  lv_obj_t *body_{nullptr}, *hint_{nullptr};
};

// ---- The card ---------------------------------------------------------------------------------------------
//
// A segmented control at the top (Chats, Nodes, the open chat; the one you are on raised, in bold), and under it:
//   the chats or the nodes, as a phone's message list: avatar, name, time, last message, a blue dot while unread;
//   a chat: blue bubbles for you and grey for the others, with the quick replies under them as chips;
//   the same chat with a phone's keyboard along the bottom of the glass, and the line you type above it.

class ChatCard : public tessera::Card {
 public:
  explicit ChatCard(MeshtasticChat *plugin) : plugin_(plugin) {}

  ~ChatCard() override {
    if (store_ != nullptr)
      store_->viewing[0] = 0;
  }

  void open(const tessera::CardContext &c) override {
    parent_ = c.parent;
    width_ = c.width;
    height_ = c.height;
    store_ = plugin_->store(c.tile);
    store_->viewing[0] = 0;
    gap_ = tui::mm(1);
    pad_ = std::max(2, gap_ * 3 / 2);
    edge_ = std::max(1, tui::px(1));
    body_h_ = tui::line_height(Font::BODY);
    key_line_ = tui::line_height(Font::BODY_LARGE);
    tab_h_ = std::max(tui::mm(8), tui::line_height(Font::TITLE) + gap_ * 2);
    top_ = tab_h_ + gap_ * 2;
    bar_h_ = std::max(tui::mm(8), key_line_ + gap_ * 2);
    compact_ = !tui::large();
    chevron_ = tui::covers(" ›", Font::BODY) ? " ›" : "";
    dots_ = tui::covers("●○", Font::BODY);
    build_tabs();
    build_rows();
    build_pager();
    build_chat();
    build_keyboard();
    show(LIST);
  }

  void on_state(JsonObjectConst data) override {
    ingest(*store_, data);
    render();
  }

  void on_tick(uint32_t) override {
    if (feedback_ticks_ > 0)
      feedback_ticks_--;
    render();
  }

  void on_theme() override {
    for (size_t i = 0; i < parts_.size(); i++)
      apply(parts_.data()[i]);
    laid_ = -1;  // the bubbles take their colours again
    render();
  }

  // Letters, delete and the page keys may follow each other at once; anything that sends may not. Plugin API 0.31
  // asks this (Card::tap_repeats); on an older core it is never called, and a second tap within 600 ms is a bounce.
  // No `override`, so the plugin also builds on a core without it.
  bool tap_repeats() {
    const Button *b = hit(tessera::tap_point());
    return b != nullptr && (b->action == KEY || b->action == BACKSPACE || b->action == UP || b->action == DOWN);
  }

  void on_tap() override {
    const Button *b = hit(tessera::tap_point());
    if (b == nullptr)
      return;
    switch (b->action) {
      case TAB:
        if (b->index == 0)
          show(LIST);
        else if (b->index == 1)
          show(NODES);
        else if (chat() != nullptr)
          enter(chat()->key);
        break;
      case OPEN_ROW:
        open_row(b->index);
        break;
      case UP:
        if (page() > 0)
          page()--;
        break;
      case DOWN:
        page()++;  // render keeps the page in range
        break;
      case QUICK_REPLY:
        send(store_->quick[b->index]);
        break;
      case TYPE:
        show(KEYBOARD);
        break;
      case KEY:
        append((numbers_ ? NUMBERS : LETTERS)[b->index]);
        break;
      case SPACE:
        append(' ');
        break;
      case BACKSPACE: {
        const size_t n = strlen(store_->draft);
        if (n > 0)
          store_->draft[n - 1] = 0;
        break;
      }
      case MODE:
        numbers_ = !numbers_;
        break;
      case SEND:
        if (store_->draft[0] && send(store_->draft))
          store_->draft[0] = 0;  // the keyboard stays, for the next line
        break;
    }
    render();
  }

  bool on_back() override {
    switch (view_) {
      case LIST:
        return false;
      case KEYBOARD:
        show(CHAT);
        return true;
      default:  // a chat or the nodes
        show(LIST);
        return true;
    }
  }

 private:
  // Views as bits, so one part can belong to several.
  enum View : uint8_t { LIST = 1, NODES = 2, CHAT = 4, KEYBOARD = 8 };
  static constexpr uint8_t LISTS = LIST | NODES;
  static constexpr uint8_t CHATS = CHAT | KEYBOARD;
  static constexpr uint8_t EVERY = LISTS | CHATS;

  enum Action : uint8_t { TAB, OPEN_ROW, UP, DOWN, QUICK_REPLY, TYPE, KEY, SPACE, BACKSPACE, MODE, SEND };

  // How a block is painted (apply).
  enum Paint : uint8_t {
    ROLE,      // a role's fill, as set_fill gives it
    PLAIN,     // the card itself: a row, a key that is only words
    TRACK,     // the segmented control's groove, and a segment that is not chosen
    SEGMENT,   // the chosen segment: raised out of the groove
    LINE,      // a hairline between rows
    AVATAR,    // a grey disc
    DOT,       // the blue dot of an unread chat
    CHIP,      // a quick reply: outlined, in the accent
    FIELD,     // the line you type: outlined
    BLUE,      // the accent: your bubble, the send key
    GREY,      // their bubble
    TRAY,      // under the keyboard
    KEYCAP,    // a letter: a white key with a shadow under it
    FUNCTION,  // 123, delete: a darker key
  };

  struct Part {
    lv_obj_t *obj;
    uint8_t views;
    theme::Role role;
    Paint paint;
    bool is_block;
  };
  struct Button {
    int x, y, w, h;
    uint8_t views;
    Action action;
    int index;
    lv_obj_t *block;  // a hidden block takes no tap
    lv_obj_t *label;
  };
  struct Tab {
    lv_obj_t *block, *label;
    int part, x;
  };
  struct Row {
    lv_obj_t *block, *dot, *avatar, *letters, *title, *sub, *time, *line;
  };
  struct Bubble {
    lv_obj_t *tail, *block, *text, *name, *stamp;
    int tail_part, part;
  };
  // Both have 26 characters, so the same keys serve both.
  static constexpr const char *LETTERS = "qwertyuiopasdfghjklzxcvbnm";
  static constexpr const char *NUMBERS = "1234567890-/:;()&@\".,?!'+=";

  // ---- Making the parts (open only) ----

  void apply(const Part &p) {
    if (!p.is_block) {
      tui::set_color(p.obj, p.role);
      return;
    }
    lv_obj_t *o = p.obj;
    const lv_color_t card = tui::card_color();
    const lv_color_t accent = tui::color(theme::ACCENT);
    int border = 0;
    lv_color_t line = grey(60, 60);
    lv_border_side_t side = LV_BORDER_SIDE_FULL;
    switch (p.paint) {
      case ROLE:
        tui::set_fill(o, Tone::NORMAL, p.role);
        lv_obj_set_style_bg_grad_dir(o, LV_GRAD_DIR_NONE, 0);
        break;
      case PLAIN:
        flat(o, card);
        break;
      case TRACK:
        flat(o, grey(20, 40));
        break;
      case SEGMENT:
        flat(o, light_look() ? card : grey(0, 92));
        border = edge_;
        line = grey(34, 30);
        break;
      case LINE:
        flat(o, grey(40, 50));
        break;
      case AVATAR:
        paint_avatar(o);
        break;
      case DOT:
      case BLUE:
        flat(o, accent);
        break;
      case CHIP:
        flat(o, card);
        border = edge_;
        line = grey(56, 70);
        break;
      case FIELD:
        flat(o, card);
        border = edge_;
        line = grey(52, 70);
        break;
      case GREY:
        flat(o, grey(22, 44));
        break;
      case TRAY:
        flat(o, grey(46, 26));
        break;
      case KEYCAP:  // the shadow under a key is its bottom edge
        flat(o, light_look() ? card : grey(0, 104));
        border = std::max(edge_, tui::px(2));
        line = grey(122, 10);
        side = LV_BORDER_SIDE_BOTTOM;
        break;
      case FUNCTION:
        flat(o, grey(82, 60));
        border = std::max(edge_, tui::px(2));
        line = grey(122, 10);
        side = LV_BORDER_SIDE_BOTTOM;
        break;
    }
    edge(o, border, line, side);
  }

  int add_part(lv_obj_t *o, uint8_t views, theme::Role role, Paint paint, bool is_block) {
    parts_.push_back({o, views, role, paint, is_block});
    if (is_block)
      apply(parts_.data()[parts_.size() - 1]);
    return static_cast<int>(parts_.size()) - 1;
  }

  lv_obj_t *add_block(uint8_t views, int x, int y, int w, int h, Paint paint, bool key,
                      theme::Role role = theme::CARD) {
    lv_obj_t *o = tui::block(parent_, role);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    // The key lights under a finger, the card around it does not: on a card from plugin API 0.31. An older core takes
    // takes_taps for a screensaver only, so it is not asked there.
    if (key && tessera::PLUGIN_API_MINOR >= 31)
      tui::takes_taps(o);
    add_part(o, views, role, paint, true);
    return o;
  }

  lv_obj_t *add_line(uint8_t views, Font font, theme::Role role, int x, int y, int w) {
    lv_obj_t *o = tui::label(parent_, font, role);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_width(o, w);
    add_part(o, views, role, ROLE, false);
    return o;
  }

  lv_obj_t *add_text(uint8_t views, theme::Role role, int x, int y, int w, int h) {
    lv_obj_t *o = tui::text(parent_, Font::BODY, role);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    add_part(o, views, role, ROLE, false);
    return o;
  }

  // A key: a block that lights under a finger, with its words in the middle.
  lv_obj_t *add_button(uint8_t views, Action action, int index, int x, int y, int w, int h, const std::string &words,
                       Paint paint, theme::Role ink, Font font = Font::BODY_LARGE, bool pill = false) {
    lv_obj_t *block = add_block(views, x, y, w - gap_, h - gap_, paint, true);
    if (pill)
      round(block);
    lv_obj_t *label = add_line(views, font, ink, x, y + (h - gap_ - tui::line_height(font)) / 2, w - gap_);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    tui::set_text(label, words);
    buttons_.push_back({x, y, w, h, views, action, index, block, label});
    return block;
  }

  // A segmented control: a grey groove with three segments; the chosen one is raised and white.
  void build_tabs() {
    lv_obj_t *groove = add_block(EVERY, 0, 0, width_, tab_h_, TRACK, false);
    lv_obj_set_style_radius(groove, gap_ * 2, 0);
    const int inset = std::max(2, gap_ / 2);
    const int w = (width_ - inset * 2) / 3;
    for (int i = 0; i < 3; i++) {
      const int x = inset + i * w;
      const int tw = i == 2 ? width_ - inset - x : w;
      tabs_[i].block = add_block(EVERY, x, inset, tw, tab_h_ - inset * 2, TRACK, true);
      lv_obj_set_style_radius(tabs_[i].block, gap_ * 2 - inset, 0);
      tabs_[i].part = static_cast<int>(parts_.size()) - 1;
      tabs_[i].x = x + gap_;
      tabs_[i].label = add_line(EVERY, Font::BODY_LARGE, theme::INK, tabs_[i].x, (tab_h_ - key_line_) / 2,
                                tw - gap_ * 2);
      lv_obj_set_style_text_align(tabs_[i].label, LV_TEXT_ALIGN_CENTER, 0);
      buttons_.push_back({x, 0, tw, tab_h_, EVERY, TAB, i, tabs_[i].block, tabs_[i].label});
    }
    tui::set_text(tabs_[0].label, plugin_->text("chats"));
    tui::set_text(tabs_[1].label, plugin_->text("nodes"));
  }

  // One set of rows serves the chats and the nodes, as a phone lists its conversations: a blue dot in the margin
  // while unread, the avatar, the name with the time and a chevron at the right, the last message under it, and a
  // hairline under the row from the name on. On the compact look (the small screens) a row is one line.
  void build_rows() {
    const int title_h = tui::line_height(Font::TITLE);
    const int wanted = compact_ ? std::max(tui::mm(7), title_h + gap_ * 2)
                                : std::max(tui::mm(10), title_h + body_h_ + gap_ * 3);
    const int room = height_ - top_ - bar_h_ - gap_;
    rows_ = std::max(1, std::min(MAX_ROWS, room / wanted));
    const int row_h = room / rows_;
    const int dot = std::max(6, gap_ * 2);
    const int margin = dot + gap_ * 2;
    const int av = std::min(row_h - gap_ * 2, tui::mm(11));
    avatar_ = av;
    const int text_x = margin + av + pad_;
    const int time_w = tui::text_width("Wed 30 Sep >", Font::BODY);
    for (int i = 0; i < rows_; i++) {
      const int y = top_ + i * row_h;
      const int title_y = compact_ ? y + (row_h - title_h) / 2 : y + (row_h - title_h - body_h_) / 2;
      Row &r = rows_of_[i];
      r.block = add_block(LISTS, 0, y, width_, row_h, PLAIN, true);
      lv_obj_set_style_radius(r.block, 0, 0);
      r.dot = add_block(LISTS, gap_, y + (row_h - dot) / 2, dot, dot, DOT, false);
      round(r.dot);
      r.avatar = add_block(LISTS, margin, y + (row_h - av) / 2, av, av, AVATAR, false);
      round(r.avatar);
      r.letters = add_line(LISTS, Font::TITLE, theme::INSTRUMENT_INK, margin, y + (row_h - title_h) / 2, av);
      lv_obj_set_style_text_align(r.letters, LV_TEXT_ALIGN_CENTER, 0);
      r.title = add_line(LISTS, Font::TITLE, theme::INK, text_x, title_y,
                         width_ - text_x - pad_ - (compact_ ? 0 : time_w));
      r.time = add_line(LISTS, Font::BODY, theme::MUTED, width_ - pad_ - time_w, title_y + (title_h - body_h_) / 2,
                        time_w);
      lv_obj_set_style_text_align(r.time, LV_TEXT_ALIGN_RIGHT, 0);
      r.sub = add_line(LISTS, Font::BODY, theme::MUTED, text_x, title_y + title_h, width_ - text_x - pad_);
      r.line = add_block(LISTS, text_x, y + row_h - edge_, width_ - text_x, edge_, LINE, false);
      lv_obj_set_style_radius(r.line, 0, 0);
      buttons_.push_back({0, y, width_, row_h, LISTS, OPEN_ROW, i, r.block, nullptr});
    }
    list_hint_ = add_text(LISTS, theme::INK_SOFT, pad_, top_ + pad_, width_ - pad_ * 2, body_h_ * 3);
  }

  // Up and Down are words in the accent, as a phone's text keys; the dots between them say which page.
  void build_pager() {
    const int y = height_ - bar_h_;
    const int w = width_ / 3;
    up_ = add_button(LISTS, UP, 0, 0, y, w, bar_h_, plugin_->text("up"), PLAIN, theme::ACCENT);
    page_label_ = add_line(LISTS, Font::BODY_LARGE, theme::INK, w, y + (bar_h_ - gap_ - key_line_) / 2, w);
    lv_obj_set_style_text_align(page_label_, LV_TEXT_ALIGN_CENTER, 0);
    down_ = add_button(LISTS, DOWN, 0, w * 2, y, width_ - w * 2, bar_h_, plugin_->text("down"), PLAIN, theme::ACCENT);
  }

  void build_chat() {
    status_ = add_line(CHATS, Font::BODY, theme::MUTED, 0, top_, width_);
    lv_obj_set_style_text_align(status_, LV_TEXT_ALIGN_CENTER, 0);
    chat_hint_ = add_line(CHATS, Font::BODY, theme::MUTED, 0, top_ + body_h_ + gap_, width_);
    lv_obj_set_style_text_align(chat_hint_, LV_TEXT_ALIGN_CENTER, 0);
    sent_label_ = add_line(CHATS, Font::BODY, theme::MUTED, 0, 0, width_);
    lv_obj_set_style_text_align(sent_label_, LV_TEXT_ALIGN_RIGHT, 0);
    tail_ = std::max(7, gap_ * 2);
    for (int i = 0; i < HISTORY; i++) {
      Bubble &b = bubbles_[i];
      b.tail = add_block(CHATS, 0, 0, tail_, tail_, GREY, false);  // under its bubble: one corner peeks out
      lv_obj_set_style_radius(b.tail, 2, 0);
      tui::rotate(b.tail, 45);
      b.tail_part = static_cast<int>(parts_.size()) - 1;
      b.block = add_block(CHATS, 0, 0, 1, 1, GREY, false);
      b.part = static_cast<int>(parts_.size()) - 1;
      b.text = add_text(CHATS, theme::INK, 0, 0, 1, 1);
      b.name = add_line(CHATS, Font::BODY, theme::MUTED, 0, 0, 1);
      b.stamp = add_line(CHATS, Font::BODY, theme::MUTED, 0, 0, width_);
      lv_obj_set_style_text_align(b.stamp, LV_TEXT_ALIGN_CENTER, 0);
    }
    // The quick replies as chips, and Type.
    const int y = height_ - bar_h_;
    const int w = width_ / (QUICK + 1);
    for (int i = 0; i < QUICK; i++)
      add_button(CHAT, QUICK_REPLY, i, i * w, y, w, bar_h_, store_->quick[i], CHIP, theme::ACCENT, Font::BODY_LARGE,
                 true);
    add_button(CHAT, TYPE, 0, QUICK * w, y, width_ - QUICK * w, bar_h_, plugin_->text("type"), BLUE, theme::ON_ACCENT,
               Font::TITLE, true);
    chat_bottom_ = y - gap_;
  }

  // A phone's keyboard along the bottom of the glass: white keys with a shadow on a grey tray, the rows q to p, a to
  // l, z to m, then 123, space and delete in darker keys. Above it the line you type, with a round send key at its
  // end.
  void build_keyboard() {
    const int lens[] = {10, 9, 7};
    const int rows = 3;
    const int total = rows + 1;
    const int draft_h = bar_h_;
    const int most = std::max(total * key_line_, (height_ - top_ - draft_h) * 62 / 100);
    const int kb_h = std::min(total * tui::mm(9), most);
    const int key_h = kb_h / total;
    const int kb_y = height_ - key_h * total;
    const int draft_y = kb_y - draft_h - gap_;

    lv_obj_t *tray = add_block(KEYBOARD, 0, kb_y - gap_, width_, height_ - kb_y + gap_, TRAY, false);
    lv_obj_set_style_radius(tray, 0, 0);

    const int w = width_ / 10;
    int key = 0;
    for (int r = 0; r < rows; r++) {
      const int x0 = (width_ - lens[r] * w) / 2;
      for (int i = 0; i < lens[r]; i++, key++)
        add_button(KEYBOARD, KEY, key, x0 + i * w, kb_y + r * key_h, w, key_h, std::string(1, LETTERS[key]), KEYCAP,
                   theme::INK);
    }
    const int last = kb_y + rows * key_h;
    const int u = width_ / 10;
    add_button(KEYBOARD, MODE, 0, 0, last, u * 2, key_h, plugin_->text("numbers"), FUNCTION, theme::INK);
    mode_label_ = buttons_.data()[buttons_.size() - 1].label;
    add_button(KEYBOARD, SPACE, 0, u * 2, last, u * 5, key_h, plugin_->text("space"), KEYCAP, theme::INK);
    const std::string del = tui::covers("⌫", Font::BODY_LARGE) ? "⌫" : plugin_->text("del");
    add_button(KEYBOARD, BACKSPACE, 0, u * 7, last, width_ - u * 7, key_h, del, FUNCTION, theme::INK);

    // The line you type in a rounded field, and the send key inside its right end: a blue disc with an arrow up.
    lv_obj_t *field = add_block(KEYBOARD, gap_, draft_y, width_ - gap_ * 2, draft_h - gap_, FIELD, false);
    round(field);
    const std::string arrow = tui::covers("↑", Font::TITLE) ? "↑" : plugin_->text("send");
    const int send_d = draft_h - gap_ * 3;
    const int send_w = arrow == "↑" ? send_d : std::max(send_d, tui::text_width(arrow, Font::TITLE) + pad_ * 2);
    const int send_x = width_ - gap_ * 2 - send_w;
    draft_w_ = send_x - gap_ - pad_ * 3;
    draft_ = add_line(KEYBOARD, Font::BODY_LARGE, theme::INK, gap_ + pad_ * 2, draft_y + (draft_h - gap_ - key_line_) / 2,
                      draft_w_);
    lv_obj_t *send = add_block(KEYBOARD, send_x, draft_y + gap_, send_w, send_d, BLUE, true);
    round(send);
    lv_obj_t *label = add_line(KEYBOARD, Font::TITLE, theme::ON_ACCENT, send_x,
                               draft_y + gap_ + (send_d - tui::line_height(Font::TITLE)) / 2, send_w);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    tui::set_text(label, arrow);
    // The whole right end of the field takes the tap, as wide as a finger, also where the disc is smaller.
    const int tap_w = std::max(send_w + gap_ * 2, tui::mm(9));
    buttons_.push_back({width_ - tap_w, draft_y, tap_w, draft_h, KEYBOARD, SEND, 0, send, label});
    keyboard_bottom_ = draft_y - gap_ * 2;
  }

  // ---- What a tap does ----

  const Button *hit(tessera::Point p) const {
    for (size_t i = 0; i < buttons_.size(); i++) {
      const Button &b = buttons_.data()[i];
      if ((b.views & view_) == 0 || (b.block != nullptr && lv_obj_has_flag(b.block, LV_OBJ_FLAG_HIDDEN)))
        continue;
      if (p.x >= b.x && p.x < b.x + b.w && p.y >= b.y && p.y < b.y + b.h)
        return &b;
    }
    return nullptr;
  }

  void show(View view) {
    view_ = view;
    if (view == LIST || view == NODES)
      store_->viewing[0] = 0;
    for (size_t i = 0; i < parts_.size(); i++) {
      const Part &p = parts_.data()[i];
      if (p.views & view)
        lv_obj_remove_flag(p.obj, LV_OBJ_FLAG_HIDDEN);
      else
        lv_obj_add_flag(p.obj, LV_OBJ_FLAG_HIDDEN);
    }
    laid_ = -1;
    render();
  }

  // The chat that was opened last, while it is still kept; nullptr for none.
  Conversation *chat() {
    if (current_ < 0)
      return nullptr;
    Conversation &c = store_->conversations[current_];
    return c.used ? &c : nullptr;
  }

  int &page() { return view_ == NODES ? node_page_ : list_page_; }

  // Open the chat with this key: it is read, and what was half typed for another chat is dropped.
  void enter(const char *key) {
    Conversation *c = find(*store_, key);
    if (c == nullptr)
      return;
    const int at = static_cast<int>(c - store_->conversations);
    if (at != current_)
      store_->draft[0] = 0;
    current_ = at;
    snprintf(store_->viewing, sizeof store_->viewing, "%s", c->key);
    c->unread = 0;
    feedback_ticks_ = 0;
    show(CHAT);
  }

  void open_row(int row) {
    const int at = shown_[row];
    if (at < 0)
      return;
    if (view_ == LIST) {
      enter(store_->conversations[at].key);
      return;
    }
    const Entry &e = store_->directory[at];
    Conversation *c = obtain(*store_, e.key, e.label);
    if (c != nullptr)
      enter(c->key);
  }

  void append(char c) {
    const size_t n = strlen(store_->draft);
    if (n < MAX_TEXT) {
      store_->draft[n] = c;
      store_->draft[n + 1] = 0;
    }
  }

  bool send(const char *text) {
    Conversation *c = chat();
    if (!text[0] || c == nullptr)
      return false;
    JsonDocument fields;
    fields["conversation"] = std::string(c->key);
    fields["text"] = std::string(text);
    sent_ = tessera::action("script.mesh_send", "", fields);
    feedback_ticks_ = 4;
    laid_ = -1;
    return sent_;
  }

  // ---- Drawing what is there now ----

  static void show_part(lv_obj_t *o, bool shown) {
    if (shown)
      lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    else
      lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
  }

  void repaint(int part, Paint paint) {
    Part &p = parts_.data()[part];
    if (p.paint == paint)
      return;
    p.paint = paint;
    apply(p);
  }

  void render() {
    render_tabs();
    if (view_ & LISTS)
      render_rows();
    else
      render_chat();
  }

  void render_tabs() {
    const int on = view_ == LIST ? 0 : view_ == NODES ? 1 : 2;
    Conversation *c = chat();
    tui::set_text(tabs_[2].label, c != nullptr ? name_of(plugin_, *store_, *c) : std::string());
    show_part(tabs_[2].block, c != nullptr);
    show_part(tabs_[2].label, c != nullptr);
    for (int i = 0; i < 3; i++) {
      repaint(tabs_[i].part, i == on ? SEGMENT : TRACK);
      const Font font = i == on ? Font::TITLE : Font::BODY_LARGE;  // bold where you are
      tui::set_font(tabs_[i].label, font);
      lv_obj_set_pos(tabs_[i].label, tabs_[i].x, (tab_h_ - tui::line_height(font)) / 2);
    }
  }

  void render_rows() {
    int order[std::max(CONVERSATIONS, DIRECTORY)];
    int n = 0;
    if (view_ == LIST) {  // newest first
      for (int i = 0; i < CONVERSATIONS; i++) {
        if (store_->conversations[i].used)
          order[n++] = i;
      }
      std::sort(order, order + n,
                [this](int a, int b) { return store_->conversations[a].last > store_->conversations[b].last; });
    } else {
      for (int i = 0; i < store_->directory_count; i++)
        order[n++] = i;
    }
    const int pages = std::max(1, (n + rows_ - 1) / rows_);
    page() = std::min(page(), pages - 1);
    for (int r = 0; r < rows_; r++) {
      const int at = page() * rows_ + r;
      Row &row = rows_of_[r];
      const bool shown = at < n;
      shown_[r] = shown ? order[at] : -1;
      for (lv_obj_t *o : {row.block, row.avatar, row.letters, row.title, row.line})
        show_part(o, shown);
      show_part(row.sub, shown && !compact_);
      show_part(row.time, shown && !compact_);
      int unread = 0;
      if (!shown) {
        show_part(row.dot, false);
        continue;
      }
      std::string name, key;
      if (view_ == LIST) {
        const Conversation &c = store_->conversations[order[at]];
        unread = c.unread;
        name = name_of(plugin_, *store_, c);
        key = c.key;
        tui::set_text(row.sub, c.count > 0 ? line_of(plugin_, c.history[c.count - 1])
                                           : std::string(plugin_->text("empty")));
        tui::set_text(row.time, (c.count > 0 ? when(c.history[c.count - 1].at) : std::string()) + chevron_);
      } else {
        const Entry &e = store_->directory[order[at]];
        name = e.label;
        key = e.key;
        tui::set_text(row.sub, describe(plugin_, e));
        tui::set_text(row.time, chevron_);
      }
      tui::set_text(row.title, name);
      std::string letters = initials(name, key[0] == 'c');
      if (letters.size() > 1 && tui::text_width(letters, Font::TITLE) > avatar_ - gap_)
        letters = letters.substr(0, (static_cast<unsigned char>(letters[0]) & 0x80) ? letters.size() : 1);
      tui::set_text(row.letters, letters);
      show_part(row.dot, unread > 0);
    }
    std::string hint;
    if (view_ == LIST) {
      if (store_->too_large)
        hint = plugin_->text("too_large");
      else if (n == 0)
        hint = plugin_->text(store_->saw_messages ? "no_chats" : "none");
    } else if (n == 0) {
      hint = plugin_->text(store_->saw_nodes ? "no_nodes" : "none_nodes");
    }
    tui::set_text(list_hint_, hint);
    // Up and Down only where there is another page; between them a dot per page, the one you are on filled.
    show_part(up_, pages > 1 && page() > 0);
    show_part(down_, pages > 1 && page() < pages - 1);
    for (size_t i = 0; i < buttons_.size(); i++) {
      const Button &b = buttons_.data()[i];
      if (b.action == UP || b.action == DOWN)
        show_part(b.label, !lv_obj_has_flag(b.block, LV_OBJ_FLAG_HIDDEN));
    }
    std::string where;
    if (pages > 1 && dots_ && pages <= 8) {
      for (int i = 0; i < pages; i++)
        where += i == page() ? "●" : "○";
    } else if (pages > 1) {
      where = std::to_string(page() + 1) + " / " + std::to_string(pages);
    }
    tui::set_text(page_label_, where);
  }

  void render_chat() {
    Conversation *c = chat();
    if (c == nullptr) {
      show(LIST);
      return;
    }
    const int bottom = view_ == KEYBOARD ? keyboard_bottom_ : chat_bottom_;
    // Over the keyboard of a small screen there is no room for the chat: the line you type says what failed there.
    const bool room = bottom - top_ >= body_h_ * 2;
    const bool feedback = feedback_ticks_ > 0 && room;
    tui::set_text(status_, feedback ? plugin_->text(sent_ ? "sent" : "failed") : "");
    tui::set_text(chat_hint_, c->count == 0 && room ? plugin_->text("empty") : "");
    if (view_ == KEYBOARD)
      render_draft();
    // Lay the bubbles out again only when something changed: measuring the words takes a moment.
    const int stamp = (current_ << 20) ^ (c->count << 16) ^ static_cast<int>(store_->clock) ^ (view_ << 24) ^
                      (feedback ? 1 << 28 : 0);
    if (stamp == laid_)
      return;
    laid_ = stamp;
    lay_bubbles(*c, bottom, top_ + (feedback ? body_h_ + gap_ : 0));
  }

  // The time a chat app writes over a message after a pause: "Today 08:20", or the day and the time.
  std::string stamp_of(uint32_t at) const {
    if (at == 0)
      return "";
    if (tessera::days_from_today(at) == 0)
      return tessera::fill(plugin_->text("today"), "time", tessera::clock_text(at));
    return tessera::date_text(at) + " " + tessera::clock_text(at);
  }

  static bool same_side(const Message &a, const Message &b) {
    return a.mine == b.mine && (a.mine || strcmp(a.sender, b.sender) == 0);
  }

  // Newest at the bottom, older ones above as far as they fit, as a phone's messages app lays them out: yours on
  // the right in blue, the others on the left in grey; messages of one sender in a row stand close together and only
  // the last of them has a tail; in a channel the sender's name stands small over the first; after a pause of a
  // quarter of an hour the time stands over the message, in the middle; "Sent" under your newest.
  void lay_bubbles(const Conversation &c, int bottom, int top) {
    const int side = gap_ + tail_ / 2;  // room for the tails at the edges
    const int max_w = (width_ - side * 2) * 3 / 4;
    const int inner = max_w - pad_ * 4;
    const bool names = c.key[0] == 'c';
    int y = bottom;
    int used = 0;
    const bool sent_shown = c.count > 0 && c.history[c.count - 1].mine;
    show_part(sent_label_, sent_shown && y - body_h_ > top);
    if (sent_shown && y - body_h_ > top) {
      y -= body_h_ + gap_ / 2;
      lv_obj_set_pos(sent_label_, 0, y);
      lv_obj_set_width(sent_label_, width_ - side);
      tui::set_text(sent_label_, plugin_->text("sent_short"));
      y -= gap_ / 2;
    }
    for (int i = c.count - 1; i >= 0 && used < HISTORY; i--) {
      const Message &m = c.history[i];
      const Message *newer = i + 1 < c.count ? &c.history[i + 1] : nullptr;
      const Message *older = i > 0 ? &c.history[i - 1] : nullptr;
      const bool tail = newer == nullptr || !same_side(m, *newer);
      const bool first = older == nullptr || !same_side(m, *older);
      const bool name = names && !m.mine && first;
      const bool pause = m.at != 0 && (older == nullptr || older->at == 0 || m.at > older->at + 15 * 60);
      const std::string stamp = pause ? stamp_of(m.at) : std::string();

      int text_w = 0, lines = 1, last = 0;
      measure(m.text, inner - 4, text_w, lines, last);  // a little room so the label wraps no sooner than measured
      text_w = std::min(inner, text_w + 4);
      const int w = text_w + pad_ * 4;
      const int text_h_full = lines * body_h_;
      int h = pad_ * 2 + text_h_full;
      const int above = (name ? body_h_ : 0) + (stamp.empty() ? 0 : body_h_ + gap_);
      if (y - h - above < top) {
        if (used > 0)
          break;
        h = y - top - above;  // the newest one is shown, cut, even when it is longer than the room
        if (h < pad_ * 2 + body_h_)
          break;
      }
      y -= h;
      const int x = m.mine ? width_ - side - w : side;
      Bubble &b = bubbles_[used++];
      const Paint paint = m.mine ? BLUE : GREY;
      repaint(b.part, paint);
      repaint(b.tail_part, paint);
      lv_obj_set_pos(b.block, x, y);
      lv_obj_set_size(b.block, w, h);
      lv_obj_set_style_radius(b.block, std::min(h / 2, body_h_), 0);  // round as a pill for one line
      // The tail: a small turned square under the bubble whose corner peeks out at the bottom outer corner.
      const int cx = m.mine ? x + w - tail_ * 2 / 5 : x + tail_ * 2 / 5;
      const int cy = y + h - tail_ * 2 / 5;
      lv_obj_set_pos(b.tail, cx - tail_ / 2, cy - tail_ / 2);
      const int text_h = std::max(body_h_, h - pad_ * 2);
      lv_obj_set_pos(b.text, x + pad_ * 2, y + pad_);
      lv_obj_set_size(b.text, w - pad_ * 4, text_h);
      tui::set_text(b.text, m.text);
      tui::set_color(b.text, m.mine ? theme::ON_ACCENT : theme::INK);
      show_part(b.block, true);
      show_part(b.text, true);
      show_part(b.tail, tail);
      show_part(b.name, name);
      if (name) {
        y -= body_h_;
        lv_obj_set_pos(b.name, x + pad_ * 2, y);
        lv_obj_set_width(b.name, width_ - x - pad_ * 2);
        tui::set_text(b.name, m.sender);
      }
      show_part(b.stamp, !stamp.empty());
      if (!stamp.empty()) {
        y -= body_h_ + gap_;
        lv_obj_set_pos(b.stamp, 0, y);
        tui::set_text(b.stamp, stamp);
      }
      y -= (older != nullptr && same_side(m, *older) && stamp.empty()) ? std::max(2, gap_ / 2) : gap_ * 2;
    }
    for (int i = used; i < HISTORY; i++) {
      for (lv_obj_t *o : {bubbles_[i].tail, bubbles_[i].block, bubbles_[i].text, bubbles_[i].name, bubbles_[i].stamp})
        show_part(o, false);
    }
  }

  void render_draft() {
    // Show the end of a long draft: that is where the typing happens.
    std::string shown = store_->draft;
    const bool empty = shown.empty();
    if (empty) {
      shown = plugin_->text("message");
    } else {
      shown += '_';
      while (shown.size() > 1 && tui::text_width(shown, Font::BODY_LARGE) > draft_w_)
        shown.erase(0, 1);
    }
    if (feedback_ticks_ > 0 && !sent_)
      shown = plugin_->text("failed");
    tui::set_text(draft_, shown);
    tui::set_color(draft_, empty ? theme::MUTED : theme::INK);
    const char *keys = numbers_ ? NUMBERS : LETTERS;
    for (size_t i = 0; i < buttons_.size(); i++) {
      const Button &b = buttons_.data()[i];
      if (b.action == KEY)
        tui::set_text(b.label, std::string(1, keys[b.index]));
    }
    tui::set_text(mode_label_, plugin_->text(numbers_ ? "letters" : "numbers"));
  }

  MeshtasticChat *plugin_;
  Store *store_{nullptr};
  lv_obj_t *parent_{nullptr};
  int width_{0}, height_{0}, gap_{0}, pad_{0}, edge_{1}, body_h_{0}, key_line_{0}, tail_{8}, avatar_{0};
  int tab_h_{0}, top_{0}, bar_h_{0}, rows_{1}, chat_bottom_{0}, keyboard_bottom_{0}, draft_w_{0};
  int current_{-1}, list_page_{0}, node_page_{0}, feedback_ticks_{0}, laid_{-1};
  View view_{LIST};
  bool numbers_{false};
  bool sent_{false};
  bool compact_{false};
  bool dots_{false};
  const char *chevron_{""};
  tessera::List<Part> parts_;
  tessera::List<Button> buttons_;
  Tab tabs_[3]{};
  Row rows_of_[MAX_ROWS]{};
  int shown_[MAX_ROWS]{};  // what each row shows now: a chat's or an entry's index, -1 for none
  Bubble bubbles_[HISTORY]{};
  lv_obj_t *list_hint_{nullptr};
  lv_obj_t *page_label_{nullptr};
  lv_obj_t *up_{nullptr};
  lv_obj_t *down_{nullptr};
  lv_obj_t *status_{nullptr};
  lv_obj_t *chat_hint_{nullptr};
  lv_obj_t *sent_label_{nullptr};
  lv_obj_t *draft_{nullptr};
  lv_obj_t *mode_label_{nullptr};
};

constexpr const char *ChatCard::LETTERS;
constexpr const char *ChatCard::NUMBERS;

Store *MeshtasticChat::store(int tile) {
  for (size_t i = 0; i < stores_.size(); i++) {
    if (stores_.data()[i].tile == tile)
      return stores_.data()[i].store;
  }
  Store *s = new Store();
  stores_.push_back({tile, s});
  return s;
}

void MeshtasticChat::setup() {
  add_tile("inbox", [this]() { return new InboxTile(this); });
  add_card("chat", [this]() { return new ChatCard(this); }, true);
}

}  // namespace meshtastic_chat
}  // namespace esphome
