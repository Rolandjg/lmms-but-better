**What this fork changes**
--------------
* **VST3 hosting**: native VST3 instruments and effects on Linux, macOS and Windows, and Windows VST3 plugins on
  Linux through Wine and [yabridge](https://github.com/robbert-vdh/yabridge). Plugin editors are embedded (Cocoa
  on macOS, HWND on Windows, X11/XWayland on Linux) and parameters are automatable. Stuck yabridge hosts are killed when a plugin
  unloads, so a crashed Windows plugin can't hang LMMS. See [doc/VST3_SETUP.md](doc/VST3_SETUP.md).
* MPE pitch gliding support in the piano roll (per-note bends go to VST3 plugins through note expression).
* **Bounce and freeze**: a track's context menu can *Bounce to audio* (renders it to a new sample track below,
  through the same mixer channel, starting at the first audible clip) or *Freeze* it (the audio replaces the
  track, which is muted). *Unfreeze* deletes the rendered audio and brings the original back. Bounced audio is
  saved next to the project and never overwrites an earlier bounce.
* **Stem / export improvements**: muted tracks aren't processed during export, and reverb and delay tails ring
  out at the end (until half a second of near-silence, at most 30 seconds). Export errors are reported instead
  of failing silently.
* **Plugin delay compensation**: effects that report latency (Formant Shifter, VST3) are delayed against the
  other inputs of their mixer channel, so everything stays in time.
* **Safer saving**: projects are written to a temporary file and swapped in only when complete, and the
  previous version is kept as a backup.
* **Project Health** (*File → Project Health...*): lists every sample, instrument file and plugin the
  project uses, where it lives and whether it's missing. *Save as Bundle* copies the project into its own
  folder with its samples.
* **Tiling windows** (toolbar button or *View → Tile windows*): the editors, mixer and plugin windows are
  arranged side by side instead of floating. The Song Editor sits on top, the editors stack below it and
  instrument and effect windows open in columns on the right. Drag a window onto the middle of another tile
  to swap them, or onto an edge to put it beside it, and drag the gaps to resize.
* **Smooth trackpad scrolling and zooming**: the Song Editor, Piano Roll, Automation Editor and knobs add up
  small trackpad scroll steps instead of treating each one as a full mouse wheel notch.
* **Automation Editor**:
  	- **Function generator**: fill a clip with sine, triangle, saw up/down, square, stepped or smooth noise,
  	  or your own math expression (`sin(tau * p) * (1 - t)`), with a live preview. Cycles, phase,
  	  symmetry / pulse width, curve, quantize, low / high, invert, and hand-drawn graphs for the amount and
  	  speed over the clip.
  	- Zoom and grid that work the same for every value range (0..1 or 0..20000), the vertical position
  	  stays put while zooming, and the tooltip shows bar, beat, tick and value.
* **Mixer channel shortcut**: Alt+click a track's mixer channel number to create a new mixer channel for it
  and route the track there.
* **Accessibility**: knobs, faders, spin boxes and combo boxes can be reached with Tab, adjusted with the
  keyboard and read by screen readers, and their menus open from the keyboard (Menu key, Shift+F10).
  *Settings* has a text size option for editors and plugins, and marker labels pick a readable color.
* **Modernized built-in plugins** with updated controls and displays (some retain their original artwork and fixed sizes): Eq, ReverbSC, Flanger, Delay,
  MultitapEcho, StereoEnhancer, WaveShaper, Peak Controller, Kicker, LB302, TripleOscillator,
  BitInvader and Watsyn (unison), Sf2Player and AudioFileProcessor (rebuilt as a sampler with warp, slicing,
  fades and key detection). See [doc/PLUGIN_MODERNIZATION.md](doc/PLUGIN_MODERNIZATION.md).
