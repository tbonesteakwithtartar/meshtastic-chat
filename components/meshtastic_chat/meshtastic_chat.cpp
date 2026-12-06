#include "meshtastic_chat.h"
#include <algorithm>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace esphome {
namespace meshtastic_chat {

using tessera::Font;
using tessera::Tone;
namespace tui = tessera::ui;

static const char *const QUICK_IDS[QUICK] = {"q1", "q2", "q3"};
static const char *const PARTS[] = {"p1", "p2", "p3", "p4", "p5"};
static const char *const SEND_ACTION = "script.mesh_send";
static const char *const FORGET_ACTION = "script.mesh_forget";
static const char *const NICKNAME_ACTION = "script.mesh_nickname";
static const char *const HISTORY_COMMAND = "call_service:script.mesh_history";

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

static uint32_t as_number(JsonVariantConst value) {
  if (value.is<uint32_t>())
    return value.as<uint32_t>();
  if (value.is<double>())
    return static_cast<uint32_t>(value.as<double>());
  return static_cast<uint32_t>(strtoul(as_text(value).c_str(), nullptr, 10));
}

// The text of a message that came in pieces (p1 to p5) of at most 47 bytes, as the screen takes them.
static std::string joined(JsonObjectConst o) {
  std::string text;
  for (const char *key : PARTS) {
    const std::string part = as_text(o[key]);
    if (part.empty())
      continue;
    if (!text.empty())
      text += ' ';
    text += part;
  }
  return text;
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

static Message &push(Conversation &c) {
  if (c.count == HISTORY) {
    memmove(&c.history[0], &c.history[1], sizeof(Message) * (HISTORY - 1));
    c.count--;
  }
  Message &m = c.history[c.count++];
  memset(&m, 0, sizeof m);
  return m;
}

// A message came in now, or you sent one: it goes in its chat, and is announced when it is someone else's.
static void add_message(MeshtasticChat *plugin, Store &s, const std::string &key, const std::string &sender,
                        const std::string &text, uint32_t id) {
  const bool mine = sender.empty();  // Home Assistant leaves the sender empty for what you sent yourself
  const bool direct = key[0] == 'n';
  Conversation *c = obtain(s, key.c_str(), (direct && !mine) ? sender : std::string());
  if (c == nullptr)
    return;
  if (direct && !mine)
    copy(c->name, sender);
  Message &m = push(*c);
  copy(m.sender, sender);
  copy(m.text, text);
  m.at = tessera::epoch();
  m.id = id;
  m.mine = mine;
  m.delivery = PENDING;
  c->last = ++s.clock;
  if (!mine && strcmp(s.viewing, c->key) != 0 && c->unread < 99)
    c->unread++;
  if (!mine && plugin != nullptr)
    plugin->announce(s, *c, m);
}

// A reaction goes on the message it answers; one to a message of yours whose id the screen never learned goes on
// your newest message of that chat.
static void add_reaction(Store &s, const std::string &key, uint32_t ref, const std::string &emoji) {
  Conversation *c = find(s, key.c_str());
  if (c == nullptr)
    return;
  Message *target = nullptr;
  for (int i = c->count - 1; i >= 0 && target == nullptr; i--) {
    if (ref != 0 && c->history[i].id == ref)
      target = &c->history[i];
  }
  for (int i = c->count - 1; i >= 0 && target == nullptr; i--) {
    if (c->history[i].mine)
      target = &c->history[i];
  }
  if (target != nullptr)
    copy(target->reaction, emoji);
}

static uint8_t delivery_of(const std::string &status) {
  if (status == "delivered")
    return DELIVERED;
  if (status == "no_ack" || status == "failed")
    return NO_ACK;
  if (status == "sent")
    return SENT;
  return PENDING;
}

// The delivery report of a message you sent: the newest of yours with that text.
static void add_status(Store &s, const std::string &key, const std::string &status, const std::string &text) {
  Conversation *c = find(s, key.c_str());
  if (c == nullptr)
    return;
  for (int i = c->count - 1; i >= 0; i--) {
    Message &m = c->history[i];
    if (m.mine && (text.empty() || strncmp(m.text, text.c_str(), sizeof m.text - 1) == 0)) {
      m.delivery = delivery_of(status);
      return;
    }
  }
}

// Take a chat off this screen (deleted here or on another screen).
static void forget(Store &s, const char *key) {
  Conversation *c = find(s, key);
  if (c != nullptr)
    memset(c, 0, sizeof *c);
}

static void read_message(MeshtasticChat *plugin, Store &s, JsonObjectConst e) {
  s.saw_messages = true;
  s.too_large = as_text(e["wait"]) == "too_large";
  if (s.too_large)
    return;
  const std::string stamp = as_text(e["state"]);
  if (stamp.empty() || stamp == "unknown" || stamp == "unavailable" || stamp == s.stamp)
    return;
  copy(s.stamp, stamp);
  if (!s.primed) {
    // What the inbox shows when the screen starts is old: the history from Home Assistant has it.
    s.primed = true;
    return;
  }
  JsonObjectConst attributes = e["attributes"];
  const std::string key = as_text(attributes["key"]);
  if (!valid_key(key))
    return;
  const std::string kind = as_text(attributes["kind"]);
  const std::string text = joined(attributes);
  if (kind == "forget") {
    forget(s, key.c_str());
  } else if (kind == "status") {
    add_status(s, key, as_text(attributes["status"]), text);
  } else if (kind == "react") {
    if (!text.empty())
      add_reaction(s, key, as_number(attributes["ref"]), text);
  } else if (!text.empty()) {
    add_message(plugin, s, key, as_text(attributes["sender"]), text, as_number(attributes["id"]));
  }
}

// "n123|87|6.2|1|1796478600": battery, SNR, hops and when it was last heard; an empty field is not known.
static void read_status(Entry &e, const std::string &line) {
  std::string field[5];
  int n = 0;
  size_t from = 0;
  while (n < 5) {
    const size_t bar = line.find('|', from);
    field[n++] = line.substr(from, bar == std::string::npos ? std::string::npos : bar - from);
    if (bar == std::string::npos)
      break;
    from = bar + 1;
  }
  if (!field[1].empty())
    e.battery = static_cast<int8_t>(std::max(0, std::min(100, atoi(field[1].c_str()))));
  if (!field[2].empty())
    e.snr10 = static_cast<int16_t>(atof(field[2].c_str()) * 10.0 + (atof(field[2].c_str()) < 0 ? -0.5 : 0.5));
  if (!field[3].empty())
    e.hops = static_cast<int8_t>(std::max(0, std::min(15, atoi(field[3].c_str()))));
  if (!field[4].empty())
    e.heard = static_cast<uint32_t>(strtoul(field[4].c_str(), nullptr, 10));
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
    // "key|name" or "key|name|nickname"
    const std::string rest = line.substr(bar + 1);
    const size_t second = rest.find('|');
    Entry &d = s.directory[n++];
    copy(d.key, key);
    copy(d.label, rest.substr(0, second));
    copy(d.nick, second == std::string::npos ? std::string() : rest.substr(second + 1));
    d.battery = -1;
    d.hops = -1;
    d.snr10 = INT16_MIN;
    d.heard = 0;
  }
  s.directory_count = n;
  for (JsonVariantConst item : e["attributes"]["status"].as<JsonArrayConst>()) {
    const std::string line = as_text(item);
    const std::string key = line.substr(0, line.find('|'));
    for (int i = 0; i < s.directory_count; i++) {
      if (key == s.directory[i].key)
        read_status(s.directory[i], line);
    }
  }
}

static void ingest(MeshtasticChat *plugin, Store &s, JsonObjectConst data) {
  JsonObjectConst entities = data["entities"];
  if (entities.isNull())
    return;
  JsonObjectConst nodes = entities["nodes"];
  if (!nodes.isNull())
    read_directory(s, nodes);
  JsonObjectConst messages = entities["messages"];
  if (!messages.isNull())
    read_message(plugin, s, messages);
}

// The answer of script.mesh_history: {"c": "<key>" or "", "m": [newest first]}. For "" the newest message of each
// chat, for the list; for a key that chat's last messages, which take the place of what the screen had of it, with
// what came in since the answer was made kept after them.
static void read_history(Store &s, JsonObjectConst answer) {
  const std::string want = as_text(answer["c"]);
  JsonArrayConst list = answer["m"].as<JsonArrayConst>();
  if (list.isNull())
    return;
  const size_t n = list.size();
  if (want.empty()) {
    for (size_t i = n; i-- > 0;) {  // oldest first, so the newest ends up on top of the list
      JsonObjectConst o = list[i];
      const std::string key = as_text(o["k"]);
      if (!valid_key(key))
        continue;
      const std::string sender = as_text(o["s"]);
      Conversation *c = obtain(s, key.c_str(), key[0] == 'n' ? sender : std::string());
      if (c == nullptr || c->count > 0)
        continue;
      Message &m = push(*c);
      copy(m.sender, sender);
      copy(m.text, as_text(o["p1"]));
      m.at = as_number(o["t"]);
      m.mine = sender.empty();
      m.delivery = SENT;
      c->last = ++s.clock;
    }
    return;
  }
  if (!valid_key(want))
    return;
  Conversation *c = find(s, want.c_str());
  if (c == nullptr)
    c = obtain(s, want.c_str(), std::string());
  if (c == nullptr)
    return;
  static Message live[HISTORY];  // what came in after the answer was made (the screen has one loop: one at a time)
  int live_count = 0;
  uint32_t newest = 0;
  for (size_t i = 0; i < n; i++)
    newest = std::max(newest, as_number(list[i]["t"]));
  for (int i = 0; i < c->count; i++) {
    if (c->history[i].at > newest)
      live[live_count++] = c->history[i];
  }
  c->count = 0;
  for (size_t i = std::min<size_t>(n, HISTORY); i-- > 0;) {
    JsonObjectConst o = list[i];
    Message &m = push(*c);
    const std::string sender = as_text(o["s"]);
    copy(m.sender, sender);
    copy(m.text, joined(o));
    copy(m.reaction, as_text(o["r"]));
    m.at = as_number(o["t"]);
    m.id = as_number(o["i"]);
    m.mine = sender.empty();
    const std::string status = as_text(o["st"]);
    m.delivery = status.empty() ? static_cast<uint8_t>(SENT) : delivery_of(status);
    if (c->key[0] == 'n' && !m.mine && !c->name[0])
      copy(c->name, sender);
  }
  // What came in while the answer was on its way, unless the answer has it already (the same id, or the same sender
  // and text: the screen's clock and Home Assistant's differ by a moment).
  const int restored = c->count;
  for (int i = 0; i < live_count; i++) {
    bool known = false;
    for (int k = 0; k < restored && !known; k++) {
      const Message &r = c->history[k];
      known = (live[i].id != 0 && r.id == live[i].id) ||
              (r.mine == live[i].mine && strcmp(r.sender, live[i].sender) == 0 && strcmp(r.text, live[i].text) == 0);
    }
    if (!known)
      push(*c) = live[i];
  }
  c->restored = true;
}

static std::string who_of(MeshtasticChat *plugin, const Message &m) {
  return m.mine ? std::string(plugin->text("me")) : std::string(m.sender);
}

static std::string line_of(MeshtasticChat *plugin, const Message &m) { return who_of(plugin, m) + ": " + m.text; }

// A node's own name, with the nickname you gave it beside it: "estafette pc (Boat)".
static std::string titled(const Entry &e) {
  std::string out = e.label;
  if (e.nick[0])
    out += std::string(" (") + e.nick + ")";
  return out;
}

static std::string name_of(MeshtasticChat *plugin, const Store &s, const Conversation &c) {
  const Entry *e = entry_of(s, c.key);
  if (e != nullptr && e->label[0])
    return titled(*e);
  if (c.name[0])
    return c.name;
  if (c.key[0] == 'c')
    return tessera::format(plugin->text("channel"), atol(c.key + 1));
  return node_label(c.key);
}

// The time of a message as a chat app writes it: the clock today, the day before that.
static std::string when(uint32_t at) {
  if (at == 0)
    return "";
  return tessera::days_from_today(at) == 0 ? tessera::clock_text(at) : tessera::date_text(at);
}

// "87% · SNR 6.5 · 1 hop · 5 min ago" for a node the integration follows; its id for one it does not; the channel's
// number for a channel.
static std::string describe(MeshtasticChat *plugin, const Entry &e) {
  if (e.key[0] == 'c')
    return tessera::format(plugin->text("channel"), atol(e.key + 1));
  std::string out;
  const char *dot = tui::covers(" · ", Font::BODY) ? " · " : ", ";
  auto add = [&](const std::string &part) {
    if (part.empty())
      return;
    if (!out.empty())
      out += dot;
    out += part;
  };
  if (e.battery >= 0)
    add(tessera::format(plugin->text("battery"), e.battery));
  if (e.snr10 != INT16_MIN) {
    char snr[16];
    snprintf(snr, sizeof snr, "%.1f", e.snr10 / 10.0);
    add(tessera::fill(plugin->text("snr"), "value", snr));
  }
  if (e.hops == 0)
    add(plugin->text("direct"));
  else if (e.hops > 0)
    add(tessera::format(plugin->text("hops"), e.hops));
  const uint32_t now = tessera::epoch();
  if (e.heard != 0 && now != 0) {
    const uint32_t ago = now > e.heard ? now - e.heard : 0;
    if (ago < 90)
      add(plugin->text("just_now"));
    else if (ago < 3600)
      add(tessera::format(plugin->text("min_ago"), ago / 60));
    else if (ago < 86400)
      add(tessera::format(plugin->text("hours_ago"), ago / 3600));
    else
      add(tessera::date_text(e.heard));
  }
  return out.empty() ? node_label(e.key) : out;
}

// Send a text to a chat through Home Assistant (script.mesh_send).
static bool send_text(const char *key, const char *text) {
  if (!text[0] || !valid_key(key))
    return false;
  JsonDocument fields;
  fields["conversation"] = std::string(key);
  fields["text"] = std::string(text);
  return tessera::action(SEND_ACTION, "", fields);
}

// How wide and how many lines a text takes in Font::BODY when it wraps at `limit` pixels, as a label wraps it:
// at spaces, and a word longer than a line over several. `last` is the width of its last line.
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
// The look of a phone's messages app: blue bubbles for you, grey for the others; coloured avatars with white
// initials; a segmented control for the tabs; a keyboard along the bottom.
//
// Every surface is the screen's ink laid thinly over the card, or a role at full strength (the accent, the colours of
// the Tessera mark). Never a block in the card's own colour: on a see-through look the card is a pale colour the core
// lays thinly over the wallpaper, so a solid block of it is a light square under white words. Ink over the card is a
// shade lighter on a dark look and a shade darker on a light one, and the ink's own words stay readable on it.

namespace shade {
constexpr lv_opa_t TRACK = 26;    // the groove of the tabs, a function key
constexpr lv_opa_t SEGMENT = 72;  // the chosen tab
constexpr lv_opa_t LINE = 46;     // a hairline, an outline
constexpr lv_opa_t BUBBLE = 48;   // their bubble
constexpr lv_opa_t TRAY = 12;     // under the keyboard
constexpr lv_opa_t KEY = 60;      // a letter key
constexpr lv_opa_t FIELD = 20;    // the line you type
}  // namespace shade

// A block in a role, at a strength: LV_OPA_COVER for a solid one, less for ink laid over the card.
static void tint(lv_obj_t *o, theme::Role role, lv_opa_t opa, Tone tone = Tone::NORMAL) {
  tui::set_fill(o, tone, role);
  lv_obj_set_style_bg_opa(o, opa, 0);
  lv_obj_set_style_bg_grad_dir(o, LV_GRAD_DIR_NONE, 0);
}

// Nothing of its own: the card shows through (a row, a key that is only words).
static void bare(lv_obj_t *o) { lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0); }

