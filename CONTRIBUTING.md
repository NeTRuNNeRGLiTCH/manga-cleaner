# Contributing to Manga Cleaner Studio

Thank you for your interest in contributing to **Manga Cleaner Studio**! We welcome bug fixes, performance optimizations, AI pipeline improvements, and localization audits from the developer and scanlation communities.

---

## 📜 Licensing Notice (Apache 2.0)

Starting with **v3.3.2**, Manga Cleaner Studio transitioned from the **MIT License** to the **Apache License 2.0** (releases prior to v3.3.2 remain under the MIT License).

By submitting a Pull Request, you agree that your contributions will be licensed under the Apache 2.0 terms:

* **Patent Grant:** Express grant of patent rights from contributors to users.
* **Open Source Continuity:** Ensures the core restoration suite remains free and accessible while protecting contributors against patent claims.
* **State Changes:** Any modified files must carry prominent notices stating that you changed the files.

---

## 🗂️ Project Architecture & Directory Structure

Manga Cleaner Studio separates GUI rendering, image/AI workers, and shared utilities into distinct modules:

```text
manga-cleaner/
├── assets/                         # Application icons and bundled UI SVG assets
├── .github/
│   └── workflows/
│       └── build.yml               # Validates locale approvals before release builds
├── locales/                        # Language JSON catalogs and index (see TRANSLATION.md)
├── src/
│   ├── backend/                    # Image processing, AI, batch, and export logic
│   │   ├── ai_manager.py           # AI model inference and cleanup
│   │   ├── batch_engine.py         # Batch job setup and processing queue
│   │   ├── model_manager.py        # AI model locations and Hugging Face downloads
│   │   ├── onnx_engine.py          # ONNX runtime setup and inference helpers
│   │   ├── photopea.py             # Photopea integration
│   │   ├── photoshop.py            # Adobe Photoshop integration
│   │   ├── processor.py            # Image processing pipeline
│   │   ├── stitcher.py             # Lossless vertical page stitching
│   │   ├── translator.py           # Translation script parsing, local bridge, and sync
│   │   └── workers.py              # Background QThread processing workers
│   ├── frontend/                   # PySide6 windows, widgets, canvas, and styles
│   │   ├── batch_setup_dialog.py   # Batch scan and export card dialogs
│   │   ├── canvas.py               # Image canvas and interactive text gizmos
│   │   ├── help_system.py          # In-app help window, state legend, and guides
│   │   ├── main_window.py          # Main application window and controller
│   │   ├── model_manager_dialog.py # Model information and download UI
│   │   ├── project_reset.py        # Project reset and session cleanup controller
│   │   ├── styles.qss              # Obsidian Dark Theme stylesheet
│   │   ├── typesetter_panel.py     # Typesetting controls and dialogue queue
│   │   └── widgets.py              # Shared custom UI widgets
│   └── utils/                      # Configuration, localization, paths, and logging
│       ├── config.py               # Application constants and settings
│       ├── history.py              # Context-aware undo and redo history
│       ├── i18n.py                 # Single-catalog loader and verification checks
│       ├── logger.py               # Application logging
│       ├── paths.py                # Runtime and resource path handling
│       └── system_info.py          # System and hardware monitoring
├── tests/
│   └── test_i18n.py                # Catalog loading, approval, and fingerprint tests
├── tools/                          # Localization extraction, migration, and validation
│   ├── check_locales.py            # Compare, complete, approve, and release-check catalogs
│   ├── extract_strings.py          # Find visible strings in the source
│   ├── fix_leftovers.py            # Apply reviewed one-time migration fixes
│   └── migrate_to_tr.py            # Migrate visible text to translation calls
├── .gitignore                      # Excluded local, generated, and runtime files
├── build.py                        # Interactive native-platform PyInstaller target selector
├── build.sh                        # Linux CPU/GPU build setup and launcher
├── CONTRIBUTING.md                 # Development, architecture, and build guidelines
├── DEVELOPMENT_NOTES.md            # Performance and maintenance review follow-ups
├── LICENSE                         # Apache 2.0 license
├── main.py                         # Application entry point
├── MangaCleaner_CPU.spec           # Windows CPU PyInstaller build
├── MangaCleaner_CPU_clean.spec     # Minimal Windows CPU PyInstaller build
├── MangaCleaner_CPU_linux.spec     # Linux CPU PyInstaller build
├── MangaCleaner_GPU.spec           # Windows GPU PyInstaller build
├── MangaCleaner_GPU_linux.spec     # Linux GPU PyInstaller build
├── README.md                       # Project overview and user quickstart
├── requirements.txt                # Windows and general Python dependencies
├── requirements_linux.txt          # Linux Python dependencies
└── TRANSLATION.md                  # Localization and catalog workflow

```

