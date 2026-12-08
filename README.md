# Meshtastic chat for Tessera (version 0.8.4)

Chat on your Meshtastic mesh from a Tessera screen, the way you chat on a phone.

![The inbox, the nodes with their status, a chat and the popup](preview.png)

- **The tile** made as large as the page is the inbox itself: Chats and Nodes, Edit. Tap a chat and it opens with
  its keyboard; Back goes back to the page. A smaller tile shows the newest chat with a badge of what is unread.
- **Chats**: your conversations, newest first, with a blue dot while unread. **Edit** lets you delete a chat (Delete,
  then Sure?), from every screen and from Home Assistant's history.
- **Nodes**: every channel of your gateway and every node the gateway hears, by its own name, with when it was last
  heard, its signal (SNR), hops and battery. Tap one to start a chat. **Edit**, **Nickname** gives a node a name of
  your own, shown beside its own name.
- **A chat**: rounded bubbles as in iMessage, yours on the right in blue. Reactions from the Meshtastic app show as a badge on
  the message, and your newest message says **Delivered**, **Sent** or **Not delivered**. Three quick replies and Type.
- **The keyboard** lies along the bottom of the glass, with Shift (and a capital by itself at the start of a
  sentence), numbers and a second page of symbols, and a round send key.
- **A popup** for a direct message: who sent it, the message in a bubble, and the quick replies to answer from, or
  Open to go to the chat. A sleeping screen wakes for it.
- **A chime** for a message that comes in, on a screen with a speaker.
- **History after a restart**: Home Assistant keeps the last 48 messages and gives them back to the screen.
- **Every look**: light, dark and see-through, on large screens and on the 4-inch square ones.

**Status:** beta. In daily use on a Guition ESP32-S3-4848S040 (Tessera firmware 0.72, plugin API 0.31); passes
Tessera's own plugin check and builds against plugin API 0.29 and newer.

```
install.sh                                            sets up Home Assistant in one go
tessera-plugin.yaml  plugin.yaml  parts/sound.yaml     the plugin: Tessera reads it from this repository
translations/en.json
components/meshtastic_chat/                           __init__.py, meshtastic_chat.cpp/.h, sounds/chime.wav
homeassistant/meshtastic_chat.yaml                    -> /homeassistant/packages/ (do not edit)
homeassistant/meshtastic_chat_config.example.yaml     -> /homeassistant/meshtastic_chat_config.yaml (yours)
```

## How it works

```
mesh --radio--> gateway node --> Meshtastic integration --event--> package (yaml)
                                                                      |
     sensor.mesh_inbox (newest message, reaction or delivery)   sensor.mesh_directory (channels, nodes, status)
     sensor.mesh_log (last 48, for script.mesh_history)               |
                                            Tessera tile, chat card and popup on the screen
screen --tap Send--> script.mesh_send --> meshtastic.send_text (with ack) --> gateway --radio--> mesh
```

## Set up

You need the Meshtastic integration (github.com/meshtastic/home-assistant) with your gateway node, and Tessera.

### Quick setup: one command

In Home Assistant's **Terminal & SSH** app, paste:

    wget -qO /tmp/mesh_install.sh https://raw.githubusercontent.com/tbonesteakwithtartar/meshtastic-chat/main/install.sh && bash /tmp/mesh_install.sh

It switches on packages (with a backup of `configuration.yaml`), downloads the package, writes your settings file
with your gateway's node number (found by itself, or it asks), checks the configuration and restarts Home Assistant.
If the check fails it puts everything back. Run it again at any time to update the package; your settings stay.
Then go on with step 6 below. Steps 1 to 5 are the same by hand.

### 1. Find your gateway's node number

Developer tools, Events (`/developer-tools/event`), listen to `meshtastic_api_text_message`, and send a direct
message to the gateway from a phone. `gateway` in the event is your gateway's node number (decimal). `to.channel` of
a channel message is that channel's number on your gateway.

### 2. Switch on packages

In `configuration.yaml`, if it is not there yet:

    homeassistant:
      packages: !include_dir_named packages

From the Terminal & SSH app:

    cp /homeassistant/configuration.yaml /homeassistant/configuration.yaml.bak
    mkdir -p /homeassistant/packages
    printf '\nhomeassistant:\n  packages: !include_dir_named packages\n' >> /homeassistant/configuration.yaml

### 3. Your settings file

`/homeassistant/meshtastic_chat_config.yaml`, beside `configuration.yaml` (**not** in `packages/`):

```yaml
gateway: 111111111           # your gateway's node number (step 1)
pace: 2                      # seconds between two things reaching the screen
channels:                    # optional: a name of your own, and on top of the Nodes list
  - { channel: 0, name: Primary }
nodes: []                    # optional: nodes to keep on top of the Nodes list
```

Or download the example and edit it:

    wget -O /homeassistant/meshtastic_chat_config.yaml https://raw.githubusercontent.com/tbonesteakwithtartar/meshtastic-chat/main/homeassistant/meshtastic_chat_config.example.yaml
    nano /homeassistant/meshtastic_chat_config.yaml

