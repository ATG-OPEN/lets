# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 ATG
"""Sentences for the trainer: commands in many wordings, each word tagged (nnlib.TAGS) and the
sentence classed (action, condition). Names of things are made up as well as common ones, so the
network learns where a name stands, not the names: a device's own names work without training.

    python gen.py N [SEED]      prints N examples as JSON lines (a look at what it makes)
"""
import json
import random
import sys

import nnlib

DEVICES = ["led", "led1", "led2", "led3", "light", "lights", "lamp", "relay", "relay1", "relay2", "pump",
           "fan", "heater", "valve", "motor", "buzzer", "siren", "output", "out1", "out2", "ch1", "ch3",
           "ch8", "camera", "cam-1", "laser", "lock", "socket", "outlet", "plug", "display", "backlight",
           "ind1", "ind2", "do3", "alarm", "cooler", "compressor", "router", "modem", "pp1", "pp4", "horn",
           "beacon", "strobe", "gate", "door", "boiler", "charger", "inverter", "ups", "radio", "fan2",
           "pump2", "aircon", "ac", "dehumidifier", "projector", "speaker", "printer", "server", "nas"]
MULTI = [["water", "pump"], ["front", "light"], ["back", "door"], ["main", "fan"], ["ch3", "limit"],
         ["channel", "3"], ["relay", "2"], ["led", "1"], ["led", "4"], ["output", "4"], ["port", "2"],
         ["socket", "3"], ["fan", "2"], ["pump", "1"], ["light", "2"], ["ch", "5"], ["out", "6"],
         ["garden", "lights"], ["roof", "fan"], ["power", "supply"], ["camera", "power"], ["usb", "port"],
         ["all", "channels"], ["all", "outputs"], ["pdu", "channel", "2"], ["pdu", "output", "7"]]
# names as the boards' node descriptions say them (/cfg/nodes, `desc`; owner 2026-12-11: "turn off
# port power" without knowing the node is pp1): words that are also verbs or sensors elsewhere
# ("power", "input", "led") must stay in the name. N: a number
DESC_NAMES = [["port", "power"], ["port", "power", "N"], ["status", "led"], ["status", "led", "N"],
              ["link", "led", "N"], ["digital", "output", "N"], ["digital", "input", "N"], ["input", "N"],
              ["output", "N"], ["relay", "N"], ["outlet", "N"], ["main", "power"], ["port", "N", "power"],
              ["power", "output", "N"], ["24v", "output", "N"], ["link", "power", "N"], ["everything"],
              ["all", "ports"], ["all", "port", "power"], ["port", "lights"], ["power", "led"]]
SENSORS = ["voltage", "vin", "vout", "current", "temperature", "temp", "humidity", "pressure", "power",
           "load", "battery", "level", "speed", "rpm", "t1", "ain3", "adc2", "frequency", "flow", "c2out",
           "c5out", "uptime", "status", "state", "signal"]
SENSORS_MULTI = [["input", "voltage"], ["battery", "voltage"], ["ch2", "current"], ["output", "current"],
                 ["tank", "level"], ["room", "temperature"], ["water", "temp"], ["supply", "voltage"],
                 ["fan", "speed"], ["total", "current"], ["light", "level"], ["cpu", "temp"]]
UNITS = {
    "V": ["v", "V", "volt", "volts", "mV", "mv"],
    "A": ["a", "A", "amp", "amps", "mA", "ma", "ampere"],
    "C": ["c", "C", "degrees", "deg", "celsius"],
    "%": ["%", "percent"],
    "W": ["w", "W", "watts"],
}
SENSOR_UNIT = {"voltage": "V", "vin": "V", "vout": "V", "battery": "V", "current": "A", "c2out": "A",
               "c5out": "A", "temperature": "C", "temp": "C", "t1": "C", "humidity": "%", "level": "%",
               "power": "W", "load": "%"}
DUR = ["ms", "msec", "milliseconds", "s", "sec", "secs", "second", "seconds", "min", "minute", "minutes"]