static void edge(lv_obj_t *o, int width, lv_opa_t opa = shade::LINE, lv_border_side_t side = LV_BORDER_SIDE_FULL,
                 theme::Role role = theme::INK) {
  lv_obj_set_style_border_width(o, width, 0);
  lv_obj_set_style_border_color(o, tui::color(role), 0);
  lv_obj_set_style_border_opa(o, opa, 0);
  lv_obj_set_style_border_side(o, side, 0);
}

static void round(lv_obj_t *o) { lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0); }

// A contact's avatar: a disc in one of the mark's four colours, the same for the same chat every time, with white
// initials (theme::INSTRUMENT_INK, white in both looks), as a phone draws a contact without a photo.
static theme::Role avatar_role(const char *key) {
  static const theme::Role ROLES[] = {theme::MARK_BLUE, theme::MARK_GREEN, theme::MARK_PURPLE, theme::MARK_AMBER};
  uint32_t h = 2166136261u;
  for (const char *p = key; *p; p++)
    h = (h ^ static_cast<unsigned char>(*p)) * 16777619u;
  return ROLES[h % 4];
}

static void paint_avatar(lv_obj_t *disc, const char *key) { tint(disc, avatar_role(key), LV_OPA_COVER); }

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

// ---- The inbox -------------------------------------------------------------------------------------------
//
// A segmented control at the top (Chats, Nodes, the open chat; the one you are on raised, in bold), and under it:
//   the chats or the nodes, as a phone's message list: avatar, name, time, last message, a blue dot while unread;
//   a chat: blue bubbles for you and grey for the others, with the quick replies under them as chips;
//   the same chat with a phone's keyboard along the bottom of the glass, and the line you type above it;
//   a node's nickname, typed on the same keyboard.
// The page (a large tile) is the inbox itself: Chats and Nodes, Edit. A chat opens on the card, keyboard and all.

