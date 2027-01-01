# PS3 Eye for Windows

Makes Sony's **PlayStation 3 Eye** a proper webcam and microphone on 64-bit and 32-bit Windows 10:
a camera driver, a microphone clean-up and a settings app. By [CeeJay.dk](https://ceejay.dk).

It works in the programs that list DirectShow cameras: Discord, OBS, Zoom, Edge, Chrome, Firefox, VLC and older
32-bit programs, and in Windows' own Camera app. It is a complete package, with everything the camera and its microphones
need: you don't have to install any other driver.

![The settings app: camera, picture and sound](docs/settings.png)

## What it does

**Camera**
- 640 × 480 at up to 150 fps, 320 × 240 at up to 375 fps, and 640 × 360 (16:9) or 640 × 400 (16:10), the middle of the picture. At 150 fps the camera compresses the picture; 576 × 432 and 576 × 324 (16:9) are 150 fps without that.
- Low delay: the picture is made while it still arrives over USB, straight into the program's buffer. Without the noise
  filter it is ready 0.1 to 0.2 ms after its last data. A *Low latency* setting for eye and motion tracking also keeps
  the exposure short.
- Automatic exposure, gain and white balance of our own, with light colour in Kelvin and *Pick a white spot*.
- No rolling bands from lamps on 50 or 60 Hz mains, also with fluorescent tubes at fast frame rates.
- A noise filter that follows the light, and leaves moving things sharp and without a trail.
- Dark frames, bias frames and flat frames, as in astrophotography, against stripes, specks and grain that stays in place, and lens shading correction.
- *Two exposures in turn (HDR)* for windows and lamps in the picture.
- Contrast, shadows, highlights, gamma, levels, vibrance, LumaSharpen and a camera look, with a live histogram and curve.
- As many cameras at once as USB can carry (16 in DirectShow programs), each with its own name and its own settings, also for its microphones. A camera
  keeps them, its number and its dark frames when it moves to another USB port. *Less USB data* makes a camera send about a
  sixth as much (up to a third in dim light), in every mode: for many cameras, or USB ports that can't carry so much. Tested with two; four and more should work but are untested.

**Microphone**
- Combines the camera's four microphones into one clear voice for every program (64-bit Windows).
- Removes noise with a small neural network (RNNoise) or a classic filter, and the camera's own tones while it films.
- A live sound graph, and a test recording that plays back while you change the settings.

**The lights stay honest.** Red means the camera is recording; blinking red means the microphone is. There is no setting to
turn that off, so nobody can hide a recording by changing a setting. It is no protection against a program written to spy:
Windows lets any program on your PC talk to the camera directly. Apps that ask for the untouched microphone don't make it blink.

## Install

Get the setup from the [Releases](https://github.com/CeeJayDK/PS3Eye-for-Windows/releases) page, or build it as described
below. Plug the camera in, run the setup, unplug the camera and plug it in again (or restart Windows), and open
*PS3 Eye Camera* from the Start menu. Everything is explained in the [guide](docs/GUIDE.txt).

The camera uses Windows' own WinUSB driver; the setup only tells Windows to use it. As the package isn't signed by
Microsoft, the setup makes a certificate on your PC, signs with it once, and deletes its key.
[driver/README.md](driver/README.md) explains that and what it means for security. The uninstaller removes it all.

## Limits

- Tested on one PC, with Windows 10 (64-bit, 22H2) and two cameras. **Windows 11 is not tested yet.**
- Programs that use only Media Foundation, such as Windows' own Camera app, need a larger driver package
  (`driver/frameserver`). The setup installs it on 64-bit Windows 10, and asks first on Windows 11 until it is tested there.
- Any processor that runs Windows 10 will do (it needs SSE2). One with AVX2, most since 2013, makes the very same picture with less work.
  When one core can't keep up, up to three share each picture.
- The microphone clean-up needs 64-bit Windows.
- One program at a time can use a camera.

Found a bug, or have an idea? [Open an issue](https://github.com/CeeJayDK/PS3Eye-for-Windows/issues).

## Build

You need Visual Studio 2026 or its Build Tools with C++ and the Windows SDK (other versions are not tested),
[NSIS 3](https://nsis.sourceforge.io) for the setup, and two sources of others in `third_party\`:

```powershell
git clone --filter=blob:none --sparse https://github.com/microsoft/Windows-classic-samples third_party/Windows-classic-samples
```

```powershell
git -C third_party/Windows-classic-samples sparse-checkout set Samples/Win7Samples/multimedia/directshow/baseclasses
```

- [RNNoise 0.2](https://github.com/xiph/rnnoise/releases): unpack `rnnoise-0.2.tar.gz` to `third_party\rnnoise-0.2`.

Then build both the 64-bit and 32-bit parts, and the setup into `build\`:

```powershell
.\build.cmd next
```

```powershell
.\installer\build-setup.cmd
```

`.\build.cmd test` runs all the tests that need no camera: the picture code, the settings, the microphone clean-up and the settings window.

### Version numbers

`1.1.42` means big version 1, public release 1, build 42. The first number changes only with something major, the second
with every public release and the third with every build.

### Where things are

| Path | What |
|---|---|
| `src/ps3eye.*`, `src/usb.h` | The camera over WinUSB: registers, clocks, packets, exposure |
| `src/image.*`, `src/tasks.*` | The picture: noise, dark frames, demosaic, adjustments, automatic exposure and white balance |
| `src/filter.cpp` | The DirectShow camera that programs see |
| `src/mfsource.cpp` | The same for Media Foundation, through Windows' Frame Server |
| `src/micclean.h`, `src/micapo.cpp` | The microphone clean-up and the Windows audio effect that runs it |
| `src/app.cpp`, `src/panel.*`, `src/darkwindow.*`, `src/theme.*` | The settings app |
| `src/settings.*`, `src/names.h` | Settings in the registry, and the cameras' names |
| `src/*test.cpp`, `tools/paneltest` | Tests |
| `driver/`, `installer/` | Driver packages, their scripts, and the setup |

## Licence and thanks

GNU General Public License, version 2 or later ([LICENSE](LICENSE)). Talking to the camera builds on
[PS3EYEDriver](https://github.com/inspirit/PS3EYEDriver) by Eugene Zatepyakin and others, and on the Linux driver by
Jim Paris, Antonio Ospite, Jean-François Moine and others. The voice filter is
[RNNoise](https://github.com/xiph/rnnoise) by Jean-Marc Valin and others. Their licences are in
[THIRD-PARTY.txt](THIRD-PARTY.txt).

Not affiliated with Sony or Code Laboratories.