R = random.Random()


def pick(xs):
    return R.choice(xs)


def made_up():
    c, v = "bcdfghjklmnprstvwz", "aeiou"
    s = "".join(pick(c) + pick(v) for _ in range(R.randint(1, 3)))
    if R.random() < 0.3:
        s = s[:-1] + pick(c)
    r = R.random()
    if r < 0.35:
        s += str(R.randint(1, 12))
    elif r < 0.45:
        s += "-" + str(R.randint(1, 9))
    elif r < 0.5:
        s += "_" + pick(["a", "b", "main", "aux", "x"])
    return s


def thing(tag, sensor=False):
    """a name: [(text, tag, glue)]"""
    r = R.random()
    if r < 0.3:
        words = [made_up()]
    elif sensor and R.random() < 0.12:
        q, p = pick(["temperature", "humidity", "voltage", "current", "level", "pressure", "speed"]), \
            pick(["room", "tank", "battery", "ch2", "pump", "motor", "kitchen", "input", made_up()])
        segs = [(q, tag, False), ("of", "O", False)]
        if R.random() < 0.6:
            segs.append(("the", "O", False))
        return segs + [(p, tag, False)], [q, p]
    elif sensor:
        words = list(pick(SENSORS_MULTI)) if R.random() < 0.3 else [pick(SENSORS)]
    elif R.random() < 0.18:
        # a numbered channel of a PDU / board: "pdu channel 1", "output 12", "ch 3" (2026-12-10:
        # "pdu channel 1 turn on" gave `on 1`)
        words = [pick(["channel", "ch", "output", "outlet", "port", "socket", "relay", "line", "out"]),
                 str(R.randint(1, 16))]
        if R.random() < 0.4:
            words = [pick(["pdu", "pdu24", "pdu220", "board", "rack", "main", "power"])] + words
        if R.random() < 0.35:
            # a part of the channel: "channel 2 limit" (set channel2_limit 6.5, not set channel2)
            words = words + [pick(["limit", "current", "fuse", "voltage", "power", "load", "state", "trip"])]
    elif R.random() < 0.22:
        words = [str(R.randint(1, 12)) if w == "N" else w for w in pick(DESC_NAMES)]
    else:
        words = list(pick(MULTI)) if R.random() < 0.3 else [pick(DEVICES)]
    segs = []
    a = R.random()
    if a < 0.35:
        segs.append((pick(["the", "my", "our", "that", "this"]), "O", False))
    for w in words:
        segs.append((w, tag, False))
    return segs, words


def number(kind=None):
    r = R.random()
    if kind == "dur":
        return str(R.choice([1, 2, 3, 5, 10, 20, 30, 50, 100, 200, 250, 300, 500, 750, 1000, 1500, 2000]))
    if r < 0.6:
        return str(R.randint(0, 100) if R.random() < 0.8 else R.randint(100, 5000))
    return "%d.%d" % (R.randint(0, 99), R.randint(0, 9)) if R.random() < 0.8 else "%d.%02d" % (R.randint(0, 9), R.randint(0, 99))


def val(tag, utag, unit_kind=None, unit_p=0.6, dur=False):
    """a number and maybe its unit, glued (5V) or not (5 V)"""
    segs = [(number("dur" if dur else None), tag, False)]
    if dur:
        u = pick(DUR) if R.random() < 0.9 else None
    else:
        k = unit_kind or pick(list(UNITS))
        u = pick(UNITS[k]) if R.random() < unit_p else None
    if u:
        glue = R.random() < 0.5 and u[0].isalpha() or u == "%" and R.random() < 0.7
        segs.append((u, utag, glue))
    return segs


def o(*words):
    return [(w, "O", False) for w in " ".join(words).split()]


