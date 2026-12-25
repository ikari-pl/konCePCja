"""The disk image's window, read by dmgbuild (see tools/make_dmg.sh).

Positions are in points from the window's top left corner; the background
picture leaves room for the two icons at exactly these places.
"""
# `defines` is put here by dmgbuild: the -D options of make_dmg.sh.
app = defines["app"]  # noqa: F821

format = "UDZO"
files = [app]
symlinks = {"Applications": "/Applications"}

# background@2x.png beside it is the Retina version; dmgbuild joins the two.
background = defines["background"]  # noqa: F821
# The picture is 640 x 400; the window's height includes its title bar.
window_rect = ((200, 160), (640, 428))
default_view = "icon-view"
icon_size = 128
text_size = 13
icon_locations = {"konCePCja.app": (170, 180), "Applications": (470, 180)}
