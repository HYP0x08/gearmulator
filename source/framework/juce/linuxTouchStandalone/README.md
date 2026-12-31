# Standalone for a phone or tablet that runs Linux

Replaces the application of JUCE's Standalone. The plugin code is untouched, only the program around it is another one.
Made for a phone with a full Linux (Arch Linux ARM, Wayland, PipeWire) and a USB sound card, tested with OsTIrus
on a Snapdragon 8 Gen 2. Off by default, a normal build does not change.

## Build and install, on the device

First a patch for the DSP emulator, a submodule of this repository. It is about dropouts, see below. The sound stays the
same to the bit, and without it the program works too:

    git -C source/cpu/dsp56300 apply ../../framework/juce/linuxTouchStandalone/dsp56300.patch

Then build. Needs a C++17 compiler, CMake, Ninja, pkg-config and the headers of ALSA, PipeWire, libsystemd, X11 (with Xcomposite,
Xcursor, Xi, Xinerama and Xrandr), OpenGL, freetype and fontconfig.

    cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -Dgearmulator_LINUX_TOUCH_STANDALONE=ON \
        -Dgearmulator_BUILD_JUCEPLUGIN_Standalone=ON -Dgearmulator_BUILD_JUCEPLUGIN_VST2=OFF \
        -Dgearmulator_BUILD_JUCEPLUGIN_VST3=OFF -Dgearmulator_BUILD_JUCEPLUGIN_CLAP=OFF -Dgearmulator_BUILD_FX_PLUGIN=OFF \
        -Dgearmulator_SYNTH_OSTIRUS=ON                       # and the other gearmulator_SYNTH_* switches OFF
    ninja -C build osTIrusJucePlugin_Standalone
    cmake --install build --component OsTIrus-Touch --prefix ~/.local

The last line installs the program, its icon and an entry for the launcher. The firmware goes where the plugins look for it:
`~/.local/share/The Usual Suspects/OsTIrus/roms/`.

Optional, as root: `tus-standalone-tmpfiles.conf`, see there. It lets the program keep the clock of its CPU cores up while
audio runs.

## What is different

- **Sound** (`audioIo`): a USB sound card is opened directly through ALSA as soon as it is plugged in, else the sound goes
  through PipeWire to the speaker or Bluetooth. Changes while running. Setup > System > Audio picks the device and the latency.
- **MIDI** (`midiIn`): every raw MIDI input, also one that is plugged in later. Kernels of phones often have no ALSA
  sequencer, which the MIDI input of JUCE needs.
- **CPU** (`scheduling`): the DSP threads run in real time on two cores of the same cluster, at full clock while they have
  something to do. With the clock left to the kernel they sat at its lower limit, as they are idle half of the time.
- **Window** (`app`, `fullScreen`): always landscape. In an upright window the picture is turned by a quarter, in a wide one
  it is not, so the desktop may turn the screen or not. Asks the desktop for a full screen, which JUCE does not, and then keeps
  the short sides free for the camera and the round corners. The on-screen keyboard is hidden until its button is pressed.
- **Meters** (`systemMeters`): battery, CPU (all cores) and DSP, the share of its core that the busiest DSP thread uses. The
  last one tells how close dropouts are.
- **Fingers** (`touchInput`, `touchRouter`): all of them, through XInput 2.2, JUCE only knows the first one on Linux. Fingers
  on the keyboard play notes. The first one elsewhere is the mouse, while it is down others turn knobs and press buttons.
- **Gestures** (`touchGestures`): a drag scrolls a list, a scroll bar can be dragged without hitting it exactly, a long press
  is a right click (MIDI Learn, the menus of the patch manager, ...) unless other fingers are down.

## Skin

The program selects the included skin with the name `TouchTI` at its first start, after that the one the user picks. Such a skin
uses the free window mode: the short side of the screen is 412 dp. `touchPanel.h` lists the elements that the program
fills: the buttons for keyboard, audio, panic, flicker and quit, the meters, and `TouchLcd`, a dot matrix display (`lcd`).
A skin without them still works, the program then shows a bar with its own buttons.

The size of the screen decides on the scale, a "GUI Scale" picked in the menu or in the settings has no effect.

`<light>` (`juceRmlUi/rmlElemLight.h`) is an LED: in a button it is lit while the button is checked, in a knob it is a ring of
eleven. Lights and the display flicker slightly, like ones that are dimmed by PWM. Setup > System > LEDs turns that off.

The logo of `TouchTI` flashes with the tempo: `logolight` is an element the plugin itself lights, from the LED signal of the
firmware. Menu > Settings > GUI > "Enable Logo Animation" turns it off.

## Dropouts at a low load

The load is an average, a dropout needs only one block that takes too long. What makes single blocks take long, and what is
done about it:

- **Code that runs for the first time.** The emulator compiles the firmware while it runs. The first chord after a start
  needed 60 to 80 ms for that, a new sound 4 to 40 ms. `virusLib/jitWarmup` remembers what was compiled in
  `~/.local/share/The Usual Suspects/OsTIrus/jit/` and compiles it at the next start, before there is sound. Everything
  played once is known from then on. Another firmware has a file of its own, a deleted one is learned again.
- **The compiler itself** skips its optimizer in this build (`VIRUS_FAST_JIT`): less than half the time for each piece of
  code, for one or two percent more load.
- **Delay memory.** For some sounds the firmware clears it in one go. The emulator asked for every single word whether there
  is code at its address, which took 6 ms, and with some sounds it did not get out of that anymore. `dsp56300.patch`
  answers that for whole pages.
- **The log.** Some sounds read addresses that have no memory, the emulator printed a line for each word. The program
  discards the log, `TUS_LOG=1` prints it.
- **What is left** is for the buffer of the output. After two dropouts of a sound card within 30 seconds the program adds a
  block by itself.

The sound is the same, but not to the bit when a file of the first point is used: the emulator handles interrupts between two
pieces of code, others mean other phases of free running oscillators.

## Tests

`TUS_AUDIO_STATS=1` prints the state of the audio once a second: the longest block in percent of the time it had, and
the dropouts, except those of the first five seconds, while the DSPs boot. A block can also take too long when a sound
uses code of the firmware for the first time, which is compiled then. `--headless` runs without a window. With
the kernel module `snd-aloop` and `audioDevice` set to `hw:Loopback,0` in `~/.config/OsTIrus.touch.settings` the path of a
USB sound card can be tested without one.

`audioIo`, `midiIn` and parts of `scheduling` come from the Linux app of KernAmp (GPLv3, same author). The bitmap fonts of the
display are Pixel Operator and m5x7, both CC0.