def politeness(segs):
    r = R.random()
    if r < 0.12:
        segs = o(pick(["please", "hey", "ok", "now", "so", "hi", "pls"])) + segs
    elif r < 0.24:
        segs = o(pick(["can you", "could you", "would you", "i want you to", "i need you to", "go and",
                       "can u", "you should", "i would like you to", "kindly", "try to"])) + segs
    if R.random() < 0.12:
        segs = segs + o(pick(["please", "now", "right now", "thanks", "asap", "immediately", "for me",
                              "thank you", "quickly", "and thanks", "and thank you", "thanks a lot", "ok",
                              "please and thanks", "if you can"]))
    return segs


ON = [["turn", "on", "X"], ["turn", "X", "on"], ["switch", "on", "X"], ["switch", "X", "on"], ["power", "on", "X"],
      ["power", "up", "X"], ["enable", "X"], ["activate", "X"], ["start", "X"], ["X", "on"], ["on", "X"],
      ["put", "X", "on"], ["set", "X", "on"], ["make", "X", "on"], ["start", "up", "X"], ["light", "up", "X"],
      ["energize", "X"], ["i", "want", "X", "on"], ["X", "should", "be", "on"], ["get", "X", "running"],
      ["fire", "up", "X"], ["bring", "X", "up"], ["run", "X"], ["give", "power", "to", "X"], ["connect", "X"],
      ["X", "on", "please"], ["let", "X", "run"], ["wake", "up", "X"], ["engage", "X"], ["open", "X"],
      ["make", "sure", "X", "is", "on"], ["make", "sure", "X", "is", "powered", "on"], ["keep", "X", "on"],
      ["ensure", "X", "is", "on"], ["have", "X", "on"], ["leave", "X", "on"],
      ["X", "turn", "on"], ["X", "switch", "on"], ["X", "power", "on"], ["X", "turn", "it", "on"],
      ["X", "enable"], ["X", "on", "now"], ["X", "needs", "to", "be", "on"], ["X", "go", "on"]]
OFF = [["turn", "off", "X"], ["turn", "X", "off"], ["switch", "off", "X"], ["switch", "X", "off"],
       ["power", "off", "X"], ["power", "down", "X"], ["disable", "X"], ["deactivate", "X"], ["stop", "X"],
       ["X", "off"], ["off", "X"], ["put", "X", "off"], ["set", "X", "off"], ["kill", "X"], ["cut", "X"],
       ["cut", "power", "to", "X"], ["shut", "down", "X"], ["shut", "off", "X"], ["shut", "X", "down"],
       ["i", "want", "X", "off"], ["X", "should", "be", "off"], ["disconnect", "X"], ["close", "X"],
       ["stop", "running", "X"], ["unpower", "X"], ["halt", "X"], ["disengage", "X"], ["X", "off", "please"],
       ["make", "sure", "X", "is", "off"], ["keep", "X", "off"], ["ensure", "X", "is", "off"], ["leave", "X", "off"],
       ["X", "turn", "off"], ["X", "switch", "off"], ["X", "power", "off"], ["X", "turn", "it", "off"],
       ["X", "disable"], ["X", "off", "now"], ["X", "needs", "to", "be", "off"], ["X", "shut", "down"]]
TOGGLE = [["toggle", "X"], ["flip", "X"], ["switch", "X"], ["change", "X"], ["invert", "X"], ["toggle", "the", "state", "of", "X"],
          ["X", "toggle"], ["flip", "the", "X"], ["change", "the", "state", "of", "X"], ["reverse", "X"]]
GET = [["give", "me", "X"], ["what", "is", "the", "X"], ["what", "is", "X"], ["whats", "the", "X"], ["what's", "X"],
       ["read", "X"], ["show", "X"], ["show", "me", "X"], ["get", "X"], ["X", "?"], ["how", "much", "X"],
       ["tell", "me", "X"], ["tell", "me", "the", "X"], ["check", "X"], ["measure", "X"], ["X", "value"],
       ["value", "of", "X"], ["status", "of", "X"], ["is", "X", "on"], ["is", "X", "off"], ["X", "now"],
       ["report", "X"], ["what", "does", "X", "read"], ["read", "out", "X"], ["display", "X"],
       ["let", "me", "know", "X"], ["what", "is", "X", "now"], ["how", "high", "is", "X"], ["how", "is", "X"],
       ["X", "reading"], ["X", "level"], ["print", "X"], ["query", "X"], ["what", "about", "X"], ["X"],
       ["give", "X"], ["i", "need", "X"], ["get", "me", "the", "X"], ["show", "the", "X"],
       ["is", "X", "open"], ["is", "X", "closed"], ["is", "X", "running"], ["is", "X", "working"],
       ["is", "X", "active"], ["what", "is", "X", "at"], ["whats", "X", "at"], ["where", "is", "X", "at"],
       ["i", "need", "the", "X"], ["do", "you", "know", "the", "X"], ["how", "is", "X", "doing"]]
