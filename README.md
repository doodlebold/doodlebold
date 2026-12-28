<p align="center">
  <img src="docs/readme/icon.png" width="160" alt="Doodlebold's icon: a little dragon carrying a big pencil">
</p>

<h1 align="center">Doodlebold</h1>

<p align="center"><b>A free, open-source painting program for Windows and Linux, made to behave similar to Paint Tool SAI.</b></p>

<p align="center">Brushes that mix colour, layers, selections, animation and timelapse, in a native program built with C++ and Qt.</p>

## ✨ What you can do

### 🖌️ Paint
- 🖊️ **Brushes that mix colour**: Pencil, Brush, Water Color, Marker, Eraser, Blur and Smudge.<br>
  <img src="docs/readme/paint-mixing.gif" width="600" alt="The Marker pulled through blue, red and yellow paint, picking the colours up and mixing them along its strokes">
- 👾 **Pixel Pen**: whole pixels with no soft edge, down to a single pixel, its size following pen pressure a pixel at a time
  if you turn it on.
- 🧬 **Clone**: paints a copy of another part of the canvas; Alt+click picks where from.
- 🪣 **Bucket**: fills the area you click, the inside of your lines or a colour, and can close small gaps in the lines.
- 〰️ **Stabilizer**: multiple levels, to stabilize handshake.<br>
  <img src="docs/readme/stabilizer.gif" width="600" alt="The same shaky line drawn twice, jagged at Stabilizer 0 and smooth at 15, the level changing in the quick bar">
- ✍️ **Pen pressure, tilt and barrel buttons**.
- 🔷 **Quick Shape**: draw a triangle, square, rectangle, circle, oval or polygon and hold the pen still at the end, and it turns
  into a clean shape you can adjust before going on.<br>
  <img src="docs/readme/quick-shape.gif" width="600" alt="A hand-drawn loop, triangle and square, each held still at the end and snapping into a clean shape, the square pulled bigger">
- 🪶 **Brush pictures**: custom tip shapes, blots, bristle tips, and brush textures.