class ChatView {
 public:
  explicit ChatView(MeshtasticChat *plugin) : plugin_(plugin) {}

  // `page`: on a tile, the lists only; a chat or a nickname opens the card.
  void open(lv_obj_t *parent, int width, int height, Store *store, bool page, const std::string &title) {
    parent_ = parent;
    width_ = width;
    height_ = height;
    store_ = store;
    page_ = page;
    copy(title_, title);
    if (!page_)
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
    chevron_ = tui::covers(" \u203A", Font::BODY) ? " \u203A" : "";
    dots_ = tui::covers("\u25CF\u25CB", Font::BODY);
    build_tabs();
    build_rows();
    build_pager();
    if (!page_) {
      build_chat();
      build_keyboard();
    }
    show(LIST);
    if (!page_ && store_->open_key[0]) {  // opened from the page or the popup: straight into that chat
      char key[12];
      snprintf(key, sizeof key, "%s", store_->open_key);
      const bool naming = store_->naming;
      store_->open_key[0] = 0;
      store_->naming = false;
      direct_ = true;  // Back closes the card again
      if (naming)
        name_node(key);
      else
        enter(key);
    }
  }

  // The card goes: no chat is open any more.
  void leave() {
    if (store_ != nullptr && !page_)
      store_->viewing[0] = 0;
  }

  void on_state(JsonObjectConst data) {
    ingest(plugin_, *store_, data);
    render();
  }

  void on_tick(uint32_t) {
    if (feedback_ticks_ > 0)
      feedback_ticks_--;
    render();
  }

  void on_theme() {
    for (size_t i = 0; i < parts_.size(); i++)
      apply(parts_.data()[i]);
    laid_ = -1;  // the bubbles take their colours again
    render();
  }

  // Letters, delete and the page keys may follow each other at once; anything that sends or opens may not.
  bool tap_repeats() {
    const Button *b = hit(tessera::tap_point());
    return b != nullptr && (b->action == KEY || b->action == BACKSPACE || b->action == UP || b->action == DOWN);
  }