SET = [["set", "X", "to", "V"], ["set", "X", "V"], ["X", "=", "V"], ["X", "to", "V"], ["make", "X", "V"],
       ["change", "X", "to", "V"], ["adjust", "X", "to", "V"], ["put", "X", "at", "V"], ["X", "at", "V"],
       ["set", "X", "at", "V"], ["write", "V", "to", "X"], ["set", "the", "X", "to", "V"],
       ["limit", "X", "to", "V"], ["X", "should", "be", "V"], ["i", "want", "X", "at", "V"],
       ["give", "X", "V"], ["X", "V"], ["V", "on", "X"], ["dim", "X", "to", "V"], ["raise", "X", "to", "V"],
       ["lower", "X", "to", "V"], ["output", "V", "on", "X"], ["move", "X", "to", "V"]]
PULSE = [["pulse", "X"], ["pulse", "X", "for", "D"], ["blink", "X"], ["blink", "X", "for", "D"],
         ["turn", "on", "X", "for", "D"], ["turn", "X", "on", "for", "D"], ["switch", "on", "X", "for", "D"],
         ["flash", "X"], ["flash", "X", "for", "D"], ["beep", "X"], ["beep", "X", "for", "D"],
         ["trigger", "X"], ["trigger", "X", "for", "D"], ["X", "on", "for", "D"], ["run", "X", "for", "D"],
         ["give", "X", "a", "pulse"], ["give", "X", "a", "D", "pulse"], ["pulse", "X", "D"],
         ["activate", "X", "for", "D"], ["start", "X", "for", "D"], ["kick", "X"], ["tap", "X"],
         ["press", "X"], ["click", "X"], ["energize", "X", "for", "D"]]
LIST = [["list"], ["list", "channels"], ["what", "do", "you", "have"], ["what", "can", "you", "control"],
        ["show", "all", "channels"], ["show", "channels"], ["what", "is", "connected"], ["list", "everything"],
        ["what", "can", "i", "control"], ["show", "me", "everything"], ["list", "all"], ["help"],
        ["what", "are", "the", "channels"], ["which", "devices", "are", "there"], ["list", "outputs"],
        ["list", "inputs"], ["what", "is", "there"], ["show", "list"], ["all", "channels"], ["inventory"]]
UNKNOWN = ["hello", "hi there", "how are you", "what is your name", "tell me a joke", "thank you",
           "good morning", "who made you", "what time is it", "nothing", "never mind", "forget it",
           "i like it", "this is a test", "why", "blah blah", "the weather is nice", "lorem ipsum dolor",
           "are you there", "yes", "no", "maybe later", "where am i", "good night", "sing a song",
           "what is the meaning of life", "open the pod bay doors", "do you love me", "ok thanks",
           "i am tired", "hmm", "well", "abc def", "asdf", "test test", "one two three",
           "make it warmer", "make it colder", "it is too hot", "it is too dark", "fix it", "do something",
           "what should i do", "make it better", "i am cold", "help me please", "something is wrong",
           "is everything ok", "how is it going", "make it brighter", "turn it up a bit", "do the usual"]
