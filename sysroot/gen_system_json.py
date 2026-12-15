#!/usr/bin/env python3
"""
Write sysroot/<model>/yi-hack/etc/system.json for every model.

Each file is the firmware default ../web/etc/system.json with the values of
MODELS[model] on top (only the keys that differ per model: day/night
thresholds, audio, sensor). It is the only system.json of the package: the firmware tree
has none in src/static or build (pack_fw.sh copies sysroot/<model>, then build).

The generated files can also be edited by hand; running this again rewrites
them from the base and the table below.

Usage: gen_system_json.py [MODEL...]     (no argument: all the models)
"""

import copy
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
BASE = os.path.join(HERE, '..', 'web', 'etc', 'system.json')

# Values that differ from the base, by model. LV of our avd (ISP LV, sensor
# drivers of our firmware), see avd/AVD.md "Soglie dello stock".
MODELS = {
    'b091qp': {}, 'h30ga': {}, 'h51ga': {}, 'h52ga': {}, 'h60ga': {},
    'q321br_lsx': {}, 'q705br': {}, 'qg311r': {}, 'r30gb': {}, 'r35gb': {},
    'r37gb': {}, 'r40ga': {}, 'y211ba': {},
    # y211ga (11/12, .187): with mic_gain 30 a background hum, gone with the
    # noise suppression (CPU of avd unchanged).
    # IR-cut directions swapped as on the y623 (11/12, .187): else purple by day.
    'y211ga': {'audio': {'ans': True}, 'daynight': {'ircut_invert': True}},
    'y213ga': {},
    # y21ga (11/12): dark room 224, IR LEDs only 188, room light 364-576.
    # IR dimming as the stock rmm (threshold 480): the room light switched on
    # at night brings it back to day.
    # IR-cut directions swapped (11/12, .244: with 21 as day the IR LEDs turn the
    # image purple, with 22 they change nothing).
    'y21ga': {'daynight': {'ir_dim_lv': 480, 'ircut_invert': True}},
    'y28ga': {},
    # y291ga (01/12): LV 0 in the dark, 744 with the IR LEDs, 864 with the room
    # light; the stock does not dim the IR LEDs.
    'y291ga': {},
    'y29ga': {},
    # y623 (11/12, .193): GC3003 in companding WDR as the stock (its Yi ISP
    # tuning is wdr=2) and IR-cut directions swapped (else magenta by day).
    'y623': {'video': {'wdr': True}, 'daynight': {'ircut_invert': True}},
}


def merge(dst, src):
    """Copy the values of src into dst (objects merged key by key)."""
    for k, v in src.items():
        if isinstance(v, dict) and isinstance(dst.get(k), dict):
            merge(dst[k], v)
        else:
            dst[k] = v


def main():
    with open(BASE, encoding='utf-8') as f:
        base = json.load(f)
    models = sys.argv[1:] or sorted(MODELS)
    for m in models:
        if m not in MODELS:
            sys.exit('unknown model: ' + m)
        cfg = copy.deepcopy(base)
        merge(cfg, MODELS[m])
        out = os.path.join(HERE, m, 'yi-hack', 'etc')
        os.makedirs(out, exist_ok=True)
        with open(os.path.join(out, 'system.json'), 'w', encoding='utf-8', newline='\n') as f:
            f.write(json.dumps(cfg, indent=4, ensure_ascii=False) + '\n')
        print(m, MODELS[m] or 'base')


if __name__ == '__main__':
    main()
