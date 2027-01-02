#!/usr/bin/env python3
"""Icons of the old Python Settings tree: the Cocoon icon.

usage: icons.py <settings source tree>

Since 0.3.0 the Settings live inside Cocoon and use its icon, so the
package leaves these files out; they are kept in step with the Cocoon icon
(data/icons/io.github.aquilescbt.Cocoon.png) so the tree still builds.
"""
import base64
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
DST = sys.argv[1]
APP = "io.github.aquilescbt.Cocoon.Settings"

png = open(os.path.join(HERE, "..", "data", "icons", "io.github.aquilescbt.Cocoon.png"), "rb").read()
scalable = ('<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" '
            'width="128" height="128" viewBox="0 0 128 128">\n'
            f'  <image width="128" height="128" xlink:href="data:image/png;base64,{base64.b64encode(png).decode()}"/>\n'
            '</svg>\n')
symbolic = '''<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16" viewBox="0 0 16 16">
  <path fill="#2e3436" d="M8 1C5.8 1 4 2.8 4 5v6c0 2.2 1.8 4 4 4s4-1.8 4-4V5c0-2.2-1.8-4-4-4zm0 1.5c1.2 0 2.2.8 2.4 2L5.6 6.6V5c0-1.4 1.1-2.5 2.4-2.5zm2.5 3.9v2.1L5.5 10.4V8.3zm0 3.8V11c0 1.4-1.1 2.5-2.5 2.5-1.2 0-2.2-.8-2.4-2z"/>
</svg>
'''
icons = os.path.join(DST, "data", "icons", "hicolor")
with open(os.path.join(icons, "scalable", "apps", f"{APP}.svg"), "w", encoding="utf-8") as f:
    f.write(scalable)
with open(os.path.join(icons, "symbolic", "apps", f"{APP}-symbolic.svg"), "w", encoding="utf-8") as f:
    f.write(symbolic)
print("icons written")
