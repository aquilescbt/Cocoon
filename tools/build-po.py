#!/usr/bin/env python3
"""Generate po/pt_PT.po from the template (.pot) and i18n/pt_PT.json.

usage: build-po.py <.pot file> <pt_PT.json> <output .po>

Translations are keyed by the original text (with the context in front,
separated by \\x04), so they survive changes in the template's order.
Untranslated strings stay in English and are listed.
"""
import json
import sys

import polib

pot_path, json_path, out_path = sys.argv[1:4]
pot = polib.pofile(pot_path)
tr = json.load(open(json_path, encoding="utf-8"))

po = polib.POFile()
po.metadata = {
    "Project-Id-Version": "cocoon-definicoes",
    "Language": "pt_PT",
    "MIME-Version": "1.0",
    "Content-Type": "text/plain; charset=UTF-8",
    "Content-Transfer-Encoding": "8bit",
    "Plural-Forms": "nplurals=2; plural=(n != 1);",
    "Language-Team": "Portuguese",
}
missing = []
for e in pot:
    if not e.msgid:
        continue
    key = (e.msgctxt + "\x04" if e.msgctxt else "") + e.msgid
    msgstr = tr.get(key, "")
    if not msgstr:
        missing.append(e.msgid)
    po.append(polib.POEntry(msgctxt=e.msgctxt, msgid=e.msgid, msgstr=msgstr,
                            occurrences=e.occurrences,
                            flags=[f for f in e.flags if f != "fuzzy"]))
po.save(out_path)
print(f"{len(po) - len(missing)}/{len(po)} translated")
for m in missing:
    print("  untranslated:", repr(m))