GT = [[">"], ["above"], ["over"], ["higher", "than"], ["more", "than"], ["greater", "than"], ["exceeds"],
      ["rises", "above"], ["goes", "above"], ["gets", "higher", "than"], ["is", "bigger", "than"],
      ["is", "over"], ["is", "above"], ["is", "higher", "than"], ["goes", "over"], [">="], ["is", "more", "than"],
      ["gets", "above"], ["climbs", "above"], ["is", "greater", "than"], ["passes"], ["reaches", "more", "than"],
      ["is", ">"], ["gets", "over"], ["is", "larger", "than"], ["exceed"], ["go", "above"], ["rise", "above"]]
LT = [["<"], ["below"], ["under"], ["lower", "than"], ["less", "than"], ["drops", "below"], ["falls", "below"],
      ["goes", "under"], ["is", "smaller", "than"], ["is", "below"], ["is", "under"], ["is", "lower", "than"],
      ["is", "less", "than"], ["goes", "below"], ["<="], ["gets", "below"], ["sinks", "below"],
      ["drops", "under"], ["is", "<"], ["falls", "under"], ["drop", "below"], ["fall", "below"],
      ["gets", "lower", "than"], ["is", "beneath"]]
EQ = [["="], ["=="], ["equals"], ["is", "equal", "to"], ["reaches"], ["hits"], ["is"], ["becomes"],
      ["is", "exactly"], ["gets", "to"], ["reach"], ["equal"], ["equal", "to"], ["is", "at"]]


# 2026-12-10 (owner: "toggle pp1 ten times", "check pp1 and put inverse on pp2"): counts, a delay
# before the action, a node following another (or its inverse), cancel, conditions on / off
TOGGLE_N = [["toggle", "X", "N", "times"], ["flip", "X", "N", "times"], ["toggle", "X", "N", "times", "every", "D"],
            ["switch", "X", "N", "times"], ["change", "X", "N", "times"], ["toggle", "X", "N", "times", "with", "D"],
            ["toggle", "X", "N", "times", "D", "apart"], ["N", "times", "toggle", "X"], ["invert", "X", "N", "times"],
            ["toggle", "X", "every", "D", "N", "times"], ["flip", "X", "N", "times", "every", "D"]]
PULSE_N = [["blink", "X", "N", "times"], ["pulse", "X", "N", "times"], ["flash", "X", "N", "times"],
           ["blink", "X", "N", "times", "every", "D"], ["blink", "X", "N", "times", "for", "D"],
           ["switch", "X", "on", "and", "off", "N", "times"], ["turn", "X", "on", "and", "off", "N", "times"],
           ["pulse", "X", "N", "times", "for", "D"], ["beep", "X", "N", "times"], ["cycle", "X", "N", "times"],
           ["blink", "X", "every", "D", "N", "times"], ["power", "cycle", "X", "N", "times"],
           ["turn", "X", "on", "and", "off", "N", "times", "every", "D"], ["N", "times", "blink", "X"],
           ["click", "X", "N", "times"], ["press", "X", "N", "times"]]
FOLLOW = [["X", "follows", "Y"], ["make", "X", "follow", "Y"], ["let", "X", "follow", "Y"], ["X", "follow", "Y"],
          ["copy", "Y", "to", "X"], ["mirror", "Y", "on", "X"], ["mirror", "Y", "to", "X"],
          ["make", "X", "the", "same", "as", "Y"], ["keep", "X", "the", "same", "as", "Y"], ["X", "same", "as", "Y"],
          ["link", "X", "to", "Y"], ["X", "tracks", "Y"], ["make", "X", "track", "Y"], ["X", "copies", "Y"],
          ["check", "Y", "and", "copy", "it", "to", "X"], ["X", "should", "follow", "Y"], ["X", "=", "Y"],
          ["keep", "X", "equal", "to", "Y"], ["X", "always", "like", "Y"], ["slave", "X", "to", "Y"]]