Channels and nodes are found by themselves, and a node always shows by its own name. A name under `nodes:` is used
only for a node the integration does not know by name; to call a node something of your own, give it a nickname on
the screen (Nodes, Edit, Nickname).

### 4. The package

    wget -O /homeassistant/packages/meshtastic_chat.yaml https://raw.githubusercontent.com/tbonesteakwithtartar/meshtastic-chat/main/homeassistant/meshtastic_chat.yaml
    ha core check
    ha core restart

### 5. Test Home Assistant before the screen

- Developer tools, Events, fire `mesh_chat` with `{kind: msg, key: c0, sender: Anna, node: 1, text: Test}`:
  `sensor.mesh_inbox` shows it, `sensor.mesh_log` counts it.
- Developer tools, Actions: `script.mesh_send` with `conversation: n<a node number>` and `text: Hello` arrives on
  that node; `conversation: c0` on channel 0.
- `script.mesh_history` (no fields) answers the newest message of each chat.

### 6. The plugin on the screen

1. Tessera, Plugins: add a plugin by its link, `https://github.com/tbonesteakwithtartar/meshtastic-chat`.
2. Add it to your screen and Install (a build of several minutes). On a screen with a speaker, tick "Chime on the
   speaker" under When building for the chime. If the build stops at "Failed to upload" (Wi-Fi), just try again.
3. ESPHome integration, your screen, Configure: **Allow the device to perform Home Assistant actions**.
4. Place the **Mesh inbox** tile on a page of its own, as large as the page: that page is your inbox. (A smaller
   tile, 2x2 to 4x4, shows the newest chat and opens the inbox on a card.) In its options choose `sensor.mesh_inbox`
   and `sensor.mesh_directory`, and your quick replies.

The settings **Mesh chat popup** and **Mesh chat sound** are on the screen's settings page, in the editor (the
plugin's details on the screen's Plugins tab) and in Home Assistant, and change at once.

### For "Delivered" and the node status

- **Delivered** needs the integration's **Mesh Chat** on for your gateway (the integration's options). Without it a
  message you send stays "Sent".
- **Last heard, SNR and hops** come for every node from the packets the gateway hears (sensor.mesh_seen), from when
  the package is in; **battery** from a node's telemetry, which most nodes send every half hour or so.

## Updating

1. Run the setup command again (or download the package over the old one, step 4, then `ha core check` and
   `ha core restart`). The CHANGELOG says when a version needs this.
2. In Tessera, **Update** the plugin on each screen (or **Build again**): a screen stays on the version it was built
   with until then.

From 0.7 or older: a node listed under `nodes:` in your config file now shows by its own name; take out a name there
that is wrong and give the node a nickname on the screen instead. From 0.6: write the settings file (step 3) with the
gateway, channels and nodes of the old package's `mesh:` block first.

## If something does not work

| What you see | Look at |
|---|---|
| `ha core check` names `meshtastic_chat_config.yaml` | The file is missing, or not beside `configuration.yaml`. |
| The tile says "Choose the inbox sensor" | The tile's options: `sensor.mesh_inbox` and `sensor.mesh_directory`. |
| Messages reach Home Assistant, not the tile | Developer tools, States: does `sensor.mesh_inbox` change? Is `gateway` right? |
| Send does nothing | "Allow the device to perform Home Assistant actions"; Scripts, Mesh send, Traces. |
| Always "Sent", never "Delivered" | Mesh Chat on in the integration's options; a channel message is never "Delivered" (no one recipient answers). |
| No history after a restart | Developer tools, Actions: `script.mesh_history` answers? The screen's log shows the question. |
| Nodes show no battery | A node's battery comes with its telemetry, about every half hour. |
| The build fails | "Failed to upload": Wi-Fi, try again. Otherwise open an issue with the last lines of the build log. |

## Limits

- Lists do not scroll: Tessera gives a plugin's card taps only, so long lists have pages (Up, Down and dots).
- A chat shows as many of its last 8 messages as fit; Home Assistant keeps the last 48 of all chats.
- The Nodes list holds 24: your channels and nodes, then who messaged you, then the nodes the integration follows,
  then the rest by name.
- A reaction to one of *your* messages lands on your newest message of that chat: the integration does not say the
  id of a message sent with a delivery report.
- Reactions and emoji show where the screen's font has them; otherwise a reaction shows as "+1".
- `sensor.mesh_log` holds up to 48 messages in one attribute (about 12 KB), which the recorder writes at every
  message, and `sensor.mesh_seen` changes whenever a node is heard (at most every 2 minutes per node). To keep both
  out of the database, add to `configuration.yaml`:

      recorder:
        exclude:
          entities:
            - sensor.mesh_log
            - sensor.mesh_seen

  (merge it with a `recorder:` you have already).
- The keyboard writes ASCII; 200 characters at most. On the 2.8-inch screen there is no room for the chat while the
  keyboard is open, and the keys are a little under 7 mm.
- On plugin API 0.29 a key does not light by itself under a finger, and two quick taps on the same key count as one;
  from 0.31 both work.
