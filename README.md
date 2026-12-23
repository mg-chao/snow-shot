<div align="center">
  <a href="https://snowshot.top">
    <img src="docs/images/readme/snow-shot-poster-en.svg" width="100%" alt="Snow Shot's main window and tools for screenshot annotation, pinning content to the screen, text recognition, and screen recording">
  </a>

  <p>
    Snow Shot is a free, open-source screenshot and screen recording tool for Windows and macOS.
    Capture a long page in one scrolling screenshot, annotate it, and pin it above other windows for easy reference.
    Use on-device OCR to extract text from images. Save screen recordings as videos or animated GIFs.
  </p>

  <p>
    <a href="https://snowshot.top"><strong>Website</strong></a> ·
    <a href="https://github.com/mg-chao/snow-shot/releases"><strong>Download</strong></a> ·
    <a href="https://github.com/mg-chao/snow-shot/issues">Report an issue</a> ·
    English · <a href="README.zh-CN.md">简体中文</a>
  </p>

  <p>
    <a href="https://github.com/mg-chao/snow-shot/releases"><img src="https://img.shields.io/github/v/release/mg-chao/snow-shot?style=flat-square&amp;color=9254DE&amp;logo=github&amp;label=release" alt="Latest release"></a>
    <a href="https://github.com/mg-chao/snow-shot/releases"><img src="https://img.shields.io/github/downloads/mg-chao/snow-shot/total?style=flat-square&amp;color=1677FF&amp;label=downloads" alt="Total GitHub release downloads"></a>
    <a href="https://github.com/mg-chao/snow-shot/stargazers"><img src="https://img.shields.io/github/stars/mg-chao/snow-shot?style=flat-square&amp;color=B88718&amp;label=stars" alt="GitHub stars"></a>
    <a href="https://github.com/mg-chao/snow-shot/commits"><img src="https://img.shields.io/github/last-commit/mg-chao/snow-shot?style=flat-square&amp;color=389E8D&amp;label=last%20commit" alt="Latest commit"></a>
    <a href="snow_shot/COPYRIGHT"><img src="https://img.shields.io/badge/license-GPL--3.0--or--later-81B950?style=flat-square" alt="GPL-3.0-or-later license"></a>
  </p>
</div>

## ✨ Features

- 📸 **Capture what matters.** Select a region, capture the focused window or current monitor, set a delay, or take a scrolling screenshot.
- ✏️ **Make your point.** Add arrows, shapes, text, numbered steps, highlights, blur, and more. Edit existing images with the same drawing tools.
- 📌 **Keep references close.** Pin images and clipboard content above other windows, then organize and restore your pins.
- 🔎 **Turn pixels into text.** Extract text with local OCR and read QR codes. Optional online services add translation, table recognition, and AI conversion.
- 🎬 **Show how it works.** Record your screen, include system or microphone audio, and export video or GIF, APNG, and WebP animations.
- 🧩 **Finish the picture.** Stitch images, split them into pieces, or sketch on a full-screen canvas.
- 🎨 **Make it yours.** Customize shortcuts, toolbars, themes, and export preferences. Use the interface in English, Simplified Chinese, or Traditional Chinese.
- 🔌 **Connect your workflow.** Enable MCP integration to let a compatible AI client use supported Snow Shot tools.

<a id="download"></a>

## 📦 Download and install

[![WinGet](https://img.shields.io/badge/WinGet-0078D4?style=flat-square)](docs/snow-shot-releases.md#winget)
[![Scoop](https://img.shields.io/badge/Scoop-2E8B57?style=flat-square)](docs/snow-shot-releases.md#scoop)
[![Homebrew](https://img.shields.io/badge/Homebrew-B88718?style=flat-square&logo=homebrew&logoColor=white)](docs-macos-build.md#homebrew-installation)

Get Snow Shot from [GitHub Releases](https://github.com/mg-chao/snow-shot/releases).
Choose a package for your operating system and processor.

| Platform                              | Installation options |
| ------------------------------------- | -------------------- |
| **Windows · x64 / ARM64**             | Installer or portable ZIP. The full edition's offline installer includes the default OCR resources. |
| **macOS 15+ · Apple Silicon / Intel** | DMG or Homebrew. Check the release for available architectures. |

<details>
<summary><strong>Windows · WinGet</strong></summary>

```powershell
winget install --exact --id mg-chao.snow-shot --source winget
```

The package includes the default OCR resources. Published beta releases may also appear in the WinGet catalog.
See [WinGet installation and updates](docs/snow-shot-releases.md#winget).

</details>

<details>
<summary><strong>Windows · Scoop</strong></summary>

Install the Windows x64 portable edition from the official Extras bucket.

```powershell
scoop bucket add extras
scoop install extras/snowshot
```

To update, quit Snow Shot and run `scoop update snowshot`. Scoop preserves your settings and history
when you update or perform a standard uninstall.
See [Scoop installation and updates](docs/snow-shot-releases.md#scoop).

</details>

<details>
<summary><strong>macOS · Homebrew</strong></summary>

```sh
brew update
brew install --cask mg-chao/tap/snow-shot
```

To update, quit Snow Shot and run `brew upgrade --cask snow-shot`.

</details>

<details>
<summary><strong>Snow Shot or Snow Shot Mini?</strong></summary>

**Snow Shot** includes the full toolkit. **Snow Shot Mini** keeps capture, annotation,
pinning, recording, and manual text recognition, with OCR models downloaded on demand.
Mini omits QR, table, Markdown, HTML, LaTeX, translation, Extended Features, and API Configuration.

Mini is available for Windows and Apple Silicon Macs. Its text-recognition toolbar
button is hidden by default, and automatic recognition of pinned content is off.
See [edition details](docs/snow-shot-releases.md#snow-shot-mini-paired-releases).

</details>

## 🚀 Get started

1. **Set your shortcut.** In **Global shortcuts**, choose a capture action and assign a key combination.
2. **Select and refine.** Capture a region, add annotations, or run text recognition.
3. **Keep it moving.** Copy the result, save it, or pin it beside your work. Use screen recording when a still image is not enough.

## 🛠 Development

Snow Shot is built with **C++ / Qt and Rust**.

```sh
git clone --recurse-submodules https://github.com/mg-chao/snow-apps.git
cd snow-apps
```

The [development guide](docs/development.md) covers platform setup, build commands,
focused validation, and the drawing, OCR and updater submodules. See also the [macOS](docs-macos-build.md)
and [Windows ARM64](docs-windows-arm64-build.md) guides.

## 🤝 Contributing

Found a bug? [Open an issue](https://github.com/mg-chao/snow-shot/issues) with your
OS, Snow Shot version, and steps to reproduce it.

Only bug-fix PRs are reviewed. For a new feature or enhancement, discuss it with the
community first to agree on the next steps. Read [CONTRIBUTING.md](CONTRIBUTING.md) and
[AGENTS.md](AGENTS.md) before making changes.

[![LINUX DO community](https://img.shields.io/badge/LINUX%20DO-Community-1677FF?style=flat-square)](https://linux.do)

## 🙏 Acknowledgments

Thanks to Bilibili for providing its free translation API, [Index Translate](https://index-translate.bilibili.com/).

## 📄 License

Snow Shot is licensed under [GPL-3.0-or-later](snow_shot/COPYRIGHT).
Components and bundled dependencies retain their respective licenses; see the
[repository license scope](LICENSE.md) and
[third-party notices](snow_shot/THIRD_PARTY_NOTICES.md).
