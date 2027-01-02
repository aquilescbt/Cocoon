#!/usr/bin/env python3
"""Translations of Cocoon Settings (the C version inside Cocoon).

usage: make-settings-po.py <settings/po> <po-settings> <src/settings> [lang]

The Settings used to be an adapted Waydroid Helper, with msgids that say
"Waydroid" and an English catalogue (en.po) that says "Cocoon" instead.
The C version uses the Cocoon wording as its msgids, so every language keeps
its translations with the msgid renamed through en.po. Strings the C code
does not use are dropped; strings it uses without a translation are listed.
Translations written for the C version itself live in po-settings/extra/
<lang>.po and fill what the old catalogues lack (or replace it).
"""
import os
import re
import sys

import polib

SRC, DST, CODE = sys.argv[1:4]

en = polib.pofile(os.path.join(SRC, "en.po"))
rename = {e.msgid: e.msgstr for e in en if e.msgstr}

# the msgids the C code uses: S_("...") and NS_("..."), adjacent literals joined
literal = r'"(?:[^"\\]|\\.)*"'
call = re.compile(r'\bN?S_\s*\(\s*((?:' + literal + r'\s*)+)\)')
used = {}
for name in sorted(os.listdir(CODE)):
    if not name.endswith(".c"):
        continue
    text = open(os.path.join(CODE, name), encoding="utf-8").read()
    for m in call.finditer(text):
        parts = re.findall(literal, m.group(1))
        s = "".join(bytes(p[1:-1], "utf-8").decode("unicode_escape").encode("latin-1").decode("utf-8")
                    for p in parts)
        line = text.count("\n", 0, m.start()) + 1
        used.setdefault(s, f"src/settings/{name}:{line}")

os.makedirs(DST, exist_ok=True)
langs = []
missing = {}
for name in sorted(os.listdir(SRC)):
    if not name.endswith(".po") or name == "en.po":
        continue
    lang = name[:-3]
    src = polib.pofile(os.path.join(SRC, name))
    out = polib.POFile()
    out.metadata = dict(src.metadata)
    out.metadata["Project-Id-Version"] = "cocoon-settings"
    seen = set()
    extra_path = os.path.join(DST, "extra", name)
    if os.path.exists(extra_path):
        for e in polib.pofile(extra_path):
            if e.obsolete or not e.msgstr or e.msgid not in used or e.msgid in seen:
                continue
            seen.add(e.msgid)
            out.append(polib.POEntry(msgid=e.msgid, msgstr=e.msgstr,
                                     occurrences=[tuple(used[e.msgid].split(":"))]))
    for e in src:
        if e.obsolete or not e.msgstr and not e.msgstr_plural:
            continue
        msgid = rename.get(e.msgid, e.msgid)
        if msgid not in used or msgid in seen:
            continue
        seen.add(msgid)
        entry = polib.POEntry(msgid=msgid, msgstr=e.msgstr, occurrences=[tuple(used[msgid].split(":"))])
        if e.msgid_plural:
            entry.msgid_plural = rename.get(e.msgid_plural, e.msgid_plural)
            entry.msgstr_plural = dict(e.msgstr_plural)
        out.append(entry)
    out.save(os.path.join(DST, f"{lang}.po"))
    langs.append(lang)
    missing[lang] = sorted(set(used) - seen)

pot = polib.POFile()
pot.metadata = {"Project-Id-Version": "cocoon-settings", "Content-Type": "text/plain; charset=UTF-8"}
for msgid, where in sorted(used.items(), key=lambda kv: kv[1]):
    pot.append(polib.POEntry(msgid=msgid, msgstr="", occurrences=[tuple(where.split(":"))]))
pot.save(os.path.join(DST, "cocoon-settings.pot"))

with open(os.path.join(DST, "LINGUAS"), "w") as f:
    f.write("\n".join(langs) + "\n")
with open(os.path.join(DST, "meson.build"), "w") as f:
    f.write("i18n.gettext('cocoon-settings', preset: 'glib')\n")
with open(os.path.join(DST, "POTFILES"), "w") as f:
    f.write("\n".join(f"src/settings/{n}" for n in sorted(os.listdir(CODE)) if n.endswith(".c")) + "\n")

print(f"{len(used)} strings in the C Settings; languages: {' '.join(langs)}")
for lang in langs:
    print(f"  {lang}: {len(missing[lang])} without a translation")
if len(sys.argv) > 4:
    for s in missing[sys.argv[4]]:
        print("   ", repr(s), used[s])