* **Gopher** instrument: puts samples on piano roll keys, like a custom drum kit. Drop samples on a key from the
  sidebar or a file manager (the key turns green), right-click a key to load one from a file or pick one you already
  added, or open a folder and drag from its list. Shift+click a sample (or right-click it) and play a key on your
  MIDI keyboard to put it there. Samples float above their keys: click to play, drag to move. They
  follow pitch bends and glides, and dragging the ends of the bar above a key stretches a sample over more keys,
  repitched. Every sample is an AudioFileProcessor: double-click it to edit start and end, loop, fades, warp and
  more. Slices go onto the keys next to it.
* **Instrument window**: redesigned tabs. Drag envelope points directly and bend attack, decay and release
  curves (like Vital/Serum), and see a preview of the arpeggio pattern and the stacked chord.
* **Draw steps by dragging**: hold the mouse button and drag across a beat clip in the Pattern Editor to set steps, or
  start on a set step to clear them. Going back without releasing puts the steps back to how they were. Hold Shift for
  every other step or Ctrl+Shift for one per beat, and scroll while dragging to change the volume of the drawn steps.
* Beat clips in the Song Editor draw their steps with the step volume, and the effect browser shows each
  plugin's name, description and author.
* Piano roll UX changes: 
  	- Better note duplication with CTRL+D: the copy lands right after the selection on the grid (on whole bars
  	  for phrases longer than half a bar) and the view follows it.
  	- Better pitch bending directly in the piano roll: grab points and Bézier handles right on the curve, with
  	  smooth / straight / stepped curve shapes and a readout of the pitch you land on. See
  	  [doc/glide-notes.md](doc/glide-notes.md).
  	- **Humanize** (Shift+H): randomize velocity, timing and length by an amount you choose, with a live preview.
* **MIDI clip instances**: linked copies that share their notes, so editing one edits them all. Ctrl+Shift+drag a clip
  (Option+Shift on Macs) or paste with Ctrl+Shift+V to make an instance; without Shift you get a separate copy. Each
  family of instances has a label (A, B, C, ...) shown on its clips. Clips that are selected together become one family,
  with every copy linked to the clip it was made from. Right-click a clip to change the label, to make
  the clip unique again, or to add it to an existing or new family. Ctrl+C and Ctrl+V now work for clips in the Song Editor,
  pasting at the song position.
* **Duplicate clips** (Ctrl+D): appends a copy right behind the selected clips and selects it, so pressing it repeatedly
  lines up more copies. Right-click a MIDI clip to duplicate it as an instance.
* **Slip audio clips**: hold Alt (Option on Macs) and scroll over a cut audio clip to move the audio inside it in fine
  steps of about a pixel. Zoom in for finer steps.
* **Command palette** (Ctrl+K or Ctrl+Shift+P, or the search field in the toolbar): fuzzy-search every menu
  entry, editor tool, instrument, effect, track and mixer channel. Type `tempo 128` to set the tempo.
  Recently used commands come first.
* **MIDI Capture** (Ctrl+Shift+R, or the circular-arrow button in the toolbar): LMMS always listens to MIDI input,
  so you can turn what you just played into a clip after the fact, even if you weren't recording. Takes played during
  playback land where you played them; free playing lands at the song position marker. Notes played on a Pattern
  Editor instrument go into the current pattern. The button's tooltip says what it would recover.
* **Pumper** effect: tempo-locked volume shaping for sidechain-style pumping, with an editable curve
  (depth, attack, hold, release, curve, offset), rates from 1/1 to 1/16 including triplets, and optional
  ducking of only the lows or highs.
* **Loudness Meter** effect: EBU R128 / ITU-R BS.1770 momentary, short-term and integrated LUFS, loudness
  range and 4x oversampled true peak, with a 60 second history and delivery targets (streaming, Apple,
  broadcast, club, podcast).
* **Limiter** effect: transparent lookahead brickwall limiter for mastering, with 4x oversampled true-peak
  detection, gain, ceiling, release, lookahead and stereo link, plus a scrolling input / output / gain
  reduction display. Drag the display up to push the level, or drag the ceiling line.