INVERSE = [["make", "X", "the", "inverse", "of", "Y"], ["make", "X", "the", "opposite", "of", "Y"],
           ["X", "inverse", "of", "Y"], ["X", "opposite", "of", "Y"], ["X", "opposite", "to", "Y"],
           ["check", "Y", "and", "put", "inverse", "on", "X"], ["check", "Y", "and", "put", "the", "inverse", "on", "X"],
           ["put", "the", "inverse", "of", "Y", "on", "X"], ["put", "inverse", "of", "Y", "on", "X"],
           ["X", "follows", "Y", "inverted"], ["make", "X", "follow", "Y", "inverted"], ["X", "is", "not", "Y"],
           ["keep", "X", "opposite", "to", "Y"], ["set", "X", "to", "not", "Y"], ["X", "=", "not", "Y"],
           ["X", "=", "!", "Y"], ["invert", "Y", "to", "X"], ["invert", "Y", "on", "X"], ["invert", "Y", "into", "X"],
           ["X", "always", "opposite", "of", "Y"], ["read", "Y", "and", "write", "the", "inverse", "to", "X"],
           ["X", "inverted", "Y"], ["make", "X", "do", "the", "opposite", "of", "Y"], ["X", "reverse", "of", "Y"],
           ["mirror", "Y", "inverted", "on", "X"], ["copy", "Y", "inverted", "to", "X"]]
CANCEL = [["cancel", "all", "rules"], ["stop", "all", "rules"], ["stop", "the", "rules"], ["cancel", "rules"],
          ["remove", "all", "rules"], ["delete", "the", "rules"], ["forget", "all", "rules"], ["clear", "rules"],
          ["stop", "everything", "you", "started"], ["cancel", "everything"], ["stop", "following"],
          ["stop", "blinking"], ["stop", "the", "blinking"], ["stop", "all", "tasks"], ["no", "more", "rules"],
          ["undo", "all", "rules"], ["cancel", "the", "timers"], ["stop", "all", "timers"], ["cancel", "it"],
          ["cancel"], ["cancel", "the", "rule"], ["stop", "the", "rule"], ["remove", "the", "rule"],
          ["stop", "toggling"], ["stop", "the", "toggling"], ["cancel", "all"], ["abort"], ["abort", "everything"],
          ["stop", "mirroring"], ["stop", "it", "all"], ["kill", "the", "rules"], ["kill", "all", "rules"]]
AFTER_PRE = [["after", "W"], ["in", "W"], ["wait", "W", "then"], ["wait", "W", "and"], ["W", "from", "now"]]
AFTER_POST = [["after", "W"], ["in", "W"], ["W", "later"], ["W", "from", "now"], ["after", "waiting", "W"]]
STATE_ON = ["on", "high", "open", "active", "running", "true", "enabled"]
STATE_OFF = ["off", "low", "closed", "inactive", "stopped", "false", "disabled"]
COUNT_WORDS = ["once", "twice", "two", "three", "four", "five", "six", "seven", "eight", "nine", "ten",
               "eleven", "twelve", "fifteen", "twenty", "thirty", "fifty", "hundred"]


def count():
    """N of "N times": a number or a word"""
    if R.random() < 0.55:
        return [(str(R.choice([2, 3, 4, 5, 6, 8, 10, 10, 12, 15, 20, 25, 50, 100])), "COUNT", False)]
    return [(pick(COUNT_WORDS), "COUNT", False)]


def fill(template, x, v=None, d=None, xtag="OBJ", y=None, n=None):
    segs = []
    for w in template:
        if w == "X":
            segs += x
        elif w == "Y":
            segs += y
        elif w == "V":
            segs += v
        elif w == "D":
            segs += d
        elif w == "N":
            nn = n or count()
            if nn[0][0] in ("once", "twice") and template[template.index("N") + 1:][:1] == ["times"]:
                nn = [(str(R.choice([2, 3, 5, 10])), "COUNT", False)]
            segs += nn
        else:
            segs.append((w, "O", False))
    return segs


