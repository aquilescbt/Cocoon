#!/usr/bin/env python3
"""Show "Cocoon" instead of "Waydroid" in the Cocoon Settings interface.

usage: rename-product.py <settings/po directory>

Rewrites the translations in every <lang>.po of the directory and writes an
en.po for English, so the upstream source strings can stay as they are.
Only the product name is replaced: "Waydroid Helper" (the credit), lower-case
commands, paths and property names (waydroid, /var/lib/waydroid,
persist.waydroid.*) are kept.
"""
import os
import re
import sys

import polib

PO_DIR = sys.argv[1]
PRODUCT = re.compile(r"\bWaydroid\b(?! Helper)(?![-_]|\.[a-z])")


# German compounds such as "Waydroidsitzung" become "Cocoon-Sitzung"
COMPOUND = re.compile(r"\bWaydroid([a-zäöüß])")


def rename(text):
    text = COMPOUND.sub(lambda m: "Cocoon-" + m.group(1).upper(), text)
    return PRODUCT.sub("Cocoon", text)


pot_path = next(os.path.join(PO_DIR, f) for f in os.listdir(PO_DIR) if f.endswith(".pot"))
pot = polib.pofile(pot_path)

# English: msgstr only where the name changes
en = polib.POFile()
en.metadata = dict(pot.metadata, Language="en", **{
    "Content-Type": "text/plain; charset=UTF-8",
    "Plural-Forms": "nplurals=2; plural=(n != 1);",
})
for e in pot:
    if not e.msgid:
        continue
    new = rename(e.msgid)
    new_plural = rename(e.msgid_plural) if e.msgid_plural else ""
    if new != e.msgid or new_plural != e.msgid_plural:
        entry = polib.POEntry(msgctxt=e.msgctxt, msgid=e.msgid, msgid_plural=e.msgid_plural,
                              occurrences=e.occurrences, flags=[f for f in e.flags if f != "fuzzy"])
        if e.msgid_plural:
            entry.msgstr_plural = {0: new, 1: new_plural}
        else:
            entry.msgstr = new
        en.append(entry)
en.save(os.path.join(PO_DIR, "en.po"))
print(f"en: {len(en)} strings")

