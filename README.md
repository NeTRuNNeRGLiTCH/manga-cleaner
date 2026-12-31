<div align="center">

<img src="assets/axis_cleaner.png" alt="Axis Studio Emblem" width="96" height="96" />

# Axis Studio `v4.1.0`

**Native C++20 / Qt 6 / TensorRT-RTX + OpenVINO AI-Assisted Manga & Webtoon Scanlation Studio**  
*Translate · Detect · Clean · Redraw · Typeset · Export Editable Photoshop PSD*

[![Version](https://img.shields.io/badge/version-4.1.0-3B82F6?style=for-the-badge)](https://github.com/NeTRuNNeRGLiTCH/manga-cleaner/releases)
[![License](https://img.shields.io/badge/license-Apache_2.0-10B981?style=for-the-badge)](LICENSE.txt)
[![Platform](https://img.shields.io/badge/Windows-10%2F11_x64-0EA5E9?style=for-the-badge&logo=windows&logoColor=white)](https://github.com/NeTRuNNeRGLiTCH/manga-cleaner/releases)
[![Runtime](https://img.shields.io/badge/NVIDIA-TensorRT--RTX_1.8.2-76B900?style=for-the-badge&logo=nvidia&logoColor=white)](#-ai-engine--model-packs)
[![OpenVINO](https://img.shields.io/badge/Intel%20%2F%20CPU-OpenVINO_2026.5-0068B5?style=for-the-badge&logo=intel&logoColor=white)](#-ai-engine--model-packs)
[![Models](https://img.shields.io/badge/Hugging_Face-axis--models-FFD21E?style=for-the-badge&logo=huggingface&logoColor=black)](https://huggingface.co/manga-cleaner-dev/axis-models)
[![VRAM](https://img.shields.io/badge/Peak_VRAM-<%201.2_GB_(4_GB_GPU_Ready)-8B5CF6?style=for-the-badge)](#-real-world-chapter-benchmarks)
[![Discord](https://img.shields.io/badge/Discord-Join_Community-5865F2?style=for-the-badge&logo=discord&logoColor=white)](https://discord.gg/zcTQ9yG3rE)

<br />

![Axis Studio — Live Redraw Workspace with Split-Wipe Curtain](.github/assets/studio_redraw.png)

</div>

---

## Overview

**Axis Studio** is a native Windows x64 scanlation workstation written from the ground up in **C++20**, **Qt 6.10.2**, **OpenGL 3.3 Core**, **OpenCV 4.12**, and **NVIDIA TensorRT-RTX 1.8.2**. Built specifically for manga pages (`~1200×1800`) and full-length vertical manhwa/webtoon strips (`800×15,000+`), it combines a 10-model local GPU pipeline with Photoshop-grade manual tools and native editable PSD export — while staying strictly **under 4 GB VRAM** (real-world peak **~1.14 GB** on 13-page manhwa chapters) so every **Turing (RTX 20 / GTX 16) and newer GPU** runs effortlessly.

### Key Capabilities

- **End-to-End 3-Phase Scanlation Workspace** — Fluidly switch between **Translate** (two-pane continuous dotted OCR & translation clipboard), **Redraw** (decoupled Detect Masks, Clean Page, Alpha Scan, live Split-Wipe curtain, and full-chapter batching), and **Typeset** (RTL-TTB Paste-to-Next-Mask, Auto-Typeset, bubble style classes, and live Layer Effects).
- **10-Engine Staged TensorRT-RTX Pipeline** — Custom fine-tuned **RF-DETR** (14-class bubble/SFX/watermark detector), **Hi-SAM** (pixel-perfect stroke masks), **Unified Multilingual OCR + Style Extractor** (text + 20-class bubble classifier + color/gradient/stroke/glow/shadow/tilt), **PatchWiper** (2-stage transparent watermark removal), **LaMa**, and staged **Moebius** diffusion inpainting.
- **Multi-Feature Adaptive 3-Tier Cleaner** — Automatically routes flat/solid bubbles to an instant multi-threaded **CPU Solid** kernel (`0.1 ms`), gradients/screentones/simple art to **LaMa** (`~35 ms`), and only genuinely complex artwork crossing under text/SFX to **Moebius** — running CPU Solid in parallel with GPU tiers.
- **Inscribed-Ellipse & Rectangular Bubble Geometry + Reference-Size Lettering** — Edge-stopped CIELAB interior flood with thin-outline sealing, geometric rectangularity detection, and axis-aligned step splitting hugs speech ovals and joined narration boxes cleanly from `Detect Masks` through `Clean Page`, while measuring the original text's pixel height from Hi-SAM to keep typeset font sizes within **±10%** of the original scan.
- **Authentic Typography & Arabic RTL Kashida Shaping** — Ships **132 curated static scanlation fonts** covering **17 English/Spanish classes** and **17 authentic Arabic scanlation classes** (`Hayah`, `Hacen Tunisia`, `Boahmed Alhour`, `Cocon Next Arabic`, `Jozoor`, `Blabeloo MagdySoliman`, `FF Bouya`, `Aref_Menna`, `Hacen Sahara TX`, `Questv1`, etc.) with HarfBuzz shaping, diamond/rectangle DP line wrapping, and balanced Arabic Kashida (`ـ`) justification.
- **Pure-C++ Native Editable Photoshop PSD Export** — Zero ImageMagick dependency. Writes spec-compliant `8BPS` files with **Original**, **Cleaned Mask-Transparency Layer**, and **live editable Photoshop Type layers** (`TySh` + ATE v7 `Txt2` + native `lfx2` Stroke/Glow/Gradient/Drop Shadow + World-Ready Arabic RTL composer) verified live in **Adobe Photoshop 2023** with **0 update dialogs and 0 corrupted-layer errors**.
- **Built for Speed & Low Memory** — Adaptive 180 Mpx chunking processes entire 150,000+ px webtoon chapters in **97–150 seconds** at **1.14 GB peak VRAM**, with one-click **Free VRAM** and **Clear All (RAM + VRAM)** session purge.

---

## Visual Showcase

### Interactive Before / After Wipe-Slider (`Original → Cleaned → Typeset`)

Real full-color manhwa output exported directly by Axis Studio (`02.psd`) — sweeping live across speech bubbles, a rectangular narrator box, and a merged double bubble with Arabic Kashida lettering:

<div align="center">
  <img src=".github/assets/showcase_wipe_slider.gif" alt="Axis Studio Before and After Wipe-Slider — Original to Cleaned to Typeset" width="84%" />
</div>

### Real-World Cleaning, Glow-Safe SFX Removal & Typesetting

![Real Full-Color Manhwa Cleaning and Typesetting Showcase](.github/assets/showcase_pipeline_cleaning.png)

### Native Editable Photoshop PSD (Verified Live in Adobe Photoshop 2023)

Real exported manhwa PSD (`02.psd`, `800×14,640`, 14 layers) opened directly in **Adobe Photoshop 2023** with **0 update prompts and 0 layer errors** — preserving the cleaned mask-transparency layer (`C_02`), native `fx` Stroke/Effects, and live editable World-Ready Arabic Type layers *(install the bundled `assets/fonts/` into Windows to resolve Photoshop's system-font lookup for bundled typefaces like `Hayah`)*:

![Adobe Photoshop 2023 Live Editable PSD Verification](.github/assets/showcase_photoshop_psd.png)

### Translate & Typeset Phases

![Translate Clipboard and Typeset Inspector](.github/assets/studio_translate_typeset.png)

### Multi-Language Font Vault & 4 Calibrated Studio Themes

<div align="center">
  <img src=".github/assets/font_vault_arabic.png" alt="Multi-Language Font Vault with Live Arabic Hayah Preview" width="88%" />
</div>

<br />

![Axis Studio 4 Themes — Carbon, Slate, Graphite, Paper](.github/assets/studio_themes.png)

<details>
<summary><b>Interactive 3D OpenGL Waiting Stage (2B, Virtuous Contract & Pod 042)</b> — click to preview</summary>

<br />

When no chapter is open, Axis Studio renders a live OpenGL 3.3 Core meadow stage featuring 2B, Virtuous Contract, and Pod 042 (`12,740-tri` PBR mesh) with interactive mouse tracking, grab/toss physics, struggle & escape, katana combos, Pod laser fire, perfect evade, and meadow resting animations — plus two hidden mini-games (**Snowfall** & **Ramadan Lanterns**) inside **Settings → Shortcuts & Games**.

<div align="center">
  <img src=".github/assets/hero_welcome_3d.png" alt="Axis Studio 3D Welcome Stage" width="90%" />
  <br /><br />
  <img src=".github/assets/stage_2b_pod042.gif" alt="2B and Pod 042 Interactive Animations" width="68%" />
</div>

</details>

---

## Real-World Chapter Benchmarks

Measured end-to-end via `axis_cleaner.exe --chapter-test` on three full-length real manhwa chapters (**NVIDIA RTX 4060 Laptop 8 GB**, `sm89_ada`, Auto 3-tier cleaning, full OCR + Google Translate + editable PSD export, 100 ms DXGI dedicated VRAM polling):

| Chapter | Input Strips / Total Height | Mode / Target | Total Wall Time | Peak DXGI VRAM | Idle / Post-Free VRAM | Detected Regions (SFX) | Cleaning Tier Split (`Solid / LaMa / Moebius`) |
| :--- | :--- | :--- | :---: | :---: | :---: | :---: | :---: |
| **Chapter 22** | 13 WebP · `161,097 px` | SFX ON · EN | **97.17 s** | **1,140 MiB** | `358 / 94 MiB` | 172 (26) | `134 / 26 / 12` |
| **Chapter 31** | 12 WebP · `151,007 px` | SFX ON · AR | **127.87 s** | **1,140 MiB** | `358 / 94 MiB` | 205 (60) | `136 / 47 / 22` |
| **Chapter 9** | 13 WebP · `180,812 px` | SFX ON · EN | **150.46 s** | **1,140 MiB** | `358 / 94 MiB` | 290 (111) | `106 / 174 / 10` |
| **Chapter 9** | 13 WebP · `180,812 px` | SFX OFF · EN | **121.93 s** | **1,140 MiB** | `358 / 94 MiB` | 179 (0) | `92 / 80 / 7` |

> [!TIP]
> Because only **one heavy TensorRT-RTX engine** is ever resident at a time and Moebius runs in wave-batched staged sub-engine mode (`vae_encoder` → `unet` → `vae_decoder`, `< 0.65 GiB`), peak GPU usage remains **~1.11 GiB** even on 180,000 px chapters — leaving massive headroom on **4 GB GPUs**.

---

## Tech Stack

| Layer | Technology |
| :--- | :--- |
| **Core Language** | C++20 (`/std:c++20`, `/utf-8`, OpenMP), MSVC `v143` (Windows x64) |
| **Desktop UI & 3D** | Qt `6.10.2` (`Core`, `Gui`, `Widgets`, `Svg`, `OpenGL`, `OpenGLWidgets`) |
| **Image & Geometry** | OpenCV `4.12.0` (`opencv_world4120`), custom CIELAB router & watershed geometry |
| **GPU & CPU Inference** | NVIDIA **TensorRT-RTX `1.8.2.18`** (`tensorrt_rtx_1_8.dll`) + **CUDA `13.3`** · **OpenVINO `2026.5.1`** (`openvino_c.dll`, Intel Arc / UHD / Iris Xe iGPU & Intel/AMD AVX2 CPU) |
| **Typography & PSD** | Qt HarfBuzz (`QTextLayout` / `QRawFont`), custom C++20 `8BPS` / `TySh` / `Txt2` / `lfx2` writer |
| **Translation & Telemetry** | Native Windows `WinHTTP` (Google Translate API + script-grouped batching), `DXGI` / `D3D12` / `PSAPI` |

---

## AI Engine & Model Packs

Pre-compiled **TensorRT-RTX `1.8.2.18` (`WINDOWS_AMD64`)** engine packs and a universal **OpenVINO `2026.5.1` IR (`.xml` + `.bin`)** pack are publicly hosted on Hugging Face at **[`manga-cleaner-dev/axis-models`](https://huggingface.co/manga-cleaner-dev/axis-models)**. On first launch (or anytime from **Settings → Models**), Axis Studio detects your hardware automatically, lets you switch live between **NVIDIA (TensorRT-RTX)** and **Intel / CPU (OpenVINO — Auto GPU / Intel iGPU / AVX2 CPU)** without restarting, and downloads your selected pack directly inside the app via native resumable WinHTTP with a non-blocking progress bar — so you can keep playing with 2B on the 3D stage or the built-in mini-games while models download.

### Supported Backends, Architectures & Direct Downloads

| Folder (Hugging Face) | Runtime / Arch | Supported Hardware | Contents | Total Size |
| :--- | :---: | :--- | :--- | ---: |
| [`sm75_turing/`](https://huggingface.co/manga-cleaner-dev/axis-models/tree/main/sm75_turing) | `TRT-RTX SM 7.5` | RTX 20-series (2060–2080 Ti), GTX 1650–1660 Ti, Quadro RTX | 10 `.trt` engines + `ocr_vocab_16384.json` + `manifest.json` *(Turing-safe `lama_fp16.trt`)* | **1.87 GB** (`1.74 GiB`) |
| [`sm86_ampere/`](https://huggingface.co/manga-cleaner-dev/axis-models/tree/main/sm86_ampere) | `TRT-RTX SM 8.6` | RTX 30-series (3050–3090 Ti), RTX A2000–A6000 | 10 `.trt` engines + `ocr_vocab_16384.json` + `manifest.json` | **1.82 GB** (`1.70 GiB`) |
| [`sm89_ada/`](https://huggingface.co/manga-cleaner-dev/axis-models/tree/main/sm89_ada) | `TRT-RTX SM 8.9` | RTX 40-series (4050–4090), RTX 2000–6000 Ada | 10 `.trt` engines + `ocr_vocab_16384.json` + `manifest.json` | **1.82 GB** (`1.70 GiB`) |
| [`sm120_blackwell/`](https://huggingface.co/manga-cleaner-dev/axis-models/tree/main/sm120_blackwell) | `TRT-RTX SM 12.0` | RTX 50-series (5060–5090), RTX PRO Blackwell | 10 `.trt` engines + `ocr_vocab_16384.json` + `manifest.json` | **1.82 GB** (`1.70 GiB`) |
| [`openvino/`](https://huggingface.co/manga-cleaner-dev/axis-models/tree/main/openvino) | `OpenVINO 2026.5` | Intel **Arc** / **UHD / Iris Xe iGPU** · Intel **6th-gen+** & **AMD Ryzen** AVX2 CPUs | 10 `.xml` + 10 `.bin` IR models + `ocr_vocab_16384.json` + `manifest.json` *(universal)* | **1.62 GB** (`1.51 GiB`) |
| [`docs/`](https://huggingface.co/manga-cleaner-dev/axis-models/tree/main/docs) | — | C++ Integration & SM-Routing Guides | `rfdetr.md`, `hisam.md`, `ocr.md`, `patchwiper.md`, `lama.md`, `moebius.md`, `tensorrt_rtx.md`, `openvino.md` | `68 KB` |

### Built-In Auto-Downloader (or Manual Hugging Face CLI)

Click **Download Models** inside Axis Studio's **Model Setup Wizard** (or **Settings → Models**) to automatically detect your hardware, resume interrupted `.part` downloads, and refresh the engine list upon completion — or fetch a pack manually from the CLI:

```powershell
# NVIDIA TensorRT-RTX (replace sm89_ada with your GPU's SM folder)
hf download manga-cleaner-dev/axis-models --include "sm89_ada/*" --local-dir ./assets

# Universal OpenVINO (Intel Arc / UHD / Iris Xe iGPU & Intel/AMD AVX2 CPU)
hf download manga-cleaner-dev/axis-models --include "openvino/*" --local-dir ./assets
```

### Model Catalog & 3 Pack Tiers

| # | Slot ID | Role | Exact Filename | Size (`sm89`) | Minimum Pack |
| :-: | :--- | :--- | :--- | ---: | :--- |
| 1 | `lama` | Fast Cleaner | `lama_fp16.trt` | 103.38 MiB | **Pack 1** — Cleaning Set |
| 2 | `moebius_vae_encoder` | Heavy Cleaner (Encoder) | `vae_encoder.trt` | 67.85 MiB | **Pack 1** — Cleaning Set |
| 3 | `moebius_unet` | Heavy Cleaner (Denoiser) | `moebius_unet.trt` | 451.42 MiB | **Pack 1** — Cleaning Set |
| 4 | `moebius_vae_decoder` | Heavy Cleaner (Decoder) | `vae_decoder.trt` | 97.11 MiB | **Pack 1** — Cleaning Set |
| 5 | `rfdetr` | Detector (14-class) | `rfdetr_bubble_14cls_fp16.trt` | 73.45 MiB | **Pack 2** — Detecting & Cleaning |
| 6 | `hisam` | Mask Generator | `hisam_fp16.trt` | 213.89 MiB | **Pack 2** — Detecting & Cleaning |
| 7 | `patchwiper_wln` | Watermark Detector | `patchwiper_wln.trt` | 38.28 MiB | **Pack 2** — Detecting & Cleaning |
| 8 | `patchwiper_rgn` | Watermark Remover | `patchwiper_rgn.trt` | 45.50 MiB | **Pack 2** — Detecting & Cleaning |
| 9 | `ocr_encoder` | OCR & Style Encoder | `ocr_encoder.trt` | 533.77 MiB | **Pack 3** — Full Scanlation |
| 10 | `ocr_decoder` | OCR & Style Decoder | `ocr_decoder.trt` + `ocr_vocab_16384.json` | 110.58 MiB | **Pack 3** — Full Scanlation |

- **Pack 1 — Cleaning Set** (`4 models · ~720 MiB`): Manual mask painting + fast & heavy AI cleaning.
- **Pack 2 — Detecting & Cleaning Set** (`8 models · ~1.07 GiB`): Automatic bubble/SFX/watermark detection + cleaning.
- **Pack 3 — Full Scanlation Set** (`10 models + vocab · ~1.70 GiB`): Complete Translate → Detect → Clean → Auto-Typeset → Editable PSD workflow.

---

## Architecture

### End-to-End Inference & Rendering Pipeline

```mermaid
flowchart LR
    A["Input Page / Chapter<br/>(PNG · JPG · WebP)"] --> B["Stage 1: RF-DETR<br/>14-Class Detection"]
    B -->|"class 13 (Watermarks)"| PW["PatchWiper<br/>1x WLN -> 1x RGN"]
    B -->|"Text & SFX Boxes"| C["Stage 2: Hi-SAM<br/>Pixel Stroke Mask"]
    C --> D["Stage 3: Unified OCR<br/>Text + 20-Class Type + Style"]
    D -->|"SFX=Off: Prune OCR btype==8<br/>Glow/Stroke Halo Dilation"| E["Multi-Feature CIELAB<br/>3-Tier Cleaning Router"]
    E -->|"Solid Bubbles"| T0["CPU Solid<br/>(Async Thread)"]
    E -->|"Gradients & Simple Art"| T1["GPU LaMa<br/>(FP16 CUDA Graph)"]
    E -->|"Complex Art + Crossing Edges"| T2["GPU Moebius<br/>(Staged Wave Batch)"]
    PW --> M["Cleaned Page Composite"]
    T0 --> M
    T1 --> M
    T2 --> M
    D --> TR["Script-Grouped Translator<br/>(Google Translate / Manual)"]
    M --> GEO["Bubble Geometry<br/>(Watershed Split + Inscribed Ellipse)"]
    GEO --> TS["Text Shaper<br/>(Diamond / Rect DP + Arabic Kashida)"]
    TR --> TS
    TS --> EXP["Export<br/>Native 8BPS Editable PSD / PNG / JPG / WebP"]
```

### Dual Manual vs Automatic SFX Filtering

- **Manual per-stage (`Detect Masks`)**: When **Settings → Redraw → Include SFX** is off, RF-DETR's `SFX` class (`class 8`) is excluded immediately.
- **Automatic / Chapter mode (`Clean Chapter` / `Auto-Typeset`)**: RF-DETR keeps `class 8` through Hi-SAM and Unified OCR, then prunes every region where **OCR predicts `btype_id == 8` (`SFX`)** before masking, cleaning, and typesetting (taking advantage of OCR's higher classification accuracy). When **Include SFX** is on, **SFX Mode** switches between **Just Clean** and **Clean & Typeset**.

### Repository Structure

```text
axis_cleaner/
├── main.cpp                          # Entry point, legacy state migration, CLI hooks
├── axis_cleaner.h / .cpp             # Main studio window, workspace state, pipeline wiring
├── axis_cleaner.vcxproj / .filters   # Visual Studio C++20 / Qt6 project files
├── axis_cleaner.slnx                 # Visual Studio solution
├── axis_cleaner.qrc / .rc / .ico     # Embedded Qt SVG/PNG icons & Win32 app icon
├── axis_deps.template.props          # Template dependency paths (copy to axis_deps.props)
├── LICENSE.txt                       # Apache-2.0 License
├── third_party/tensorrt_rtx/include/ # Vendored TensorRT-RTX 1.8.2 C++ headers
├── assets/
│   ├── axis_cleaner.png              # Brand emblem
│   ├── icons/                        # 38 monochrome Lucide SVGs (compiled into .qrc)
│   ├── 3d/                           # Optimized 2B, Virtuous Contract & Pod 042 PBR assets
│   ├── fonts/                        # 132 curated EN/ES + authentic Arabic scanlation fonts
│   └── sm<arch>/                     # User-installed TensorRT-RTX engines (gitignored)
└── src/
    ├── core/
    │   ├── hardware/                 # DXGI/D3D12/CPUID scanner & live RAM/VRAM telemetry
    │   ├── image_ops/                # adaptive_cleaner (3-tier), bubble_geometry, cv_painter
    │   ├── input/                    # Focus-aware rebindable shortcut manager
    │   ├── network/                  # Native WinHTTP resumable Hugging Face model downloader
    │   ├── pipeline/                 # ai_backend, pipeline_manager, studio_worker, batch_worker, task_queue
    │   ├── state/                    # Thread-safe session_data + per-page cache, dual history_stack
    │   └── translation/              # WinHTTP Google Translate (script-grouped batching)
    ├── diagnostics/                  # Asynchronous session file logger (logs/axis_session_*.log)
    ├── engine/
    │   ├── trt_rtx_runtime.*         # Dynamic tensorrt_rtx_1_8.dll loader, SM probe, SHA-256 .trtcache
    │   ├── trt_rtx_backend.*         # Staged <4 GB VRAM orchestrator & 12-page LRU cache
    │   └── models/                   # rfdetr, hisam, patchwiper, ocr, lama, moebius runners
    ├── storage/                      # config_mgr (axis_studio_state.json), pure-C++ psd_exporter
    └── ui/
        ├── canvas/                   # studio_canvas, auto-hiding tool rail & HUD, 3D welcome stage
        ├── dialogs/                  # model_setup, settings, export, font_vault, about
        ├── models/                   # scanlation_doc, font_vault (multi-lang), text_shaper
        ├── panels/                   # top_command_bar, inspector, translate, redraw, typeset
        ├── theme/                    # 4 studio themes (Carbon, Slate, Graphite, Paper) & SVG loader
        └── widgets/                  # command_palette, download_banner, filmstrip_drawer, minimap_rail, phase_switcher, toasts
```

---

## Getting Started (Users)

### System Requirements

- **OS**: Windows 10 / 11 (64-bit)
- **GPU**: NVIDIA Turing (GTX 16xx / RTX 20xx) or newer with **>= 4 GB VRAM** and a recent Game Ready / Studio driver *(non-NVIDIA systems run in manual editing, translation, and PSD export mode)*
- **RAM**: 8 GB minimum (16 GB recommended for multi-page 15,000 px webtoon chapters)
- **Storage**: ~2 GB free space for the Full Scanlation model pack

### Quick Start

1. Download the latest **Axis Studio v4.1.0** portable ZIP from [Releases](https://github.com/NeTRuNNeRGLiTCH/manga-cleaner/releases) and extract it anywhere (no installer required).
2. Launch `axis_cleaner.exe`.
3. On first launch, the **Model Setup Wizard** detects your GPU architecture (`sm75_turing`, `sm86_ampere`, `sm89_ada`, or `sm120_blackwell`) and lets you choose your model pack (Pack 1 / Pack 2 / Pack 3).
4. Click **Download Models** to automatically download your hardware's exact pack from **[Hugging Face (`manga-cleaner-dev/axis-models`)](https://huggingface.co/manga-cleaner-dev/axis-models)** in the background (with live progress while you interact with the 3D stage or mini-games), or place `.trt` / `.xml`+`.bin` files manually inside `assets/<sm_folder>/` (or `assets/openvino/`) and click **Rescan**.
5. Drop a manga page or an entire chapter folder onto the welcome stage — or press **`Ctrl+O`** / **`Ctrl+Shift+O`**.

---

## Building From Source (Developers)

### Prerequisites

- **Visual Studio 2022** (or newer MSVC `v143` toolset) with the **Desktop development with C++** workload
- **Qt VS Tools** extension + **Qt 6.10.2** (MSVC 64-bit) with modules: `Core`, `Gui`, `Widgets`, `Svg`, `OpenGL`, `OpenGLWidgets`
- **CUDA Toolkit 13.3**
- **OpenCV 4.12.0** (`opencv_world4120.lib` / `opencv_world4120.dll`)
- **NVIDIA TensorRT-RTX 1.8.2** runtime DLL (`tensorrt_rtx_1_8.dll`; headers are already vendored in `third_party/tensorrt_rtx/include/`)

### Build Steps

1. **Clone the repository**:
   ```powershell
   git clone https://github.com/NeTRuNNeRGLiTCH/manga-cleaner.git
   cd manga-cleaner
   ```

2. **Register Qt 6.10.2 in Visual Studio**:
   Open `Extensions → Qt VS Tools → Qt Versions` and register your Qt 6.10.2 MSVC x64 installation under the exact name **`Qt_6.10.2`**.

3. **Configure dependency paths**:
   Copy [`axis_deps.template.props`](axis_deps.template.props) to `axis_deps.props` (gitignored) and point `AxisDepsMSVC` to your OpenCV 4.12.0 root (expects `$(AxisDepsMSVC)\opencv\build\include` and `\x64\vc16\lib\opencv_world4120.lib`) and `CUDA_PATH` to CUDA 13.3:
   ```powershell
   Copy-Item axis_deps.template.props axis_deps.props
   ```

4. **Compile (`Release | x64` or `Debug | x64`)**:
   Open `axis_cleaner.slnx` in Visual Studio and build, or run MSBuild from PowerShell:
   ```powershell
   msbuild axis_cleaner.vcxproj /p:Configuration=Release /p:Platform=x64 /m
   ```

5. **Runtime deployment layout** (for running or packaging a portable Release ZIP next to `axis_cleaner.exe`):
   - **Core DLLs**: `tensorrt_rtx_1_8.dll`, `opencv_world4120.dll`, `cudart64_13.dll`, `vcomp140.dll` (OpenMP), MSVC C++ runtime DLLs
   - **Qt 6.10.2 DLLs & Plugins**: `Qt6Core.dll`, `Qt6Gui.dll`, `Qt6Widgets.dll`, `Qt6Svg.dll`, `Qt6OpenGL.dll`, `Qt6OpenGLWidgets.dll`, `Qt6Network.dll`, `platforms/qwindows.dll`, `styles/qmodernwindowsstyle.dll`, `iconengines/qsvgicon.dll`, `imageformats/` (`qgif`, `qico`, `qjpeg`, `qsvg`), `tls/`
   - **Runtime Assets**: `assets/3d/` (all 14 `.axmesh`/`.axprop`/`.png` files including Pod 042) and `assets/fonts/` (all 132 bundled `.ttf`/`.otf` scanlation fonts)

---

## Configuration, State & CLI Tools

### Persisted Paths

| Path | Purpose |
| :--- | :--- |
| `<app_dir>\axis_studio_state.json` | Unified settings, model pack choice, Font Vault profiles, shortcuts, and last open workspace (with `.bak` backup) |
| `%LOCALAPPDATA%\AxisStudio\working_state\` | Per-page edited images and masks across chapter navigation (auto-pruned after 30 days; wiped by **Clear All**) |
| `%LOCALAPPDATA%\AxisStudio\trt_cache\<sm>\` | Content-hashed SHA-256 TensorRT-RTX JIT kernel cache (auto-invalidates when engines update) |
| `%LOCALAPPDATA%\AxisStudio\ov_cache\` | Persistent OpenVINO OpenCL GPU compiled-model disk cache (`7–33s` first-run JIT → `< 0.3s` reload) |
| `<app_dir>\logs\axis_session_*.log` | Hardware telemetry banner + session warnings/errors |

> [!NOTE]
> **Hidden Power-User / Developer Options**: In **Settings**, click the version text (`v4.1.0`) in the bottom-left sidebar **3 times** to unlock the **Advanced Options** tab (Moebius step count, deterministic seed, router variance thresholds, mask dilation radius, and JIT cache toggle).

### CLI Verification Hooks

```powershell
# Capture full UI, theme, Font Vault & 3D stage visual snapshots (optional --showcase-dir for custom pages)
.\axis_cleaner.exe --ui-snapshot <output_dir> [--showcase-dir <pages_dir>]

# Run single-page decoupled end-to-end verification (TensorRT-RTX or OpenVINO GPU/iGPU/CPU)
.\axis_cleaner.exe --e2e-test <input_image> <output_dir> [--backend trt|openvino] [--ov-device gpu|igpu|cpu] [--inpaint auto|fast|heavy]

# Benchmark an entire chapter with 100 ms DXGI peak VRAM sampling & comparison strips
.\axis_cleaner.exe --chapter-test <chapter_dir> <output_dir> [--sfx-off] [--lang en|ar|es] [--translate|--no-translate] [--backend trt|openvino] [--ov-device gpu|igpu|cpu] [--inpaint auto|fast|heavy]
```

---

## Keyboard & Mouse Shortcuts

All primary shortcuts can be rebound live inside **Settings → Shortcuts & Games** (just click any binding pill and press your new key combo):

| Action | Shortcut | Action | Shortcut |
| :--- | :--- | :--- | :--- |
| **Command Palette** | `Ctrl+K` | **Detect Masks / Clean Page** | `1` / `2` |
| **Import Image / Folder** | `Ctrl+O` / `Ctrl+Shift+O` | **Export Active Page** | `Ctrl+S` |
| **Undo / Redo Mask** | `Ctrl+Z` / `Ctrl+Q` | **Undo / Redo Clean & Paint** | `Shift+Z` / `Shift+Q` |
| **Select / Pan Tool** | `V` / `H` *(or hold `Space`)* | **Brush / Rect / Lasso / Wand** | `B` / `M` / `L` / `W` |
| **Mask / Erase / Paint Mode** | `A` / `E` / `P` | **Eyedropper / New Text Box** | `I` / `N` |
| **Brush Size / Tolerance** | `[` / `]` *(or `Alt + Right-Drag`)* | **Delete Selected Text Box** | `Delete` / `Backspace` |
| **Toggle Filmstrip / Zen Mode** | `G` / `Tab` | **Fit View / Zoom** | `Ctrl+0` / `Ctrl+Wheel` |
| **Previous / Next Page** | `PgUp` / `PgDown` | **Clear All (RAM + VRAM)** | Inspector Footer or `Ctrl+K` |

---

## Troubleshooting

<details>
<summary><b>TensorRT-RTX shows "Missing Models" or "Standby"</b></summary>

- Confirm your `.trt` files match your GPU's exact SM folder (`assets/sm75_turing/`, `sm86_ampere/`, `sm89_ada/`, or `sm120_blackwell/`) or your OpenVINO `.xml`+`.bin` files are in `assets/openvino/` (or `assets/models_openvino/`) from [`manga-cleaner-dev/axis-models`](https://huggingface.co/manga-cleaner-dev/axis-models).
- If using Pack 3 (Full Scanlation), verify `ocr_vocab_16384.json` is placed alongside `ocr_decoder.trt`.
- Ensure `tensorrt_rtx_1_8.dll` and `cudart64_13.dll` are in the same folder as `axis_cleaner.exe`, then click **Scan Models** in **Settings → Models**.

</details>

<details>
<summary><b>First AI run after installing models feels slightly slower than subsequent runs</b></summary>

- On the very first run of each `.trt` engine, TensorRT-RTX compiles GPU-optimized kernels into `%LOCALAPPDATA%\AxisStudio\trt_cache\`. Every subsequent run loads the cached kernels in milliseconds.

</details>

<details>
<summary><b>Want to free all RAM and VRAM between chapters?</b></summary>

- Click **Free VRAM** in the bottom-right inspector footer to unload resident GPU engines (`LaMa` drops from ~358 MiB back down to baseline ~94 MiB).
- Click **Clear All** right beside it to wipe all loaded chapter images, filmstrip thumbnails, undo stacks, OCR/translation clipboards, RAM caches, and VRAM in one action.

</details>

<details>
<summary><b>Fonts in exported PSDs look different or show a missing-font badge in Photoshop</b></summary>

- Axis Studio bundles 132 scanlation fonts in `assets/fonts/` for in-app rendering and embeds their exact PostScript font names inside PSD `TySh`/`Txt2` layers. To edit text layers in Adobe Photoshop using the exact same typeface without missing-font warnings, install the fonts from `assets/fonts/` into Windows (select all in `assets/fonts/` → Right-click → **Install**).

</details>

---

## Community & Support

- **Discord Community**: [Join the Axis Studio Discord Server](https://discord.gg/zcTQ9yG3rE) — English, Arabic, Spanish & International scanlation channels, model updates, feature requests, and bug reports.
- **Model Repository**: [manga-cleaner-dev/axis-models on Hugging Face](https://huggingface.co/manga-cleaner-dev/axis-models)
- **GitHub Issues & Releases**: [NeTRuNNeRGLiTCH/manga-cleaner](https://github.com/NeTRuNNeRGLiTCH/manga-cleaner)
- **License**: Distributed under the [Apache License 2.0](LICENSE.txt).