Runtime data (`cache/`, `models/`, `translations/`), build outputs (`build/`, `dist/`), and processed images are generated or downloaded separately and excluded from version control.

---

## 🛠️ Development Environment Setup

1. **Fork the repository** on GitHub and clone your fork locally:
```bash
git clone https://github.com/YOUR-USERNAME/manga-cleaner.git
cd manga-cleaner

```


2. **Create and activate a virtual environment** (Python 3.10–3.12):
```bash
# Windows
python -m venv venv
.\venv\Scripts\activate

# Linux / macOS
python3 -m venv venv
source venv/bin/activate

```


3. **Install runtime dependencies:**
```bash
# Windows / Default CPU
pip install -r requirements.txt

# Linux (including NVIDIA GPU support)
pip install -r requirements_linux.txt

```


4. **Launch and fetch AI models:**
```bash
python main.py

```


On first launch, use the model setup prompt (or open **AI Models** in the top toolbar) to download the required ONNX models from Hugging Face into `models/`.

---

## ⚙️ Building Standalone Executables (PyInstaller)

Builds must be compiled natively on the target operating system (Windows targets on Windows; Linux targets on Linux, containers, or VMs). PyInstaller does not cross-compile between platforms.

`build.py` automatically checks the active Python environment for PyInstaller and installs the pinned version (`6.18.0`) via `pip` if missing (requires internet access; PyInstaller is not added to runtime requirements).

### Linux Builds (`build.sh`)

Install the required system libraries first (Debian/Ubuntu example):

```bash
sudo apt-get install python3.12-venv libgl1 libglib2.0-0 libegl1 libxkbcommon-x11-0 libdbus-1-3

```

Run the interactive CPU/GPU selector, or pass a target directly:

```bash
bash build.sh
bash build.sh cpu
bash build.sh gpu
bash build.sh all

```

`build.sh` creates isolated Python 3.12 environments under `build/`, installs `requirements_linux.txt` and PyInstaller, and invokes `build.py`. To specify a custom interpreter path, set `PYTHON` (e.g., `PYTHON=python3.12 bash build.sh cpu`).

### Windows GPU Prerequisites

Before building the Windows GPU target, install the CUDA 12 runtime DLL packages in your build environment:

```powershell
python -m pip install nvidia-cuda-runtime-cu12 nvidia-cudnn-cu12 nvidia-cublas-cu12 nvidia-cufft-cu12 nvidia-curand-cu12

```

### Target Selector (`build.py`)

Run the interactive target selector or pass CLI flags directly:

```bash
python build.py
python build.py --list
python build.py --target windows-cpu-clean
python build.py --all --yes

```

* **Available Target IDs:** `windows-cpu`, `windows-cpu-clean`, `windows-gpu`, `linux-cpu`, and `linux-gpu` (only targets matching the host OS are shown).
* **Flags:** `--all` builds every target supported on the current OS; `--yes` overwrites existing outputs without prompting.
* **Isolation & Weights:** Each target uses its dedicated `.spec` file and outputs to separate `build/<target>/` and `dist/<target>/` directories. ONNX model weights are downloaded at runtime and must never be bundled into `dist/`.