  void on_tap() {
    const Button *b = hit(tessera::tap_point());
    if (b == nullptr)
      return;
    if (b->action != DELETE_ROW)
      confirm_row_ = -1;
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
        if (!editing_)
          open_row(b->index);
        break;
      case EDIT:
        editing_ = !editing_;
        break;
      case DELETE_ROW:  // on the chats a first tap asks, a second deletes; on the nodes it gives a nickname
        if (view_ == NODES) {
          if (shown_[b->index] >= 0)
            name_node(store_->directory[shown_[b->index]].key);
          if (closing_)
            return;
          break;
        }
        if (confirm_row_ == b->index && shown_[b->index] >= 0) {
          const Conversation &c = store_->conversations[shown_[b->index]];
          plugin_->delete_chat(c.key);
          confirm_row_ = -1;
          render();
          return;
        }
        confirm_row_ = b->index;
        render();
        return;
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
        shift_ = capital_next();
        show(KEYBOARD);
        break;
      case KEY: {
        char ch = keys()[b->index];
        if (!numbers_ && shift_)
          ch = static_cast<char>(toupper(static_cast<unsigned char>(ch)));
        append(ch);
        shift_ = capital_next();
        break;
      }
      case SPACE:
        append(' ');
        shift_ = capital_next();
        break;
      case BACKSPACE: {
        const size_t n = strlen(store_->draft);
        if (n > 0)
          store_->draft[n - 1] = 0;
        shift_ = capital_next();
        break;
      }
      case MODE:
        numbers_ = !numbers_;
        symbols_ = false;
        break;
      case SHIFT:  // a capital for the next letter; on the numbers, the second page of symbols
        if (numbers_)
          symbols_ = !symbols_;
        else
          shift_ = !shift_;
        break;
      case SEND:
        if (view_ == NAMING) {  // the nickname: saved, also when empty (that takes it away)
          plugin_->set_nickname(naming_key_, store_->draft);
          store_->draft[0] = 0;
          if (direct_) {
            closing_ = true;
            tessera::close_card();
            return;
          }
          show(NODES);
          break;
        }
        if (store_->draft[0] && send(store_->draft)) {
          store_->draft[0] = 0;  // the keyboard stays, for the next line
          shift_ = capital_next();
        }
        break;
    }
    render();
  }

  // Back: the keyboard to its chat, a chat or the nodes to the chats. Opened on a chat or a nickname (from the page
  // or the popup), Back from there closes the card, the way it came.
  bool on_back() {
    if (closing_)
      return false;
    switch (view_) {
      case LIST:
        return false;
      case KEYBOARD:
        show(CHAT);
        return true;
      case NAMING:
        if (direct_)
          return false;
        store_->draft[0] = 0;
        show(NODES);
        return true;
      case CHAT:
        if (direct_)
          return false;
        show(LIST);
        return true;
      default:  // the nodes
        show(LIST);
        return true;
    }
  }

 private:
  // Views as bits, so one part can belong to several.
  enum View : uint8_t { LIST = 1, NODES = 2, CHAT = 4, KEYBOARD = 8, NAMING = 16 };
  static constexpr uint8_t LISTS = LIST | NODES;
  static constexpr uint8_t CHATS = CHAT | KEYBOARD;
  static constexpr uint8_t KEYS = KEYBOARD | NAMING;
  static constexpr uint8_t EVERY = LISTS | CHATS | NAMING;
  static constexpr int TAIL_STEPS = 6;     // a bubble's pointed tail, in thin strips beside it
  static constexpr int NICK_LENGTH = 12;

  enum Action : uint8_t {
    TAB, OPEN_ROW, UP, DOWN, EDIT, DELETE_ROW, QUICK_REPLY, TYPE, KEY, SPACE, BACKSPACE, MODE, SHIFT, SEND
  };

  // How a block is painted (apply).
  enum Paint : uint8_t {
    ROLE,      // a role's fill, as set_fill gives it
    PLAIN,     // the card itself: a row, a key that is only words
    DANGER,    // Delete: the colour of an alert
    TRACK,     // the segmented control's groove, and a segment that is not chosen
    SEGMENT,   // the chosen segment: raised out of the groove
    LINE,      // a hairline between rows
    AVATAR,    // a coloured disc: its role is the chat's (avatar_role)
    DOT,       // the blue dot of an unread chat
    CHIP,      // a quick reply: outlined, in the accent
    BADGE,     // a reaction on a bubble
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
    lv_obj_t *block, *dot, *avatar, *letters, *title, *sub, *time, *line, *del, *del_label;
    int avatar_part, del_part;
  };
  struct Bubble {
    lv_obj_t *tail[TAIL_STEPS];
    lv_obj_t *block, *text, *name, *stamp, *react, *react_label;
    int tail_part[TAIL_STEPS], part;
  };
  // Both have 26 characters, so the same keys serve both.
  static constexpr const char *LETTERS = "qwertyuiopasdfghjklzxcvbnm";
  static constexpr const char *NUMBERS = "1234567890-/:;()&@\".,?!'+=";
  static constexpr const char *SYMBOLS = "[]{}#%^*+=_\\|~<>$&@:;.,?!'";  // 26 as well

  const char *keys() const { return numbers_ ? (symbols_ ? SYMBOLS : NUMBERS) : LETTERS; }

  // A capital at the start of the message and of a sentence, as a phone's keyboard does.
  bool capital_next() const {
    const size_t n = strlen(store_->draft);
    if (n == 0)
      return true;
    return n >= 2 && store_->draft[n - 1] == ' ' && strchr(".!?", store_->draft[n - 2]) != nullptr;
  }

  // ---- Making the parts (open only) ----

  void apply(const Part &p) {
    if (!p.is_block) {
      tui::set_color(p.obj, p.role);
      return;
    }
    lv_obj_t *o = p.obj;
    int border = 0;
    lv_opa_t line = shade::LINE;
    lv_border_side_t side = LV_BORDER_SIDE_FULL;
    switch (p.paint) {
      case ROLE:
      case AVATAR:
        tint(o, p.role, LV_OPA_COVER);
        break;
      case PLAIN:
        bare(o);
        break;
      case DANGER:
        tint(o, theme::ACCENT, LV_OPA_COVER, Tone::ALERT);
        break;
      case TRACK:
        tint(o, theme::INK, shade::TRACK);
        break;
      case SEGMENT:
        tint(o, theme::INK, shade::SEGMENT);
        break;
      case LINE:
        tint(o, theme::INK, shade::LINE);
        break;
      case DOT:
      case BLUE:
        tint(o, theme::ACCENT, LV_OPA_COVER);
        break;
      case CHIP:
        bare(o);
        border = edge_;
        break;
      case BADGE:
        tint(o, theme::INK, shade::SEGMENT);
        border = edge_;
        break;
      case FIELD:
        tint(o, theme::INK, shade::FIELD);
        border = edge_;
        break;
      case GREY:
        tint(o, theme::INK, shade::BUBBLE);
        break;
      case TRAY:
        tint(o, theme::INK, shade::TRAY);
        break;
      case KEYCAP:  // the shadow under a key is its bottom edge
        tint(o, theme::INK, shade::KEY);
        border = std::max(edge_, tui::px(2));
        side = LV_BORDER_SIDE_BOTTOM;
        break;
      case FUNCTION:
        tint(o, theme::INK, shade::TRACK);
        border = std::max(edge_, tui::px(2));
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
    tab_count_ = page_ ? 2 : 3;  // the page has no open chat
    const int w = (width_ - inset * 2) / tab_count_;
    for (int i = 0; i < tab_count_; i++) {
      const int x = inset + i * w;
      const int tw = i == tab_count_ - 1 ? width_ - inset - x : w;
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
      r.avatar = add_block(LISTS, margin, y + (row_h - av) / 2, av, av, AVATAR, false, theme::MARK_BLUE);
      r.avatar_part = static_cast<int>(parts_.size()) - 1;
      round(r.avatar);
      r.letters = add_line(LISTS, Font::TITLE, theme::INSTRUMENT_INK, margin, y + (row_h - title_h) / 2, av);
      lv_obj_set_style_text_align(r.letters, LV_TEXT_ALIGN_CENTER, 0);
      r.title = add_line(LISTS, Font::TITLE, theme::INK, text_x, title_y,
                         width_ - text_x - pad_ - (compact_ ? 0 : time_w));
      r.time = add_line(LISTS, Font::BODY, theme::MUTED, width_ - pad_ - time_w, title_y + (title_h - body_h_) / 2,
                        time_w);
      lv_obj_set_style_text_align(r.time, LV_TEXT_ALIGN_RIGHT, 0);
      r.sub = add_line(LISTS, Font::BODY, theme::MUTED, text_x, title_y + title_h, width_ - text_x - pad_);
      sub_x_ = text_x;
      r.line = add_block(LISTS, text_x, y + row_h - edge_, width_ - text_x, edge_, LINE, false);
      lv_obj_set_style_radius(r.line, 0, 0);
      // Delete (the chats) or Nickname (the nodes), at the right end of the row while editing; its tap comes before
      // the row's.
      const int del_w = std::max({tui::mm(16), tui::text_width(plugin_->text("delete"), Font::BODY_LARGE) + pad_ * 4,
                                  tui::text_width(plugin_->text("nickname"), Font::BODY_LARGE) + pad_ * 4});
      del_w_ = del_w;
      const int del_h = std::min(row_h - gap_ * 2, std::max(tui::mm(8), key_line_ + gap_ * 2));
      r.del = add_block(LISTS, width_ - pad_ - del_w, y + (row_h - del_h) / 2, del_w, del_h, DANGER, true);
      r.del_part = static_cast<int>(parts_.size()) - 1;
      round(r.del);
      r.del_label = add_line(LISTS, Font::BODY_LARGE, theme::ON_ACCENT, width_ - pad_ - del_w,
                             y + (row_h - key_line_) / 2, del_w);
      lv_obj_set_style_text_align(r.del_label, LV_TEXT_ALIGN_CENTER, 0);
      buttons_.push_back({width_ - pad_ - del_w, y, del_w + pad_, row_h, LISTS, DELETE_ROW, i, r.del, r.del_label});
      buttons_.push_back({0, y, width_, row_h, LISTS, OPEN_ROW, i, r.block, nullptr});
    }
    list_hint_ = add_text(LISTS, theme::INK_SOFT, pad_, top_ + pad_, width_ - pad_ * 2, body_h_ * 3);
  }

  // Up and Down are words in the accent, as a phone's text keys; the dots between them say which page.
  // Up, the page dots, Edit (on the chats) and Down, as a phone's text keys.
  void build_pager() {
    const int y = height_ - bar_h_;
    const int w = width_ / 4;
    up_ = add_button(LISTS, UP, 0, 0, y, w, bar_h_, plugin_->text("up"), PLAIN, theme::ACCENT);
    page_label_ = add_line(LISTS, Font::BODY_LARGE, theme::INK, w, y + (bar_h_ - gap_ - key_line_) / 2, w);
    lv_obj_set_style_text_align(page_label_, LV_TEXT_ALIGN_CENTER, 0);
    add_button(LISTS, EDIT, 0, w * 2, y, w, bar_h_, plugin_->text("edit"), PLAIN, theme::ACCENT);
    edit_label_ = buttons_.data()[buttons_.size() - 1].label;
    down_ = add_button(LISTS, DOWN, 0, w * 3, y, width_ - w * 3, bar_h_, plugin_->text("down"), PLAIN, theme::ACCENT);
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
      for (int k = 0; k < TAIL_STEPS; k++) {  // the tail: strips that narrow to a point, beside the bubble
        b.tail[k] = add_block(CHATS, 0, 0, 1, 1, GREY, false);
        lv_obj_set_style_radius(b.tail[k], 0, 0);
        b.tail_part[k] = static_cast<int>(parts_.size()) - 1;
      }
      b.block = add_block(CHATS, 0, 0, 1, 1, GREY, false);
      b.part = static_cast<int>(parts_.size()) - 1;
      b.text = add_text(CHATS, theme::INK, 0, 0, 1, 1);
      b.name = add_line(CHATS, Font::BODY, theme::MUTED, 0, 0, 1);
      b.stamp = add_line(CHATS, Font::BODY, theme::MUTED, 0, 0, width_);
      lv_obj_set_style_text_align(b.stamp, LV_TEXT_ALIGN_CENTER, 0);
      // A reaction: a small round badge on the bubble's top corner, as a phone's tapback.
      b.react = add_block(CHATS, 0, 0, 1, 1, BADGE, false);
      round(b.react);
      b.react_label = add_line(CHATS, Font::BODY, theme::INK, 0, 0, 1);
      lv_obj_set_style_text_align(b.react_label, LV_TEXT_ALIGN_CENTER, 0);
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

    lv_obj_t *tray = add_block(KEYS, 0, kb_y - gap_, width_, height_ - kb_y + gap_, TRAY, false);
    lv_obj_set_style_radius(tray, 0, 0);

    const int w = width_ / 10;
    int key = 0;
    for (int r = 0; r < rows; r++) {
      const int x0 = (width_ - lens[r] * w) / 2;
      for (int i = 0; i < lens[r]; i++, key++)
        add_button(KEYS, KEY, key, x0 + i * w, kb_y + r * key_h, w, key_h, std::string(1, LETTERS[key]), KEYCAP,
                   theme::INK);
    }
    const int last = kb_y + rows * key_h;
    const int u = width_ / 10;
    add_button(KEYS, MODE, 0, 0, last, u * 2, key_h, plugin_->text("numbers"), FUNCTION, theme::INK);
    mode_label_ = buttons_.data()[buttons_.size() - 1].label;
    add_button(KEYS, SHIFT, 0, u * 2, last, u * 2, key_h, "", FUNCTION, theme::INK);
    shift_part_ = static_cast<int>(parts_.size()) - 2;
    shift_label_ = buttons_.data()[buttons_.size() - 1].label;
    copy(shift_glyph_, std::string(tui::covers("\u21E7", Font::BODY_LARGE) ? "\u21E7" : plugin_->text("shift")));
    add_button(KEYS, SPACE, 0, u * 4, last, u * 4, key_h, plugin_->text("space"), KEYCAP, theme::INK);
    const std::string del = tui::covers("\u232B", Font::BODY_LARGE) ? "\u232B" : plugin_->text("del");
    add_button(KEYS, BACKSPACE, 0, u * 8, last, width_ - u * 8, key_h, del, FUNCTION, theme::INK);

    // The line you type in a rounded field, and the send key inside its right end: a blue disc with an arrow up.
    lv_obj_t *field = add_block(KEYS, gap_, draft_y, width_ - gap_ * 2, draft_h - gap_, FIELD, false);
    round(field);
    const std::string arrow = tui::covers("\u2191", Font::TITLE) ? "\u2191" : plugin_->text("send");
    const int send_d = draft_h - gap_ * 3;
    const int send_w = arrow == "\u2191" ? send_d : std::max(send_d, tui::text_width(arrow, Font::TITLE) + pad_ * 2);
    const int send_x = width_ - gap_ * 2 - send_w;
    draft_w_ = send_x - gap_ - pad_ * 3;
    draft_ = add_line(KEYS, Font::BODY_LARGE, theme::INK, gap_ + pad_ * 2, draft_y + (draft_h - gap_ - key_line_) / 2,
                      draft_w_);
    lv_obj_t *send = add_block(KEYS, send_x, draft_y + gap_, send_w, send_d, BLUE, true);
    round(send);
    lv_obj_t *label = add_line(KEYS, Font::TITLE, theme::ON_ACCENT, send_x,
                               draft_y + gap_ + (send_d - tui::line_height(Font::TITLE)) / 2, send_w);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    tui::set_text(label, arrow);
    // The whole right end of the field takes the tap, as wide as a finger, also where the disc is smaller.
    const int tap_w = std::max(send_w + gap_ * 2, tui::mm(9));
    buttons_.push_back({width_ - tap_w, draft_y, tap_w, draft_h, KEYS, SEND, 0, send, label});
    keyboard_bottom_ = draft_y - gap_ * 2;
    // Over the keyboard while naming: whose nickname, and how to take it away.
    naming_label_ = add_text(NAMING, theme::INK, pad_, top_ + pad_, width_ - pad_ * 2,
                             std::max(body_h_, keyboard_bottom_ - top_ - pad_));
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
    editing_ = false;
    confirm_row_ = -1;
    if (!page_ && (view == LIST || view == NODES))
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
    if (!c->restored) {  // its history from Home Assistant, once after the screen started
      c->restored = true;
      plugin_->ask_history(c->key);
    }
    show(CHAT);
  }

  void open_row(int row) {
    const int at = shown_[row];
    if (at < 0)
      return;
    const char *key = nullptr;
    if (view_ == LIST) {
      key = store_->conversations[at].key;
    } else {
      const Entry &e = store_->directory[at];
      Conversation *c = obtain(*store_, e.key, e.label);
      if (c != nullptr)
        key = c->key;
    }
    if (key == nullptr)
      return;
    if (page_)
      open_card(key, false);
    else
      enter(key);
  }

  // On the page: the card, straight into this chat, or into the keyboard for this node's nickname.
  void open_card(const char *key, bool naming) {
    snprintf(store_->open_key, sizeof store_->open_key, "%s", key);
    store_->naming = naming;
    tessera::open_card(plugin_->plugin_id(), "chat", "", store_->tile, title_);
  }

  // The keyboard, to give this node a nickname; what it has now is there to change.
  void name_node(const char *key) {
    if (page_) {
      open_card(key, true);
      return;
    }
    const Entry *e = entry_of(*store_, key);
    if (e == nullptr)
      return;
    snprintf(naming_key_, sizeof naming_key_, "%s", key);
    snprintf(store_->draft, sizeof store_->draft, "%s", e->nick);
    tui::set_text(naming_label_, tessera::fill(plugin_->text("nickname_for"), "name", e->label) + "\n" +
                                     plugin_->text("nickname_hint"));
    numbers_ = symbols_ = false;
    shift_ = strlen(store_->draft) == 0;
    show(NAMING);
  }

  void append(char c) {
    const size_t n = strlen(store_->draft);
    if (n < (view_ == NAMING ? static_cast<size_t>(NICK_LENGTH) : MAX_TEXT)) {
      store_->draft[n] = c;
      store_->draft[n + 1] = 0;
    }
  }

  bool send(const char *text) {
    Conversation *c = chat();
    if (!text[0] || c == nullptr)
      return false;
    sent_ = send_text(c->key, text);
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
    else if (view_ == NAMING)
      render_draft();
    else
      render_chat();
  }

  void render_tabs() {
    const int on = view_ == LIST ? 0 : (view_ == NODES || view_ == NAMING) ? 1 : 2;
    if (tab_count_ > 2) {
      Conversation *c = chat();
      tui::set_text(tabs_[2].label, c != nullptr ? name_of(plugin_, *store_, *c) : std::string());
      show_part(tabs_[2].block, c != nullptr);
      show_part(tabs_[2].label, c != nullptr);
    }
    for (int i = 0; i < tab_count_; i++) {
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
      const bool del = shown && editing_;  // Delete on the chats, Nickname on the nodes
      show_part(row.sub, shown && !compact_);
      show_part(row.time, shown && !compact_ && !del);
      show_part(row.del, del);
      show_part(row.del_label, del);
      lv_obj_set_width(row.sub, width_ - sub_x_ - pad_ - (del ? del_w_ + pad_ : 0));  // stops short of Delete
      tui::set_text(row.del_label, plugin_->text(view_ == NODES           ? "nickname"
                                                 : confirm_row_ == r ? "confirm_delete"
                                                                     : "delete"));
      repaint(row.del_part, view_ == NODES ? BLUE : DANGER);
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
        name = titled(e);
        key = e.key;
        tui::set_text(row.sub, describe(plugin_, e));
        tui::set_text(row.time, chevron_);
      }
      tui::set_text(row.title, name);
      Part &face = parts_.data()[row.avatar_part];
      if (face.role != avatar_role(key.c_str())) {
        face.role = avatar_role(key.c_str());
        apply(face);
      }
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
        where += i == page() ? "\u25CF" : "\u25CB";
    } else if (pages > 1) {
      where = std::to_string(page() + 1) + " / " + std::to_string(pages);
    }
    tui::set_text(page_label_, where);
    tui::set_text(edit_label_, plugin_->text(editing_ ? "done" : "edit"));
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
    // "Sent to Home Assistant" over the chat; with the keyboard open the room is the bubbles', and the line you type
    // says when something failed.
    const bool feedback = feedback_ticks_ > 0 && room && view_ == CHAT;
    tui::set_text(status_, feedback ? plugin_->text(sent_ ? "sent" : "failed") : "");
    tui::set_text(chat_hint_, c->count == 0 && room ? plugin_->text("empty") : "");
    if (view_ == KEYBOARD)
      render_draft();
    // Lay the bubbles out again only when something changed: measuring the words takes a moment.
    uint32_t marks = 0;  // a delivery report or a reaction changes the layout too
    for (int i = 0; i < c->count; i++)
      marks = marks * 31u + c->history[i].delivery * 7u + static_cast<unsigned char>(c->history[i].reaction[0]) +
              static_cast<unsigned char>(c->history[i].reaction[1]) * 3u;
    const int stamp = static_cast<int>((static_cast<uint32_t>(current_) << 20) ^ (static_cast<uint32_t>(c->count) << 16) ^
                                       store_->clock ^ (static_cast<uint32_t>(view_) << 24) ^
                                       (feedback ? 1u << 28 : 0u) ^ (marks << 4));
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
    const int side = gap_ + tail_;  // room for the tails at the edges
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
      const uint8_t delivery = c.history[c.count - 1].delivery;
      tui::set_text(sent_label_, plugin_->text(delivery == DELIVERED ? "delivered"
                                               : delivery == NO_ACK   ? "not_delivered"
                                                                      : "sent_short"));
      tui::set_tone(sent_label_, delivery == NO_ACK ? Tone::ALERT : Tone::NORMAL, theme::MUTED);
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
      const bool reacted = m.reaction[0] != 0;
      const int pill_h = body_h_ + gap_;
      const int above = (name ? body_h_ : 0) + (stamp.empty() ? 0 : body_h_ + gap_) + (reacted ? pill_h / 2 : 0);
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
      for (int k = 0; k < TAIL_STEPS; k++)
        repaint(b.tail_part[k], paint);
      lv_obj_set_pos(b.block, x, y);
      lv_obj_set_size(b.block, w, h);
      const int radius = std::min(h / 2, body_h_);  // round as a pill for one line
      lv_obj_set_style_radius(b.block, radius, 0);
      if (tail)
        lay_tail(b, m.mine, x, y, w, h, radius);
      const int text_h = std::max(body_h_, h - pad_ * 2);
      lv_obj_set_pos(b.text, x + pad_ * 2, y + pad_);
      lv_obj_set_size(b.text, w - pad_ * 4, text_h);
      tui::set_text(b.text, m.text);
      tui::set_color(b.text, m.mine ? theme::ON_ACCENT : theme::INK);
      show_part(b.block, true);
      show_part(b.text, true);
      if (!tail) {
        for (lv_obj_t *o : b.tail)
          show_part(o, false);
      }
      show_part(b.react, reacted);
      show_part(b.react_label, reacted);
      if (reacted) {
        const std::string mark = tui::covers(m.reaction, Font::BODY) ? std::string(m.reaction)
                                                                     : std::string(plugin_->text("reacted"));
        const int pill_w = std::max(pill_h, tui::text_width(mark, Font::BODY) + pad_ * 2);
        const int px = m.mine ? std::max(0, x - pill_w / 3) : std::min(width_ - pill_w, x + w - pill_w * 2 / 3);
        lv_obj_set_pos(b.react, px, y - pill_h / 2);
        lv_obj_set_size(b.react, pill_w, pill_h);
        lv_obj_set_pos(b.react_label, px, y - pill_h / 2 + (pill_h - body_h_) / 2);
        lv_obj_set_width(b.react_label, pill_w);
        tui::set_text(b.react_label, mark);
        y -= pill_h / 2;
      }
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
    if (used == 0)
      show_part(sent_label_, false);  // never a delivery without its bubble
    for (int i = used; i < HISTORY; i++) {
      for (lv_obj_t *o : bubbles_[i].tail)
        show_part(o, false);
      for (lv_obj_t *o : {bubbles_[i].block, bubbles_[i].text, bubbles_[i].name, bubbles_[i].stamp,
                          bubbles_[i].react, bubbles_[i].react_label})
        show_part(o, false);
    }
  }

  // A speech bubble's tail: a point at the bubble's bottom outer corner, as wide as `tail_` at the bottom and
  // narrowing upward into the bubble's side, filling the rounded corner it grows from. Thin strips side by side with
  // the bubble, never over it, so a see-through bubble is as see-through under its tail.
  void lay_tail(Bubble &b, bool mine, int x, int y, int w, int h, int radius) {
    const int high = std::max(1, std::min(radius, h));
    for (int k = 0; k < TAIL_STEPS; k++) {
      const int top = y + h - high + high * k / TAIL_STEPS;
      const int bottom = y + h - high + high * (k + 1) / TAIL_STEPS;
      show_part(b.tail[k], bottom > top);
      if (bottom <= top)
        continue;
      // How far the bubble's rounded corner stands in from its side at the middle of this strip.
      const float d = (y + h) - (top + bottom) / 2.0f;  // up from the bubble's bottom
      const float r = static_cast<float>(radius);
      const float in = d >= r ? 0.0f : r - sqrtf(std::max(0.0f, r * r - (r - d) * (r - d)));
      const int inset = static_cast<int>(in + 0.5f);
      const int out = std::max(1, tail_ * (k + 1) / TAIL_STEPS);  // widest at the bottom: the point
      const int sx = mine ? x + w - inset : x - out;
      lv_obj_set_pos(b.tail[k], sx, top);
      lv_obj_set_size(b.tail[k], inset + out, bottom - top);
    }
  }

  void render_draft() {
    // Show the end of a long draft: that is where the typing happens.
    std::string shown = store_->draft;
    const bool empty = shown.empty();
    if (empty) {
      shown = plugin_->text(view_ == NAMING ? "nickname" : "message");
    } else {
      shown += '_';
      while (shown.size() > 1 && tui::text_width(shown, Font::BODY_LARGE) > draft_w_)
        shown.erase(0, 1);
    }
    if (feedback_ticks_ > 0 && !sent_)
      shown = plugin_->text("failed");
    tui::set_text(draft_, shown);
    tui::set_color(draft_, empty ? theme::MUTED : theme::INK);
    const char *now = keys();
    for (size_t i = 0; i < buttons_.size(); i++) {
      const Button &b = buttons_.data()[i];
      if (b.action != KEY)
        continue;
      char ch = now[b.index];
      if (!numbers_ && shift_)
        ch = static_cast<char>(toupper(static_cast<unsigned char>(ch)));
      tui::set_text(b.label, std::string(1, ch));
    }
    tui::set_text(mode_label_, plugin_->text(numbers_ ? "letters" : "numbers"));
    tui::set_text(shift_label_, numbers_ ? std::string(plugin_->text(symbols_ ? "numbers" : "symbols")) : std::string(shift_glyph_));
    repaint(shift_part_, (numbers_ ? symbols_ : shift_) ? KEYCAP : FUNCTION);  // lit while it is on
  }

  MeshtasticChat *plugin_;
  Store *store_{nullptr};
  lv_obj_t *parent_{nullptr};
  int width_{0}, height_{0}, gap_{0}, pad_{0}, edge_{1}, body_h_{0}, key_line_{0}, tail_{8}, avatar_{0};
  int tab_h_{0}, top_{0}, bar_h_{0}, rows_{1}, chat_bottom_{0}, keyboard_bottom_{0}, draft_w_{0};
  int current_{-1}, list_page_{0}, node_page_{0}, feedback_ticks_{0}, laid_{-1};
  View view_{LIST};
  bool numbers_{false};
  bool editing_{false};    // the chats show Delete
  int confirm_row_{-1};    // the row whose Delete was tapped once
  int sub_x_{0}, del_w_{0};
  lv_obj_t *edit_label_{nullptr};
  bool symbols_{false};
  bool shift_{false};
  bool sent_{false};
  int shift_part_{0};
  lv_obj_t *shift_label_{nullptr};
  char shift_glyph_[16]{};  // the Shift key's arrow, or its word where the font has no arrow
  bool compact_{false};
  bool dots_{false};
  bool page_{false};     // on the page (a tile): the lists only
  bool direct_{false};   // the card came open on a chat or a nickname: Back closes it
  bool closing_{false};  // the card closes itself
  int tab_count_{3};
  char title_[48]{};
  char naming_key_[12]{};
  lv_obj_t *naming_label_{nullptr};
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

