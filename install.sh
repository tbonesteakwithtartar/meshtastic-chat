#!/bin/bash
# Meshtastic chat for Tessera: sets up (or updates) the Home Assistant side in one go.
#
# Run it from the Terminal & SSH app in Home Assistant:
#
#   wget -qO /tmp/mesh_install.sh https://raw.githubusercontent.com/tbonesteakwithtartar/meshtastic-chat/main/install.sh && bash /tmp/mesh_install.sh
#
# What it does, each step only when needed:
#   1. switches on packages in configuration.yaml (a backup first),
#   2. downloads the package to /homeassistant/packages/meshtastic_chat.yaml (again on every run: that is the update),
#   3. writes /homeassistant/meshtastic_chat_config.yaml with your gateway's node number, found by itself
#      (an existing one is kept as it is),
#   4. checks the configuration and restarts Home Assistant; if the check fails, it puts everything back.
# Run it again at any time to update the package; your settings file stays.

set -u

REPO="https://raw.githubusercontent.com/tbonesteakwithtartar/meshtastic-chat/main"
CONFIG_DIR="${CONFIG_DIR:-/homeassistant}"
[ -d "$CONFIG_DIR" ] || CONFIG_DIR=/config
CONFIGURATION="$CONFIG_DIR/configuration.yaml"
PACKAGES="$CONFIG_DIR/packages"
PACKAGE="$PACKAGES/meshtastic_chat.yaml"
SETTINGS="$CONFIG_DIR/meshtastic_chat_config.yaml"
STAMP="$(date +%Y%m%d-%H%M%S)"

say() { printf '\n\033[1m%s\033[0m\n' "$*"; }
ok() { printf '  \033[32m✓\033[0m %s\n' "$*"; }
warn() { printf '  \033[33m!\033[0m %s\n' "$*"; }
BACKUP=""
OLD_PACKAGE=""
PACKAGE_WRITTEN=0
NEW_SETTINGS=0
# Everything this run changed, as it was before.
put_back() {
  [ -n "$BACKUP" ] && cp "$BACKUP" "$CONFIGURATION"
  if [ "$PACKAGE_WRITTEN" = 1 ]; then
    if [ -n "$OLD_PACKAGE" ]; then mv "$OLD_PACKAGE" "$PACKAGE"; else rm -f "$PACKAGE"; fi
  fi
  [ "$NEW_SETTINGS" = 1 ] && rm -f "$SETTINGS"
  return 0
}
fail() {
  printf '  \033[31m✗\033[0m %s\n' "$*"
  put_back
  exit 1
}

fetch() {  # fetch URL FILE
  if command -v curl >/dev/null 2>&1; then
    curl -fsSL "$1" -o "$2"
  else
    wget -qO "$2" "$1"
  fi
}

# A template rendered by Home Assistant itself (the app's own access to it), "" when that is not possible.
render() {
  [ -n "${SUPERVISOR_TOKEN:-}" ] || return 0
  local body
  body=$(printf '{"template": "%s"}' "$1")
  if command -v curl >/dev/null 2>&1; then
    curl -fsS -X POST -H "Authorization: Bearer $SUPERVISOR_TOKEN" -H "Content-Type: application/json" \
      -d "$body" http://supervisor/core/api/template 2>/dev/null
  else
    wget -qO- --header="Authorization: Bearer $SUPERVISOR_TOKEN" --header="Content-Type: application/json" \
      --post-data="$body" http://supervisor/core/api/template 2>/dev/null
  fi
}

# The gateways of the Meshtastic integration, from Home Assistant's own list of integrations.
gateways_from_storage() {
  local entries="$CONFIG_DIR/.storage/core.config_entries"
  [ -r "$entries" ] || return 0
  if command -v jq >/dev/null 2>&1; then
    jq -r '.data.entries[] | select(.domain == "meshtastic") | .unique_id // empty' "$entries" 2>/dev/null |
      grep -E '^[0-9]+$' | sort -u | tr '\n' ' '
  elif command -v python3 >/dev/null 2>&1; then
    python3 -c 'import json,sys
for e in json.load(open(sys.argv[1]))["data"]["entries"]:
    u = str(e.get("unique_id") or "")
    if e.get("domain") == "meshtastic" and u.isdigit(): print(u)' "$entries" 2>/dev/null | sort -u | tr '\n' ' '
  fi
}

