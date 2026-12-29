# Standalone for a phone or tablet that runs Linux

Replaces the application of JUCE's Standalone. The plugin code is untouched, only the program around it is another one.
Made for a phone with a full Linux (Arch Linux ARM, Wayland, PipeWire) and a USB sound card, tested with OsTIrus
on a Snapdragon 8 Gen 2. Off by default, a normal build does not change.

## Build and install, on the device

Needs a C++17 compiler, CMake, Ninja, pkg-config and the headers of ALSA, PipeWire, libsystemd, X11 (with Xcomposite,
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
- **CPU** (`scheduling`): the DSP threads run in real time on two cores of the same cluster.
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

## Tests

`TUS_AUDIO_STATS=1` prints the state of the audio once a second: the longest block in percent of the time it had, and
the dropouts, except those of the first five seconds, while the DSPs boot. A block can also take too long when a sound
uses code of the firmware for the first time, which is compiled then. `--headless` runs without a window. With
the kernel module `snd-aloop` and `audioDevice` set to `hw:Loopback,0` in `~/.config/OsTIrus.touch.settings` the path of a
USB sound card can be tested without one.

`audioIo`, `midiIn` and parts of `scheduling` come from the Linux app of KernAmp (GPLv3, same author). The bitmap fonts of the
display are Pixel Operator and m5x7, both CC0.