constexpr const char *ChatView::LETTERS;
constexpr const char *ChatView::NUMBERS;
constexpr const char *ChatView::SYMBOLS;

// ---- The tile -----------------------------------------------------------------------------------------------
// A large tile (best as the whole page) is the inbox itself: Chats and Nodes, Edit, the pages; a chat opens on the card
// with its keyboard. A smaller one is the newest chat as a phone's notification: its avatar and name, a blue badge
// with what is unread, the last message, and its time; a tap opens the inbox on the card.

class InboxTile : public tessera::Tile {
 public:
  explicit InboxTile(MeshtasticChat *plugin) : plugin_(plugin), view_(plugin) {}

  void create(const tessera::TileContext &c) override {
    copy(name_, c.name);
    store_ = plugin_->store(c.tile);
    store_->tile = c.tile;
    tile_ = c.tile;
    for (int i = 0; i < QUICK; i++)
      copy(store_->quick[i], std::string(c.options[QUICK_IDS[i]] | ""));

    gap_ = tui::mm(1);
    width_ = c.width;
    const int title_h = tui::line_height(Font::TITLE);
    const int body_h = tui::line_height(Font::BODY);
    // Room for the tabs, three chats and the keys under them: the tile is the inbox.
    const int row = std::max(tui::mm(10), title_h + body_h + gap_ * 3);
    const int bars = std::max(tui::mm(8), tui::line_height(Font::BODY_LARGE) + gap_ * 2) * 2 + gap_ * 3;
    page_ = c.full || c.height >= row * 3 + bars;
    if (page_)
      view_.open(c.parent, c.width, c.height, store_, true, name_[0] ? name_ : plugin_->text("title"));
    else
      build_summary(c.parent, title_h, body_h, c.height);
    refresh();
  }