REPLY=""
has_tty() { { true </dev/tty; } 2>/dev/null; }
ask() {  # ask PROMPT -> REPLY (from the terminal, also when the script itself comes from a pipe)
  REPLY=""
  if has_tty; then
    read -r -p "  $1 " REPLY </dev/tty || REPLY=""
  fi
}

say "Meshtastic chat for Tessera: Home Assistant setup"
[ -f "$CONFIGURATION" ] || fail "No $CONFIGURATION here. Run this in Home Assistant's Terminal & SSH app."
ok "Home Assistant's configuration is in $CONFIG_DIR"

# ---- The Meshtastic integration ------------------------------------------------------------------------------
NODES=$(render "{{ states.notify | selectattr('attributes.node_id', 'defined') | list | count }}")
if [ -z "$NODES" ]; then
  if [ -n "$(gateways_from_storage)" ]; then
    ok "The Meshtastic integration is set up"
  else
    warn "Could not find the Meshtastic integration. Set it up first (github.com/meshtastic/home-assistant)"
    warn "if it is not there yet; going on with the files."
  fi
elif [ "$NODES" = "0" ]; then
  warn "The Meshtastic integration shows no nodes yet. Set it up first (github.com/meshtastic/home-assistant),"
  warn "with your gateway node connected; the chat needs it. Going on with the files."
else
  ok "The Meshtastic integration knows $NODES nodes"
fi

# ---- 1. Packages on ------------------------------------------------------------------------------------------
say "1. Packages in configuration.yaml"
if grep -Eq '^[[:space:]]+packages:' "$CONFIGURATION"; then
  ok "Packages are on already"
  if ! grep -Eq 'packages:.*!include_dir_(named|merge_named)[[:space:]]+packages' "$CONFIGURATION"; then
    warn "They are not read from the packages folder; this script puts the package in $PACKAGES."
    warn "Check the packages: line in configuration.yaml if the chat does not show up."
  fi
else
  BACKUP="$CONFIGURATION.bak-$STAMP"
  cp "$CONFIGURATION" "$BACKUP"
  if grep -Eq '^homeassistant:' "$CONFIGURATION"; then
    # under the homeassistant: that is there, indented as its first line is
    INDENT=$(awk '/^homeassistant:/{f=1;next} f&&/^[[:space:]]+[^[:space:]#]/{match($0,/^[[:space:]]+/);print substr($0,1,RLENGTH);exit} f&&/^[^[:space:]#]/{exit}' "$CONFIGURATION")
    [ -n "$INDENT" ] || INDENT="  "
    sed -i "/^homeassistant:/a\\
${INDENT}packages: !include_dir_named packages" "$CONFIGURATION"
  else
    printf '\nhomeassistant:\n  packages: !include_dir_named packages\n' >>"$CONFIGURATION"
  fi
  ok "Packages switched on (the old file is ${BACKUP##*/})"
fi
mkdir -p "$PACKAGES"

# ---- 2. The package ------------------------------------------------------------------------------------------
say "2. The package"
if [ -f "$PACKAGE" ]; then
  OLD_PACKAGE="$CONFIG_DIR/meshtastic_chat_package.old-$STAMP"
  cp "$PACKAGE" "$OLD_PACKAGE"
fi
TMP=$(mktemp)
if fetch "$REPO/homeassistant/meshtastic_chat.yaml" "$TMP" && grep -q "mesh_send" "$TMP"; then
  mv "$TMP" "$PACKAGE"
  PACKAGE_WRITTEN=1
  ok "$( [ -n "$OLD_PACKAGE" ] && echo Updated || echo Downloaded ) $PACKAGE ($(grep -m1 -o 'version [0-9.]*' "$PACKAGE"))"