### 🗂️ Layers and editing
- 📚 **Layers** with folders, clipping groups, masks and Preserve Opacity.
- ✂️ **Selections**, the Magic Wand and a Selection Pen and Eraser included, **free transform** and text.
- 📐 **Canvas Size, Image Size** and Trim to Selection, and flips and turns of the whole canvas.
- ⌨️ **Your own keys** for every command and tool, your custom tools too, and for the keys held on the canvas (Options › Keys, or
  Key Shortcut… on a tool's right-click menu).
- 🎛️ **Color panel** with wheel, RGB and HSV/HSL sliders, and swatches.
- 🪄 **Effects**: Brightness/Contrast, Hue/Saturation/Lightness, Levels, Color Balance, Invert, Desaturate, Posterize, Gaussian,
  Motion and Radial Blur, Sharpen, Add Noise and Chromatic Aberration, with a live preview on the canvas.<br>
  <img src="docs/readme/effects-preview.gif" width="600" alt="The Hue slider of Hue/Saturation/Lightness swept round while the painting on the canvas changes colour with it">

### 🎬 Animation and timelapse
- 🎞️ **Basic Animation**: a timeline under each canvas (Animation › Show Timeline), tracks that draw over each other (each with
  its own opacity, and can be hidden), frames with their own layers held for several beats, onion skins, playback with a loop,
  and sound clips you can trim, with their waveform.<br>
  <img src="docs/readme/animation.gif" width="600" alt="A ball falling over six frames, played in a loop in the timeline under the canvas">
- 🗃️ **Several frames at once**: select frames in the timeline to copy, cut, paste, duplicate or delete them, or to run the
  Layer menu's commands (it becomes Frames) and the Effects on each of them in one undo step.
- 📹 **Video**: draw over a video frame by frame, start a canvas from a video, and export your animation as an MP4.
- 🌀 **GIF**: open a GIF as an animation (Open, or File › New from File…), and export your animation as a GIF.
- ⏺️ **Timelapse**: record your drawings, replay it, and export the whole thing or a 30-second cut.<br>
  <img src="docs/readme/timelapse.gif" width="600" alt="A timelapse replay of a quick painting, its strokes coming back one by one">

### 💾 Files
- 📂 Opens and saves `.doodle`, PSD / PSB, PNG, JPEG, BMP and TGA, and opens GIF.
- 🧩 **Plugins** can add more file formats and effects. More documentation on this to follow.

## 💻 What you need

- 🧠 A processor with **AVX2**. Most PCs made since 2013 (Intel) or 2015 (AMD) have it.
- 🖥️ A graphics driver with **OpenGL 3.3** or newer. Most PCs from about 2012 onwards have it, but virtual machines and
  Remote Desktop often don't.
- ✍️ **For a pen:** on Windows, a tablet driver with Windows Ink or Wintab. On Linux, a Wayland desktop.
- 🎬 **For video, GIF and timelapse export, and drawing over a video:** [FFmpeg](https://ffmpeg.org/download.html), a free
  program. Doodlebold tells you how to get it when you need it.

## 🚀 Good to know

- 💾 **Autosave Feature** Every few minutes Doodlebold keeps a recovery copy of each canvas with unsaved changes, and the next start
  offers to restore them. It never saves over your files, so save as usual. Edit › Options › Recovery sets how often and where.
- ✍️ **My pen acting up** Help › Tablet Diagnostics shows what your pen is sending. Edit › Options › Pen Tablet shows the tablet
  Doodlebold found, and on Windows chooses between Windows Ink and Wintab.
- 🐢 **Doodlebold is lagging** Edit › Options › Performance can show how long each stroke takes to paint, and turn off the frosted
  menus or the smooth zoomed-out view for weaker graphics.
- 🧠 **Big canvases and long animations** Undo steps, and frames away from the playhead, move to disk when memory fills. Edit ›
  Options › Performance sets how much memory they may take, and where on disk they go.
- 🔍 **Interface too small or too big** Edit › Options › View › UI size draws it from 50 to 300 %.

## 🗺️ Coming later

Not built yet:

- 🗂️ **Layers**: paper texture, linework, shape and ruler layers.
- ✂️ **Selections**: soft selection edges.
- 🎞️ **Animation**: Frames › Bulk Change… shows what it would change across the selected frames, but can't apply it yet.


## ❓ FAQ

### Is it free?
Yes, there's no account, trial or subscription, and the code is open source under the [MIT licence](LICENSE).

### Was AI Assisted Coding used in this project?
Yes, with Claude. I am a senior software engineer, and have been developing software for +15 years now. Most code has been reviewed and merged by me.

### Does it work on a Mac?
Not at the moment. Doodlebold runs on Windows and Linux.

### Why did you make this?
I love Paint Tool SAI, and have been using it for many years. I've tried many art programs, but I always keep coming back to SAI.
Unfortunately, SAI does not have a handful of features I wish it had, and the lack of linux support is a dealbreaker to me. I wanted an art program
that felt similar and resembled Paint Tool SAI, but with some of the modern features I want.

If there are features you want, please share with me.

### How close is it to PaintTool SAI?
It's made to behave like SAI, but don't expect a 100% faithful experience, as recreating it was not the goal.

The brushes are tuned by comparing their strokes with SAI. On a 1 to 10
scale of closeness to SAI, the Pencil, Brush, Water Color, Marker, Eraser, Blur, Smudge and the stabilizer all score
about 8 or more. Close, not identical: some of the brushes you use on SAI may feel different here.

### Is any code copied from SAI?
No. The brush engine was written from scratch, without access to SAI's code. It was tuned only from
descriptions of how SAI behaves, pictures of its strokes and measurements of those pictures. The rest of the program, such as layers, the interface, 
PSD and timelapse, is my own code. 

**In short**: Doodlebold was made by studying how SAI behaves, not by decompiling it.

### How many bits per channel does Doodlebold use?
Doodlebold paints in 16 bits per channel. Each of red, green, blue and alpha has 65,536 levels, where 8 bits has 256.
It only works in 8 bits when showing the canvas on your screen and when saving pictures for other programs.

## 🛠️ For developers

Written in C++20 with Qt 6.5 or newer, CMake and GoogleTest.

### Linux

It builds with Clang and the LLD linker. On Fedora, install the dependencies. Other distributions work too with Qt 6.5 or newer,
under their own package names.

```bash
sudo dnf install cmake ninja-build clang lld qt6-qtbase-devel qt6-qtsvg-devel qt6-qtwayland-devel qt6-qtmultimedia-devel mesa-libGL-devel gtest-devel gmock-devel libjpeg-turbo-devel wayland-devel wayland-protocols-devel
```

Optional: `ffmpeg-free` for video and timelapse export and to hear an animation's sound clips, and `ccache` for faster rebuilds.

Build, run the tests and start the app:

```bash
cmake --workflow --preset test-before-commit
```

```bash
./build/src/doodlebold
```

[tools/README.md](tools/README.md) describes every preset and tool, including how to check a change before committing it.

### Windows

There are two ways to build on Windows, and one of them is enough. A third makes the Windows zip on Linux.

**With MSYS2**, the simpler one: install [MSYS2](https://www.msys2.org) and the packages [tools/README.md](tools/README.md) lists.
Then build and run the tests in its MINGW64 shell:

```bash
cmake --workflow --preset windows-mingw
```

**With Clang and Visual Studio's libraries**, which the released zip is built with: you need [LLVM](https://releases.llvm.org) 22
(`winget install LLVM.LLVM`), Visual Studio 2022 or its Build Tools with the C++ desktop workload, for the C++ library and the Windows
SDK, Qt 6.5 or newer (MSVC 2022 64-bit, with its Qt Multimedia add-on), CMake 3.25 or newer, and `vcpkg install gtest libjpeg-turbo`.
In a Developer prompt, with `VCPKG_ROOT` set and LLVM's and Qt's `bin` folders on the `PATH`:

```bat
cmake --workflow --preset windows-clang
cmake --workflow --preset windows-zip
```

The first builds and runs the tests, the second makes the zip, with Qt beside `doodlebold.exe`.

**From Linux**, with Fedora's MinGW-w64 packages (`ci/install-fedora-mingw-packages.sh` installs them), the Windows zip without
the tests:

```bash
cmake --workflow --preset windows-mingw-zip
```

## 💜 Credits

- 🔤 The interface font is [Inter](https://github.com/rsms/inter) (SIL Open Font License 1.1, `third_party/Inter-OFL.txt`).
- 📦 [miniz](https://github.com/richgel999/miniz) (MIT, `third_party/miniz/`) reads `.zip` packs.
- 🧮 The painting's maths functions are [musl](https://musl.libc.org/)'s and [CORE-MATH](https://core-math.gitlabpages.inria.fr/)'s
  (both MIT, `third_party/musl/` and `third_party/core-math/`), so every system paints the same pixels.
- 🧰 Everything else is Qt (LGPLv3), libjpeg-turbo and the platform: see `THIRD-PARTY-NOTICES.txt`. FFmpeg runs as a separate
  program and is never linked.

Doodlebold is an independent project, not affiliated with SYSTEMAX, the makers of PaintTool SAI.

## 📄 Licence

[MIT](LICENSE)