  void on_state(JsonObjectConst data) override {
    if (page_) {
      view_.on_state(data);
      return;
    }
    ingest(plugin_, *store_, data);
    refresh();
  }

  void on_tick(uint32_t now) override {
    if (page_)
      view_.on_tick(now);
    else
      refresh();
  }

  void on_theme() override {
    if (page_) {
      view_.on_theme();
      return;
    }
    tui::set_color(title_, theme::INK);
    tui::set_color(body_, theme::INK_SOFT);
    tui::set_color(hint_, theme::MUTED);
    tui::set_color(letters_, theme::INSTRUMENT_INK);
    tui::set_color(count_, theme::ON_ACCENT);
    tui::set_fill(badge_, Tone::NORMAL, theme::ACCENT);
    refresh();
  }

  // Plugin API 0.31 asks this of a tile; no `override`, so the plugin also builds on an older core.
  bool tap_repeats() { return page_ && view_.tap_repeats(); }

  void on_tap() override {
    if (page_)
      view_.on_tap();
    else
      tessera::open_card(plugin_->plugin_id(), "chat", "", tile_, name_[0] ? name_ : plugin_->text("title"));
  }

 private:
  void build_summary(lv_obj_t *parent, int title_h, int body_h, int height) {
    const int av = std::min(title_h + gap_ * 3, height / 3);
    const int badge_w = tui::text_width("99", Font::BODY) + gap_ * 4;
    avatar_ = tui::block(parent, theme::CARD);
    lv_obj_set_pos(avatar_, 0, 0);
    lv_obj_set_size(avatar_, av, av);
    round(avatar_);
    letters_ = tui::label(parent, Font::TITLE, theme::INSTRUMENT_INK);
    lv_obj_set_pos(letters_, 0, (av - title_h) / 2);
    lv_obj_set_width(letters_, av);
    lv_obj_set_style_text_align(letters_, LV_TEXT_ALIGN_CENTER, 0);
    title_ = tui::label(parent, Font::TITLE, theme::INK);
    lv_obj_set_pos(title_, av + gap_ * 2, (av - title_h) / 2);
    lv_obj_set_width(title_, width_ - av - gap_ * 3 - badge_w);
    badge_ = tui::block(parent, theme::ACCENT);
    lv_obj_set_pos(badge_, width_ - badge_w, (av - body_h) / 2);
    lv_obj_set_size(badge_, badge_w, body_h);
    round(badge_);
    count_ = tui::label(parent, Font::BODY, theme::ON_ACCENT);
    lv_obj_set_pos(count_, width_ - badge_w, (av - body_h) / 2);
    lv_obj_set_width(count_, badge_w);
    lv_obj_set_style_text_align(count_, LV_TEXT_ALIGN_CENTER, 0);
    body_ = tui::text(parent, Font::BODY, theme::INK_SOFT);
    lv_obj_set_pos(body_, 0, av + gap_ * 2);
    lv_obj_set_size(body_, width_, std::max(body_h, height - av - gap_ * 2 - body_h));
    hint_ = tui::label(parent, Font::BODY, theme::MUTED);
    lv_obj_set_pos(hint_, 0, height - body_h);
    lv_obj_set_width(hint_, width_);
    lv_obj_set_style_text_align(hint_, LV_TEXT_ALIGN_RIGHT, 0);
  }

