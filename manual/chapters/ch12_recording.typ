#import "../template.typ": *
#set-chapter("Recording")

= Recording

#intro[
  konCePCja can capture what happens on the emulated machine in several formats:
  video, animated images, chiptune audio, and complete replayable sessions. This
  chapter covers each, and when to reach for which.
]

The recording controls live in the developer tools (#fkey[F12]); single
screenshots and frame dumps also have function-key shortcuts (#fkey[F3] for a
screenshot). At a glance:

#table(
  columns: (auto, auto, 1fr), stroke: 0.4pt + rule-grey, inset: 5pt,
  [*Format*], [*Output*], [*Best for*],
  [AVI], [`.avi` (video + audio)], [Full gameplay or demo capture with sound],
  [GIF / PNG], [`.gif` or numbered `.png`], [Short clips, documentation, sharing a moment],
  [YM], [`.ym` chiptune], [Preserving the music exactly as the PSG plays it],
  [Session], [input + state log], [Deterministic replay, bug reports, regression tests],
)

== AVI video recording

#idx("AVI recording")Record the CPC display and sound together to an `.avi` video
file --- useful for capturing gameplay or a demo with synchronised audio.

The picture is the machine's own frame, each line shown twice: 768 by 544
pixels at 50 frames a second, the same picture a screenshot (#fkey[F3]) saves.
It does not include what the window adds on top --- scanlines, the window's
size or the render style --- so a recording looks the same however the window
is set up, and the same on a headless emulator (`-H`) with no window at all.
The sound is the machine's sound, recorded even when sound output is switched
off.

An AVI or WAV file can hold at most 4 GB. A recording that gets there ends
cleanly: the file is complete and plays up to that point, the Recording
Controls window says it stopped writing at the size limit, and stopping the
recording reports the file as cut at the size limit. If the disc fills up or
the file cannot be written, the window and the stop report say so instead.

== GIF and frame dumps

#idx("GIF recording")For short clips and screenshots, konCePCja can save an
animated GIF (LZW-compressed) of the display, or a sequence of numbered PNG
frames. These are ideal for documentation and for sharing a moment of a game
without a full video file.

== YM audio recording

#idx("YM recording")Rather than recording sampled audio, the YM recorder captures
the actual register writes to the PSG sound chip and saves them as a `.ym`
chiptune file. The result is a compact, authentic record of the music that can be
replayed in YM players, exactly as the CPC produced it.

== Session recording and playback

#idx("session recording")A session recording captures the machine's input and
state over time so that an entire run can be replayed deterministically --- the
same inputs producing the same result every time. This is valuable for
demonstrations, for bug reports (a recording reproduces the problem exactly), and
as the basis for automated regression testing alongside the IPC interface
(Chapter 9).
