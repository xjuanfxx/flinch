# Installing Flinch

Flinch is tested on After Effects 2026 and 2027 for Windows. It is expected to work on
After Effects 2022 or later; see [Compatibility](#compatibility).

## Windows

1. Download `Flinch-Setup.exe` from the release and open it.
2. Windows does not know the program yet and shows *Windows protected your PC*. Click
   **More info**, then **Run anyway**, and give it administrator permission.
3. Click **Install**. Every After Effects on the computer is on the timeline; click a version
   to leave it out.
4. Open After Effects and apply **Effect › Flinch › Flinch** to a layer.

Run a newer setup to update: it replaces the copy you have, also if you installed it by hand.

`Flinch-Setup.exe --silent` installs without a window, and `--uninstall --silent` removes it.
The exit code is 0 if it worked, 1 if something failed, 2 if there is no After Effects 2022 or
later, and 3 if After Effects is open.

### By hand

1. Download `Flinch-windows.zip` from the release and unzip it.
2. Close After Effects.
3. Create this folder (adjust the year to your version of After Effects):
   `C:\Program Files\Adobe\Adobe After Effects 2026\Support Files\Plug-ins\Flinch`
4. Copy `Flinch.aex` into it. Windows will ask for administrator permission.

If you built Flinch from source, `scripts/install.ps1` does steps 3–4 for you.

## macOS (Apple Silicon and Intel)

1. Download `Flinch.pkg` from the release and open it.
2. The package is not signed with an Apple certificate, so macOS blocks it the first time.
   Close the message, open *System Settings › Privacy & Security*, scroll down to
   *Security* and click **Open Anyway** next to `Flinch.pkg`.
3. Follow the installer. It puts Flinch in every After Effects of your *Applications*
   folder, 2022 or later, and replaces the copy you have, also if you installed it by hand.
4. Restart After Effects and apply **Effect › Flinch › Flinch** to a layer.

### By hand

1. Download `Flinch-macos.zip` from the release and unzip it. You get `Flinch.plugin`.
2. Close After Effects.
3. Open Terminal in the folder that contains `Flinch.plugin` and run:

   ```sh
   xattr -dr com.apple.quarantine Flinch.plugin
   sudo mkdir -p "/Applications/Adobe After Effects 2026/Plug-ins/Flinch"
   sudo cp -R Flinch.plugin "/Applications/Adobe After Effects 2026/Plug-ins/Flinch/"
   ```

   The first command removes the "downloaded from the internet" flag; without
   it macOS may refuse to load the plugin, because the build is only ad-hoc
   signed (not notarized). Adjust the year to your version of After Effects.

If you have the repository, `sh scripts/install-mac.sh /path/to/Flinch.plugin`
does step 3 for you.

## Using your Twitch presets

Flinch can make a copy for itself of `.ffx` presets saved with Video Copilot's Twitch.
Twitch does not need to be installed.

1. In After Effects, turn on **Allow Scripts to Write Files and Access Network**
   in *Preferences › Scripting & Expressions*.
2. Apply Flinch to any layer and press **Twitch Presets › Convert...** at the end of its panel.
3. Choose a folder (subfolders are included) or some presets, and click **Convert**.
   With a single preset, **Apply it now** also puts it on the layer, in place of the Flinch
   whose button you pressed. Its keyframes start at the current time, and one undo takes it back.
4. In the menu of the *Effects & Presets* panel, choose **Refresh List**. The copies
   are in *User Presets › Flinch* unless you chose another folder.

The original presets are never changed, and nothing is overwritten. Values,
keyframes, expressions and other effects in the preset are kept, and **Style** is set to
**OG Twitch** so that the twitches happen at the same moments. A list shows anything that
could not be converted.

The converter is also a script that works without the plugin: *File › Scripts › Run Script
File…* and pick `scripts/Convert Twitch Presets.jsx` from the repository.

It converts presets, not projects: compositions that already use Twitch keep using it.

## Uninstalling

- **Windows:** *Settings › Apps › Installed apps › Flinch*, or open the setup again and click
  **Uninstall**.
- **macOS:** open `Uninstall Flinch.command` in `/Library/Application Support/Flinch`.
- **Installed by hand:** delete the `Flinch` folder inside the After Effects `Plug-ins` folder.

Your presets and projects stay as they are.

## GPU or CPU

Flinch renders on the GPU when the project does (*File › Project Settings ›
Video Rendering and Effects*: Mercury GPU Acceleration with CUDA, OpenCL or
Metal). Set **Render Using** to **CPU Only** to force the CPU. With
"Mercury Software Only", or if the GPU kernels cannot load, Flinch uses the CPU
automatically.

## Compatibility

| | Status |
|---|---|
| After Effects 2026 and 2027, Windows x64 | Tested |
| After Effects 2022–2025, Windows x64 | Expected to work, not tested |
| After Effects 2022+, macOS (Apple Silicon / Intel) | Builds and passes tests in CI; not tested inside After Effects yet |
| Older than After Effects 2022 | Not supported (no Multi-Frame Rendering; untested) |

Requirements: 64-bit After Effects; macOS 11 or later.
