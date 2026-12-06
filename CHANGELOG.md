# Changelog

## 0.8.4 - 2026-12-06
- **The popup's message** stands in a grey bubble, in larger letters.
- **Bubbles** are rounded rectangles again, without the pointed tail.
- **Last heard on a small screen**: the Nodes list on a 4-inch screen now shows each node's battery, signal, hops
  and when it was last heard under its name, as on a large one (a row was one line there, which hid it).

## 0.8.3 - 2026-12-06
- **The popup drawn whole on every page**: during its first second the popup has the screen draw it, and the dim
  around it, once more. On a Guition 4848S040 a popup over a quiet page (nothing on it changing) stayed a pale,
  see-through card without its words; over the inbox page, which changes with the new message, it was fine.

## 0.8.2 - 2026-12-06
- **The popup follows the screen's look**: Tessera's own card, light on a light look and dark on a dark one, with the
  words in its ink, the quick replies outlined in blue and Open filled. No dark panels of its own any more, so it is
  the plain rounded card again.

## 0.8.1 - 2026-12-06
- **The popup on a sleeping screen**: a direct message that comes while the screen is dark wakes it first, and the
  popup shows a second later, once the screen has drawn its page again. Shown in the same moment as the wake, the
  wake's redraw washed the popup out (a pale, see-through card without words).

## 0.8.0 - 2026-12-05
- **The page is the inbox**: the Mesh inbox tile, made as large as the page (or 4x4), is the inbox itself, with the
  Chats and Nodes tabs and Edit. A chat opens on the card with its keyboard; Back goes straight back to the page.
- **Every look reads**, also a see-through (glass) one: surfaces are the screen's ink laid thinly over the card,
  never solid blocks in the card's pale colour, so the tabs, keys, rows and bubbles show and their words read.
- **The popup** is a dark solid panel with white words on every look, the quick replies outlined and Open in blue.
- **Pointed speech bubbles**: the last bubble of a run has a real tail, a point at its bottom outer corner.
- **Coloured avatars**, one of four colours per chat, with white initials.
- **Real names**: a node shows by its own name as the mesh knows it. A name in the config file's `nodes:` is only
  for a node the integration does not know by name.
- **Nicknames**: Nodes, Edit, Nickname on a node; the nickname shows beside its name ("estafette pc (Boat)"), on
  every screen, and Home Assistant keeps it (script.mesh_nickname, sensor.mesh_nicknames). Empty takes it away.
- New in the package, so download it again: script.mesh_nickname and sensor.mesh_nicknames.

## 0.7.2 - 2026-12-05
- **Last seen for every node**: Home Assistant now follows every packet the gateway hears (sensor.mesh_seen), so the
  Nodes list shows when each node was last heard, its SNR and hops, and its battery from its telemetry, for all nodes,
  not only the ones the integration makes a device for. Nodes heard most recently come first.
- **The tile is the list of chats** when it has room for three: avatar, name, last message, time and a blue dot while
  unread. A tap on a chat opens it. A smaller tile stays the newest chat with its badge.
- **Delete chats**: Edit on the Chats list, then Delete on a chat and Sure? to confirm. It goes from every screen and
  from Home Assistant's history (script.mesh_forget), so it does not come back after a restart.
- New in the package, so download it again: sensor.mesh_seen and script.mesh_forget.

## 0.7.1 - 2026-12-05
- The popup has a solid panel under its words and keys, so it reads on a see-through look (a glass theme), where
  the page behind used to show through it.

## 0.7.0 - 2026-12-05
- **The Nodes list fills itself**: every channel of your gateway by its own name, and every node the Meshtastic
  integration knows, besides the ones in your config file. The gateway itself is left out.
- **Node status** on the Nodes list: battery, SNR, hops ("direct" for none) and when it was last heard, for the nodes
  the integration follows (the ones chosen in its options).
- **History after a restart**: Home Assistant keeps the last 48 messages (sensor.mesh_log); the screen asks for the
  newest of each chat when it starts, and for a chat's last 8 when you open it (script.mesh_history).
- **Delivered**: a message you send asks the mesh for an acknowledgement. With the integration's Mesh Chat on, your
  newest message then says Delivered, Sent or Not delivered.
- **Reactions**: a reaction (a tapback from the Meshtastic app) shows as a small badge on the message it answers.
- **Popup**: a direct message lights the screen with who sent it, what, and the quick replies to answer from, and
  Open to go to the chat. Setting "Mesh chat popup".
- **Chime**: on a screen with a speaker, a short chime for a message that comes in. Setting "Mesh chat sound".
- **Keyboard**: a Shift key (capitals, and a capital by itself at the start of a sentence), and a second page of
  symbols.
