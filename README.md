# SQRT sampler

## Download

Ready-to-install zips (macOS universal Intel + Apple Silicon, Windows 64-bit) are on this repository's
**Releases** page. Every push to `main` rebuilds everything (**Actions** tab); to publish a new version, create a
release on GitHub (**Releases > Draft a new release**, new tag `vX.Y.Z`) and the zips are built and attached to it
automatically. Alternatively: **Actions > Build > Run workflow** and type the new tag in *release_tag*.
Installation steps are in the README file inside the zip.

Amiga-style sampler for JUCE (AU / VST3 / Standalone). The main goal is to run inside a plugin an emulation of the
**Paula** audio chip (Amiga 500 / 1200) that is as faithful as possible, with new features built "on top" of the chip,
i.e. using the same means an Amiga program would have had: registers, DMA, audio interrupts, the Copper and a software
mixer in chip RAM.

The interface is in the 1-bit classic Macintosh style (black and white, Chicago font), like SQRT machine: see
section 6.

**Version 0.10**: notes **above ProTracker's B-3** keep rising (before, they stopped: with the sample
at 24803 Hz already 4 semitones above the ROOT). From there up the note plays from an **octave copy** of the sample,
reading one byte every 2, 4, 8... (like OctaMED's multi-octave instruments), filtered so it does not alias. New
**HOLD** button above the waveform: the note keeps playing after the key is released. New **GRIT** knob (Time
Stretch, Hard only, default 0.5): from 0 (the clean Hard of 0.9) to 1 (joins on a fixed grid like the Akais: metallic,
stuttering), always without clicks. **BITS** (1..8) is replaced by **FORMAT**: **Paula 8-bit** (as before, fixed
8 bits) or **S950 12-bit** (12-bit samples and DAC like the Akai S950: quantisation noise 24 dB lower).
See sections 3, 5 and 7.

**Version 0.9**: time stretch no longer clicks. In Smooth (and on every volume change) there was a mistake in the
emulation of Paula's PWM volume; in Hard the "CPU" picks joins that continue the waveform and, where there are none,
dips the volume for a moment with the Copper. **LENGTH** defaults to **50 ms** (was 24). **END** also works without
a loop and in One shot: the sample stops there. See "Ninth version" in section 5.

**Version 0.8**: in Chop, **double-clicking** the waveform adds a chop and double-clicking a line deletes it
(in Auto, Regular and Manual); below the panels there is **GENERATE**, a step sequencer of chops that opens and closes
(closed by default), switches on and off, generates the sequence from the chops with a **TEMPERATURE** (how chaotic it
is), randomises pitch, stretch and reverse per step, and can then be edited by hand. See "Generate" in section 4.

**Version 0.7**: the *Trigger* mode is now called **Chop**; every chop has a draggable start and **end (END)**
(also in Auto); 1 voice by default; the initial sample is a synthesised **drum break**; sample loads and chop
edits reach the DAW's undo (in Live, cmd Z after replacing the plugin brings back the last configuration, not the
initial sample); the REVERSE button above the waveform was removed (it stays in the Play panel).

```
audio file ──► "Amiga sampler": rate = Paula period (12 choices), input filter, 8-bit PCM, bit reduction
                         │  chip RAM (2 MB) holding the signed 8-bit sample
MIDI ──► "CPU": 50 Hz tick (volume 0..64, ProTracker periods), Copper (volume per video line),
         audio interrupt per DMA block (loop, slices, stretch segments, grain buffer)
                         │  AUDxLC / AUDxLEN / AUDxPER / AUDxVOL
                Paula: 4 channels, DMA state machine timed in colour clocks,
                DMA slots per line, PWM volume, zero-order hold (minBLEP)
                         │  per voice: Akai S950-style low-pass filter
                mono mix: (left + right) / 2, like the Amiga's RF / composite output
                         │
                A500 / A1200 output stage: RC low-pass, "LED" filter, RC high-pass  ──► out
```

## Structure

| folder | contents |
|---|---|
| `src/amiga_tables.h` | PAL/NTSC clocks, colour clocks per line, DMA slots, period limits, ProTracker period table (16 finetunes × 36 notes) |
| `src/blep.*` | polyphase minBLEP table (windowed sinc → minimum phase via cepstrum → step) |
| `src/paula.*` | `PaulaChannel` (one channel: registers, DMA, interrupt, PWM) and `AmigaOutputStage` (analog filters) |
| `src/amiga_sample.*` | conversion of any file into an 8-bit Amiga sample, slice computation |
| `src/s950_filter.h` | S950-style per-voice filter |
| `src/sampler_engine.*` | the "replayer": voices, tick, envelope, pitch, Normal/Chop modes, Hard/Smooth/Grain time stretch, mix |
| `src/chop_sequencer.*` | GENERATE: sequence generation (temperature, pitch, stretch, reverse) and tempo-synced sequencer following the host position |
| `plugin/` | JUCE wrapper: parameters and state (`PluginProcessor`), editor (`PluginEditor`), 1-bit widgets (`RetroWidgets`), waveform (`WaveformView`), GENERATE panel and step grid (`GenerateView`) |
| `resources/` | ChicagoFLF font (public domain) |
| `test/engine_test.cpp` | numerical checks of the model (also mono, voices, one shot, ping-pong, low-speed stretch cleanliness, no clicks at joins and volume changes, END without loop, sequencer notes, GENERATE generation and events) + 5 demo renders as WAV |
| `test/plugin_check.cpp` | headless plugin test (audio, live stretch, grains, cursor, chops, chop start and END with the mouse, DAW undo, state, dragging END / LOOP / S, END without loop, double-click adding and deleting chops, GENERATE: generation, transport, grid edits, undo, editor snapshots) |

