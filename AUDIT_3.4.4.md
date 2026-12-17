# Manga Cleaner Studio 3.4.4 — code audit

## Scope

Reviewed the application source, entry point, build scripts and specifications, CI workflow, developer tools, tests, and recent Git history. The review focused on the changes around the local translation bridge, page states, localization, and Linux packaging. This report describes findings and verification for the working tree based on `42677b7`.

## Findings and corrections

### Image loading and export

- Centralized image decoding and encoding in `src/utils/image_io.py`. Filesystem reads and writes now support Unicode paths on Windows and Linux. PNG alpha is preserved, JPEG drops alpha, and 16-bit input is scaled to the application's 8-bit representation.
- Writes use a temporary file in the destination directory and replace the destination only after encoding and writing succeed. Batch failures no longer delete the destination.
- An unreadable page now clears the active canvas and receives an error state. Batch processing stops on a failed decode. Opening a new folder checks for images before clearing the project and asks before discarding the previous in-memory project.
- Batch output rejects duplicate filename stems and skips existing batch directories, preventing accidental overwrites after a counter reset or wrap.
- Photoshop batch transfer now looks for the actual `_cleaned.png` outputs. Photopea uses a separate temporary directory per application session and reports browser or missing-file failures.

### Cleaning and stitching

- Cleaning now applies generated pixels only to the selected mask, preserves untouched pixels and alpha, and covers large connected masks across multiple tiles. Overlapping tiles use the latest result. The working image remains 8-bit to reduce memory use.
- Stitcher plans output heights before allocating the current output part. It loads and aligns pages individually instead of keeping every decoded and aligned page in the block at once. Height splitting and width normalization remain available.
- Default stitch names avoid collisions after removing blocks. Duplicate names are rejected before export. Unreadable pages stop export instead of being silently skipped.
- JPEG export no longer assumes optional OpenCV chroma flags are available. The save helper was renamed to reflect that JPEG is lossy.

### Translation import and local bridge

- Replacing pending dialogue now affects only matched pages. Unmatched pages retain their existing queues. Ambiguous filename stems are reported instead of assigning dialogue to an arbitrary page.
- TXT import accepts UTF-8 files with a BOM. The disk and local bridge paths continue to use the same script parser and queue logic.
- Concurrent valid bridge requests are rejected as busy while a confirmation is open, preventing nested import prompts. The unused sender-side helpers in Cleaner's protocol module were removed. The receiver still verifies the existing protocol signature.
- The bridge acknowledges receipt before the user's final import decision. Its shared embedded HMAC key filters protocol messages and detects changes, but cannot prove the identity of a hostile local process. The protocol does not enforce the sender's application version. These limitations remain relevant to future changes across both applications.

### Platform behavior and packaging

- Writable portable installations keep their data beside the application. If a data directory is not writable, Windows uses the user's local application data directory and Linux uses `XDG_DATA_HOME` or `~/.local/share`.
- Linux uses the system UI font and a system font for the initial Typesetter selection. The help window no longer forces Segoe UI. The font list is sorted once per preference change.
- Windows retains DLL search-directory handles for the lifetime of the ONNX engine. The displayed device now reflects the providers actually initialized by the session.
- The Linux GPU specification retains cuDNN and CUDA libraries that may be loaded dynamically. Photoshop integration remains Windows-only. Photopea opens its web application and serves images through a loopback-only local server.

### Maintainability and dead code

- Reviewed references to application helpers, Qt overrides and callbacks, worker entry points, and developer scripts. Removed unused protocol sender helpers and superseded image conversion paths. Framework hooks and documented release tools remain in place.
- Split tiled inference from mask traversal and replaced the all-images stitching helpers with single-page alignment and output planning. Shared image I/O removes repeated conversion and error-handling logic.
- Kept existing module boundaries and UI event handlers in place where moving them would change behavior or increase regression risk. `main_window.py` remains a large controller and can be decomposed further with UI-level coverage.

## Verification

- Compiled 50 Python and PyInstaller specification files with Python 3.12 on Windows.
- Ran 37 unit tests successfully, including new regression coverage for Unicode image paths, 16-bit input, failed encoding, tiled mask coverage, stitching dimensions, dialogue routing and replacement, and bridge validation.
- Ran the release localization checker. All eight secondary catalogs reported zero errors and warnings.
- Started the Qt interface offscreen and switched through Typesetter, Stitcher, and Translator workspaces.
- Checked the working diff for whitespace errors with `git diff --check`.

## Remaining verification and limitations

- No native Linux runtime or packaged Windows/Linux builds were available for this audit. Linux filesystem permissions, Qt plugins, CUDA/cuDNN loading, and packaged startup still require testing on the target systems.
- Real ONNX models, GPU inference, Photoshop COM, Photopea browser loading, and the two applications communicating together were not exercised end to end. The cleaning tests use a substitute inference engine.
- Stitcher still needs memory for one full output part and its encoded bytes. Very large unsplit outputs can exceed RAM or codec dimension limits. The height guard reduces this risk.
- Project reset can still wait for the background model flush. The main controller and translator UI retain substantial responsibilities. Further extraction should be guided by interaction tests.
- The bridge uses session-only replay tracking and an embedded shared key. Strong local sender authentication and final acceptance reporting would require coordinated protocol changes in both applications.
