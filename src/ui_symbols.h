#pragma once

struct ImFontAtlas;

// The arrows, transport signs, dots and dash the UI's labels use, drawn by
// us. ImGui's built-in font has none of them and only macOS and Windows have
// a system symbol font we can count on: elsewhere they came out as "?".

// Every code point ui_symbols_merge() supplies, as pairs of first and last,
// ended by a 0.
const unsigned short* ui_symbol_ranges();

// Adds them to the font added last, for the code points it still lacks.
void ui_symbols_merge(ImFontAtlas* atlas);