* **Formant Shifter** effect with two engines:
  	- *Spectral*: moves a sound's own formants (±24 st) without changing its pitch, pitch-shifts while
  	  keeping the formants (or letting them follow, for chipmunk / slowed-tape sounds), and imprints vowels
  	  onto any sound like a talkbox. It analyses with a true spectral envelope and shifts pitch with a
  	  phase-locked vocoder, and adds ~43 ms of latency, which LMMS compensates.
  	- *Resonant*: the classic zero-latency formant filter (five resonant band-passes).
  	- Vowel morph A–E–I–O–U over sung formant tables (bass to soprano), stereo spread, drive, an LFO
  	  (7 shapes, free or tempo-synced to the song position) and an envelope follower on the vowel and the
  	  formants, and 26 presets (Helium, Monster, Male to Female, Talkbox Vowel Sweep, Yoi Bass, Wobble Talk,
  	  Auto-Wah Vowels, Throat Singer...). Drag the spectrum display sideways to shift the formants and scroll
  	  it to morph the vowel. Every control can be automated.
* **Audio clip fades and clip gain**: hover an audio clip in the Song Editor and drag the handles on its top
  edge. The corner handles set equal-power fade in / fade out, and the middle handle sets clip gain (drag up
  or down, Shift for fine steps). Drag the diamond on a fade up or down to bend its curve, like inline automation
  (Shift for fine steps). Double-click a handle to reset it. The context menu adds *Fades and gain…*
  (type exact values), *Normalize clip gain*, *Reset clip gain* and *Remove fades*. Fades stay at the outer edges when a clip is split.
* **Sample editor**: double-click an audio clip in the Song Editor to open its waveform in an editor that zooms in to
  single samples. Trim the clip, cut it (S), keep (T) or remove (Delete) a selection, shape the fades, and set gain,
  speed and pitch by dragging or by typing exact values. Edges, cuts and fades can sit between ticks, and can snap to
  time, the song's grid or zero crossings. The knife (K) slices the sample without splitting the clip: click to
  slice or drag over a section to isolate it, then reverse it or change its gain, speed and pitch on its own.
  Slice edges work like warp markers: drag the square on top of one to stretch the audio on both sides of it (with
  Shift only the left side), double-click to add or remove one, slice at all transients, and quantize the slices to
  the grid. With *Follow tempo* a clip is stretched whenever the song's tempo changes. Space previews the selection or the clip. *Replace sample…* in the
  clip's context menu picks another file.
* **Arrangement markers**: name the sections of your song (Intro, Verse, Chorus, Drop...) on a colored
  marker lane above the Song Editor timeline. Double-click the lane or press M to add a marker, drag to move,
  click to jump, and right-click for presets, colors, *Loop this section* and removal. Alt+Left / Alt+Right
  jump between markers, and the command palette lists every marker ("Go to marker: Chorus").
