#import "../template.typ": *
#set-chapter("Configuration")

= Configuration

#intro[
  konCePCja reads its settings from a plain-text configuration file and from
  command-line arguments. This chapter covers where that file lives, the options
  you are most likely to change, and how to override any setting without editing
  the file.
]

== The configuration file

#idx("configuration file")konCePCja looks for a file named #cfg-key[koncepcja.cfg]
in the following locations, in order of precedence (the first one found wins):

+ the path given with #cmd[--cfg_file] (`-c`) on the command line. When that
  file does not exist yet, the settings are read from the next place on this
  list, and are saved to the file you named;
+ #cfg-key[\$XDG_CONFIG_HOME/koncepcja/koncepcja.cfg] (or
  `~/.config/koncepcja/koncepcja.cfg`) — your profile configuration;
+ the older flat paths #cfg-key[\$XDG_CONFIG_HOME/koncepcja.cfg]
  (or `~/.config/koncepcja.cfg`) and #cfg-key[~/.koncepcja.cfg];
+ on Windows, #cfg-key[%APPDATA%\\konCePCja\\koncepcja.cfg] --- your profile
  configuration there. Settings found next to the program are copied to it by
  the first save;
+ #cfg-key[koncepcja.cfg] in the current working directory, then next to the
  binary;
+ #cfg-key[/etc/koncepcja.cfg];
+ on macOS, #cfg-key[koncepcja.cfg] in the app bundle's `Resources/` folder.

Your profile configuration therefore wins over a #cfg-key[koncepcja.cfg]
that happens to sit in the directory you launch from. The Settings ▸ System
tab shows which file is in use; over IPC, `config get file` reports it.

Settings are saved to the file in use. When you may not write that file (the
#cfg-key[/etc/koncepcja.cfg] of an installed Linux package, for example), the
first save copies it to your profile configuration and later starts read the
copy. A read-only file in some other folder is copied only when you press
*Save* in Settings; the automatic saves (when you quit or open a file) leave
it alone. On Windows a read-only file in one of the places listed before
#cfg-key[%APPDATA%] is not copied either, and the save fails. When no file was
found, the first save makes the profile configuration. A folder the file does
not name follows the folder konCePCja was started from; it is saved only once
you change it.
A file named with `-c` is never swapped for another: if it is read-only, the
save fails and konCePCja says so. The
window-layout file (`imgui.ini`) and the DevTools `layouts/` folder are kept
next to whichever configuration file is in use.

#idx("macOS, where files are kept")On macOS the app bundle is read-only: every
update replaces it whole. Settings are saved to your profile configuration, and
everything konCePCja writes for you goes to
`~/Library/Application Support/konCePCja/konCePCja/`: snapshots and save
states in `snap/`, screenshots in `screenshots/`, the printer output in
`printer.dat`, and `disk/`, `tape/` and `cart/` as the folders the file
dialogs open in. On startup, konCePCja redirects these paths to your user
folder if they point inside the bundle. It also moves files that earlier
versions left there. The window settings in `imgui.ini` and `layouts/` go
next to your profile configuration. Files
of yours that lie among the app's own, for example snapshots directly in its
`rom/` folder, are not moved, and neither is a folder that another setting
still uses, such as a ROM slot. Updates stay off until you move those files
outside the app, adjust the settings and restart. At startup, konCePCja
also disables updates if serial output, an IDE image or the M4 SD folder
points inside the app, even if the destination is empty. Always choose
locations outside the app, including when changing settings during a session.

To use your own M4 ROM on a Mac, copy the app's
`Contents/Resources/resources` folder to a location outside the app. Set
`resources_path` in `[system]` to the full path of that copy. Inside the copy,
create a `roms` folder and put `M4ROM.BIN` or `m4board.rom` there. Leave
`rom_path` at its default so updates still supply your system ROMs.

If a folder cannot be written, screenshots and snapshots go to that same
`Application Support` folder. A path value may start with `~/`, which is your
home folder.

The file is divided into `[section]` headings, each containing
#cfg-key[key=value] lines.
A `#` after a blank starts a comment; a value that holds one goes in double
quotes, as in `file="/games/Disc #1.dsk"`. The Silicon Disc's contents are kept
in `silicon-disc.ksdx`, next to the configuration file.

== Key options

=== System

```ini
[system]
model=2           ; 0=464, 1=664, 2=6128, 3=6128+
crtc_type=-1      ; video chip: -1=the model's own, 0-3=that type
ram_size=128      ; RAM in KB
speed=4           ; pace: 4=a real CPC, 8=twice as fast, 2=half
```

#idx("CPC model")The #cfg-key[system.model] option selects which machine to
emulate. The default, `2`, is the CPC 6128; `3` is the 6128+ (needed for
cartridges and ASIC features).

=== Video

```ini
[video]
scr_scale=2       ; window size: 0=fit 1=1x 2=1.5x 3=2x 4=3x
text_size=100     ; text and buttons in per cent: 100, 125, 150, 175, 200
scr_style=1       ; rendering style (0-21)
scr_window=1      ; 1 = start windowed, 0 = start fullscreen
vsync=1           ; 1=VSYNC on (default)
```

#note[
  Keep `vsync=1` on a variable-refresh-rate (VRR) display. VRR locks the
  panel's refresh to the cadence at which frames are presented; with `vsync=0`
  the main window may present in IMMEDIATE mode, which has no cadence for the
  panel to follow, and the picture visibly snaps back to earlier frames. With
  VSYNC a VRR display settles onto the CPC's own 50 Hz. `vsync=0` exists only
  to work around the present stall some remote-desktop setups cause; emulation
  speed is the same either way.
]

