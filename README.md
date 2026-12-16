# 🌌 MANGA CLEANER STUDIO

**AI-assisted manga and webtoon cleanup, typesetting, live script sync, and page assembly in one desktop studio.**

[![Latest Release](https://img.shields.io/github/v/release/NeTRuNNeRGLiTCH/manga-cleaner?label=DOWNLOAD&color=00d4ff&style=for-the-badge&logo=github)](https://github.com/NeTRuNNeRGLiTCH/manga-cleaner/releases/latest)
[![Platform](https://img.shields.io/badge/Platform-Windows%20%7C%20Linux-blue?style=for-the-badge)](https://github.com/NeTRuNNeRGLiTCH/manga-cleaner/releases/latest)
[![Downloads](https://img.shields.io/github/downloads/NeTRuNNeRGLiTCH/manga-cleaner/total?color=blue&style=for-the-badge)](https://github.com/NeTRuNNeRGLiTCH/manga-cleaner/releases)
[![License](https://img.shields.io/badge/License-Apache_2.0-blue.svg?style=for-the-badge)](https://opensource.org/licenses/Apache-2.0)
[![Sibling App](https://img.shields.io/badge/Sibling_Project-Manga_Translate_Studio-ff007f?style=for-the-badge)](https://github.com/santiagodvergara05-debug/manga-translate-studio)

**Manga Cleaner Studio** is a free, open-source desktop toolkit built to streamline the entire scanlation workflow. Clean complex SFX and speech bubbles with AI at full resolution, style and place dialogue effortlessly, receive live translations from **Manga Translate Studio**, and stitch vertical webtoons without quality loss—available in **9 languages** (see [`TRANSLATION.md`](TRANSLATION.md)).

---

## 🖥️ Studio Preview

![Manga Cleaner Studio UI](.github/assets/ui.png)

*Features the Obsidian Dark Theme, a two-column workspace layout, per-page visual status tracking, and four specialized tools: **Cleaner · Typesetter · Stitcher · Translator**.*

---

## ✨ AI Restoration in Action

Remove sound effects and dialogue over complex backgrounds while preserving original artwork details and resolution:

| Original Scan | AI Restored |
| :---: | :---: |
| ![Before 1](.github/assets/before_1.jpg) | ![After 1](.github/assets/after_1.jpg) |
| ![Before 2](.github/assets/before_2.jpg) | ![After 2](.github/assets/after_2.jpg) |

---

## 🛠️ Four Specialized Workspaces

Manga Cleaner Studio unifies every stage of chapter production into a single interface:

### 1. 🧹 Cleaner (AI Inpainting & Manual Touch-Up)
* **Full-Resolution AI Cleanup:** Powered by LaMa ONNX models to erase text and SFX cleanly without downscaling or blurring your pages.
* **One-Click Automated Scanners:** Detect speech bubble text or transparent/alpha regions across your pages in seconds.
* **Precision Masking & Manual Tools:** Switch seamlessly between Brush, Eraser, Lasso, Polygon, and Bucket Fill, or paint directly onto flat bubbles with the Manual Brush and Eyedropper.
* **Smart Undo/Redo:** Context-aware history automatically separates manual paint strokes from selection mask edits.

### 2. 🔤 Typesetter (Typography & Dialogue Placement)
* **Interactive Transform Controls:** Resize, wrap, and freely rotate text boxes directly on the canvas with real-time outer vector outlines and one-click fill/stroke color swapping.
* **Priority Queue Placement:** Select any pending dialogue from your script list and click the canvas to place that exact line first.
* **Favorite Fonts & Custom Aliases:** Filter installed system fonts by favorites (**★ Only**) and assign custom role labels (e.g., `★ Shout [Wild Words]`) saved automatically across sessions.
* **Layer & Outline Inspection:** Toggle dashed bounding boxes to spot hidden text on dark backgrounds and jump directly to any placed layer.

### 3. 📄 Translator (Live Sync & Script Management)
* **Direct Bridge with Manga Translate Studio:** Enable the optional local listener to receive translated scripts straight from **[Manga Translate Studio](https://github.com/santiagodvergara05-debug/manga-translate-studio)** (v1.7.1 v2+) over a local offline connection—no intermediate files required.
* **Safe Import Preview:** Review series info, chapter details, line counts, and unmatched pages before importing, with real-time toggles for bracket matching and layer replacement.
* **Favorite Scripts Folder:** Set your preferred default directory for `.txt` scripts while keeping local system paths private in the UI, and clear unplaced queue lines anytime without touching placed canvas text.

### 4. 🧩 Stitcher (Lossless Webtoon Assembly)
* **Vertical Strip Stitching:** Merge webtoon pages into continuous strips while preserving active cleanings and typeset layers.
* **Flexible Grouping & Height Guard:** Combine pages manually (`From ➔ To`), by fixed pages-per-file, or into a target file count, with automatic height limits and export in lossless PNG or 100% 4:4:4 JPG.

---

## ⚡ Smart Workflow & Export

* **Visual Card Selectors & Batch Automation:** Configure multi-page AI cleaning, OCR, or transparency scans through clean visual cards without blocking your workflow.
* **Dedicated Batch Export:** Export checked pages—or your entire chapter—independently from AI processing to **PNG**, **JPG**, **Adobe Photoshop**, or **Photopea** with one click.
* **8 Per-Page Status Indicators:** Track progress across long chapters at a glance (unmodified, modified, in progress, cleaned, OCR done, pending dialogues, exported, or error), complete with a built-in visual legend.
* **Natural Numerical Sorting & Instant Reset:** Automatically orders pages `1, 2, 10, 100` chronologically and lets you wipe active sessions (`RESET`) to start a new chapter without restarting.

---

## 📦 Download: Which Edition Should You Choose?

Download the ready-to-run build for **Windows** or **Linux** from the **[Releases Page](https://github.com/NeTRuNNeRGLiTCH/manga-cleaner/releases/latest)**:

| Feature | ⚡ CUDA GPU Edition | ☁️ Standard CPU Edition |
| :--- | :--- | :--- |
| **Best For** | PCs with compatible NVIDIA GPUs | Laptops and integrated graphics |
| **Cleaning Speed** | Sub-second per region | Moderate CPU execution |
| **Package Size** | ~900 MB | ~260 MB |
| **Hardware Requirement** | NVIDIA GPU (Compute Capability 6.0+) | Modern x64 CPU |

> **Note on AI Models:** Models are not bundled in the download to keep updates lightweight. On first launch, the app automatically offers to download the required ONNX models from Hugging Face into your local `models/` folder.

### 🎥 Video Walkthrough

Prefer a visual overview of the core workflow? Watch the setup and usage walkthrough on YouTube:

[![Watch the Video Tutorial](https://img.youtube.com/vi/9psnwpJG3aE/hqdefault.jpg)](https://www.youtube.com/watch?v=9psnwpJG3aE)

*Note: Recorded on an earlier release; refer to the sections above and the in-app Help guide for the latest UI and features.*

---

## 📚 Built-in Manual & Source Quickstart

Need keyboard shortcuts, `.txt` script formatting rules, or a visual legend of page status icons? Click **Help** in the top bar inside Manga Cleaner Studio for the full interactive guide in **9 languages**.

### 🚀 Running from Source (Developers)


```bash
git clone https://github.com/NeTRuNNeRGLiTCH/manga-cleaner.git
cd manga-cleaner
python -m venv venv
# Windows: .\venv\Scripts\activate | Linux/macOS: source venv/bin/activate
pip install -r requirements.txt  # Use requirements_linux.txt on Linux
python main.py
```

For full development setup, PyInstaller executable builds, CUDA packaging, and codebase architecture, see **[CONTRIBUTING.md](CONTRIBUTING.md)**.

---

## 🗺️ Roadmap

* **Python Edition (v3.5.0 — Under Investigation):** Exploring AI-assisted watermark removal, subject to model feasibility and upstream attribution.
* **C++ Edition (v4.0.0 — In Development):** Native rewrite featuring planned **AMD GPU** support via DirectML alongside performance and community-requested upgrades.

---

## 🤝 Contributing & Localization

Bug reports, feature ideas, pull requests, and language audits are always welcome:

* **Development, Architecture & Builds:** Review **[CONTRIBUTING.md](CONTRIBUTING.md)**.
* **Translations & Audits:** Help improve or audit any of the 9 supported languages in **[TRANSLATION.md](TRANSLATION.md)**.

---

## 📜 License

Manga Cleaner Studio is open-source software licensed under the **[Apache License 2.0](LICENSE)** — Copyright © 2024–2026 NeTRuNNeRGLiTCH & Contributors.
