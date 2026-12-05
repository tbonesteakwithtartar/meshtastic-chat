# Meshtastic chat for Tessera (version 0.6.1)

A tile that shows your newest Meshtastic message. Tap it and a chat screen opens with tabs at the top:

- **Chats**: your conversations, newest first, with the last message, its time and an unread badge.
- **Nodes**: the channels and nodes you can start a chat with.
- **The open chat** (its name): bubbles as in iMessage, yours on the right in blue and the others on the left in
  grey, three quick replies and Type. Type brings up the keyboard along the bottom, with what you type just above
  it and a round blue send key.

The tab you are on is raised in white, in bold. Back goes one step back: keyboard, chat, list, then the card
closes. The tile on the page shows a blue badge with what is unread.

**Status: written and checked against stand-in headers (it compiles and its logic is tested), but not yet built
with the real Tessera firmware or run on a screen.** The first real build is the first real test.

```
tessera-plugin.yaml  plugin.yaml          the plugin: Tessera reads it from this repository
translations/en.json
components/meshtastic_chat/               __init__.py, meshtastic_chat.cpp, meshtastic_chat.h
homeassistant/meshtastic_chat.yaml        -> copy to /config/packages/ in Home Assistant
```

Add the plugin in Tessera's editor: Plugins page, add a plugin by its link, and paste
`https://github.com/tbonesteakwithtartar/meshtastic-chat`.

![The card and the tile](preview.png)

## How it works

```
mesh --radio--> gateway node --> Meshtastic integration --event--> package (yaml)
                                                                      |
                     sensor.mesh_inbox (newest message) + sensor.mesh_directory (channels and nodes)
                                                                      |
                                            Tessera tile + chat card on the screen
screen --tap Send--> script.mesh_send --> meshtastic.send_text --> gateway --radio--> mesh
```

The screen keeps the history itself (6 messages per chat, up to 12 chats). Home Assistant only holds the newest
message, so nothing grows in your database.

## Set up, step by step

### 1. Meshtastic in Home Assistant
1. Install the integration from https://github.com/meshtastic/home-assistant (HACS, custom repository), restart,
   and add your gateway node (Settings, Devices & services, Add integration, Meshtastic).
2. Find your **gateway's node number** (decimal). Easiest: Developer tools, Events, listen to
   `meshtastic_api_text_message`, send a message from a phone on the mesh, and read `gateway` in the event.
   (A node id like `!4338d2fc` is hexadecimal; the decimal number is `int("4338d2fc", 16)`.)
   The `from` of a message is the sender's node number in the same form.

### 2. The Home Assistant package
1. If you do not use packages yet, add to `configuration.yaml`:

       homeassistant:
         packages: !include_dir_named packages

2. Copy `homeassistant/meshtastic_chat.yaml` to `/config/packages/`.
3. Edit the `mesh:` block near the top of that file (it exists once; the rest of the file reuses it):
   - `gateway`: your gateway's node number.
   - `channels`: the channels you want in the list (the channel number on your gateway, and a name).
   - `nodes`: nodes you want to find in the list at once (node number and a name). A node that messages you is
     added by itself under its number (`!4338d2fc`); put it here to see a name instead.
   - `pace`: seconds between two messages reaching the screen (2 is fine).
4. Settings, System, Developer tools, YAML, Check configuration. Then restart Home Assistant.
5. If you ran version 0.2: delete the old file's sensors `sensor.mesh_c1` to `sensor.mesh_c5` in Settings,
   Entities (they stay behind as unavailable).
6. Test **without any radio traffic**: Developer tools, Events, fire event `mesh_chat` with

       {"key": "c0", "sender": "Anna", "node": 222222222, "text": "Test message"}

   `sensor.mesh_inbox` now has a message and `sensor.mesh_directory` lists your channels and nodes.

