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
  [#cfg-key[speed]], [How fast the whole CPC runs, picture and sound together, 1 to 32. 4 is a real CPC (100 %), 8 is twice as fast, 2 is half as fast. Needs `limit_speed=1`],
  [#cfg-key[limit_speed]], [1 holds emulation to the pace set by `speed`. Set 0 for an unpaced run],
  [#cfg-key[auto_pause]], [1 pauses the CPC when the window loses focus],
  [#cfg-key[boot_time]], [Frames to wait before typing the first `-a` command, 0 to 30000],
  [#cfg-key[keyboard]], [CPC layout. 0 English, 1 French, 2 Spanish],
  [#cfg-key[joysticks]], [1 enables host joystick support],
  [#cfg-key[printer]], [1 directs printer output to `file.printer_file`],
  [#cfg-key[mf2]], [1 enables the Multiface II. Set its ROM under `[rom]`],
  [#cfg-key[smartwatch]], [1 enables the clock in the upper ROM socket],
  [#cfg-key[resources_path]], [Folder holding the keymaps and other bundled resources],
)

== [video]

#table(
  columns: (auto, 1fr),
  stroke: 0.4pt + rule-grey, inset: 4.5pt,
  [*Key*], [*Meaning*],
  [#cfg-key[scr_window]], [1 starts in a window, 0 in full screen],
  [#cfg-key[scr_fps]], [1 displays the frame rate],
  [#cfg-key[scr_preserve_aspect_ratio]], [1 keeps the picture in proportion when resizing],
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
  [#cfg-key[volume]], [CPC sound volume, 0--100 (default 80)],
  [#cfg-key[stereo_width]], [Distance between the sound channels in percent: 100 (default) = A left, C right; 0 = the same on both sides],
  [#cfg-key[channel_b]], [Level of the middle channel, B, on each side, 40--100 percent of A and C (default 45, as a CPC mixes it)],
  [#cfg-key[playback_rate]], [Fixed at 2 (44100 Hz): the emulated machine's sound is 16-bit stereo at 44.1 kHz, and another value is put back to 2 when the file is read],
  [#cfg-key[pp_device]], [1 = Digiblaster on the printer port],
  [#cfg-key[amdrum]], [1 = AmDrum plugged in],
  [#cfg-key[disk_sounds]], [1 = drive motor and seek sounds],
  [#cfg-key[tape_sounds]], [1 = tape hiss],
  [#cfg-key[drivesnd_params]], [Drive Sound Lab preset, including separate disk and tape hiss volumes (0--100, default 40 each)],
  [#cfg-key[tape_data_volume]], [Tape data sound volume, 0--100 (default 35)],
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
  [#cfg-key[serial_enabled]], [1 enables the serial interface],
  [#cfg-key[serial_backend]], [0 discards output, 1 uses files, 2 uses a host device, 4 connects to TCP, 5 drives the plotter],
  [#cfg-key[serial_input_file]], [Bytes to feed to the CPC with backend 1],
  [#cfg-key[serial_output_file]], [Capture file for backend 1. Opening it for output replaces previous contents],
  [#cfg-key[serial_device]], [Host serial device for backend 2],
  [#cfg-key[serial_baud]], [Serial rate, default 9600],
  [#cfg-key[serial_tcp_host]], [Server for backend 4, default `127.0.0.1`],
  [#cfg-key[serial_tcp_port]], [TCP port for backend 4, default 23],
)

== [input]

#table(
  columns: (auto, 1fr),
  stroke: 0.4pt + rule-grey, inset: 4.5pt,
  [*Key*], [*Meaning*],
  [#cfg-key[amx_mouse]], [Enable the AMX mouse],
  [#cfg-key[lightgun]], [Light gun: `0` off, `1` Magnum Phaser, `2` Trojan Light Phazer],
)

== [file]

#idx("user data paths")A path beginning with `~/` starts in your home
directory. Use a separate directory for each machine if you want its
snapshots and printer output kept apart.

#table(
  columns: (auto, 1fr), stroke: 0.4pt + rule-grey, inset: 4.5pt,
  [*Key*], [*Meaning*],
  [#cfg-key[snap_path]], [Folder for snapshots],
  [#cfg-key[sdump_dir]], [Folder for screenshots],
  [#cfg-key[dsk_path]], [Starting folder for disc images],
  [#cfg-key[tape_path]], [Starting folder for tape files],
  [#cfg-key[cart_path]], [Starting folder for cartridges],
  [#cfg-key[printer_file]], [Output filename for BASIC's `PRINT #8` when `system.printer=1`],
)

The recent-file lists also live here. Each has ten positions, numbered
`00` through `09`, for example `mru_disk_00`. The other lists begin
with `mru_tape_`, `mru_cart_` and `mru_snap_`.

== [rom] and [control]

#idx("ROM slots")Set `rom.rom_path` to the directory containing the ROM
images. The expansion entries are named `slot00` through `slot15`.
An empty entry leaves the slot unused. In slot 7, `DEFAULT` selects
AMSDOS on machines with the built-in disc interface. The Multiface II
uses `rom.rom_mf2`, normally `MF2.rom`.

Use `control.kbd_layout` to choose a host keyboard map by filename,
for example `keymap_us.map`. The emulator looks in the `keymaps` folder
under `system.resources_path`. If a symbol appears on the wrong physical
key, check this map as well as the emulated `system.keyboard` layout.

== [ipc]

#idx("binary port")Use `binary_port_enabled=0` to turn off the KCPC server.
The text interface remains available. With the default value of 1, use
`ports.binary` in the startup manifest to connect a second window.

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