The DSP in `src/` is pure C++17 without JUCE: it can be tested and reused on its own.

## 1. Paula: the audio channel in colour clocks

In the second version the channel was rewritten to follow the Amiga Hardware Reference Manual's **audio state
machine**, as implemented by WinUAE (the reference cycle-exact emulator). Internal time is no longer "one sample every
`period`", it is counted in **colour clocks** (CCK, 3 546 895 Hz PAL / 3 579 545 Hz NTSC).

| state | what happens |
|---|---|
| 000 idle | DMA is switched on: request for a word, with the pointer reloaded from `AUDxLC` |
| 001 first word | arrives in the channel's DMA slot: LEN counter −1, **audio interrupt**, new request |
| 101 second word | overwrites the holding register: **the first word after DMA start is never played**. Output starts, the volume PWM counter restarts |
| 010 high byte | lasts `period` CCK |
| 011 low byte | lasts `period` CCK; at the end the holding register moves to the output buffer and the next word is requested |

Resulting behaviours that are now reproduced:

- **DMA slots per video line**: each channel gets at most one word per line (227 CCK in PAL, 227.5 in NTSC),
  in its fixed slot (horizontal 0x0F, 0x11, 0x13, 0x15). A note therefore starts 1–2 lines late
  (64–128 µs), as on the chip.
- **Starvation below period ~114**: if the low byte ends before the slot has delivered the new word,
  Paula **replays the old word**. This is why the practical limit is 113/114: here the minimum accepted period
  is 64 (like the real registers), and below 114 you hear the real repetition instead of an artificial limit.
- **Discarded first word**: the engine compensates as players did (pointer −1 word, length +1), so the
  sample plays in full; but an `AUDxLEN` written "by hand" behaves as on the chip.
- **Double-buffered `AUDxLC`/`AUDxLEN`**: the registers are reloaded when the LEN counter runs out; at that
  moment the interrupt fires and the CPU writes the *next* block. Loops, samples over 128 KB (chains of 65535-word
  blocks), slices, stretch segments and the grain buffer all use this mechanism.
- **Period** read on every sample: a new `AUDxPER` applies from the next sample.
- **PWM volume, like the hardware**: in every 64-CCK window the DAC outputs the sample while the 6-bit counter
  is below `AUDxVOL`, then 0. **Every PWM edge is generated** (carrier at ~55 kHz, then band-limited), and the
  counter restarts when output starts. The measured mean at volume 21/64 is 0.2563, exactly 21/64 × amplitude.
- **DMA off**: the channel finishes the word it is playing, then goes idle and the DAC **holds the last value**.
  Switching DMA back on during playback restarts from the current word, as on the chip.
- **Zero-order hold, no interpolation**: every byte stays exactly `period` CCK. This is where the Amiga sound
  comes from: the images of the sampling rate fall inside the audible band.

### minBLEP instead of "holding the sample" at the host rate

Every step (sample change and every PWM edge) is placed at its exact instant, at sub-sample positions of the host,
with a minimum-phase band-limited step (16 zero crossings, 64× oversampled). The result is the true analog staircase,
cut only above the host's Nyquist, with zero latency.

Checks in `engine_test`:

| test | result | expected |
|---|---|---|
| frequency of a note at period 428, 32-byte cycle | 258.977 Hz | 258.973 Hz |
| ZOH image at 15 538 Hz | −23.53 dB | −23.52 dB |
| ZOH image at 17 610 Hz | −24.61 dB | −24.61 dB |
| image that would fold to 15.9 kHz | −118.2 dB | (−29.8 dB without band-limiting) |
| PWM volume 21/64, mean | 0.2563 | 0.2563 |
| repeated words in 0.1 s: period 114 / 113 / 100 | 0 / 7 / 211 | 0 / >0 / many |
| A500 + LED at 1 kHz and 3.09 kHz | −0.39 / −5.28 dB | −0.39 / −5.33 dB (circuit) |

### Optimisation

Generating every PWM edge was expensive (on the Linux machine the first prototype reached ~2.6% of a core). The minBLEP
table was reorganised into contiguous phases with linear interpolation between two phases, so adding a step is a
vectorisable loop; the DSP is compiled with `-O3`. Rendering is event-driven (end of sample, DMA slot, PWM edge),
with no work for CCKs in which nothing happens. Result for 4 active channels with PWM, S950 filter and output stage
(`engine_test` demo renders): **0.7–0.85% of a core** on the Linux development machine (version 0.4), **0.85–1.6%**
on a MacBook Pro (Intel i7-9750H, version 0.3).

## 2. The A500 / A1200 output stage

Values taken from the schematics (A500 rev 6A, A1200 rev 1D4), the same ones used by pt2-clone:

| stage | A500 | A1200 |
|---|---|---|
| fixed RC low-pass | 360 Ω, 0.1 µF → 4421 Hz | 680 Ω, 6800 pF → 34.4 kHz |
| 2-pole Sallen-Key "LED" filter | R1=R2=10 kΩ, C1=6800 pF, C2=3900 pF → 3090.5 Hz, Q 0.660 | same |
| RC high-pass | 1390 Ω, 22.33 µF → 5.13 Hz | 1360 Ω, 22 µF → 5.32 Hz |

