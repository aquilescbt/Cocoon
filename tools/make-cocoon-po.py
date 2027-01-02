#!/usr/bin/env python3
"""Write po/<lang>.po for the Cocoon window from i18n/cocoon_translations.py.

usage: make-cocoon-po.py <po/cocoon.pot> <po dir>

Checks that every language has one translation per string, in the template's
order, and that mnemonics (_) and the keyword list format are kept.
"""
import importlib.util
import os
import sys

import polib

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("tr", os.path.join(HERE, "..", "i18n", "cocoon_translations.py"))
tr = importlib.util.module_from_spec(spec)
spec.loader.exec_module(tr)

pot_path, po_dir = sys.argv[1], sys.argv[2]
pot = polib.pofile(pot_path)
entries = [e for e in pot if e.msgid]
ids = [e.msgid for e in entries]
if ids != tr.IDS:
    missing = [i for i in ids if i not in tr.IDS]
    extra = [i for i in tr.IDS if i not in ids]
    raise SystemExit(f"the template changed: new {missing}, gone {extra}")

for lang, texts in tr.LANGS.items():
    if len(texts) != len(ids):
        raise SystemExit(f"{lang}: {len(texts)} translations for {len(ids)} strings")
    for src, dst in zip(ids, texts):
        if ("_" in src.replace("translator-credits", "").replace("home_key", "")) != ("_" in dst.replace("home_key", "")):
            raise SystemExit(f"{lang}: mnemonic mismatch: {src!r} → {dst!r}")
        if src.endswith(";") != dst.endswith(";"):
            raise SystemExit(f"{lang}: keyword list must end with ';': {dst!r}")
    po = polib.POFile()
    po.metadata = {
        "Project-Id-Version": "cocoon",
        "Language": lang,
        "MIME-Version": "1.0",
        "Content-Type": "text/plain; charset=UTF-8",
        "Content-Transfer-Encoding": "8bit",
        "Plural-Forms": tr.PLURAL_FORMS.get(lang, "nplurals=2; plural=(n != 1);"),
    }
    for e, text in zip(entries, texts):
        po.append(polib.POEntry(msgctxt=e.msgctxt, msgid=e.msgid, msgstr=text,
                                occurrences=e.occurrences, comment=e.comment))
    po.save(os.path.join(po_dir, f"{lang}.po"))
    print(f"{lang}: {len(texts)} strings")
