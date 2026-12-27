# FSR 4 for Cyberpunk 2077 on Snapdragon X2

AMD FSR 4 with its neural network on the NPU instead of the graphics card, frame generation, and extra effects.

**Made for Snapdragon X2.** The mod is built, set and measured on an X2 Elite, and every picture and figure here comes from it if
nothing else is said. FSR 4 also runs on the first Snapdragon X, tried on one computer with X1 Elite, but the graphics card there
is much slower: 41 to 43 FPS drawn in 960x540, without frame generation. See [What you need](#what-you-need).

I made this mostly to see what Claude can do, and how good the game can be made to look on a Snapdragon X2 Elite. The code is
written with [Claude Code](https://claude.com/claude-code); I had the ideas, played, and said what looked wrong. It is here
for anyone who wants to try it, help, or take the code for something of their own. It is a hobby project, made and tested on
one computer: no promises.

It stands on the work of others, above all [vela](https://github.com/zrprod9-cmyk/vela) and
[fsr4vk](https://github.com/dvj5411/fsr4vk): see [Thanks](#thanks).

The mod's files and folders are called `npu-fsr4`. It takes the place of the game's `libxess.dll`. When the game asks for Intel's
XeSS, it gets a picture made by FSR 4. If anything goes wrong, the game's own XeSS takes over again.

## Why use it

**FSR 4 with frame generation, and the extras.** With both on I think the game looks clearly better than with Auto SR, or with the
game's own FSR 2.1 and frame generation. And it is faster too. In the game's benchmark, drawn in 1280x720 on a 2560x1440 screen:

| | FPS shown |
|---|---|
| **This mod: FSR 4, frame generation and all the extras** | **84** |
| FSR 2.1 and frame generation, both the game's own | 62 |
| Auto SR, without frame generation | 44 to 49 |

The mod's own picture in between takes far less of the graphics card than AMD's. Auto SR was not tried with frame generation. More
figures, and how they were measured, stand under Numbers.

![Playing on a wet street at night](docs/play.webp)

*Played on the X2 Elite at 72 to 79 FPS with frame generation and everything on: FSR 4, faces, photo look, puddles. The clip
here shows 15 of them a second.*

**FSR 4**: the game draws a quarter of the screen's points, the NPU makes the rest. Click for real size.

![Before and after FSR 4](docs/upscaled.jpg)

**Faces and photo look**, the optional networks. Click for real size.

![Without and with the faces and the photo look](docs/faces.jpg)

**All the extras in the game**: puddles that reflect, deeper colours and the photo look. FSR 4 is on in both. Click for real size.

![A wet street without and with the extras](docs/effects.jpg)

## Numbers

The game's own benchmark on an HP OmniBook Ultra 14 (X2 Elite, Adreno X2-85, 32 GB) with a 2560x1440 screen, version 2.51,
the same settings, ray tracing off. Lowest and mean FPS as the game tells them.

| | Drawn by the game | Upscaled to | Lowest | Mean |
|---|---|---|---|---|
| The game alone, FSR 2.1 Quality | 1707x960 | 2560x1440 | 31 | **38** |
| FSR 4 on the NPU, and the faces | 1280x720 | 1920x1080, then the mod's scaler | 40 | **49** |
| The same, and the effects | 1280x720 | 1920x1080, then the mod's scaler | 40 | **50** |
| The same, and frame generation by the mod | 1280x720 | 1920x1080, then the mod's scaler | 69 | **85** shown |

Be fair when you compare: most of the step from 38 to 49 is that the game draws fewer points, which FSR 4 can afford to do and
still look good. The second and the last line are means of five runs, the others single runs, with versions 1.41 to 1.49. The
chip lowers its own speed when it has been warm for a while: the same settings gave from 41 to 50 FPS on the same afternoon.

### Against Auto SR and FSR 2.1

Auto SR is the upscaler in Windows, which runs on the NPU too. FSR 2.1 comes with the game. The same benchmark, screen and
graphics settings on one afternoon, with version 1.50.1 and only FSR 4 on, none of the extras, and single runs, where nothing else is said.

| | Drawn by the game | Lowest | Mean |
|---|---|---|---|
| No upscaling, two runs | 1280x720 | 49 to 50 | 62 to 63 |
| FSR 2.1 Performance | 1280x720 | 38 | **47** |
| Auto SR, three runs | 1280x720 | 35 to 38 | **44 to 49** |
| Auto SR, the game held at 45 FPS | 1280x720 | 44 | **45** |
| FSR 4 on the NPU | 1280x720 | 36 | **45** |
| FSR 4 on the NPU | 960x540 | 43 | **53** |
| *With frame generation:* | | | |
| FSR 2.1 Performance, all of it AMD's | 1280x720 | 52 | **62** shown |
| FSR 4, the picture in between by the mod | 1280x720 | 69 | **85** shown |
| The same, and all the extras (1.51.0) | 1280x720 | 69 | **84** shown |
| Without the extras, with performance tweaks, about what High is now | 1280x720 | 73 | **92** shown |
| Without extras and tweaks | 960x540 | 77 | **94** shown |

Without pictures in between they are about as fast at the same size; FSR 2.1 is the lightest and gives two or three FPS more than
FSR 4. With them it turns round. AMD's own picture in between takes 6.6 ms on the graphics card and the mod's 1.2, so the game
keeps about 42 pictures of its own a second instead of 31. Several of the runs with Auto SR and FSR 4 were filmed meanwhile,
which costs a little; the FSR 2.1 runs were photographed twice a second instead.

![The park in the benchmark, with FSR 2.1, Auto SR and FSR 4](docs/upscalers.jpg)

*FSR 2.1 leaves loose dots round the leaves when the camera moves, and FSR 4 holds small patterns best, as in the round fans. The
haze by the tower and the leaves in the air come from the game, not from the mod: they are there with FSR 2.1 too, but not in the
Auto SR runs, where the game's own upscaling is off and it runs in 1280x720.*

![The signs on the screen, with Auto SR and with FSR 4](docs/hud.jpg)

*The game's own signs (HUD) are drawn after FSR 4, in the size it makes: 1920x1080 here. With Auto SR they are drawn in 1280x720
and made bigger with the rest.*

**Which one to take?** Take this mod for frame generation and the extras: the puddles, the faces, the photo look and the colours
come only with it. It also gives a cleaner HUD and steadier small details, and works in a borderless window, which is good if you
have more than one screen. If you do not want to fiddle with anything, Auto SR works quite well too, above all if you limit the
game's FPS: with no limit it gives the NPU more than it can do and runs unevenly, held at 45 it is steady.

### What it takes

| | Time for a picture |
|---|---|
| FSR 4's network on the NPU | 2.9 ms to 1920x1080, about 4 ms to 2560x1440, 17 to 19 ms to 3840x2160; about 5 ms to 1920x1080 on X1 Elite |
| FSR 4's other steps on the graphics card | about 2.5 ms |
| All of FSR 4 on the same graphics card, without the NPU | 38 to 41 ms, 1280x720 to 2560x1440 |
| A picture in between | about 1.2 ms on the graphics card, AMD's own 6.6 ms |

## How I play

Frame generation on, Performance tweaks off, and the extras on: faces, general scene effects and puddles. I think that works well.
The first two are how the mod starts, too. The charger is in, and Windows' power mode is on *Best performance*. These are my graphics
settings in the game, on the X2 Elite with a 2560x1440 screen:

| Setting | Mine | | Setting | Mine |
|---|---|---|---|---|
| Resolution, window | 2560x1440, borderless | | Volumetric fog | Low |
| VSync, FPS limit | off | | Volumetric clouds | Off |
| Resolution scaling | XeSS, Ultra Quality (FSR 4 overrides it) | | Dynamic decals | Low |
| Frame generation | FSR 3 | | Screen space reflections | Low |
| The mod's FSR 4 output size | 3/4 of the screen | | Subsurface scattering | High |
| Textures | High | | Ambient occlusion | Low |
| Ray tracing | off | | Color precision | Medium |
| Contact shadows | on | | Mirror quality | Low |
| Improved facial lighting | on | | Level of detail | High |
| Anisotropy | 16 | | Crowd density | Medium |
| Local shadows, both kinds | Medium | | Field of view | 80 |
| Cascaded shadows, both kinds | Medium | | Film grain, chromatic aberration, depth of field, | |
| Distant shadows | High | | lens flare, motion blur | off |

## The menu in the game

![The menu](docs/menu.png)

*The figures here are only examples. In the game they are measured while you play.*

## Packages

Download them under [Releases](https://github.com/bjornF1978/cyberpunk-snapdragon-fsr4/releases). There are three: take the base
package, and the others if you want them.

| Package | What is in it | Needs |
|---------|---------------|-------|
| **base** | FSR 4 on the NPU, the menu, the final scaler, colour and contrast, in-between pictures, shorter queue | a Snapdragon X2 computer (or the first Snapdragon X, see below) |
| **faces** (optional) | networks for lifelike faces, livelier eyes and the photo look, also on the NPU | base |
| **effects** (optional) | performance tweaks (half-rate effects, coarser shading), extra puddles, sharp reflections in them, glossier floors | base, RED4ext, REDGraph |

Each part works without the ones after it, and the menu says what is not installed.

## What you need

- **Snapdragon X2** (Hexagon v81 NPU) and Windows 11: what the mod is made for, and tested on a computer with X2 Elite.
- **Or the first Snapdragon X** (v73 NPU): FSR 4 and the effects run on a computer with X1 Elite, about 5 ms on the NPU to
  1920x1080, but the graphics card holds it back. The faces and frame generation have not been tried there.
- Cyberpunk 2077 version 2.x. The hidden maximum resolution and the effects were made for 2.51. If the game's code is not
  recognised, the menu says so and the rest still works.
- [Microsoft Visual C++ Redistributable for ARM64](https://aka.ms/vs/17/release/vc_redist.arm64.exe).
- For the effects: [REDGraph 0.7.4](https://github.com/dimkatet/REDGraph/releases/tag/v0.7.4), the file
  `REDGraph-0.7.4.zip`. Put it beside `Install.cmd` as it is, and it is installed too. Newer versions have not been tried. [RED4ext](https://github.com/wopss/RED4ext) 1.32.1 comes with the package.
- **The charger in, and full performance.** In Windows: Settings, System, Power & battery, Power mode, *Best performance*. If the
  computer's maker has a setting of its own for this, choose performance there too. The NPU, the graphics card and the processor
  share the same power, so when the computer saves on it, all three get slower.

## Install and remove

Unpack a package, close the game, and double-click `Install.cmd`. It finds the game by itself (Steam, GOG, Epic) or asks for
its folder. `Uninstall.cmd` takes the package out again. Intel's file is kept as `libxess_original.dll` and put back.
After a game update, or after Steam has verified the files, install again.

In the game, choose XeSS as upscaler, which FSR 4 overrides, and load a save. The first time the NPU gets ready, which takes a
while.

## The menu

End opens and closes it; the arrow keys choose and change, and Tab turns the page: FSR 4, Extra effects, Performance tweaks.
The box at the bottom tells about the chosen row. The rows of a group can be changed when the group is set to Custom. Page Up
and Page Down each do one thing of your choice at any time: a part off and on to compare, a photo, a recording.

**FSR 4**

- **FSR 4**: on, or off to compare.
- **FSR 4 output size**: the size set in the game, or 3/4, 2/3 or 1/2 of the screen (at most 2560x1440). With a share, FSR 4
  makes a picture of that size and the mod's own scaler fills the screen with it, which gives more FPS. The game's own setting
  is never changed. Needs a restart. Above 2560x1440 FSR 4 uses its 4K network, which needs all of the NPU, so the faces rest.
- **Frame generation**: with the game's FSR frame generation on, who makes the picture in between: this mod, in about a fifth
  of the time on the graphics card, or AMD.
- **Sharpness**: of the mod's own scaler.
- **Glint fix**: keeps FSR 4's memory within the nearest points when it moves, which stops glints that grow in slow pans.
  *Calm* also brings down small spots far lighter than white, which flash.

Two things are always on, against the delay. FSR 4 on the NPU finishes each picture one too late, so it is moved to where
everything is now. And the game begins on each picture just before it is needed, instead of two pictures ahead. To find a
fault they can be turned off in `bin\x64\npu-fsr4\settings.ini`: `picture_delay=1` and `long_queue=1`.

**Extra effects**, three groups that are each Off, Recommended or Custom. On the right stands what a part gives or costs, in FPS or
in per cent of the NPU.

- **General scene effects**: colour and contrast (deeper blacks, livelier colours), people in dark places and glossier floors
  inside (both effects), and the photo look (faces).
- **Improved NPC faces** (faces): lifelike skin and light, how often, how many, how far away, sharper faces and livelier eyes.
- **Water puddle effects** (effects): extra puddles outside, how much of them, sharp reflections close to ray tracing, and waves.
  Inside they leave everything as the game made it, and cost nothing while no open ground is in sight.

**Performance tweaks** (effects) are off from the start, and make the picture a little worse for more FPS. Two kinds: some of the
game's effects run every other picture and its sharpening is off, and surfaces and light are worked out coarser where it hardly
shows. The second is not possible on graphics cards without variable-rate shading, tier 2.

- **Off**: everything as the game does it.
- **Medium**: all of the first kind, and less detail where it hardly shows.
- **High**: the same, and less detail in more places: also dirt and posters. It can show.
- **Custom**: every row by itself, beginning from the step you had.

**The corner** can show sizes, FPS, the delay from the mouse, how busy the processor, graphics card and NPU are, and whether
Windows holds the chip back for heat.

**Photo** saves the picture before FSR 4, without and with the mod's layers, side by side in `Pictures\npu-fsr4`. **Record** saves
three seconds of what the game gives FSR 4, as PNG files.

## If something is wrong

`log.txt` and `helper_log.txt` in `bin\x64\npu-fsr4` say what happened, and `red4ext\logs\npu-fsr4-effects-*.log` for the
effects. If you report a fault, send them along with the computer's model and what you did. Have a look first: paths in
them may hold your Windows user name.

- If the NPU helper stops, the game's own upscaler takes over for a few seconds while it is started again.
- Only Cyberpunk 2077. Other games are not supported.
- HDR has not been tried. Colour and contrast and the faces do nothing then.
- Ultra Performance can show a faint grid pattern at 1440p.
- Other mods that replace `libxess.dll` cannot be used at the same time.
- A few faults in the game's own pictures (rows of far too light points, broken numbers) are mended before FSR 4 sees them,
  since it would make flashes of them. A version built with `build.ps1 -BlinkWatch` counts them in the log.

## Help, or take the code

Changes are welcome as pull requests, also small ones: other computers, other screens and HDR are what has been tried least.
Say what you tried it on. You may take any part for something of your own. What was written here is GPL-3.0, so if you pass on
a program built on it, its source has to be open in the same way. The parts made by others keep their own licenses, see the end.

## Build

Needs Visual Studio with the C++ tools for x64 and ARM64, and the Windows SDK.

    git clone --depth 1 https://github.com/wopss/RED4ext.SDK third_party/RED4ext.SDK      (only for the effects)
    powershell -ExecutionPolicy Bypass -File build.ps1
    powershell -ExecutionPolicy Bypass -File effects\build.ps1
    powershell -ExecutionPolicy Bypass -File package.ps1                                  (the zips, in dist)

Two folders are not in the repository; take them from a finished package:

- `runtime`: ONNX Runtime and Qualcomm's QNN, from the Python package onnxruntime-qnn 2.9.0. Qualcomm's files may be passed on
  only as part of a finished program.
- `models\faces`: some of the files are bigger than GitHub takes. `tools\make_face_models.py`, `make_vistas_model.py`,
  `compile_for_x1.py` and `make_sharp_model.py` make them. Those in the package are built for the X1's NPU and run just as well on X2.

## Test

The tests run without the game, but borrow a few files from its folder. Close the game first; they use the same NPU and card.

    powershell -ExecutionPolicy Bypass -File test.ps1                (resolution, FSR 4, FPS meter, menu)
    powershell -ExecutionPolicy Bypass -File test.ps1 <one of them>  (the first lines of test.ps1 list them all)

The upscaler test plays a made-up scene, compares it with how the scene really looks, changes sizes, and stops and freezes the
helper. It prints a number for each picture: the same number before and after a change means exactly the same picture.

## How it works

For each picture the graphics card prepares the network's input from the game's small picture, its motion and what FSR 4
remembers. The network runs on the NPU in a helper program (ARM64, while the game is x64), and the graphics card puts the new
picture together from its answer. The two take turns with a shared fence, so nothing passes through the processor. There are
networks for 1920x1080, 2560x1440 and 3840x2160, each in a normal version and one for Ultra Performance; other sizes use the
smallest one they fit in. On X2 Elite the network takes about 4 ms at 2560x1440 and 17 to 19 ms at 3840x2160.

The networks are ordinary ONNX files. The first start compiles them for the computer's own NPU and keeps the result in
`models\cache`. The face networks take minutes to compile, so they come compiled.

| Part | What it does |
|------|--------------|
| `src/dll/xess_proxy.cpp` | `libxess.dll` as the game sees it |
| `src/dll/upscaler.cpp`, `fsr4_gpu.cpp` | FSR 4 in place of XeSS, the helper, and FSR 4's steps on the graphics card |
| `src/dll/resolution.cpp`, `window.cpp`, `swapchain.cpp` | the hidden maximum: the game believes in its own smaller size |
| `src/dll/final_scaler.cpp`, `scene_colour.cpp` | the last step, up to the screen's size |
| `src/dll/faces.cpp`, `vistas.cpp` | the graphics card's part of the faces and the photo look |
| `src/dll/frames.cpp` | the pictures in between |
| `src/dll/short_queue.cpp`, `rest.cpp`, `rest_game.cpp` | the shorter queue; the game's waiting threads rest instead of spinning |
| `src/dll/queue_watch.cpp`, `response.cpp`, `card_time.cpp`, `usage.cpp` | measuring |
| `src/dll/overlay.cpp`, `settings.cpp`, `photo.cpp` | the menu, the settings and the log, photos and films |
| `src/dll/effects.h`, `src/common/effects_api.h` | the way to the effects |
| `src/helper` | the program that runs the networks on the NPU |
| `effects` | the graphics effects; `effects/src/main.cpp` says what is where |
| `installer`, `package.ps1` | the finished packages |

## Thanks

This would not exist without:

- [vela](https://github.com/zrprod9-cmyk/vela), which ran FSR 4 on the NPU of a Snapdragon before this did, in Cyberpunk 2077 too, and
  describes the network layer by layer. The networks here are put together with its code.
- [fsr4vk](https://github.com/dvj5411/fsr4vk), which took AMD's shaders and the network's numbers out of FSR 4.1.1 and showed in which
  order everything is done.
- AMD, for FSR 4 itself.

And for the extras:

- [YaNR](https://github.com/koth/YaNR), whose network makes the lifelike skin and light. It was trained to imitate the network in
  NVIDIA's DLSS 5, by way of [OpenDLSS-NR](https://github.com/maanHimself/OpenDLSS-NR). Its maker says that it holds none of NVIDIA's
  weights and may be passed on.
- [HyPER-GAN](https://github.com/stefanos50/HyPER-GAN) by Stefanos Pasios, for the photo look.
- [Real-ESRGAN](https://github.com/xinntao/Real-ESRGAN) by Xintao Wang, for sharper faces.
- YuNet by Shiqi Yu, from [OpenCV's collection](https://github.com/opencv/opencv_zoo), which finds the faces.
- [RED4ext](https://github.com/wopss/RED4ext) and [REDGraph](https://github.com/dimkatet/REDGraph), which let the effects into the game.
- [ONNX Runtime](https://github.com/microsoft/onnxruntime) by Microsoft and Qualcomm's QNN, which run it all on the NPU.

## Licenses

The texts are in `licenses`. AMD, Intel, Qualcomm and CD PROJEKT have nothing to do with this project.

| Part | Made by | License |
|------|---------|---------|
| The shaders of FSR 4.1.1 and the numbers in the networks | AMD, taken from its own DLL by [fsr4vk](https://github.com/dvj5411/fsr4vk), converted and changed here | MIT |
| How the networks in `models` are put together, and `tools/make_models.py` | built with code from [vela](https://github.com/zrprod9-cmyk/vela) | GPL-3.0 |
| `find.onnx` | YuNet, OpenCV | MIT |
| `cnn_*.onnx` | [YaNR](https://github.com/koth/YaNR)'s own student network, trained to imitate DLSS 5's, rewritten for the NPU | YaNR has no license file, but says that these weights may be redistributed |
| `vistas_0.onnx` | [HyPER-GAN](https://github.com/stefanos50/HyPER-GAN), Stefanos Pasios, trained on Mapillary Vistas | MIT |
| `sharp_0.onnx` | [Real-ESRGAN](https://github.com/xinntao/Real-ESRGAN), Xintao Wang | BSD-3 |
| `third_party` | Intel, Microsoft, AMD, REDGraph and RED4ext contributors | MIT |
| `onnxruntime*.dll` | Microsoft, Qualcomm | MIT |
| `Qnn*.dll`, `libQnn*`, `libqnn*` | Qualcomm | Qualcomm AI Stack License |
| Everything else | this project | GPL-3.0, with an exception for the libraries it works with: `LICENSE-EXCEPTION.md` |

The code in `src` was written for this project. The order of AMD's steps and the layout of their constants were learnt by
reading fsr4vk, whose own code is GPL-3.0.
