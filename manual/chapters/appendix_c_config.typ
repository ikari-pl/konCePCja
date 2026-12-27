#import "../template.typ": *
#set-appendix(3, "Configuration Reference")

= Configuration Reference

The options in #cfg-key[koncepcja.cfg] (Chapter 4), by section. Any of these can
also be set for one run with #cmd[-O section.key=value].

== [system]

#table(
  columns: (auto, 1fr),
  stroke: 0.4pt + rule-grey, inset: 4.5pt,
  [*Key*], [*Meaning*],
  [#cfg-key[model]], [0 = 464, 1 = 664, 2 = 6128, 3 = 6128+],
  [#cfg-key[crtc_type]], [The video chip (CRTC) fitted: -1 = the one the model came with (default), 0--3 = that type, for every model],
  [#cfg-key[ram_size]], [RAM in KB (up to 4096 with expansion)],
  [#cfg-key[speed]], [Clock speed in MHz],
)

== [video]

#table(
  columns: (auto, 1fr),
  stroke: 0.4pt + rule-grey, inset: 4.5pt,
  [*Key*], [*Meaning*],
  [#cfg-key[scr_scale]], [Window size: 0 = fit, 1 = 1x, 2 = 1.5x, 3 = 2x, 4 = 3x],
  [#cfg-key[text_size]], [Size of the text, buttons and menus in per cent: 100 (default), 125, 150, 175 or 200. The CPC picture keeps its size. Also in Settings, Video, "Text size"],
  [#cfg-key[scr_tube]], [0 = colour monitor, 1 = green monitor. Changes the picture in the window; screenshots of the machine's frame stay in colour],
  [#cfg-key[scr_intensity]], [Picture brightness in tenths: 10 = normal],
  [#cfg-key[scr_style]], [Rendering style (0--21; `koncepcja --list-plugins` names them)],
  [#cfg-key[vsync]], [1 = VSYNC on (default), 0 = off. Keep 1 on a variable-refresh-rate (VRR) display; 0 is only for the remote-desktop present stall],
)

== [sound]

#table(
  columns: (auto, 1fr),
  stroke: 0.4pt + rule-grey, inset: 4.5pt,
  [*Key*], [*Meaning*],
  [#cfg-key[enabled]], [Enable sound],
  [#cfg-key[volume]], [Output volume, 0--100 (default 80)],
  [#cfg-key[stereo_width]], [Distance between the sound channels in percent: 100 (default) = A left, C right; 0 = the same on both sides],
  [#cfg-key[channel_b]], [Level of the middle channel, B, on each side, 40--100 percent of A and C (default 45, as a CPC mixes it)],
  [#cfg-key[playback_rate]], [Fixed at 2 (44100 Hz): the emulated machine's sound is 16-bit stereo at 44.1 kHz, and another value is put back to 2 when the file is read],
  [#cfg-key[pp_device]], [1 = Digiblaster on the printer port],
  [#cfg-key[amdrum]], [1 = AmDrum plugged in],
  [#cfg-key[disk_sounds]], [1 = drive motor and seek sounds],
  [#cfg-key[tape_sounds]], [1 = tape loading sounds],
)

== [peripheral]

#table(
  columns: (auto, 1fr),
  stroke: 0.4pt + rule-grey, inset: 4.5pt,
  [*Key*], [*Meaning*],
  [#cfg-key[m4board]], [Enable the M4 Board (0 = off, the default; 1 = on --- its ROM then owns the disc vectors until `|DISC`)],
  [#cfg-key[m4_http_port]], [M4 Board web-server port (default 8080)],
  [#cfg-key[m4_bind_ip]], [M4 bind address],
  [#cfg-key[m4_allow_loopback]], [Let CPC programs connect to this computer itself (0 = no, the default)],
  [#cfg-key[symbiface]], [Enable the Symbiface II board],
  [#cfg-key[ide_master]], [Symbiface II hard disc image, first drive],
  [#cfg-key[ide_slave]], [Symbiface II hard disc image, second drive],
)

== [input]

#table(
  columns: (auto, 1fr),
  stroke: 0.4pt + rule-grey, inset: 4.5pt,
  [*Key*], [*Meaning*],
  [#cfg-key[amx_mouse]], [Enable the AMX mouse],
  [#cfg-key[lightgun]], [Light gun: `0` off, `1` Magnum Phaser, `2` Trojan Light Phazer],
)

== [updates]

#table(
  columns: (auto, 1fr),
  stroke: 0.4pt + rule-grey, inset: 4.5pt,
  [*Key*], [*Meaning*],
  [#cfg-key[check]], [Check for updates automatically: `1` yes, `0` no, `-1` not asked yet],
  [#cfg-key[skipped]], [The version you chose to skip (empty for none); it and every older version are not offered],
  [#cfg-key[last_check]], [Time of the last successful check, in seconds since 1970 (`0` for never)],
  [#cfg-key[launches]], [How many times this build has started; the question is asked on the second],
)
