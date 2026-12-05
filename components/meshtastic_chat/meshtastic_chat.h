#pragma once
#include "esphome/core/component.h"
#include "esphome/components/smart_display/plugin_api.h"

namespace esphome {
namespace meshtastic_chat {

constexpr int CONVERSATIONS = 12;  // chats the screen keeps; the quietest one makes way for a new one
constexpr int HISTORY = 8;         // messages kept per chat
constexpr int DIRECTORY = 24;      // channels and nodes you can start a chat with
constexpr int QUICK = 3;
constexpr int MAX_ROWS = 10;       // rows of a list on one page
constexpr size_t MAX_TEXT = 200;

struct Message {
  char sender[16];
  char text[240];
  uint32_t at;  // when the screen got it, seconds since 1970 (0 while the clock is not set)
  bool mine;    // sent from here: a bubble on the right
};

// A chat is told apart by its key: "c0" is channel 0, "n1127918844" is a direct chat with that node number.
struct Conversation {
  bool used;
  char key[12];
  char name[40];  // a name to fall back on until the directory knows the key
  uint32_t last;  // bigger is newer
  int unread;
  int count;
  Message history[HISTORY];  // oldest first
};

struct Entry {
  char key[12];
  char label[40];
};

// What one tile knows. Kept by the plugin so the card sees it too; lost on a restart.
struct Store : public tessera::InPsram {
  Conversation conversations[CONVERSATIONS]{};
  Entry directory[DIRECTORY]{};
  int directory_count{0};
  uint32_t clock{0};
  bool saw_messages{false};  // the inbox sensor is chosen in the editor
  bool saw_nodes{false};     // the nodes sensor is chosen in the editor
  bool too_large{false};
  char stamp[40]{};    // the state of the inbox sensor last taken in
  char viewing[12]{};  // key of the chat open on the card now, "" for none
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
  float get_setup_priority() const override { return setup_priority::DATA; }
  Store *store(int tile);

 private:
  tessera::List<StoreSlot> stores_;
};

}  // namespace meshtastic_chat
}  // namespace esphome