---

## 📐 Coding Standards & Guidelines

### 1. Separation of Concerns

* **`src/frontend/`**: PySide6 GUI views, canvas rendering, transform gizmos, and widgets. Keep heavy image/AI computation out of the GUI thread.
* **`src/backend/`**: File parsers, AI inference workers (`QThread`), export pipelines, local bridge handlers, and external editor integrations.
* **`src/utils/`**: Configuration, path resolution, logging, i18n verification, and undo/redo history.

### 2. Path Resolution & Cache Isolation

* Always resolve runtime directories through `src.utils.paths.Paths` (`Paths.CACHE`, `Paths.TRANSLATIONS`, `Paths.MODELS`, etc.). **Never hardcode relative paths** like `./cache` or write inside `_internal/`.
* **Shared Ecosystem Isolation:** Manga Cleaner Studio shares data directories with its sibling app (**Manga Translate Studio**). All JSON state/cache files created by Cleaner must use the `MC_` prefix (e.g., `MC_settings.json`, `MC_font_presets.json`, `MC_bridge_settings.json`) to prevent file collisions.

### 3. Unicode Compatibility

* Enforce **NFC normalization** (`unicodedata.normalize("NFC", text)`) when handling image filenames, script headers, or dialogue strings to prevent cross-platform mismatches across Windows, Linux, and macOS.

### 4. UI Localization Workflow

All user-visible strings must go through the localization system—never hardcode UI labels, tooltips, dialogs, or user-facing console `print()` messages.

1. **Edit `en.json` Only:** Add new keys and English source strings exclusively to `locales/en.json`. (If `en.json` is missing at startup, the app displays a critical warning.)
2. **Use Stable Keys & Named Placeholders:** Call `tr("area.key")` for static labels and `tr("area.saved_to", path=path)` for dynamic values. Keep internal IDs, file formats, and enum values separate from display text using `tr_label()` or `QComboBox` item data (`addItem(label, stable_id)` / `currentData()`).
3. **Sync & Approve Catalogs:** Any edit to `en.json` invalidates existing secondary-catalog fingerprints. Before committing or building a release, run:
```bash
python tools/check_locales.py --approve
python tools/check_locales.py --release

```


4. **New Languages & Audits:** Refer to [`TRANSLATION.md`](TRANSLATION.md) for catalog structure, reusable LLM translation prompts, and human linguistic audit rules.

### 5. Code Quality

* Keep internal code comments, docstrings, and commit messages in **English**.
* Remove temporary debug `print()` calls before opening a PR; use `src.utils.logger` for runtime diagnostics.

---

## 🌿 Git Workflow & Pull Requests

1. **Check the target branch:** Do not assume `main` is the active development branch for every release line. Check the repository's current default/development branch before branching, and never push directly to protected branches.
2. **Create a descriptive feature branch:**
* `feat/<feature-name>` — New workspaces, UI tools, or pipeline capabilities.
* `fix/<bug-description>` — Bug fixes and stability patches.
* `refactor/<module>` — Performance improvements and code cleanup.


```bash
git checkout YOUR-TARGET-BRANCH
git pull upstream YOUR-TARGET-BRANCH
git checkout -b fix/text-gizmo-sensitivity

```


3. **Commit and push:**
```bash
git commit -m "fix(canvas): stabilize text transform gizmo center and sensitivity"
git push -u origin fix/text-gizmo-sensitivity

```


4. **Open a Pull Request:**
* Target the upstream development branch.
* Describe the problem solved, outline your testing steps (including checking at least one translated locale alongside English if UI text changed), and attach screenshots or recordings for visual changes.



---

## 💬 Community & Issues

Have a bug report, workflow suggestion, or question about upcoming milestones? Open an **Issue** on GitHub. For translation contributions and catalog audits, see [`TRANSLATION.md`](TRANSLATION.md).
