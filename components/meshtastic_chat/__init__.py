"""Meshtastic chat: a tile and a chat card for a Meshtastic mesh through Home Assistant.

The settings "Mesh chat popup" and "Mesh chat sound" are switches of plugin.yaml. The speaker comes from the part
parts/sound.yaml, which the app offers and builds only on a screen with a speaker (the feature `speaker`); with it the
chime sounds/chime.wav beside this file is built in and played for a message that comes in.
"""
from pathlib import Path

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import smart_display, switch
from esphome.const import CONF_ID

DEPENDENCIES = ["smart_display"]

CONF_POPUP_ON = "popup_on"
CONF_SOUND_ON = "sound_on"
CONF_SPEAKER = "speaker"
CHIME = Path(__file__).parent / "sounds" / "chime.wav"

ns = cg.esphome_ns.namespace("meshtastic_chat")
MeshtasticChat = ns.class_("MeshtasticChat", cg.Component)


def _speaker_id(value):
    from esphome.components import speaker

    return cv.use_id(speaker.Speaker)(value)


def check_chime(config):
    if CONF_SPEAKER in config:
        smart_display.read_sound(CHIME)
    return config


CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(MeshtasticChat),
            cv.Optional(CONF_POPUP_ON): cv.use_id(switch.Switch),
            cv.Optional(CONF_SOUND_ON): cv.use_id(switch.Switch),
            cv.Optional(CONF_SPEAKER): _speaker_id,
        }
    ).extend(cv.COMPONENT_SCHEMA),
    check_chime,
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    await smart_display.register_plugin(var, __file__)
    if CONF_POPUP_ON in config:
        cg.add(var.set_popup_on(await cg.get_variable(config[CONF_POPUP_ON])))
    if CONF_SOUND_ON in config:
        cg.add(var.set_sound_on(await cg.get_variable(config[CONF_SOUND_ON])))
    if CONF_SPEAKER in config:
        cg.add_define("MESHTASTIC_CHAT_SOUND")
        cg.add(var.set_speaker(await cg.get_variable(config[CONF_SPEAKER])))
        cg.add(var.set_chime(smart_display.sound(config[CONF_ID], "chime", CHIME)))