The RCs use impulse invariance (exact time constant), the Sallen-Key the bilinear transform with pre-warping.
The **LED** switches live: the filter keeps running and the output is selected, like the hardware's JFET.
On the A1200 the 34.4 kHz low-pass is only applied when the host runs at 88.2 kHz or more.

## 3. The sample: rate, bits and codec

Conversion happens where it happened on the Amiga, i.e. **on the sample in memory**, before Paula.

- **FORMAT** (0.10): **Paula 8-bit**, signed 8-bit PCM as on the Amiga, or **S950 12-bit**, 12-bit PCM
  like the Akai S950. The 12-bit format is not an Amiga one: chip RAM still holds the 8-bit bytes (the truncated
  12 bits, the ones the "CPU" uses to choose joins and that the waveform shows) plus a parallel plane with the low
  4 bits of every byte, at the same addresses. The channel DAC outputs 12 bits, the grain mixer sums at 12 bits and the
  octave copies carry the low 4 bits too; everything else (periods, DMA, PWM volume, filters) is unchanged. Measured
  on a sine at −12 dB: 75.6 dB signal-to-noise against 51.6 at 8 bits, also in Grain and one octave above B-3. The
  Fibonacci codec was removed; so was reduction below 8 bits (BITS 1..8 up to 0.9).
- **Sampling rate** (*RATE Hz*, a number box like ROOT): 12 choices, each one a ProTracker note,
  hence an integer Paula period (rate = PAL clock / period). Changing it while playing no longer detunes notes:
  the new sample replaces the old one at the same position and the voice moves to its note's period.

  | note | Hz | period |
  |---|---|---|
  | C-1 | 4 144 | 856 |
  | F-1 | 5 542 | 640 |
  | A-1 | 6 982 | 508 |
  | C-2 | 8 287 | 428 |
  | E-2 | 10 463 | 339 |
  | G-2 | 12 445 | 285 |
  | A-2 | 13 964 | 254 |
  | C-3 | 16 574 | 214 |
  | E-3 | 20 864 | 170 |
  | G-3 | 24 803 | 143 (default) |
  | A-3 | 27 928 | 127 |
  | B-3 | 31 388 | 113 |

  The higher the rate, the fewer notes remain above the root before B-3 (period 113): the same trade-off as back then.
- **Input filter**: *Clean* (windowed sinc) or *Raw* (no anti-aliasing, like cheap parallel-port samplers).
- **Normalize** always on (no longer an option), then quantisation to the nearest value (−128..127 or −2048..2047).
- As in ProTracker the first word of the sample is zero. Maximum length 2 MB − 4 KB (all of an A1200's chip RAM
  minus the space for the grain mixer). Conversion runs on the message thread; the audio thread picks up the new
  sample lock-free.

## 4. Playback modes

### Normal

The sample plays from the **Start** position up to **END**, with an optional loop (**Loop start** / **END**), pitch
from the ProTracker table. END always applies: without a loop (Gate or One shot) the sample stops there, with the
loop it is the loop end. In reverse the note starts from END and goes down to Start.

- **Ping-pong**: the loop goes forward and then backward. Paula can only read memory forwards, so the engine
  keeps a **reversed copy** of the sample in chip RAM and, at the end of the loop, the interrupt points the next DMA
  block at the copy (from the loop end to the loop start), then at the original again. No jump: you only hear
  the reversal. It works as long as the sample takes at most half the chip RAM (about 1 MB).
- **Reverse** (Play panel): the note plays backwards, from END down to
  Start; with the loop on, the loop runs backwards (with ping-pong it starts from the loop end). It uses the same
  reversed copy in chip RAM, so Paula always reads forwards. It applies from the next note, also in Chop (the chop
  backwards, from its END to its start) and with stretch (the cursor moves down instead of up).

### Gate / One shot (Amp Env panel, "NOTE")

- **Gate**: the note plays while the key is held, then the release starts.
- **One shot**: note off is ignored and **the whole sample** plays (in Normal, from Start to END) or **the whole
  chop** (in Chop, up to its END), then the voice stops by itself. The loop is ignored, otherwise the note would never end.

### Voices

**Voices** 1..4 sets how many Paula channels notes can use (at most 2 in Smooth, because every note uses
a pair of channels). The default is **1**: a monophonic sampler, every new note steals the previous one (like the
chops of a break on a pad sampler).

### Chop (formerly Trigger)

The sample is split into chops; the *Root key* note plays chop 1, the note above chop 2 and so on, all
at the sampling rate, shifted only by **PITCH** (semitones). Every chop is a DMA block. Three ways to split
(*CHOP MODE*):

- **Auto**: hit detection on ~4 ms windows. A chop starts where the signal exceeds the **Threshold**
  (in dBFS, adjustable from −60 to 0 dB, drawn on the waveform as a dashed line and draggable). A hit
  counts if the signal had dropped at least 6 dB below the threshold (peak envelope with 50 ms release, so low
  notes are not split between cycles), or if above the threshold the energy jumps suddenly
  (*Sensitivity*: higher, smaller jumps). Minimum distance 60 ms, at most 64 chops. The detected lines can then
  be **dragged** as in Regular (they stay in order). Changing *Threshold* or *Sensitivity* redoes the detection
  from scratch (and removes chops added or deleted by hand).
