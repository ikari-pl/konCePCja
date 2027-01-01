#import "../template.typ": *
#set-chapter("The Interface")

= The konCePCja Interface

#intro[
  konCePCja wraps the emulated machine in a thin modern interface: a menu bar, a
  set of function-key shortcuts, an on-screen display, and a virtual keyboard.
  This chapter is your map to the controls.
]

== The main window

#idx("main window")The window shows the live CPC display. The emulated machine
runs continuously; you interact with it by typing (the host keyboard maps to the
CPC keyboard) and through the menu and function keys described below.

#figure(image("../images/main-display.png", width: 90%), caption: [The main window: the toolbar across the top --- the pause button, the drive and tape status, transport controls, and the speed indicator --- above the live CPC display (here running a short BASIC colour demo)])

Along the top of the window is a toolbar: the #menu-path("Pause (F1)") button,
the status of each disc drive and the tape, transport controls for tape playback,
and a speed indicator showing the current frame rate and emulation speed. It stays
visible while the machine runs, so the drive and tape state are always in view.

== The menu bar

Press #fkey[F1] to open the in-emulator menu, which pauses emulation while it is
open. From here you can load and eject disks and tapes, load snapshots and
cartridges, reset the CPC, and open the developer tools.

The menu also has eight save-state slots. It opens with #menu-path("Load")
chosen; choose #menu-path("Save") to write the state of the machine into a
slot. A slot that already holds a state asks before it is replaced.

#menu-path("Help") in the menu bar opens this manual in your browser and lists
every keyboard shortcut.

== Function keys

#idx("function keys")The function keys are the quickest way to drive the
emulator:

#table(
  columns: (auto, 1fr),
  stroke: 0.4pt + rule-grey,
  inset: 5pt,
  [*Key*], [*Action*],
  [#fkey[F1]], [Open the menu (pauses emulation)],
  [#fkey[F2]], [Toggle fullscreen],
  [#fkey[F3]], [Take a screenshot],
  [#fkey[F4]], [Tape play / pause],
  [#fkey[F5]], [Reset the CPC],
  [#fkey[F6]], [Multiface II stop button],
  [#fkey[F7]], [Step through the joystick emulation modes: off, keys press the joystick (arrow keys, Z = Fire 1, X = Fire 2), mouse, stick presses keys],
  [#fkey[F8]], [Toggle the FPS display],
  [#fkey[F9]], [Toggle the speed limiter],
  [#fkey[F10]], [Exit konCePCja],
  [#fkey[F11]], [Paste: type the clipboard's text on the CPC],
  [#fkey[F12]], [Toggle the developer tools],
  [#fkey[Shift+F1]], [Virtual keyboard],
  [#fkey[Shift+F2]], [Toggle the developer tools, like #fkey[F12]],
  [#fkey[Shift+F3]], [Save a snapshot],
  [#fkey[Shift+F4]], [Load the last snapshot],
  [#fkey[Shift+F5]], [Next disc of the ZIP archive in drive A],
  [#fkey[Shift+F6]], [Virtual joystick],
  [#fkey[Shift+F7]], [Light gun: off, Magnum Phaser, Trojan Light Phazer (Chapter 6)],
  [#fkey[Shift+F9]], [Step through the run tiers, how closely the hardware is simulated: auto (picks by itself), fast, wake],
)

While a developer-tools window has the keyboard, four of these belong to the
debugger instead: #fkey[F5] runs or pauses the CPC, #fkey[F7] steps one
instruction, #fkey[Shift+F7] steps over a call, and #fkey[Shift+F11] runs until
the current subroutine returns. Click the CPC picture to give the keys back to
the emulator.

== Virtual keyboard

#idx("virtual keyboard")Some CPC keys have no obvious host equivalent. Press
#fkey[Shift+F1] for an on-screen CPC keyboard you can click, showing the true
CPC layout including the numeric keypad and the #cmd[COPY] key. #cmd[SHIFT] and
#cmd[CTRL] stay down for the next key you click, whichever it is; #cmd[CAPS
LOCK] stays on and changes letters only, as on the CPC.

== On-screen display

#idx("OSD")Brief status messages --- a snapshot saved, the speed limiter toggled
--- appear as a transient on-screen display overlaid on the CPC picture.

== Screenshots

Press #fkey[F3] to save a PNG of the current CPC display. It contains
the 768 × 544 picture with each scanline doubled. Window borders, the
menus, DevTools and display filters stay out of the picture. To show a
debugger window in a bug report, take a desktop screenshot as well.

For a reproducible picture from BASIC, type the following lines, pressing
Return after each. The first selects 40 columns and clears the display.
The second positions the message near the centre.

```basic
MODE 1
LOCATE 16,12:PRINT "FIRST CPC"
```

With the cursor back at the prompt, press #fkey[F3]. For a sequence of
pictures or a capture with sound, see Chapter 12.

== Command palette

#idx("command palette")For quick access to any action without hunting through
menus, press #fkey[Ctrl+K] (or #fkey[Cmd+K] on macOS) to open the command
palette. Start typing and it filters a searchable list of every command --- each
shown with its description and keyboard shortcut --- and runs the one you choose.
It is the fastest route to a feature whose menu location you have forgotten.

== Configuration profiles

#idx("configuration profiles")A configuration profile is a named bundle of
machine settings --- model, RAM size, emulation speed, frame-skip, screen scale and
scanlines, the sound options, and the joystick and keyboard modes. Save the
current settings as a named profile and switch between profiles in one step,
rather than changing options one at a time. This is convenient for keeping, say,
a "464 with tape" setup and a "6128+ with sound" setup side by side.