  static void show(lv_obj_t *o, bool on) {
    if (on)
      lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    else
      lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
  }

  void refresh() {
    if (!page_)
      refresh_summary();
  }

  void refresh_summary() {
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
    const char *key = "";
    if (store_->too_large)
      body = plugin_->text("too_large");
    if (latest != nullptr) {
      title = name_of(plugin_, *store_, *latest);
      const Message &m = latest->history[latest->count - 1];
      body = line_of(plugin_, m);
      letters = initials(title, latest->key[0] == 'c');
      key = latest->key;
      const std::string time = when(m.at);
      if (!time.empty())
        hint = time;
    }
    tui::set_text(title_, title);
    tui::set_text(body_, body);
    tui::set_text(hint_, hint);
    tui::set_text(letters_, letters);
    paint_avatar(avatar_, key);
    tui::set_text(count_, unread > 0 ? std::to_string(unread) : std::string());
    show(badge_, unread > 0);
    show(count_, unread > 0);
  }

  MeshtasticChat *plugin_;
  ChatView view_;
  Store *store_{nullptr};
  char name_[48]{};
  int tile_{-1}, gap_{0}, width_{0};
  bool page_{false};
  lv_obj_t *avatar_{nullptr}, *letters_{nullptr}, *title_{nullptr}, *badge_{nullptr}, *count_{nullptr};
  lv_obj_t *body_{nullptr}, *hint_{nullptr};
};

// ---- The card -----------------------------------------------------------------------------------------------

class ChatCard : public tessera::Card {
 public:
  explicit ChatCard(MeshtasticChat *plugin) : plugin_(plugin), view_(plugin) {}
  ~ChatCard() override { view_.leave(); }

  void open(const tessera::CardContext &c) override {
    view_.open(c.parent, c.width, c.height, plugin_->store(c.tile), false, "");
  }
  void on_state(JsonObjectConst data) override { view_.on_state(data); }
  void on_tick(uint32_t now) override { view_.on_tick(now); }
  void on_theme() override { view_.on_theme(); }
  // Plugin API 0.31 asks this (Card::tap_repeats); an older core never does, and takes a second tap within 600 ms
  // for a bounce. No `override`, so the plugin also builds on a core without it.
  bool tap_repeats() { return view_.tap_repeats(); }
  void on_tap() override { view_.on_tap(); }
  bool on_back() override { return view_.on_back(); }

 private:
  MeshtasticChat *plugin_;
  ChatView view_;
};

// ---- The popup ----------------------------------------------------------------------------------------------
// A direct message that comes in while its chat is not open: the screen lights up with who sent it and what, and the
// quick replies under it, as a phone's notification you answer from. Open goes to the chat. Only with the setting
// "Mesh chat popup" on (a popup that shows by itself needs a setting, Tessera's rule).

class ReplyPopup : public tessera::Popup {
 public:
  ReplyPopup(MeshtasticChat *plugin, Store *store, const char *key, const std::string &title, const std::string &text)
      : plugin_(plugin), store_(store) {
    snprintf(key_, sizeof key_, "%s", key);
    copy(title_text_, title);
    copy(body_text_, text);
  }

