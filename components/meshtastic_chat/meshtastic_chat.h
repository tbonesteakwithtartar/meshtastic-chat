#pragma once
#include "esphome/core/component.h"
#include "esphome/core/hal.h"
#include "esphome/components/switch/switch.h"
#include "esphome/components/smart_display/plugin_api.h"
#ifdef MESHTASTIC_CHAT_SOUND
#include "esphome/components/speaker/speaker.h"
#include "esphome/components/smart_display/plugin_sound.h"
#endif

namespace esphome {
namespace meshtastic_chat {

constexpr int CONVERSATIONS = 12;  // chats the screen keeps; the quietest one makes way for a new one
constexpr int HISTORY = 8;         // messages kept per chat
constexpr int DIRECTORY = 24;      // channels and nodes you can start a chat with
constexpr int QUICK = 3;
constexpr int MAX_ROWS = 10;       // rows of a list on one page
constexpr size_t MAX_TEXT = 200;

// What became of a message you sent, as Home Assistant's Mesh Chat reports it.
enum Delivery : uint8_t { PENDING, SENT, DELIVERED, NO_ACK };

struct Message {
  char sender[16];
  char text[240];
  char reaction[12];  // the last reaction to it (an emoji), "" for none
  uint32_t at;        // when it was sent or came in, seconds since 1970 (0 while the clock is not set)
  uint32_t id;        // the mesh's packet id, for a reaction to find it; 0 when not known
  bool mine;          // sent from here: a bubble on the right
  uint8_t delivery;   // a Delivery, for a message of yours
};

// A chat is told apart by its key: "c0" is channel 0, "n1127918844" is a direct chat with that node number.
struct Conversation {
  bool used;
  bool restored;  // its history came from Home Assistant since the screen started
  char key[12];
  char name[40];  // a name to fall back on until the directory knows the key
  uint32_t last;  // bigger is newer
  int unread;
  int count;
  Message history[HISTORY];  // oldest first
};

struct Entry {
  char key[12];
  char label[40];  // the node's own name, as the mesh knows it
  char nick[16];   // a nickname of your own (set on the screen with Edit), "" for none
  int8_t battery;  // %, -1 not known
  int8_t hops;     // -1 not known
  int16_t snr10;   // SNR in tenths of a dB, INT16_MIN not known
  uint32_t heard;  // seconds since 1970, 0 not known
};

// What one tile knows. Kept by the plugin so the card and the popup see it too; Home Assistant gives the history
// back after a restart (script.mesh_history).
struct Store : public tessera::InPsram {
  Conversation conversations[CONVERSATIONS]{};
  Entry directory[DIRECTORY]{};
  int directory_count{0};
  uint32_t clock{0};
  int tile{-1};
  bool saw_messages{false};  // the inbox sensor is chosen in the editor
  bool saw_nodes{false};     // the nodes sensor is chosen in the editor
  bool too_large{false};
  bool primed{false};        // the inbox's state at start was taken as old, not as a new message
  char stamp[40]{};          // the state of the inbox sensor last taken in
  char viewing[12]{};        // key of the chat open on the card now, "" for none
  char open_key[12]{};       // the chat the card opens with next (from the popup or the page), "" for the list
  bool naming{false};        // ... and the card opens it to give that node a nickname
  char quick[QUICK][68]{};
  char draft[MAX_TEXT + 1]{};
};

struct StoreSlot {
  int tile;
  Store *store;
};

class MeshtasticChat : public Component, public tessera::Plugin {
 public:
  void setup() override;
  void loop() override;
  float get_setup_priority() const override { return setup_priority::LATE; }
  void on_ready() override;
  void on_message(JsonObjectConst message) override;
  bool settings(tessera::SettingsPage &page) override;
  void before_update() override;
  void on_standby(bool dark) override;
  void on_interval(uint32_t now_ms) override;

  void set_popup_on(switch_::Switch *s) { popup_on_ = s; }
  void set_sound_on(switch_::Switch *s) { sound_on_ = s; }
#ifdef MESHTASTIC_CHAT_SOUND
  void set_speaker(speaker::Speaker *s) { sounds_.set_speaker(s); }
  void set_chime(tessera::Sound s) { chime_ = s; }
#endif

  Store *store(int tile);
  // A message came in now (not from the history): the chime, and the popup for a direct message.
  void announce(Store &store, const Conversation &conversation, const Message &message);
  // Delete a chat from every screen's store and from Home Assistant's history (script.mesh_forget).
  void delete_chat(const char *key);
  // Ask Home Assistant for the last messages of one chat, or ("") for the newest message of each.
  void ask_history(const char *key);
  // Give a node (or a channel) a nickname, shown beside its own name; "" takes it away (script.mesh_nickname).
  void set_nickname(const char *key, const char *nick);
  bool popup_wanted() const { return popup_on_ == nullptr || popup_on_->state; }

 private:
  // Questions to Home Assistant still waiting for their answer (tessera::send).
  struct Pending {
    uint32_t re;
    char key[12];
  };
  static constexpr int PENDING = 4;
  tessera::List<StoreSlot> stores_;
  switch_::Switch *popup_on_{nullptr};
  switch_::Switch *sound_on_{nullptr};
  Pending pending_[PENDING]{};
  uint32_t next_pending_{0};
  bool ready_{false};
  // A direct message that came while the screen was dark: the screen wakes first, and the popup shows once it is lit
  // and has drawn its page again. Shown in the same pass as the wake, the wake's redraw washed the popup out.
  bool dark_{false};
  bool popup_waiting_{false};
  uint32_t woke_at_{0}, waiting_since_{0};
  Store *waiting_store_{nullptr};
  char waiting_key_[12]{};
  char waiting_title_[48]{};
  char waiting_text_[240]{};
  void show_reply_popup(Store *store, const char *key, const std::string &title, const std::string &text);
#ifdef MESHTASTIC_CHAT_SOUND
  tessera::SoundPlayer sounds_;
  tessera::Sound chime_;
#endif
};

}  // namespace meshtastic_chat
}  // namespace esphome