* **Python scripting** (like Blender's `bpy`), built so AI agents can make music in LMMS: the `lmms` module
  creates tracks, notes, chords, patterns, automation and mixer routing, loads instruments and effects
  (VST3 included), sets any plugin parameter, and renders with peak/RMS stats. You can run scripts in the
  **Script Console** (Ctrl+8), with `lmms --script song.py`, headless with `lmms script song.py`, or from any
  Python process via `lmms --script-server` and `lmms.connect()` / `lmms.launch()`. See
  [doc/SCRIPTING.md](doc/SCRIPTING.md) and the examples in `data/scripting/examples`.

**Contributing to THIS fork**
--------------
Go crazy with any pull requests.

If you use an LLM in your PR, name the LLM.

<div align="center">
	<h1>
	<img src="https://raw.githubusercontent.com/LMMS/artwork/master/Icon%20%26%20Mimetypes/lmms-64x64.svg" alt="LMMS Logo"><br>LMMS
	</h1>
	<p>Cross-platform music production software</p>
	<p>
		<a href="https://lmms.io/">Website</a>
		⦁︎
		<a href="https://github.com/LMMS/lmms/releases">Releases</a>
		⦁︎
		<a href="https://lmms.io/documentation">User manual</a>
		⦁︎
		<a href="https://lmms.io/showcase/">Showcase</a>
		⦁︎
		<a href="https://lmms.io/lsp/">Sharing platform</a>
		⦁︎
		<a href="https://github.com/LMMS/lmms/wiki">Developer wiki</a>
		⦁︎
		<a href="https://lmms.github.io/lmms">Internal documentation</a>
	</p>
	<p>
		<a href="https://github.com/LMMS/lmms/actions/workflows/build.yml"><img src="https://github.com/LMMS/lmms/actions/workflows/build.yml/badge.svg" alt="Build status"></a>
		<a href="https://lmms.io/download"><img src="https://img.shields.io/github/release/LMMS/lmms.svg?maxAge=3600" 	alt="Latest stable release"></a>
		<a href="https://github.com/LMMS/lmms/releases"><img src="https://img.shields.io/github/downloads/LMMS/lmms/total.svg?maxAge=3600" alt="Overall downloads on Github"></a>
		<a href="https://discord.gg/3sc5su7"><img src="https://img.shields.io/badge/chat-on%20discord-7289DA.svg" alt="Join the chat at Discord"></a>
		<a href="https://www.transifex.com/lmms/lmms/"><img src="https://img.shields.io/badge/localise-on_transifex-green.svg"></a>
	</p>
</div>

What is LMMS?
--------------

LMMS is an open-source cross-platform digital audio workstation designed for music production. It includes an advanced Piano Roll, Beat Sequencer, Song Editor, and Mixer for composing, arranging, and mixing music. It comes with 15+ synthesizer plugins by default, along with VST2 and SoundFont2 support.

Features
---------

* Song-Editor for arranging melodies, samples, patterns, and automation
* Pattern-Editor for creating beats and patterns
* An easy-to-use Piano-Roll for editing patterns and melodies
* A Mixer with unlimited mixer channels and arbitrary number of effects
* Many powerful instrument and effect-plugins out of the box
* Full user-defined track-based automation and computer-controlled automation sources
* Compatible with many standards such as SoundFont2, VST2 (instruments and effects), LADSPA, LV2, GUS Patches, and full MIDI support
* MIDI file importing and exporting

Building
---------

See [Compiling LMMS](https://github.com/LMMS/lmms/wiki/Compiling)

**Running the tests:** after building, run `QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure -j4`
(the GUI tests need the offscreen platform when no display is available).

**Missing instruments (SF2 Player, VeSTige, ...)?** The instruments panel only lists plugins that were built.
If `PLUGIN_LIST` is set or `LMMS_MINIMAL` is `ON` in your CMake cache (e.g. left over from a quick dev build),
every plugin not on the list, including SF2 Player, VeSTige, GIG Player, Sid and ZynAddSubFx, is silently
skipped (`LMMS_MINIMAL` builds only AudioFileProcessor, Kicker and TripleOscillator). Check with
`grep -E "PLUGIN_LIST|LMMS_MINIMAL" build/CMakeCache.txt`, then reset both and rebuild:

```
cd build && cmake -DLMMS_MINIMAL=OFF -DPLUGIN_LIST="" .. && ninja
```

SF2 Player also needs the FluidSynth development package (2.2.0 or newer), and the Windows VST hosts need
Wine; the `cmake` summary lists what was found.

Join LMMS-development
----------------------

If you are interested in LMMS, its programming, artwork, testing, writing demo songs, (and improving this README...) or something like that, you're welcome to participate in the development of LMMS!

Information about what you can do and how can be found in the [wiki](https://github.com/LMMS/lmms/wiki).

Before coding a new big feature, please _always_ [file an issue](https://github.com/LMMS/lmms/issues/new) for your idea and suggestions about your feature and about the intended implementation on GitHub, or ask in one of the tech channels on Discord and wait for replies! Maybe there are different ideas, improvements, or hints, or maybe your feature is not welcome/needed at the moment.