- **Regular**: 8, 16 or 32 equal parts. The chop start lines start evenly spaced but can be
  dragged (they stay in order); changing *Steps* spaces them evenly again. Positions are saved in the
  project.
- **Manual**: markers placed by hand on the waveform (drag to move, right-click to delete). Markers are saved
  in the project.

**Adding and deleting chops** (all three modes): **double-click on the waveform** adds a chop at that point (the
chop being split passes its Single settings to the new one, which gets selected); **double-click on a
line** deletes that chop (at least one chop remains; in Manual chop 1 always starts at the beginning of the sample).
Right-clicking a line also deletes it. Double-clicking above the waveform (in the numbers band) shows the whole
sample again.

**Chop end (END)**: in all three modes a chop ends by default where the next one starts. The
selected chop (click on the waveform: dashed band above and below, number inverted, *CHOP n* in the status line) has
the **END** flag above the waveform, hanging to the left of its line: dragging it shortens the chop (or
lengthens it past the start of the next one, up to the end of the sample). A moved END is inverted, with a dashed
line on the waveform (which can also be grabbed there); double-clicking the flag brings it back to the next chop.
In Gate the note stops at the END, in One shot it plays up to the END; reversed it starts from the END and goes down
to the start. ENDs are saved in the project, separately for Auto, Regular and Manual; changing *Steps* resets the
Regular ones, a new threshold the Auto ones, a new sample all of them.

**Affect** (Chops panel, before *Chop mode*):

- **Group**: as before, PITCH, REVERSE, STRETCH, SPEED and LENGTH apply to all chops.
- **Single**: every chop has its own PITCH, REVERSE, STRETCH, SPEED and LENGTH. Clicking a chop in the waveform
  selects it (*CHOP n (SINGLE)* in the status line) and the knobs show and edit that chop; the others keep
  their values. New chops start from the group values;
  going back to Group the knobs show the group values again. Everything is saved in the project.

### Generate (chop sequencer)

Below the panels, the **GENERATE** triangle opens and closes a panel (closed by default; when open the window gets
taller). It is an "acid"-style step sequencer: one row of steps, each with its lanes, a sequence that is
generated with a button and then edited by hand. Switching it on (**ON**) moves the plugin to Chop if it was in
Normal, and the sequencer plays the chops through the usual chain (Paula, envelope, stretch, filter). MIDI notes
keep working alongside.

**Timing**: in a DAW the sequencer follows the host position and only plays while the transport runs (on a loop or
a jump it restarts from the right point: step n falls on beat n × RATE, the sequence repeats every STEPS steps). In
the standalone, or if the host gives no position, it runs by itself at the host tempo (120 BPM if there is none).

**Generation**: at temperature 0 the sequence is the sample as it was. The plugin estimates how many beats the sample
lasts at the current tempo (rounded to a power of 2: the initial break at 136 BPM = 16 beats = 4 bars), puts every
chop on the step closest to its start and holds it until the next one begins: played back, the sequence recreates the break.
**TEMPERATURE** adds chaos, always starting from that base:

- repeats (a chop retriggering on the next step: stutter),
- other chops instead of the right one: nearby ones when it is low, any one when it is high,
- rests, and extra hits instead of rests.

Then, for every step that plays: **PITCH** is the probability of another pitch, within **RANGE** semitones (first
octaves, fifths and fourths, then smaller intervals); **STRETCH** the probability that the step plays time-stretched, at
speed **SPEED** (0.50x by default, with the mode and length of the Time Stretch panel); **REVERSE** the probability
that it plays backwards. **GATE** is how long the note lasts relative to the step (1 = up to the next step).

The random choices are fixed for every step and every parameter: raising the temperature adds changes without
reshuffling the existing ones, and turning PITCH does not change the chops. The **GENERATE** button draws a new
sequence (a new seed). As long as the sequence has not been touched, changing a parameter, the chops or the tempo
regenerates it immediately.

**Editing the sequence** (grid, one column per step; the playing step is inverted):

- **CHOP**: click = play / hold (the previous chop continues, a line) / rest; dragging up and down (or the wheel)
  picks the chop.
- **PITCH**: drag up and down (semitones, −24..+24), double-click = 0.
- **STRETCH** and **REVERSE**: click, or drag to switch several steps in a row on or off.

An edited sequence ("(edited)" in the line above the panel) stays as it is until you press GENERATE; every
edit goes into the DAW's undo, and the sequence is saved in the project. Adding or deleting a chop shifts the
chop numbers in the edited sequence.

## 5. Live switchable time stretching

Time stretching is done **with Paula's means**: the audio interrupt picks the next DMA block from a "head"
(the **cursor**) that moves at **Speed** (**0x** = still, **1x** = original speed), while the pitch
stays that of the period. Switched on or off live with *Stretch on*: switching on, DMA restarts from the position being
played; switching off, the next block continues contiguously.

- **Hard (4 voices)**: DMA segments one after another on a single channel, the tracker sound (9xx offset). Since
  version 0.9 the "CPU" picks every join so that the waveform continues, and where that is not possible it lowers the
  volume for about 1.5 ms on both sides of the join (Copper), so it does not click. **GRIT** (0.10) sets how far the
  CPU searches: see "Version 0.10: GRIT" below.
- **Smooth (2 voices)**: every voice uses a **pair of channels** (0+3, 1+2) with segments
  offset by half a segment, and crossfades written into the volume registers once per video line (15 625 Hz), as
  the Copper would. Volume quantised to 64 levels.
