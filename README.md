# 🌌 MANGA CLEANER STUDIO

**AI-assisted manga and webtoon cleanup, typesetting, live script sync, and page assembly in one desktop studio.**

[![Latest Release](https://img.shields.io/github/v/release/NeTRuNNeRGLiTCH/manga-cleaner?label=DOWNLOAD&color=00d4ff&style=for-the-badge&logo=github)](https://github.com/NeTRuNNeRGLiTCH/manga-cleaner/releases/latest)
[![Platform](https://img.shields.io/badge/Platform-Windows%20%7C%20Linux-blue?style=for-the-badge)](https://github.com/NeTRuNNeRGLiTCH/manga-cleaner/releases/latest)
[![Downloads](https://img.shields.io/github/downloads/NeTRuNNeRGLiTCH/manga-cleaner/total?color=blue&style=for-the-badge)](https://github.com/NeTRuNNeRGLiTCH/manga-cleaner/releases)
[![License](https://img.shields.io/badge/License-Apache_2.0-blue.svg?style=for-the-badge)](https://opensource.org/licenses/Apache-2.0)
[![Sibling App](https://img.shields.io/badge/Sibling_Project-Manga_Translate_Studio-ff007f?style=for-the-badge)](https://github.com/santiagodvergara05-debug/manga-translate-studio)

**Manga Cleaner Studio** is a free, open-source desktop toolkit built to streamline the entire scanlation workflow. Clean complex SFX and speech bubbles with AI at full resolution, style and place dialogue effortlessly, receive live translations from **Manga Translate Studio**, and stitch vertical webtoons without quality loss—available in 9 languages (see [`TRANSLATION.md`](TRANSLATION.md)).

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
* **One-Key Automated Scanners:** Detect speech bubble text (`O`) or transparent/alpha regions (`T`) across pages in seconds.
* **Precision Masking & Manual Tools:** Switch seamlessly between Brush (`B`), Eraser (`E`), Lasso (`L`), Polygon (`P`), Bucket Fill (`G`), or paint directly onto flat bubbles with the Manual Brush (`D`) and Eyedropper (`I`).
* **Smart Undo/Redo:** Context-aware history (`Ctrl+Z` / `Ctrl+Shift+Z`) separates manual paint strokes from selection mask edits.

### 2. 🔤 Typesetter (Typography & Dialogue Placement)
* **Interactive Transform Controls:** Resize, wrap, and freely rotate text boxes on the canvas (hold `Shift` for 15° snapping) with real-time outer vector outlines and one-click fill/stroke color swapping (`⇄`).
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

## 📚 Quick Reference & Developer Setup

<details>
<summary><b>⌨️ Keyboard Shortcuts</b></summary>

<br>

| Key | Action |
| --- | --- |
| `O` | Run OCR text detection |
| `T` | Scan transparent areas |
| `C` | Execute AI inpainting clean |
| `B` / `E` / `M` | Select Brush / Eraser / Move tools |
| `R` / `L` / `P` | Select Rectangle / Lasso / Polygon tools |
| `G` | Bucket Fill tool |
| `D` / `I` | Select Manual Cleaner / Eyedropper Color Picker |
| `X` | Switch to Typesetter & activate Text mode |
| `Shift + Click` | Draw straight line between points |
| `Double-Click` | Commit polygon selection / Edit existing text box |
| `Alt + Right-Click Drag` | Dynamically resize brush |
| `Alt + Left-Click` | Sample color while Manual Cleaner is active |
| `Ctrl + Scroll` | Adjust selected text font size |
| `Ctrl + Shift + Scroll` | Rotate text in 5° steps |
| `Ctrl + Z` / `Ctrl + Shift + Z` | Smart undo / redo (Image stroke in Manual mode, Mask otherwise) |
| `Alt + Z` / `Alt + Shift + Z` | Image history undo / redo (AI clean patches) |

</details>

<details>
<summary><b>📝 Translator <code>.txt</code> Script Format</b></summary>

<br>

The **Translator** workspace parses UTF-8 `.txt` scripts structured like this:

```text
### SERIES TITLE: My Series
### CHAPTER: 12

<translation>

Image 1 [001.jpg]
- First dialogue bubble
- Second bubble//with a manual line break

Image 2 [002.jpg]
-
-

</translation>