- Your gateway and names move to their own file, /homeassistant/meshtastic_chat_config.yaml, so an update replaces
  only the package. **Make that file before you put in the new package** (README, "Update from 0.6").

## 0.6.1 - 2026-12-05
- Builds on the current Tessera release (plugin API 0.29), not only on its dev version (0.31). On 0.29 a key does
  not light by itself under a finger, and two quick taps on the same key count as one; from 0.31 both work as
  before, with no change to the plugin.

## 0.6.0 - 2026-12-05
- The look of a phone's messages app (iMessage):
  - Your messages in blue bubbles with white text, the others in grey, on the plain card. Bubbles are round
    (a pill for one line); messages of one sender in a row stand close together and only the last has a tail.
  - In a channel the sender's name stands small and grey over their first bubble.
  - After a pause of 15 minutes or more the time stands centred over the message ("Today 08:20"), instead of a
    time in every bubble. "Sent" stands under your newest message.
  - The chat list as on a phone: grey avatars with white initials, a blue dot while unread, the time with a ›,
    and hairlines between the rows.
  - The tabs are a segmented control: a grey groove, the tab you are on raised in white and bold.
  - The keyboard: white keys with a shadow on a grey tray, 123 and delete (⌫) in darker keys, and a round blue
    send key with an arrow (↑) at the end of a rounded text field.
  - Quick replies are outlined chips in blue; Type is a blue chip.
  - The tile shows a grey avatar and a blue unread badge. It no longer turns mint.
- The ✓✓ ticks and the warm chat background of 0.5 are gone.

## 0.5.0 - 2026-12-05
- A new look. Keys and tabs are brushed silver with a soft sheen, and the tab you are on glows in the accent
  colour, in bold.
- Every chat and node has a round avatar with its initials, in one of the four colours of the Tessera mark. The
  same name always gets the same colour.
- Unread chats have a green badge and a green time, as in WhatsApp.
- In a chat: a warm background, bubbles with a small tail, each person's name in their own colour, and ticks
  (✓✓) after the time of what you sent.
- The keyboard sits on a silver tray, with the text in a rounded field and a glowing Send key.
- Page dots (●○○) between Up and Down instead of page numbers.
- The tile shows the newest chat's avatar, a green unread badge and the time of the last message, and turns
  mint while something is unread.
- All colours are the screen's own (theme roles, mixed), so it all follows light and dark.

## 0.4.0 - 2026-12-05
- Tabs at the top of the card: Chats, Nodes and the open chat. The one you are on is bold and darker.
- Silver keys, tabs and framed rows, mixed from the screen's own colours so they work in light and dark.
- The chat shows speech bubbles: yours on the right in green, the others on the left in silver, with the
  sender's name in a channel and the time at the end of the last line.
- The keyboard sits along the bottom of the glass, with the line you type and Send right above it and the chat
  above that. It stays open after Send, for the next line.
- The keyboard is always the familiar q-to-p layout.
- Lists show Up and Down only when there is another page, with the page number between them ("1 / 3").
  Chats show the time of their last message and an unread badge.
- On small screens (the compact look) a list row is one line, so several fit, and bubbles leave out the time.
- Keeps 8 messages per chat (was 6).
- Home Assistant package unchanged since 0.3.

## 0.3.0 - 2026-12-05
- Up to 12 chats at once (was 5). They appear by themselves when a message arrives; the quietest one makes way
  for a new one. A chat shows how many messages are unread.
- A **Nodes** list: the channels and nodes you listed in Home Assistant, plus every node that has messaged you.
  Tap one to start a chat with it, no setup per chat any more.
- Lists have pages (< and >), so any number of rows fits any screen.
- Keys light under a finger (`ui::takes_taps`).
- The keyboard fits the glass: ten keys to a row where 7 mm each fits, fewer and more rows on a small screen.
  Delete moved to the bottom row.
- One inbox sensor and one nodes sensor replace the five `sensor.mesh_c1..c5`. **New Home Assistant file and
  new tile options: replace the old file and choose the two sensors again.**
- Messages reach the screen at least `pace` seconds apart, so two quick messages are not merged into one.
- Lists and texts the plugin keeps are in PSRAM (`tessera::List`), as the API asks.

## 0.2.0 - 2026-12-05
- One tile that opens a chat screen with a conversation list, history, quick replies and a keyboard.
- New Home Assistant file: replace the old one.

## 0.1.1 - 2026-12-05
- Builds on current Tessera: declares plugin API 0.4.

## 0.1.0 - 2026-12-05
- First version: one tile per conversation with a one-tap quick reply.