def command(act):
    if act == "on":
        x, _ = thing("OBJ")
        return fill(pick(ON), x)
    if act == "off":
        x, _ = thing("OBJ")
        return fill(pick(OFF), x)
    if act == "toggle":
        x, _ = thing("OBJ")
        return fill(pick(TOGGLE), x)
    if act == "get":
        x, _ = thing("OBJ", sensor=R.random() < 0.7)
        return fill(pick(GET), x)
    if act == "set":
        x, _ = thing("OBJ", sensor=R.random() < 0.3)
        return fill(pick(SET), x, v=val("VAL", "UNIT"))
    if act == "pulse":
        x, _ = thing("OBJ")
        t = pick(PULSE)
        return fill(t, x, d=val("DVAL", "DUNIT", dur=True))
    if act == "toggle_n":
        x, _ = thing("OBJ")
        return fill(pick(TOGGLE_N), x, d=val("DVAL", "DUNIT", dur=True))
    if act == "pulse_n":
        x, _ = thing("OBJ")
        return fill(pick(PULSE_N), x, d=val("DVAL", "DUNIT", dur=True))
    if act in ("follow", "inverse"):
        x, _ = thing("OBJ")
        y, _ = thing("COBJ", sensor=R.random() < 0.3)
        return fill(pick(FOLLOW if act == "follow" else INVERSE), x, y=y)
    raise ValueError(act)


def later(segs):
    """the command after a delay: "... in 5 s", "after 2 minutes ..." """
    w = val("WVAL", "WUNIT", dur=True)
    if R.random() < 0.5:
        return [x for t in pick(AFTER_PRE) for x in (w if t == "W" else [(t, "O", False)])] + segs
    return segs + [x for t in pick(AFTER_POST) for x in (w if t == "W" else [(t, "O", False)])]


def condition():
    """(segs, cond): SUBJECT CMP VALUE, the subject sometimes left out (then mostly with a unit)"""
    if R.random() < 0.25:
        # a state: "pp1 is on", "the door is open", "pump turns off" (nn.c: = 1 / = 0)
        x, _ = thing("COBJ")
        st = pick(STATE_ON if R.random() < 0.5 else STATE_OFF)
        verb = pick([["is"], ["is"], ["turns"], ["goes"], ["gets"], ["becomes"], ["is", "switched"], ["was"], []])
        return x + o(" ".join(verb)) + [(st, "CVAL", False)], "eq"
    c = R.random()
    cond, words = ("gt", pick(GT)) if c < 0.45 else ("lt", pick(LT)) if c < 0.85 else ("eq", pick(EQ))
    no_subject = R.random() < 0.15
    segs = []
    unit_kind = None
    if no_subject:
        segs += o(pick(["it", "it is", "its", "the reading", "the value", "that"]) if R.random() < 0.7 else "")
        unit_kind = pick(list(UNITS))
        v = val("CVAL", "CUNIT", unit_kind, unit_p=1.0)
    else:
        x, w = thing("COBJ", sensor=R.random() < 0.85)
        segs += x
        unit_kind = SENSOR_UNIT.get(w[-1])
        v = val("CVAL", "CUNIT", unit_kind, unit_p=0.5 if unit_kind else 0.3)
    if words[0] not in ("is",) and R.random() < 0.15 and not no_subject:
        segs += o(pick(["is", "gets", "goes"])) if words[0] in ("above", "below", "over", "under") else []
    segs += [(w, "O", False) for w in words]
    segs += v
    return segs, cond


def rule():
    act = pick(["on", "off", "on", "off", "off", "set", "toggle", "pulse"])
    cmd = command(act)
    cmd = [(w, "OBJ" if t == "OBJ" else t, g) for w, t, g in cmd]
    cond, c = condition()
    r = R.random()
    if r < 0.3:
        segs = o(pick(["if", "when", "whenever", "once", "as soon as", "in case"])) + cond + \
            o(pick(["then", "", "", ","])) + cmd
    elif r < 0.6:
        segs = cmd + o(pick(["if", "when", "whenever", "once", "as soon as", "in case", "while"])) + cond
    elif r < 0.75:
        segs = o(pick(["if", "when"])) + cond + o(pick(["then", "do", ","])) + cmd
    elif r < 0.9:
        segs = cmd + o(pick(["if", "when"])) + cond
    else:
        segs = o(pick(["make", "set", "create", "add"]) + " " + pick(["a rule", "a rule:", "rule", "a trigger"])) + \
            o(pick(["if", "when"])) + cond + o(pick(["then", ","])) + cmd
    return segs, act, c