- **Grain (4 voices)**: new. Every voice plays on one channel a **chip RAM buffer filled by a software mixer**, like
  the Amiga players that went beyond 4 channels: on every interrupt the "CPU" fills the other half of a 128-byte double
  buffer by summing up to 16 grains (8-bit sample × 6-bit Hann window, integer sum, integer division
  rounding towards −∞, 8-bit clip). The buffer plays at the note's period, so the pitch stays Paula's.
  Parameters: **Grains** (1..16 overlapping grains), **Grain / segment length** (5..500 ms, default 50 ms; 24 ms up to version 0.8), **Spray**
  (0..2000 ms of random position around the cursor), **Cursor direction** (forward, backward, ping-pong).

### Low-speed artifacts (fixed in the fourth version)

At low speed every join between one DMA block and the next fell at an arbitrary point of the waveform: at 0.1x or
0x the same small piece is repeated dozens of times per second and every phase jump became a buzzing "brrr".
Now the "CPU" does what a musician did with loop points: **it picks the join by ear for every block**.
On the interrupt, before writing `AUDxLC`, it searches around the cursor position (within half a segment, at most
10 ms) for the point where the sample most resembles what is playing (normalised correlation):

- **Hard**: the new block starts where the waveform continues the one that just ended;
- **Smooth**: the segment fading in is aligned to the one fading out on the other channel of the
  pair (the engine keeps a schedule of DMA blocks to know what is playing at that moment);
- **Grain**: every new grain is aligned to the strongest grain playing.

Measured on a steady harmonic tone (harmonics-to-noise ratio below 6 kHz, higher is cleaner):

| mode | before, 0.25x / 0.1x / 0x | after, 0.25x / 0.1x / 0x | 1x, before / after |
|---|---|---|---|
| Hard | 2.8 / −5.8 / −3.1 dB | 44.8 / 44.1 / 43.6 dB | 49.0 / 49.0 dB |
| Smooth | −11.3 / −8.7 / −2.4 dB | 35.1 / 35.2 / 34.9 dB | 35.3 / 35.2 dB |
| Grain | −11.0 / −17.6 / −10.4 dB | 27.2 / 27.5 / 27.7 dB | 28.9 / 27.7 dB |

The envelope tremolo (RMS variation over 5 ms windows) is gone too: in Smooth at 0.25x it goes from
21.8% to 1.1%.

The segment is still a hard-cut DMA block (Hard) or a Copper crossfade (Smooth): only *where* it starts changes.

### Fifth version: Smooth closer to the Amiga, fewer artifacts

- **Smooth**: the crossfade is still a **linear** `AUDxVOL` ramp (64 levels) written by the Copper once per
  video line, like a real copper list: no computed curves an Amiga program would not have used. The DMA block
  schedule of the partner channel now reads Paula's real state (how much of the current word is left, and the
  one-line delay when DMA restarts): before, the estimate from the interrupt was off by up to half a word and at
  1x you could hear a comb filter.
- **Join search** (Hard and Smooth) using the mean absolute difference on the 8-bit bytes (integer subtractions and
  sums only): on a near-exact tie the natural continuation wins (fewer useless jumps), and in silence nothing is
  searched. The search window was then widened in the sixth version (below).
- **Grain**: every new grain is aligned to the **weighted mix** of the other grains (not to a single one), and at 1x
  it follows the position of the strongest grain. Fixed an off-by-one-byte error in grain respawning that since the
  fourth version slightly detuned Grain.

Measurement (spectral distance from the ideally stretched original, dB, lower is better; LENGTH 24 ms):

| case | fourth version | fifth version |
|---|---|---|
| Smooth 1x, voice | 3.3 | 1.8 |
| Smooth 0.5x, drums | 9.5 | 5.3 |
| Smooth 0.1x, drums | 17.0 | 8.5 |
| Hard 0.25x, drums | 9.6 | 6.8 |
| Grain 1x, voice | 6.2 | 3.1 |
| Grain 0.5x, tone | 4.0 | 0.5 |
| Grain 0.1x, voice (smoothed) | 2.6 | 1.1 |

Grain harmonics-to-noise ratio at 0.5x with 24 ms: from 9.7 to 37.8 dB. Remaining limit: on a pure tone Smooth
at 0.5x stays around 16 dB, because Paula can only start from a whole word (2 bytes) and the crossfade sums two
slightly different phases.

### Sixth version: short lengths below 0.5x

With low LENGTH (5–10 ms) and speed below 0.5x you could hear buzzing and noise. The reason: the join search
reached at most half a segment (±2.5 ms with 5 ms), while a jump-free join needs to choose among at least a whole
period of what is playing: 15 ms for a C-2, about 30 ms for a major chord. With short segments the "CPU" never found
the right point and every join was a jump, 100–200 times per second.

Now Hard, Smooth and Grain always search within **±20 ms** of the head, whatever the LENGTH, comparing
12 ms of sample (Hard and Smooth). The segment is still as long as LENGTH and hard-cut (Hard) or with the Copper
crossfade (Smooth): only the start point changes, as before. The search drops a candidate as soon as it exceeds the
best found, so CPU stays close to what it was (on the development machine a 5 ms Smooth costs 1.7% of a core per voice at 31 kHz).

Measured at 24803 Hz on A1200, averaged over 0.5x, 0.25x, 0.1x and 0x with LENGTH 5 and 10 ms (harmonics-to-noise
ratio below 6 kHz, higher is better):