  void open(const tessera::PopupContext &c) override {
    const int gap = tui::mm(1);
    const int title_h = tui::line_height(Font::TITLE);
    const int body_h = tui::line_height(Font::BODY);
    const int key_h = std::max(tui::mm(8), tui::line_height(Font::BODY_LARGE) + gap * 2);
    const int rim = gap * 3;  // the panel reaches past the room, over the popup's own edge
    width_ = c.width;

    // A dark, solid panel under everything: the instrument's ground, dark in both looks and never see-through, with
    // the instrument's white words on it. One beside the close key in the top right (which stays the core's), and one
    // under the message and the keys (sized at the end).
    for (int i = 0; i < 2; i++) {
      panels_[i] = tui::block(c.parent, theme::INSTRUMENT);
      lv_obj_set_style_radius(panels_[i], gap * 2, 0);
    }
    lv_obj_set_pos(panels_[0], -rim, -rim);
    lv_obj_set_size(panels_[0], std::max(c.key, c.width - c.corner) + rim, c.key + rim + gap);
    paint_panels();

    // The first row: the avatar as large as the close key, and the name, on one line with the key.
    avatar_ = tui::block(c.parent, theme::MARK_BLUE);
    lv_obj_set_pos(avatar_, 0, 0);
    lv_obj_set_size(avatar_, c.key, c.key);
    round(avatar_);
    paint_avatar(avatar_, key_);
    letters_ = tui::label(c.parent, Font::TITLE, theme::INSTRUMENT_INK);
    lv_obj_set_pos(letters_, 0, (c.key - title_h) / 2);
    lv_obj_set_width(letters_, c.key);
    lv_obj_set_style_text_align(letters_, LV_TEXT_ALIGN_CENTER, 0);
    tui::set_text(letters_, initials(title_text_, key_[0] == 'c'));
    title_ = tui::label(c.parent, Font::TITLE, theme::INSTRUMENT_INK);
    lv_obj_set_pos(title_, c.key + gap * 2, (c.key - title_h) / 2);
    lv_obj_set_width(title_, c.width - c.key - gap * 2 - c.corner);
    tui::set_text(title_, title_text_);

    // The message: its first lines, as many as the glass leaves room for.
    int y = c.key + gap * 2;
    int lines = 1, w = 0, last = 0;
    measure(body_text_, c.width - 4, w, lines, last);
    const int room = c.height - y - key_h - gap * 3;
    lines = std::max(1, std::min({lines, 4, room / std::max(1, body_h)}));
    body_ = tui::text(c.parent, Font::BODY, theme::INSTRUMENT_INK);
    lv_obj_set_pos(body_, 0, y);
    lv_obj_set_size(body_, c.width, lines * body_h);
    tui::set_text(body_, body_text_);
    y += lines * body_h + gap * 2;

    // The quick replies, outlined, and Open in the accent; "Sent" takes their place after a tap.
    keys_y_ = y;
    key_h_ = key_h;
    const int n = QUICK + 1;
    const int kw = c.width / n;
    for (int i = 0; i < n; i++) {
      const bool open_key = i == QUICK;
      lv_obj_t *chip = tui::block(c.parent, open_key ? theme::ACCENT : theme::INSTRUMENT);
      lv_obj_set_pos(chip, i * kw, y);
      lv_obj_set_size(chip, kw - gap, key_h);
      round(chip);
      if (tessera::PLUGIN_API_MINOR >= 31)
        tui::takes_taps(chip);
      lv_obj_t *label = tui::label(c.parent, open_key ? Font::TITLE : Font::BODY_LARGE,
                                   open_key ? theme::ON_ACCENT : theme::INSTRUMENT_INK);
      lv_obj_set_pos(label, i * kw, y + (key_h - tui::line_height(open_key ? Font::TITLE : Font::BODY_LARGE)) / 2);
      lv_obj_set_width(label, kw - gap);
      lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
      tui::set_text(label, open_key ? std::string(plugin_->text("open_chat")) : std::string(store_->quick[i]));
      chips_[i] = chip;
      chip_labels_[i] = label;
    }
    kw_ = kw;
    sent_ = tui::label(c.parent, Font::BODY_LARGE, theme::INSTRUMENT_MUTED);
    lv_obj_set_pos(sent_, 0, y + (key_h - tui::line_height(Font::BODY_LARGE)) / 2);
    lv_obj_set_width(sent_, c.width);
    lv_obj_set_style_text_align(sent_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_add_flag(sent_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_pos(panels_[1], -rim, c.key + gap);
    lv_obj_set_size(panels_[1], c.width + rim * 2, y + key_h - c.key - gap + rim);
    paint_panels();
  }

  void on_tick(uint32_t) override {
    if (closing_ > 0 && --closing_ == 0)
      tessera::close_popup(plugin_);
  }

  void on_theme() override { paint_panels(); }

  void on_tap() override {
    const tessera::Point p = tessera::tap_point();
    if (closing_ > 0 || p.y < keys_y_ || p.y >= keys_y_ + key_h_ || kw_ <= 0)
      return;
    const int i = std::min(QUICK, p.x / kw_);
    if (i == QUICK) {  // Open: the card, straight into this chat
      snprintf(store_->open_key, sizeof store_->open_key, "%s", key_);
      store_->naming = false;
      tessera::close_popup(plugin_);
      tessera::open_card(plugin_->plugin_id(), "chat", "", store_->tile, plugin_->text("title"));
      return;
    }
    const bool ok = send_text(key_, store_->quick[i]);
    for (int k = 0; k <= QUICK; k++) {
      lv_obj_add_flag(chips_[k], LV_OBJ_FLAG_HIDDEN);
      lv_obj_add_flag(chip_labels_[k], LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_remove_flag(sent_, LV_OBJ_FLAG_HIDDEN);
    tui::set_text(sent_, plugin_->text(ok ? "sent" : "failed"));
    closing_ = 2;  // seen, then gone
  }

 private:
  MeshtasticChat *plugin_;
  Store *store_;
  char key_[12]{};
  char title_text_[40]{};
  char body_text_[240]{};
  int width_{0}, keys_y_{0}, key_h_{0}, kw_{0}, closing_{0};
  lv_obj_t *avatar_{nullptr}, *letters_{nullptr}, *title_{nullptr}, *body_{nullptr}, *sent_{nullptr};
  lv_obj_t *chips_[QUICK + 1]{};
  lv_obj_t *chip_labels_[QUICK + 1]{};
  lv_obj_t *panels_[2]{};

  // Every colour is an instrument's role or the accent: the same on a light, a dark and a see-through look.
  void paint_panels() {
    for (lv_obj_t *p : panels_) {
      if (p != nullptr)
        tint(p, theme::INSTRUMENT, LV_OPA_COVER);
    }
    if (avatar_ == nullptr || chips_[QUICK] == nullptr)
      return;
    paint_avatar(avatar_, key_);
    tui::set_color(letters_, theme::INSTRUMENT_INK);
    tui::set_color(title_, theme::INSTRUMENT_INK);
    tui::set_color(body_, theme::INSTRUMENT_INK);
    tui::set_color(sent_, theme::INSTRUMENT_MUTED);
    for (int i = 0; i < QUICK; i++) {
      tint(chips_[i], theme::INSTRUMENT, LV_OPA_COVER);
      edge(chips_[i], std::max(1, tui::px(1)), LV_OPA_COVER, LV_BORDER_SIDE_FULL, theme::INSTRUMENT_LINE);
      tui::set_color(chip_labels_[i], theme::INSTRUMENT_INK);
    }
    tint(chips_[QUICK], theme::ACCENT, LV_OPA_COVER);
    tui::set_color(chip_labels_[QUICK], theme::ON_ACCENT);
  }
};

// ---- The plugin -----------------------------------------------------------------------------------------------

Store *MeshtasticChat::store(int tile) {
  for (size_t i = 0; i < stores_.size(); i++) {
    if (stores_.data()[i].tile == tile)
      return stores_.data()[i].store;
  }
  Store *s = new Store();
  s->tile = tile;
  stores_.push_back({tile, s});
  return s;
}

void MeshtasticChat::setup() {
  add_tile("inbox", [this]() { return new InboxTile(this); });
  add_card("chat", [this]() { return new ChatCard(this); }, true);
}

void MeshtasticChat::loop() {
#ifdef MESHTASTIC_CHAT_SOUND
  sounds_.loop();  // hands the speaker what it takes now, never waits
#endif
}

void MeshtasticChat::before_update() {
#ifdef MESHTASTIC_CHAT_SOUND
  sounds_.stop();
#endif
}

// The interface is up: the newest message of each chat from Home Assistant, so the list is there after a restart.
void MeshtasticChat::on_ready() {
  ready_ = true;
  ask_history("");
}

void MeshtasticChat::ask_history(const char *key) {
  if (!ready_)
    return;
  JsonDocument request;
  request["ask"] = HISTORY_COMMAND;
  JsonObject data = request["data"].to<JsonObject>();
  if (key[0])
    data["conversation"] = std::string(key);
  const uint32_t re = tessera::send(this, request.as<JsonObjectConst>());
  if (re == 0)
    return;
  Pending &slot = pending_[next_pending_++ % PENDING];
  slot.re = re;
  snprintf(slot.key, sizeof slot.key, "%s", key);
}

// The answer of script.mesh_history. Home Assistant may hand an action's response over as it is or wrapped
// ({"response": {...}}); either way it is the object with "m".
void MeshtasticChat::on_message(JsonObjectConst message) {
  const uint32_t re = message["re"] | 0u;
  bool ours = false;
  for (Pending &slot : pending_) {
    if (slot.re != 0 && slot.re == re) {
      ours = true;
      slot.re = 0;
    }
  }
  if (!ours || !(message["ok"] | false))
    return;
  JsonObjectConst answer = message["result"];
  if (answer["m"].isNull()) {
    for (JsonPairConst pair : answer) {
      JsonObjectConst inner = pair.value().as<JsonObjectConst>();
      if (!inner.isNull() && !inner["m"].isNull()) {
        answer = inner;
        break;
      }
      if (!inner.isNull() && !inner["response"].isNull() && !inner["response"]["m"].isNull()) {
        answer = inner["response"];
        break;
      }
    }
  }
  if (answer["m"].isNull())
    return;
  for (size_t i = 0; i < stores_.size(); i++)
    read_history(*stores_.data()[i].store, answer);
}

void MeshtasticChat::delete_chat(const char *key) {
  const std::string k = key;
  for (size_t i = 0; i < stores_.size(); i++)
    forget(*stores_.data()[i].store, k.c_str());
  JsonDocument fields;
  fields["conversation"] = k;
  tessera::action(FORGET_ACTION, "", fields);  // out of the history too, so it does not come back
}

// The nickname shows at once on every screen's store; Home Assistant keeps it (script.mesh_nickname) and hands it back
// with the directory.
void MeshtasticChat::set_nickname(const char *key, const char *nick) {
  const std::string k = key;
  std::string n = nick;
  while (!n.empty() && n.back() == ' ')
    n.pop_back();
  for (size_t i = 0; i < stores_.size(); i++) {
    Store &s = *stores_.data()[i].store;
    for (int e = 0; e < s.directory_count; e++) {
      if (k == s.directory[e].key)
        copy(s.directory[e].nick, n);
    }
  }
  JsonDocument fields;
  fields["conversation"] = k;
  fields["nickname"] = n;
  tessera::action(NICKNAME_ACTION, "", fields);
}

void MeshtasticChat::announce(Store &store, const Conversation &conversation, const Message &message) {
#ifdef MESHTASTIC_CHAT_SOUND
  if (sound_on_ == nullptr || sound_on_->state)
    sounds_.play(chime_);
#endif
  if (conversation.key[0] != 'n' || !popup_wanted() || strcmp(store.viewing, conversation.key) == 0)
    return;
  const std::string title = name_of(this, store, conversation);
  if (dark_) {  // wake first; on_interval shows it once the screen is lit
    waiting_store_ = &store;
    snprintf(waiting_key_, sizeof waiting_key_, "%s", conversation.key);
    copy(waiting_title_, title);
    copy(waiting_text_, std::string(message.text));
    waiting_since_ = esphome::millis();
    popup_waiting_ = true;
    tessera::wake(this);
    return;
  }
  show_reply_popup(&store, conversation.key, title, message.text);
}

void MeshtasticChat::show_reply_popup(Store *store, const char *key_text, const std::string &title,
                                      const std::string &text) {
  popup_waiting_ = false;
  const std::string key = key_text;
  tessera::show_popup(this, [this, store, key, title, text]() {
    return new ReplyPopup(this, store, key.c_str(), title, text);
  });
}

void MeshtasticChat::on_standby(bool dark) {
  dark_ = dark;
  if (!dark)
    woke_at_ = esphome::millis();
}

// The popup that waited for the screen to wake: a second after it lit (its page drawn again by then), or after six
// seconds whatever happened (show_popup lights the screen itself).
void MeshtasticChat::on_interval(uint32_t now_ms) {
  if (!popup_waiting_)
    return;
  const bool lit = !dark_ && now_ms - woke_at_ >= 1000;
  if (lit || now_ms - waiting_since_ >= 6000)
    show_reply_popup(waiting_store_, waiting_key_, waiting_title_, waiting_text_);
}

// Rows on the screen's own settings page.
bool MeshtasticChat::settings(tessera::SettingsPage &page) {
  if (popup_on_ != nullptr)
    page.toggle(text("setting_popup"), [this] { return popup_on_->state; },
                [this](bool on) { on ? popup_on_->turn_on() : popup_on_->turn_off(); });
#ifdef MESHTASTIC_CHAT_SOUND
  if (sound_on_ != nullptr)
    page.toggle(text("setting_sound"), [this] { return sound_on_->state; },
                [this](bool on) { on ? sound_on_->turn_on() : sound_on_->turn_off(); });
#endif
  return popup_on_ != nullptr || sound_on_ != nullptr;
}

}  // namespace meshtastic_chat
}  // namespace esphome