# Texts that Cocoon made translatable or added (settings-use-engine.py)
EXTRA = {
    'Install Cocoon': {'de': 'Cocoon installieren', 'ru': 'Установить Cocoon', 'zh_CN': '安装 Cocoon', 'zh_TW': '安裝 Cocoon'},
    'Android TV setup assistant': {k: v for k, v in {'pt_PT': 'Assistente de configuração do Android TV', 'de': 'Einrichtungsassistent von Android TV', 'ru': 'Мастер настройки Android TV', 'zh_CN': 'Android TV 设置向导', 'zh_TW': 'Android TV 設定精靈'}.items() if k != 'pt_PT'},
    'Turn it off to skip the remote pairing and the first setup': {k: v for k, v in {'pt_PT': 'Desliga para saltar o emparelhamento do comando e a configuração inicial', 'de': 'Ausschalten, um die Fernbedienungskopplung und die Ersteinrichtung zu überspringen', 'ru': 'Выключите, чтобы пропустить сопряжение пульта и первоначальную настройку', 'zh_CN': '关闭后可跳过遥控器配对和初始设置', 'zh_TW': '關閉後可略過遙控器配對和初始設定'}.items() if k != 'pt_PT'},
    'Android volume': {k: v for k, v in {'pt_PT': 'Volume do Android', 'de': 'Android-Lautstärke', 'ru': 'Громкость Android', 'zh_CN': 'Android 音量', 'zh_TW': 'Android 音量'}.items() if k != 'pt_PT'},
    'Android TV starts below the top and makes the sound quieter. At the top, only the system volume counts': {k: v for k, v in {'pt_PT': 'O Android TV começa abaixo do máximo e deixa o som mais baixo. No máximo, só conta o volume do sistema', 'de': 'Android TV startet unter dem Maximum und macht den Ton leiser. Im Maximum zählt nur die Systemlautstärke', 'ru': 'Android TV запускается не на максимальной громкости и делает звук тише. На максимуме важна только громкость системы', 'zh_CN': 'Android TV 启动时音量未达最大，声音会更小。调到最大后，只由系统音量控制', 'zh_TW': 'Android TV 啟動時音量未達最大，聲音會較小。調到最大後，只由系統音量控制'}.items() if k != 'pt_PT'},
    'Maximum': {k: v for k, v in {'pt_PT': 'Máximo', 'de': 'Maximum', 'ru': 'Максимум', 'zh_CN': '最大', 'zh_TW': '最大'}.items() if k != 'pt_PT'},
    'The Android volume is at the top': {k: v for k, v in {'pt_PT': 'O volume do Android está no máximo', 'de': 'Die Android-Lautstärke ist auf Maximum', 'ru': 'Громкость Android на максимуме', 'zh_CN': 'Android 音量已调到最大', 'zh_TW': 'Android 音量已調到最大'}.items() if k != 'pt_PT'},
    'Could not change the Android volume': {k: v for k, v in {'pt_PT': 'Não foi possível mudar o volume do Android', 'de': 'Die Android-Lautstärke konnte nicht geändert werden', 'ru': 'Не удалось изменить громкость Android', 'zh_CN': '无法更改 Android 音量', 'zh_TW': '無法變更 Android 音量'}.items() if k != 'pt_PT'},
    'System': {'de': 'System', 'ru': 'Система', 'zh_CN': '系统', 'zh_TW': '系統'},
    'Cocoon Properties': {k: v for k, v in {'pt_PT': 'Propriedades do Cocoon', 'de': 'Cocoon-Eigenschaften', 'ru': 'Свойства Cocoon', 'zh_CN': 'Cocoon 属性', 'zh_TW': 'Cocoon 屬性'}.items() if k != 'pt_PT'},
    'Privileged Cocoon Options': {k: v for k, v in {'pt_PT': 'Opções privilegiadas do Cocoon', 'de': 'Privilegierte Cocoon-Optionen', 'ru': 'Привилегированные параметры Cocoon', 'zh_CN': 'Cocoon 特权选项', 'zh_TW': 'Cocoon 特權選項'}.items() if k != 'pt_PT'},
    'Cocoon Configuration': {k: v for k, v in {'pt_PT': 'Configuração do Cocoon', 'de': 'Cocoon-Konfiguration', 'ru': 'Конфигурация Cocoon', 'zh_CN': 'Cocoon 配置', 'zh_TW': 'Cocoon 設定'}.items() if k != 'pt_PT'},
    "When Android starts, this computer's adb connects to it": {'de': 'Beim Start von Android verbindet sich adb dieses Computers damit', 'ru': 'При запуске Android adb этого компьютера подключается к нему', 'zh_CN': 'Android 启动时，本机的 adb 会自动连接到它', 'zh_TW': 'Android 啟動時，本機的 adb 會自動連線到它'},
    'Default': {'de': 'Standard', 'zh_TW': '預設'},
    'USB devices in Android': {'de': 'USB-Geräte in Android', 'ru': 'USB-устройства в Android', 'zh_CN': 'Android 中的 USB 设备', 'zh_TW': 'Android 中的 USB 裝置'},
    'Mouse as touch screen': {'de': 'Maus als Touchscreen', 'ru': 'Мышь как сенсорный экран', 'zh_CN': '将鼠标用作触摸屏', 'zh_TW': '將滑鼠用作觸控螢幕'},
    'Pretend to be on Wi-Fi': {'de': 'WLAN-Verbindung vortäuschen', 'ru': 'Имитировать подключение по Wi-Fi', 'zh_CN': '伪装为 Wi-Fi 连接', 'zh_TW': '偽裝為 Wi-Fi 連線'},
    'Device to imitate': {'de': 'Nachzuahmendes Gerät', 'ru': 'Имитируемое устройство', 'zh_CN': '要模拟的设备', 'zh_TW': '要模擬的裝置'},
    'Connect ADB automatically': {'de': 'ADB automatisch verbinden', 'ru': 'Подключать ADB автоматически', 'zh_CN': '自动连接 ADB', 'zh_TW': '自動連線 ADB'},
    'Android screen width': {'de': 'Breite des Android-Bildschirms', 'ru': 'Ширина экрана Android', 'zh_CN': 'Android 屏幕宽度', 'zh_TW': 'Android 螢幕寬度'},
    'Android screen height': {'de': 'Höhe des Android-Bildschirms', 'ru': 'Высота экрана Android', 'zh_CN': 'Android 屏幕高度', 'zh_TW': 'Android 螢幕高度'},
    'In pixels, 1920 when empty. Cocoon scales the screen to the window': {'de': 'In Pixeln, leer bedeutet 1920. Cocoon passt den Bildschirm an das Fenster an', 'ru': 'В пикселях, если пусто — 1920. Cocoon масштабирует экран под окно', 'zh_CN': '以像素为单位，留空则为 1920。Cocoon 会将屏幕缩放到窗口大小', 'zh_TW': '以像素為單位，留空則為 1920。Cocoon 會將螢幕縮放至視窗大小'},
    'In pixels, 1080 when empty. Cocoon scales the screen to the window': {'de': 'In Pixeln, leer bedeutet 1080. Cocoon passt den Bildschirm an das Fenster an', 'ru': 'В пикселях, если пусто — 1080. Cocoon масштабирует экран под окно', 'zh_CN': '以像素为单位，留空则为 1080。Cocoon 会将屏幕缩放到窗口大小', 'zh_TW': '以像素為單位，留空則為 1080。Cocoon 會將螢幕縮放至視窗大小'},
    'Details': {'de': 'Details', 'zh_TW': '詳細資訊'},
}

for name in sorted(os.listdir(PO_DIR)):
    if not name.endswith(".po") or name == "en.po":
        continue
    po = polib.pofile(os.path.join(PO_DIR, name))
    lang = name[:-3]
    changed = 0
    for msgid, by_lang in EXTRA.items():
        if lang not in by_lang:
            continue
        e = po.find(msgid)
        if e is None:
            src = pot.find(msgid)
            if src is None:
                continue
            e = polib.POEntry(msgid=msgid, occurrences=src.occurrences)
            po.append(e)
        if not e.msgstr:
            e.msgstr = by_lang[lang]
            changed += 1
    for e in po:
        if e.msgstr and (PRODUCT.search(e.msgstr) or COMPOUND.search(e.msgstr)):
            e.msgstr = rename(e.msgstr)
            changed += 1
        for k, v in list(e.msgstr_plural.items()):
            if PRODUCT.search(v) or COMPOUND.search(v):
                e.msgstr_plural[k] = rename(v)
                changed += 1
    po.save()
    print(f"{name}: {changed} strings renamed")

linguas = os.path.join(PO_DIR, "LINGUAS")
langs = open(linguas, encoding="utf-8").read().split()
if "en" not in langs:
    with open(linguas, "a", encoding="utf-8") as f:
        f.write("en\n")