| case | fifth version | sixth version |
|---|---|---|
| Hard, note at 65 Hz | 1.4 dB | 44.1 dB |
| Hard, chord (C major) | −7.4 dB | 19.4 dB |
| Smooth, note at 65 Hz | −5.9 dB | 25.9 dB |
| Smooth, chord | −6.2 dB | 18.7 dB |
| Grain, note at 65 Hz | −16.4 dB | 48.2 dB |
| Grain, chord | −12.9 dB | 16.7 dB |

On voice, pads and drums the spectral distance from the ideal stretch with short LENGTH drops from 4–15 to 1.5–8 dB;
with long LENGTH it stays as before (drums get half a dB worse).

What remains in Smooth is **Paula's PWM volume**: during crossfades the two channels play at partial volume,
and the 55 kHz PWM mixes with the sample steps (products around 5.8 kHz and lower). With volume emulated as a
plain multiplication Smooth reaches the same 44–48 dB as Hard, so it does not come from the joins. (Version 0.9
showed that almost all of this noise was not the hardware but an emulation mistake: see below.)

### Ninth version (0.9): no clicks

The clicks heard in Hard and Smooth had two causes.

**1. A mistake in Paula's volume (PWM).** Paula makes the volume by switching the output on and off 55 000 times a
second; every edge is placed at its exact instant. When the "CPU" wrote a new `AUDxVOL` between one host sample and
the next, the edge was dated to the sample *after* instead of the one just output: if the write landed near an edge,
the output stayed on (or off) for up to 20 µs too long, at full amplitude. Smooth writes the volume on every video
line during crossfades, so it clicked about every 12 ms; the same happened, more rarely, on every envelope step
(attack, decay, release) in all modes. Fixed: the write lands at the right instant. This was also the "PWM noise"
left in Smooth (above).

**2. Hard's joins.** One channel, no crossfades: every join that does not continue the waveform is a step. Now,
when the word that best matches what is playing would still jump, the "CPU" picks among the almost-as-good ones the
one whose first bytes continue the value and slope of the last byte played (like putting a loop point on a zero
crossing going in the same direction). If no word within ±20 ms fits (a jump bigger than 1.5 times the normal
movement of the signal there, for example in the middle of a drum hit), the copper list lowers `AUDxVOL` to zero in
the last 1.5 ms of the block and raises it in the first 1.5 ms of the next one: the join happens at zero volume. In
the tests this happens at about 2 joins in 100.

Strong clicks per second (linear prediction residual over 30 times its typical level), average over 0.75x, 0.5x and
0.25x with LENGTH 24 and 60 ms, A1200 at 24803 Hz:

| material | Hard 0.8 | Hard 0.9 | Smooth 0.8 | Smooth 0.9 |
|---|---|---|---|---|
| 65 Hz note | 0 | 0 | 69.5 | 0 |
| chord | 1.4 | 0 | 42.4 | 0 |
| voice | 1.0 | 0.4 (like the original sound: glottal pulses) | 34.6 | 0 |
| pad | 0 | 0 | 0.7 | 0 |
| drum break | 0.1 | 0.1 | 0.2 | 0 |

Smooth harmonics-to-noise ratio on the 65 Hz note: from 31 to 49 dB at 1x, from 31 to 42 dB at 0.5x. Hard on chords
with very short segments (10 ms) loses about 2 dB of harmonics, the price of joins without steps.

**LENGTH default 50 ms.** With longer segments there are half as many joins, so less buzz at the segment rate and
fewer chances to click; at very low speeds (0.25x) on drums the echoes are more audible (every hit comes back after
about LENGTH × (1 − speed)). It can always be adjusted with LENGTH. The Akai S950's time stretch (1988) worked on the
same principle (repeated pieces joined together, a "D-time" parameter for their length; high D-time gives echoes,
low D-time a ring-modulator effect), but it was an offline function that created a new sample; here everything
happens live.

**Clickable cursor**: with stretch on (Hard, Smooth or Grain) click or drag on the waveform to move the cursor of
all playing voices; in Normal mode the click also updates *Start*, so the following notes start from there. In
Chop the cursor stays inside the note's chop.

Changing the stretch or playback mode stops the playing notes (the number of voices changes).

### Version 0.10: GRIT (Akai-style Hard)

In 0.9 Hard searched for the best join within ±20 ms: enough to always find a whole period of the waveform, so the
result was very clean. Akai samplers (S950, S1000) instead cut fixed-length pieces wherever the head is, without
aligning them to the waveform: every join is a small phase jump at the segment rate, and that is where the metallic,
stuttering sound of jungle breaks comes from (long segments: echoes; short ones: a ring-modulator-like tone).