=== Sound

```ini
[sound]
enabled=1
volume=80         ; 0-100
playback_rate=2   ; fixed: the emulated machine's sound is 44100 Hz stereo
```

In *Settings ▸ Audio*, *Volume* controls the CPC sound. Use *Disk volume*
and *Tape hiss volume* for the two effects. Both start at 40% on a fresh
installation. If you saved a single level in the Drive Sound Lab, both
sliders start at that level.

== Updates

#idx("updates")The konCePCja builds published on the project's release
page can tell you when a newer version is out. A copy you built yourself, or
one from a development snapshot, never checks.

=== Asking first

konCePCja does not look for updates until you say it may. On the second
time you start it, a short question appears in the top bar: "Check for new
versions automatically?", with *Yes* and *No*. It does not block the window;
you can keep using the emulator and answer later. You can change your answer
at any time in Settings ▸ General ▸ Updates:

- *Automatically check for updates* turns the regular checks on or off.
- *Check now* looks once, straight away, whatever the switch says.
- Below them, a line says when the last check was and what it found.

=== When it checks

The first check runs 30 seconds after the emulator starts. Two more follow
during the day: one a third of the way from that first check to midnight,
and one two thirds of the way. If you leave konCePCja running past
midnight, the same pattern starts again for the new day. A check never runs
within half an hour of the previous one, and a check that fails (no network,
say) simply waits for the next one.

=== What it looks at

#idx("appcast")Each check downloads a small file from
`https://koncepcja.link/appcast.xml`, the _appcast_: a list of the
released versions, with a link to each and to its release notes. Nothing
about you or your machine is sent, apart from what any web request carries.

=== On macOS

#idx("Sparkle")On a Mac the work is done by _Sparkle_, the update framework
many Mac applications use. When a newer version is listed, Sparkle shows its
own window with the release notes and offers to install it. If you agree, it
downloads the new disk image, checks its _EdDSA signature_ (a digital seal
made with a key only the project holds, so a file that was altered on the
way, or did not come from the project, is refused), replaces the
application and restarts it. If a disc image has changes that are not saved
yet, konCePCja asks you first.

The app menu also has *Check for Updates…*. Sparkle keeps its own settings
for these checks, separate from #cfg-key[koncepcja.cfg].

=== On Windows and Linux

Nothing is installed for you. When a newer version is out, a notice appears
in the top bar with *What's new* (the release notes), *Download* (the
release page, where you pick the file for your system), *Skip this version*
and a close button. The Debian and Ubuntu package says *Download the .deb*
instead: the package was installed by your package manager, so you
download the new `.deb` and install it the same way. The appcast is always
fetched over HTTPS, and the notice only ever links to the project's GitHub
page or to `koncepcja.link`.

Skipping a version hides it, and every older one, until a newer release
comes out.

=== Turning checks off

Besides the switch in Settings, checks never run when:

- the environment variable `KONCPC_NO_UPDATE_CHECK` is set to `1`;
- konCePCja runs without a window (#cmd[--headless], `-H`);
- it was started to exit on its own: #cmd[--exit-after] (`-E`),
  #cmd[--exit-on-break] (`-B`), or `-a KONCPC_EXIT`;
- `KONCPC_NO_DIALOGS` is set to `1`;
- it shows another instance's machine (#cmd[--connect]).

The answers are stored in the `[updates]` section of the configuration
file (Appendix C). On macOS, if konCePCja was reading a
#cfg-key[koncepcja.cfg] from inside the application bundle, it saves your
settings to your profile configuration instead, so installing an update does
not wipe them.

== Overriding settings on the command line

#idx("override")Any configuration option can be overridden for a single run with
#cmd[--override] (`-O`), without touching the file. The argument is
#cfg-key[section.key=value], and the flag may be repeated:

```
./koncepcja -O system.model=3 -O sound.enabled=0 game.dsk
```

This is the quickest way to try a different machine or disable sound for one
session. A full reference of every configuration option is given in Appendix C.

== Check which configuration is active

On a fresh headless 6128, try the following IPC commands (Chapter 9).
Save your work before `config apply`. It rebuilds the machine and ends
the current BASIC session.

```
config get file
config get model
config set model 0
config apply
config get model
```

The first reply tells you which file the emulator loaded. The two
model numbers should be 2 (6128) and 0 (464). The reply
`OK (apply required)` means the new choice is staged. A 464 has a
cassette drive, so a missing disc command after the switch is expected.
To return to the 6128, send `config set model 2` and `config apply`.

A headless instance exits without saving automatically. To keep the
changes, check `config get file` before sending `config save`.
An `ERR 403 config-not-writable` reply means you should start with
`-c` and a writable copy of the configuration file.