def example():
    r = R.random()
    if r < 0.12:
        r2 = R.random()
        if r2 < 0.3:
            act, segs = "toggle", command("toggle_n")
        elif r2 < 0.6:
            act, segs = "pulse", command("pulse_n")
        elif r2 < 0.8:
            act, segs = "follow", command("follow")
        else:
            act, segs = "inverse", command("inverse")
        return politeness(segs), act, ""
    if r < 0.15:
        return o(" ".join(pick(CANCEL))), "cancel", ""
    if r < 0.21:
        act = pick(["on", "off", "off", "toggle", "set", "pulse", "toggle_n", "pulse_n"])
        segs = later(command(act))
        return politeness(segs), {"toggle_n": "toggle", "pulse_n": "pulse"}.get(act, act), ""
    r = (r - 0.21) / 0.79
    if r < 0.14:
        act, cond, segs = "on", "", command("on")
    elif r < 0.28:
        act, cond, segs = "off", "", command("off")
    elif r < 0.33:
        act, cond, segs = "toggle", "", command("toggle")
    elif r < 0.48:
        act, cond, segs = "get", "", command("get")
    elif r < 0.60:
        act, cond, segs = "set", "", command("set")
    elif r < 0.67:
        act, cond, segs = "pulse", "", command("pulse")
    elif r < 0.71:
        act, cond, segs = "list", "", [(w, "O", False) for w in pick(LIST)]
    elif r < 0.76:
        act, cond, segs = "unknown", "", o(pick(UNKNOWN))
    else:
        segs, act, cond = rule()
    if act not in ("list", "unknown"):
        segs = politeness(segs)
    return segs, act, cond


def typo(w):
    if len(w) < 4 or not w.isalpha():
        return w
    i = R.randrange(len(w) - 1)
    r = R.random()
    if r < 0.4:
        return w[:i] + w[i + 1] + w[i] + w[i + 2:]
    if r < 0.7:
        return w[:i] + w[i + 1:]
    return w[:i] + w[i] + w[i:]


def render(segs):
    """the text and each nn word's tag"""
    text, spans = "", []
    for w, tag, glue in segs:
        if not w:
            continue
        if tag == "O" and R.random() < 0.04:
            w = typo(w)
        if text and not glue and not (w in ",?" and R.random() < 0.7):
            text += " "
        spans.append((len(text), len(text) + len(w), tag))
        text += w
    r = R.random()
    if r < 0.15:
        text = text.upper()
    elif r < 0.3:
        text = text[:1].upper() + text[1:]
    if R.random() < 0.1:
        text += pick([".", "!", "?", " ."])
    _, ws = nnlib.words(text)
    tags = []
    for a, b in ws:
        tag = "O"
        for sa, sb, st in spans:
            if sa <= a < sb:
                tag = st
                break
        tags.append(nnlib.TAGS.index(tag))
    return text, tags


def sample():
    while True:
        segs, act, cond = example()
        text, tags = render(segs)
        if len(text) <= nnlib.TEXT_MAX and 0 < len(tags) <= nnlib.TMAX:
            ci = {"": 0, "gt": 1, "lt": 2, "eq": 3}[cond]
            if act == "unknown":
                tags = [0] * len(tags)
            return text, tags, nnlib.ACTS.index(act), ci


if __name__ == "__main__":
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 20
    R.seed(int(sys.argv[2]) if len(sys.argv) > 2 else 1)
    for _ in range(n):
        text, tags, a, c = sample()
        s, ws = nnlib.words(text)
        print(json.dumps({"text": text, "act": nnlib.ACTS[a], "cond": nnlib.CONDS[c],
                          "words": " ".join("%s/%s" % (s[x:y], nnlib.TAGS[t]) for (x, y), t in zip(ws, tags))}))