**GRIT** narrows the search: the window is 0.6 ms + 19.4 ms × (1 − GRIT)². At 0 it is the Hard of 0.9; at 0.5 it
searches within about ±5 ms (bass notes no longer find their period and buzz, highs stay clean); at 1 it stays on the
grid and moves only ±0.6 ms towards the word that continues the value and slope of the last byte. The Copper lowers
the volume where the jump is still large, so **there are no clicks** at any value (largest third difference on a
chord at 0.5x and 0.25x: 0.113 at GRIT 0.5, 0.135 at 1, against 0.150 for 0.9's Hard and 0.090 for normal playback).
Default **0.5**; at speed 1 the sound stays as recorded at any GRIT. Harmonics-to-noise ratio of a held note at 0.1x
with 60 ms segments: 43 dB at GRIT 0, 19 dB at 0.5, about 0 dB at 1.

## 6. The interface

1-bit classic Macintosh style, the same as SQRT machine: black ink on white paper, Chicago font
(ChicagoFLF, public domain, included in the plugin), panels with a striped title bar. The window resizes
keeping its proportions.

- **Top bar**: *LOAD* (or drop a file on the window), sample name and details, and on the right
  *@square_____root*.
- **SAMPLE**: the waveform of the **already converted** sample (what is really in chip RAM: you can see the chosen
  bits and rate). In the title bar the *NORMAL* / *CHOP* and *STRETCH* buttons.
  - **Zoom**: holding the left button on the waveform, dragging down zooms in and up zooms out around the pointer
    (moving sideways meanwhile scrolls); the wheel also zooms and horizontal scrolling moves the view. Double-clicking
    the waveform shows the whole sample again. At most 32 bytes across the full width: you can see the steps of
    single samples. A mostly sideways drag does its normal job instead (start, cursor, chop line).
  - Normal: *END* always sits above the waveform (also without a loop and in One shot: after END the waveform has
    dashed bands and does not play; double-clicking END puts it back at the end), *LOOP* only with the loop (END
    hangs to the left of its line, so it does not overlap LOOP); the *S* (start) flag sits inside the waveform, at
    the top. They are all grabbed by their box and dragged without jumps; a click on the waveform moves the start.
    With One shot the loop is not used and the LOOP flag disappears.
  - Chop: the numbered chops. The (thick) lines can be dragged; double-clicking the waveform adds a chop,
    double-clicking (or right-clicking) a line deletes it; in Auto the dashed threshold can also be dragged up and down.
    Clicking a chop selects it: its *END* flag appears (draggable, double-click resets it); with
    Affect = Single the knobs edit that chop. In Chop, double-click above the waveform, in the numbers band, to see
    the whole sample.
  - Stretch: a click or drag on the waveform moves the **cursor** (thick bar with the arrow at the bottom).
  - The DMA blocks Paula is playing are **inverted**, like a selection; each channel's playheads are
    thin lines.
  - Grain: the part read by each grain is inverted (at least 3 pixels), with the read head as a white line.
- **RATE Hz** is a number box like ROOT (drag up and down, wheel, double-click goes back to
  24803 Hz); the tooltip says which ProTracker note each rate corresponds to.
- **GENERATE**: the triangle below the panels opens and closes the sequencer (see section 4); on the right the line
  says whether it is on, steps, rate and temperature, and what is under the mouse in the grid. When on, the panel
  title is inverted.
- **Panels**: Amiga, Sample, Pitch, Play, Chops, Amp Env, Time Stretch, S950 Filter. Values are changed by
  dragging up and down (shift = fine), with the wheel, and double-click goes back to the default. Panels that are not
  needed in the current mode (Play in Chop, Chops in Normal, grain controls outside Grain) are
  dimmed; an inverted title marks the active one.

## 7. Pitch and volume

- Notes only from the **ProTracker 2.3 period table** with its 16 finetunes (−8..+7). The *Root key* plays the sample
  at its sampling note. **PITCH** (−24..+24 semitones, Pitch panel) shifts everything by whole semitones on the
  same table, chops included. Below C-1 the period doubles for every octave, so the keyboard keeps going
  down (no longer an option).
- **Above B-3** (0.10): up to 0.9 the period stayed at 113 and the note stopped rising. ProTracker's B-3 is the DMA
  limit (one word per video line), so where it falls depends on the sample rate: at 8287 Hz (C-2) it is 23 semitones
  above the ROOT, at 24803 Hz (G-3, the default) only 4. Now from B-3 up the note uses an **octave copy**: Paula reads
  one byte every 2^k (SKIP k: the pointer advances 2^k words on every fetch, LEN still counts the sample's words) at
  the period of the octave below, between 120 (A#-3) and 226 (B-2), so DMA keeps up and the note is in tune with the
  table (within 1 cent in the tests, up to ROOT+48). This is what replayers did with multi-octave instruments
  (OctaMED). With *Input filter* **Clean** every octave has its own filtered copy (cascaded ~80 dB half-band, computed
  at load time like the rest): a partial at 10.5 kHz played one octave above B-3 leaves an alias at −73 dB; with
  **Raw** bytes are simply skipped (alias at −3 dB, the "dirty" sound of unfiltered samplers). It also applies to
  stretch (Hard and Smooth: SKIP on the channel; Grain: the mixer advances 2^k bytes per grain). In the channel display
  `AUDxPER` is the real period (120..226).
- **HOLD** (0.10, button above the waveform, parameter *Hold*): with HOLD on, released keys keep playing, as with the
  sustain pedal; the same key pressed again restarts from the beginning instead of taking another voice (also with the
  pedal). Switching HOLD off sends held notes into release (unless the pedal is down). GENERATE notes are not held.
- **Pitch bend** is fixed at ±2 semitones, rounded to integer periods and updated on the tick: you hear it in steps.
- Control happens on the fixed 50 Hz **tick** (PAL VBlank), as in ProTracker.
- **Volume envelope** ADSR in seconds, written into `AUDxVOL` as an integer 0..64 on every tick.
- Polyphony **Voices** 1..4 (2 in Smooth); when more notes are needed the oldest is stolen.
- **Mono output**: the four channels are summed and divided by two, like the Amiga's RF / composite output, and the
  same signal goes out left and right.

## 8. Akai S950-style filter

The S950 filters every voice with a **National MF6**: switched-capacitor low-pass, **6th-order Butterworth
(36 dB/octave)**, cutoff 0..99 and key tracking. The model is a cascade of three biquads with the Butterworth Qs
(0.518, 0.707, 1.932) and an exponential cutoff from 25 Hz to 20 kHz in 100 steps. At 99 the filter is bypassed.
*Resonance (extra)* does not exist on the S950: it raises the Q of the steepest section. *Velocity > cutoff* works in steps 0..99.
Honest limit: the S950's exact 0..99 → Hz map is not documented; the one used is an estimate.

## What was removed in the second version

Fibonacci codec, filter envelope (EG2), Stereo separation, Bend range (now fixed ±2), Glide, Vibrato. Speed goes from 0x
to 1x (it used to reach 4x). In the third version *Video clock* was removed too: the machine is always PAL
(clock 3 546 895 Hz, 227 CCK per line); the engine keeps the NTSC model, but it is no longer a user choice.

In the fifth version the *PAL MONO* label at the top was replaced by *@square_____root*, and the notched sampling
rate slider became a number box like the others.

In the fourth version: hard-panned stereo output (now mono) and the four AUD indicators at the top, *Pitch mode*
(only ProTracker remains), the *Below C-1* choice (the downward extension remains), *Normalize* (always on),
*Tick rate* (always 50 Hz), the lane with the grains' Hann windows.

## Building

CMake ≥ 3.22 is needed. JUCE 8.0.4 is downloaded once, or a local copy is reused:

```bash
cmake -S . -B build -DJUCE_DIR=/path/to/JUCE -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release -j4
./build/engine_test .                                 # checks + 5 demo WAVs
```

The build copies AU and VST3 into `~/Library/Audio/Plug-Ins/` on macOS, or VST3 into `C:\Program Files\Common Files\VST3`
on Windows (name *SQRT sampler*, codes `Stpl`/`Sqsm`); `-DSQS_COPY_PLUGIN=OFF` disables that.
For a universal Mac build add `-DCMAKE_OSX_ARCHITECTURES="arm64;x86_64"`.

## Parameters

**Amiga**: Model (A500/A1200, default A1200), LED filter, Voices (1..4, default 1), Output gain.
**Sample**: Sampling rate (12 notes, default 24803 Hz), Input filter (Clean/Raw), Format (Paula 8-bit / S950 12-bit), Root key, Play mode (Normal/Chop),
Hold, Start, Loop, Ping-pong loop, Loop start, End (where the sample stops, and the loop end), Reverse.
**Chops**: Affect (Group/Single), Chop mode (Auto/Regular/Manual), Regular steps (8/16/32), Auto threshold
(dB), Auto sensitivity.
**Pitch**: Finetune, Pitch (semitones; the root key is in the Sample group).
**Volume envelope**: Note length (Gate/One shot), Attack, Decay, Sustain, Release, Velocity.
**Time stretch**: Stretch on, Stretch mode (Hard/Smooth/Grain), Speed (0..1x), Grain / segment length (default 50 ms), Grains,
Spray, Cursor direction, Hard grit (0..1, default 0.5).
**S950 filter**: Cutoff, Resonance (extra), Key track, Velocity > cutoff.
**Generate**: Generate on, Temperature (0..1, default 0.3), Steps (8/16/32/64, default 64), Rate (1/8, 1/16, 1/32,
default 1/16), Pitch chance (0.2), Pitch range (1..24 semitones, 12), Stretch chance (0.2), Stretch speed (0.50x),
Reverse chance (0.1), Gate (1.0).

**Sample / chop edits**: does not change the sound, see below.

The loaded sample is saved inside the DAW project (16-bit PCM) together with the parameters, the manual markers,
the moved Regular and Auto lines, the chop ENDs, the per-chop settings (Affect = Single) and the GENERATE sequence
(with its seed, and whether it was edited).

### Initial sample

A new instance starts with an "Amen"-style **drum break** (4 bars at 136 BPM: kick, snare with ghost
notes, eighth-note ride, a crash in the fourth bar), **synthesised in code**, so it is not the original
recording. With Chop / Regular / 8 every chop is half a bar. To start with another sound just put a file
`resources/init_break.wav` in the sources and rebuild: the build includes it and uses it instead of the
synthesised one.

### Undo and state in the DAW

Loading a sample and moving lines, markers or ENDs changes no parameter, and a DAW that keeps its own copy of the
state between parameter changes (Live) would hand back the old one: for example, replacing the plugin with another
instrument and pressing cmd Z brought back the initial sample. Now every load and every chop edit (at the end of the
drag) steps the **Sample / chop edits** parameter: the DAW takes an updated state, and undoing that step (cmd Z)
restores the sample and chops as they were. The plugin remembers the last 100 steps (with the audio of at most 8
different samples). In VST3 the project is also marked as modified. The parameter should not be automated.


## References

- Amiga Hardware Reference Manual, ch. 5 "Audio Hardware" and ch. 6 (DMA slots).
- WinUAE (`audio.cpp`): audio state machine, discarded first word, DMA behaviour.
- pt2-clone by 8bitbubsy: RC values of the output stages, ProTracker period table.
- National Semiconductor MF6 (the Akai S900/S950 filter).