else
  rm -f "$TMP"
  fail "Could not download the package from GitHub (nothing changed). Is Home Assistant online?"
fi

# ---- 3. Your settings ----------------------------------------------------------------------------------------
say "3. Your settings"
if [ -f "$SETTINGS" ]; then
  ok "Kept your $SETTINGS"
else
  # The gateway: the Meshtastic integration keeps each gateway's node number as its entry's id; else ask
  # Home Assistant which nodes its channels go through.
  GATEWAYS=$(gateways_from_storage)
  [ -n "$GATEWAYS" ] || GATEWAYS=$(render "{{ states.notify | selectattr('attributes.gateways', 'defined') | map(attribute='attributes.gateways') | map('list') | sum(start=[]) | map('string') | unique | join(' ') }}")
  GATEWAY=""
  set -- $GATEWAYS
  if [ $# -eq 1 ]; then
    GATEWAY=$1
    ok "Found your gateway: node $GATEWAY"
  elif [ $# -gt 1 ]; then
    echo "  Your integration has more than one gateway: $*"
    ask "Which one is the screen's (a number from the list)?"
    GATEWAY=$REPLY
  fi
  while ! printf '%s' "$GATEWAY" | grep -Eq '^[0-9]+$'; do
    echo "  Your gateway's node number: Developer tools, Events, listen to meshtastic_api_text_message,"
    echo "  send the gateway a direct message from your phone; it is \"gateway\" in the event."
    ask "Gateway node number (digits only):"
    GATEWAY=$REPLY
    [ -n "$GATEWAY" ] || has_tty || fail "No gateway number; run the script again from the terminal."
  done
  cat >"$SETTINGS" <<EOF
# Your settings for the Meshtastic chat package (written by install.sh; yours to edit, never overwritten).

# Your gateway's node number (decimal).
gateway: $GATEWAY

# Seconds between two things reaching the screen, so quick messages are not merged.
pace: 2

# Optional. Channels and nodes are found by themselves. A channel here gets a name of your own and stays on top of
# the screen's Nodes list; a node here stays on top (its name is used only if the integration does not know it).
# Nicknames for nodes: on the screen, Nodes, Edit, Nickname.
channels: []
nodes: []
EOF
  NEW_SETTINGS=1
  ok "Wrote $SETTINGS"
fi

next_steps() {
  say "Home Assistant is ready. Then the screen, in Tessera:"
  cat <<'EOF'
  1. Tessera Screen Manager, Plugins: add a plugin by its link,
     https://github.com/tbonesteakwithtartar/meshtastic-chat , add it to your screen and build.
  2. Settings, Devices & services, ESPHome, your screen, Configure:
     tick "Allow the device to perform Home Assistant actions".
  3. In the layout editor, put the Mesh inbox tile on a page of its own, as large as the page;
     in its options choose sensor.mesh_inbox and sensor.mesh_directory.
  To update later: run this script again, then Update the plugin on each screen.
EOF
}

# ---- 4. Check and restart ------------------------------------------------------------------------------------
say "4. Checking the configuration"
if ! command -v ha >/dev/null 2>&1; then
  warn "No 'ha' command here: check and restart yourself (Developer tools, YAML, Check configuration, Restart)."
else
  if CHECK=$(ha core check 2>&1); then
    ok "The configuration is good"
    [ -n "$OLD_PACKAGE" ] && rm -f "$OLD_PACKAGE"
    next_steps
    say "Restarting Home Assistant (a minute or two)"
    echo "  This window loses its connection while it restarts: that is the end of the setup."
    ha core restart >/dev/null 2>&1 && ok "Restarted"
    exit 0
  else
    echo "$CHECK" | tail -15
    fail "The check failed, so everything is put back as it was. Send the lines above with an issue on GitHub."
  fi
fi
next_steps