### 3. The plugin on the screen
1. In the Tessera editor, open the Plugins page and add a plugin by its link:
   `https://github.com/tbonesteakwithtartar/meshtastic-chat`. Without a release it shows as a test plugin that
   follows this repository's main branch.
2. (Or, without GitHub: copy this repository's files to `/config/tessera-plugins/meshtastic_chat/`, so that
   `/config/tessera-plugins/meshtastic_chat/tessera-plugin.yaml` exists, beside your ESPHome folder.)
3. Add it to your screen and press Install. This builds the screen's firmware once, which takes several minutes;
   wait for it to finish. After a push to this repository, Build again in the plugin's details takes the new code.
4. The plugin needs **plugin API 0.29** or newer (the current Tessera release). On 0.29 a key does not light by
   itself under a finger, and two quick taps on the same key count as one: type a double letter a little slower.
   From 0.31 (Tessera's dev version, and its next release) both work.
5. Let the screen run Home Assistant actions: Settings, Devices & services, ESPHome, your screen, Configure,
   switch on "Allow the device to perform Home Assistant actions". Without this a tap on Send does nothing.

### 4. The tile
1. In the editor place the **Mesh inbox** tile (2x2 up to 4x4 cells).
2. In its options choose `sensor.mesh_inbox` as Inbox sensor and `sensor.mesh_directory` as Nodes sensor, and
   write your three quick replies. Save and install.
3. The tile shows the test message. Tap it: the list shows the chat with Anna. Tap **Nodes** and pick a node or a
   channel to start a chat; type with the keyboard or use a quick reply.

### 5. Try it for real
Send a message to the gateway's channel or as a direct message from a phone: it should show on the tile within
a few seconds. Reply from the screen: Home Assistant's logbook shows `Mesh send` ran, and a moment later your
message shows in the chat as "Me".

## If something does not work

| What you see | Look at |
|---|---|
| The build fails with "plugin API too new" | Step 3.4: use the dev version of Tessera. |
| The build fails with a compiler error | Send me the last lines of the build log. This is the first build on real headers. |
| The tile says "Choose the inbox sensor" | Step 4.2: pick both sensors in the tile's options. |
| The sensors do not exist | Check configuration, restart, and fire the test event (step 2.6). |
| Messages arrive in Home Assistant but not on the tile | Developer tools, States: does `sensor.mesh_inbox` change? If yes, the tile's options point at the wrong sensor. |
| A message never shows on the tile | Developer tools, Events, listen to `meshtastic_api_text_message`: is `gateway` the number in your package, and `to` either `node: null` (channel) or `node` = the gateway (direct)? |
| Send does nothing | Step 3.5, and Settings, Automations & scenes, Scripts, Mesh send, Traces. |
| "Sent to Home Assistant" but the mesh got nothing | That only means Home Assistant took the request. Check the script's trace and the Meshtastic integration's log. |

## Limits
- Lists do not scroll: Tessera gives a plugin's card taps only (a finger that moves is ignored), so a long list
  has pages, with Up and Down at the bottom and the page number between them.
- A chat shows as many of its last 8 messages as fit above the keys; older ones are not shown.
- On a small screen (the 2.8-inch one) the keyboard keys are about 6 mm wide, under Tessera's 7 mm, and with the
  keyboard open there is no room left for the chat itself.
- The Nodes list holds the channels and nodes you wrote in the package plus nodes that have messaged you, 24 at
  most. It is **not** every node your gateway has ever heard: I found no list of those in the integration's
  documentation that I could rely on. After a Home Assistant restart the "heard" part may start empty on some
  versions and fills again as nodes speak; your own list is always there.
- Heard nodes show as `!4338d2fc` until you name them under `nodes:`.
- History is what the screen saw since it started, eight messages per chat, twelve chats. A restart clears it.
- Messages that arrive while the tile's page was never shown may be missing from the history.
- The keyboard is lower case, with numbers and punctuation. 200 characters at most. Emoji may not show.
- "Sent to Home Assistant" does not mean the mesh received it.
