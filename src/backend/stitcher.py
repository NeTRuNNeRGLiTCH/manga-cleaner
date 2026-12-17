import os
import re
import cv2
import numpy as np
from PySide6.QtWidgets import (QWidget, QVBoxLayout, QHBoxLayout, QLabel, 
                             QPushButton, QFrame, QComboBox, QSpinBox, 
                             QListWidget, QListWidgetItem, QFileDialog, 
                             QMessageBox, QCheckBox, QProgressDialog,
                             QInputDialog, QLineEdit)
from PySide6.QtCore import Qt, QCoreApplication
from src.utils.config import Config
from src.utils.logger import logger
from src.utils.i18n import tr
from src.utils.image_io import read_rgb_image, write_rgb_image


def _natural_sort_key(path: str) -> list:
    """
    Splits a filename into text and integer chunks so '2.jpg' comes before '10.jpg' and '100.jpg'.
    """
    basename = os.path.basename(path)
    return [int(part) if part.isdigit() else part.lower() for part in re.split(r"(\d+)", basename)]


#/////////////////////////////////#
#     LOSSLESS STITCH ENGINE      #
#/////////////////////////////////#

class StitchEngine:
    """Handles vertical image concatenation without seams or quality loss."""

    @staticmethod
    def align_image(image: np.ndarray, target_w: int, target_c: int) -> np.ndarray:
        """Match one page to the block's width and channel count."""
        if image.shape[2] == 3 and target_c == 4:
            image = cv2.cvtColor(image, cv2.COLOR_RGB2RGBA)
        height, width = image.shape[:2]
        if width != target_w:
            height = max(1, int(round(height * target_w / float(width))))
            image = cv2.resize(image, (target_w, height), interpolation=cv2.INTER_LANCZOS4)
        return image

    @staticmethod
    def plan_parts(pages: list, target_w: int, max_height: int) -> list:
        """Group (path, height, width, channels) metadata by scaled height."""
        parts, current, height = [], [], 0
        for path, page_h, page_w, _ in pages:
            scaled_h = max(1, int(round(page_h * target_w / float(page_w))))
            if current and max_height > 0 and height + scaled_h > max_height:
                parts.append(current)
                current, height = [], 0
            current.append((path, scaled_h))
            height += scaled_h
        if current:
            parts.append(current)
        return parts

    @staticmethod
    def save_image(stitched_rgb: np.ndarray, out_path: str, fmt: str) -> bool:
        """Save a stitched image using the selected format and quality settings."""
        fmt = fmt.lower()
        if fmt in ("jpg", "jpeg"):
            params = [int(cv2.IMWRITE_JPEG_QUALITY), 100]
            if hasattr(cv2, "IMWRITE_JPEG_SAMPLING_FACTOR") and hasattr(cv2, "IMWRITE_JPEG_SAMPLING_FACTOR_444"):
                params.extend([
                    int(cv2.IMWRITE_JPEG_SAMPLING_FACTOR),
                    int(cv2.IMWRITE_JPEG_SAMPLING_FACTOR_444),
                ])
        else:
            params = [int(cv2.IMWRITE_PNG_COMPRESSION), 3]
        write_rgb_image(out_path, stitched_rgb, params)
        return True


#/////////////////////////////////#
#     STITCHER UI WORKSPACE       #
#/////////////////////////////////#

class StitcherPanel(QWidget):
    """Self-contained UI workspace for the STITCHER category."""

    def __init__(self, main_window):
        super().__init__()
        self.mw = main_window
        # Each block is a dict: {"name": "stitched_001", "paths": [path1, path2, ...]}
        self.stitch_blocks = []
        self.init_ui()

    def init_ui(self):
        lay = QVBoxLayout(self)
        lay.setContentsMargins(4, 6, 4, 4)
        lay.setSpacing(6)

        title = QLabel(tr("stitcher.lossless_image_stitcher"))
        title.setStyleSheet(f"color: {Config.COLOR_ACCENT}; font-size: 11px; font-weight: bold;")
        lay.addWidget(title)

        # --- GROUPING MODE ---
        lbl_mode = QLabel(tr("stitcher.1_grouping_block_builder"))
        lbl_mode.setStyleSheet(f"color: {Config.COLOR_TEXT_DIM}; font-size: 9px; font-weight: bold;")
        lay.addWidget(lbl_mode)

        self.chk_natural_sort = QCheckBox(tr("stitcher.natural_numeric_sort_1_2_10"))
        self.chk_natural_sort.setChecked(True)
        self.chk_natural_sort.setToolTip(
            tr("stitcher.automatically_orders_files_numerically_e")
        )
        self.chk_natural_sort.setStyleSheet(f"color: {Config.COLOR_TEXT}; font-size: 10px;")
        self.chk_natural_sort.toggled.connect(self.refresh_file_combos)
        lay.addWidget(self.chk_natural_sort)

        self.mode_combo = QComboBox()
        self.mode_combo.addItems([
            tr("stitcher.manual_blocks_by_filename_checked"),
            tr("stitcher.auto_pages_per_output_file"),
            tr("stitcher.auto_fit_to_max_file_count")
        ])
        self.mode_combo.setStyleSheet(f"background: {Config.COLOR_BG}; border: 1px solid #2a2a32; padding: 4px; font-size: 11px;")
        self.mode_combo.currentIndexChanged.connect(self.on_mode_changed)
        lay.addWidget(self.mode_combo)

        # Dynamic Controls Frame
        self.ctrl_frame = QFrame()
        ctrl_lay = QVBoxLayout(self.ctrl_frame)
        ctrl_lay.setContentsMargins(0, 2, 0, 2)
        ctrl_lay.setSpacing(4)

        # File Selectors (From File -> To File)
        self.manual_row = QWidget()
        m_lay = QVBoxLayout(self.manual_row)
        m_lay.setContentsMargins(0, 0, 0, 0)
        m_lay.setSpacing(4)

        row_from = QHBoxLayout()
        lbl_from = QLabel(tr("stitcher.from"))
        lbl_from.setStyleSheet(f"color: {Config.COLOR_TEXT_DIM}; font-size: 10px;")
        self.combo_from = QComboBox()
        self.combo_from.setMaxVisibleItems(12)
        self.combo_from.setStyleSheet(f"background: {Config.COLOR_BG}; border: 1px solid #2a2a32; padding: 3px; font-size: 11px;")
        row_from.addWidget(lbl_from)
        row_from.addWidget(self.combo_from, 1)

        row_to = QHBoxLayout()
        lbl_to = QLabel(tr("stitcher.to"))
        lbl_to.setStyleSheet(f"color: {Config.COLOR_TEXT_DIM}; font-size: 10px;")
        self.combo_to = QComboBox()
        self.combo_to.setMaxVisibleItems(12)
        self.combo_to.setStyleSheet(f"background: {Config.COLOR_BG}; border: 1px solid #2a2a32; padding: 3px; font-size: 11px;")
        row_to.addWidget(lbl_to)
        row_to.addWidget(self.combo_to, 1)

        # Keep the localized range labels aligned without clipping longer translations.
        range_label_width = max(lbl_from.sizeHint().width(), lbl_to.sizeHint().width()) + 6
        lbl_from.setFixedWidth(range_label_width)
        lbl_to.setFixedWidth(range_label_width)

        m_lay.addLayout(row_from)
        m_lay.addLayout(row_to)
        ctrl_lay.addWidget(self.manual_row)

        self.btn_add_range = QPushButton(tr("stitcher.add_file_range_from_to"))
        self.btn_add_range.setToolTip(tr("stitcher.groups_all_files_between_from_and"))
        self.btn_add_range.clicked.connect(self.add_range_as_block)
        ctrl_lay.addWidget(self.btn_add_range)

        self.btn_add_checked = QPushButton(tr("stitcher.add_checked_files_as_block"))
        self.btn_add_checked.setToolTip(tr("stitcher.groups_all_currently_checked_files_in"))
        self.btn_add_checked.clicked.connect(self.add_checked_as_block)
        ctrl_lay.addWidget(self.btn_add_checked)

        # Row for Auto Modes (Pages per Strip OR Max Target Files)
        self.auto_row = QWidget()
        a_lay = QHBoxLayout(self.auto_row)
        a_lay.setContentsMargins(0, 0, 0, 0)
        self.lbl_auto_param = QLabel(tr("stitcher.pages_per_file"))
        self.lbl_auto_param.setStyleSheet(f"color: {Config.COLOR_TEXT_DIM}; font-size: 10px;")
        self.spin_auto_val = QSpinBox()
        self.spin_auto_val.setRange(2, 9999)
        self.spin_auto_val.setValue(5)
        a_lay.addWidget(self.lbl_auto_param)
        a_lay.addWidget(self.spin_auto_val, 1)
        ctrl_lay.addWidget(self.auto_row)

        self.btn_auto_gen = QPushButton(tr("stitcher.auto_generate_blocks"))
        self.btn_auto_gen.setObjectName("ActionBtn")
        self.btn_auto_gen.clicked.connect(self.auto_generate_blocks)
        ctrl_lay.addWidget(self.btn_auto_gen)

        lay.addWidget(self.ctrl_frame)

        # --- QUEUE LIST OF STITCH BLOCKS ---
        self.lbl_queue = QLabel(tr("stitcher.2_stitch_queue_0_files_double"))
        self.lbl_queue.setStyleSheet(f"color: {Config.COLOR_TEXT_DIM}; font-size: 9px; font-weight: bold; margin-top: 4px;")
        lay.addWidget(self.lbl_queue)

        self.block_list = QListWidget()
        self.block_list.setMinimumHeight(120)
        self.block_list.setStyleSheet(f"background: {Config.COLOR_BG}; border: 1px solid #2a2a32; font-size: 11px;")
        self.block_list.itemDoubleClicked.connect(self.rename_selected_block)
        lay.addWidget(self.block_list, 1)

        row_q_btns = QHBoxLayout()
        btn_ren = QPushButton(tr("stitcher.rename"))
        btn_ren.setToolTip(tr("stitcher.set_custom_output_filename_for_the"))
        btn_ren.clicked.connect(self.rename_selected_block)
        btn_rem = QPushButton(tr("stitcher.remove"))
        btn_rem.clicked.connect(self.remove_selected_block)
        btn_clr = QPushButton(tr("stitcher.clear"))
        btn_clr.clicked.connect(self.clear_blocks)
        row_q_btns.addWidget(btn_ren, 1)
        row_q_btns.addWidget(btn_rem, 1)
        row_q_btns.addWidget(btn_clr, 1)
        lay.addLayout(row_q_btns)

        # --- EXPORT & HEIGHT GUARD SETTINGS ---
        lbl_exp = QLabel(tr("stitcher.3_output_height_guard"))
        lbl_exp.setStyleSheet(f"color: {Config.COLOR_TEXT_DIM}; font-size: 9px; font-weight: bold; margin-top: 4px;")
        lay.addWidget(lbl_exp)

        self.chk_height_guard = QCheckBox(tr("stitcher.split_if_height_exceeds_limit"))
        self.chk_height_guard.setStyleSheet(f"color: {Config.COLOR_TEXT}; font-size: 10px;")
        self.chk_height_guard.setChecked(False)
        lay.addWidget(self.chk_height_guard)

        row_h = QHBoxLayout()
        lbl_max_h = QLabel(tr("stitcher.max_height"))
        lbl_max_h.setStyleSheet(f"color: {Config.COLOR_TEXT_DIM}; font-size: 10px;")
        self.spin_max_h = QSpinBox()
        self.spin_max_h.setRange(512, 4096)
        self.spin_max_h.setSingleStep(512)
        self.spin_max_h.setSuffix(" px")
        self.spin_max_h.setValue(2048)
        btn_sync_tile = QPushButton("↻")
        btn_sync_tile.setAccessibleName(tr("stitcher.sync_tile"))
        btn_sync_tile.setToolTip(tr("stitcher.sync_max_height_with_current_max"))
        btn_sync_tile.setFixedWidth(32)
        btn_sync_tile.clicked.connect(self.sync_height_from_tile_slider)
        row_h.addWidget(lbl_max_h)
        row_h.addWidget(self.spin_max_h, 1)
        row_h.addWidget(btn_sync_tile)
        lay.addLayout(row_h)

        row_fmt = QHBoxLayout()
        lbl_f = QLabel(tr("stitcher.format"))
        lbl_f.setStyleSheet(f"color: {Config.COLOR_TEXT_DIM}; font-size: 10px;")
        self.fmt_combo = QComboBox()
        self.fmt_combo.addItem(tr("stitcher.png_100_lossless"), "png")
        self.fmt_combo.addItem(tr("stitcher.jpg_100_quality_4_4_4"), "jpg")
        self.fmt_combo.setStyleSheet(f"background: {Config.COLOR_BG}; border: 1px solid #2a2a32; padding: 4px; font-size: 11px;")
        row_fmt.addWidget(lbl_f)
        row_fmt.addWidget(self.fmt_combo, 1)
        lay.addLayout(row_fmt)

        # Use '&&' so Qt displays literal '&' instead of an underline shortcut
        self.btn_execute_stitch = QPushButton(tr("stitcher.execute_stitch_export"))
        self.btn_execute_stitch.setObjectName("PrimaryBtn")
        self.btn_execute_stitch.setFixedHeight(42)
        self.btn_execute_stitch.clicked.connect(self.execute_stitch_export)
        lay.addWidget(self.btn_execute_stitch)

        self.on_mode_changed(0)

    def showEvent(self, event):
        """Automatically refreshes the filename dropdowns whenever the user opens the STITCHER tab."""
        super().showEvent(event)
        self.refresh_file_combos()

    def sync_height_from_tile_slider(self):
        tile_px = self.mw.t_slider.slider.value() * 512
        self.spin_max_h.setValue(max(512, min(4096, tile_px)))
        self.chk_height_guard.setChecked(True)

    def on_mode_changed(self, idx):
        is_manual = (idx == 0)
        self.manual_row.setVisible(is_manual)
        self.btn_add_checked.setVisible(is_manual)
        self.btn_add_range.setVisible(is_manual)
        self.auto_row.setVisible(not is_manual)
        self.btn_auto_gen.setVisible(not is_manual)

        if idx == 1:
            self.lbl_auto_param.setText(tr("stitcher.pages_per_file"))
            self.spin_auto_val.setRange(2, 500)
            self.spin_auto_val.setValue(5)
        elif idx == 2:
            self.lbl_auto_param.setText(tr("stitcher.max_output_files"))
            self.spin_auto_val.setRange(1, 5000)
            self.spin_auto_val.setValue(100)

    def _get_ordered_project_paths(self) -> list:
        paths = [self.mw.file_list.item(i).data(Qt.UserRole) for i in range(self.mw.file_list.count())]
        if self.chk_natural_sort.isChecked():
            paths = sorted(paths, key=_natural_sort_key)
        return paths

    def refresh_file_combos(self):
        paths = self._get_ordered_project_paths()
        prev_from = self.combo_from.currentData(Qt.UserRole)
        prev_to = self.combo_to.currentData(Qt.UserRole)

        self.combo_from.blockSignals(True)
        self.combo_to.blockSignals(True)
        self.combo_from.clear()
        self.combo_to.clear()

        for idx, p in enumerate(paths, start=1):
            label = f"{idx:03d}. {os.path.basename(p)}"
            self.combo_from.addItem(label, p)
            self.combo_to.addItem(label, p)

        if paths:
            from_idx = self.combo_from.findData(prev_from, Qt.UserRole)
            to_idx = self.combo_to.findData(prev_to, Qt.UserRole)
            self.combo_from.setCurrentIndex(max(0, from_idx))
            if to_idx >= 0:
                self.combo_to.setCurrentIndex(to_idx)
            else:
                self.combo_to.setCurrentIndex(min(len(paths) - 1, 9))

        self.combo_from.blockSignals(False)
        self.combo_to.blockSignals(False)

    def _next_default_block_name(self) -> str:
        used = {block["name"].casefold() for block in self.stitch_blocks}
        index = 1
        while f"stitched_{index:03d}".casefold() in used:
            index += 1
        return f"stitched_{index:03d}"

    def _refresh_queue_ui(self):
        self.block_list.clear()
        total_outputs = len(self.stitch_blocks)
        self.lbl_queue.setText(tr("stitcher.2_stitch_queue_total_outputs_files", total_outputs=total_outputs))

        for block in self.stitch_blocks:
            out_name = block["name"]
            paths = block["paths"]
            names = [os.path.basename(p) for p in paths]
            if len(names) == 1:
                desc = tr("stitcher.one_page_desc", name=names[0])
            else:
                desc = tr("stitcher.page_range_desc", first=names[0], last=names[-1], count=len(names))
            item = QListWidgetItem(f"{out_name}  ⟵  [{desc}]")
            item.setToolTip(tr("stitcher.double_click_to_set_a_custom"))
            self.block_list.addItem(item)

    def add_checked_as_block(self):
        checked_paths = []
        for i in range(self.mw.file_list.count()):
            it = self.mw.file_list.item(i)
            if it.checkState() == Qt.Checked:
                checked_paths.append(it.data(Qt.UserRole))
                it.setCheckState(Qt.Unchecked)

        if not checked_paths:
            QMessageBox.information(
                self, tr("stitcher.no_checked_pages"),
                tr("stitcher.check_the_pages_you_want_to")
            )
            return

        if self.chk_natural_sort.isChecked():
            checked_paths = sorted(checked_paths, key=_natural_sort_key)

        self.mw.chk_all.blockSignals(True)
        self.mw.chk_all.setChecked(False)
        self.mw.chk_all.blockSignals(False)

        self.stitch_blocks.append({
            "name": self._next_default_block_name(),
            "paths": checked_paths
        })
        self._refresh_queue_ui()

    def add_range_as_block(self):
        all_paths = self._get_ordered_project_paths()
        if not all_paths:
            QMessageBox.information(self, tr("stitcher.empty_project"), tr("stitcher.import_a_folder_of_images_first"))
            return

        if self.combo_from.count() != len(all_paths):
            self.refresh_file_combos()

        start_idx = self.combo_from.currentIndex()
        end_idx = self.combo_to.currentIndex()

        if start_idx < 0 or end_idx < 0 or start_idx > end_idx:
            QMessageBox.warning(
                self, tr("stitcher.invalid_file_range"),
                tr("stitcher.please_select_a_from_file_that")
            )
            return

        block_paths = all_paths[start_idx:end_idx + 1]
        self.stitch_blocks.append({
            "name": self._next_default_block_name(),
            "paths": block_paths
        })
        self._refresh_queue_ui()

        # Advance file dropdowns conveniently for the next block!
        span = max(1, (end_idx - start_idx) + 1)
        next_start = end_idx + 1
        if next_start < len(all_paths):
            self.combo_from.setCurrentIndex(next_start)
            self.combo_to.setCurrentIndex(min(len(all_paths) - 1, next_start + span - 1))

    def auto_generate_blocks(self):
        all_paths = self._get_ordered_project_paths()
        total = len(all_paths)
        if total == 0:
            QMessageBox.information(self, tr("stitcher.empty_project"), tr("stitcher.import_a_folder_of_images_first"))
            return

        self.stitch_blocks.clear()
        mode_idx = self.mode_combo.currentIndex()
        val = self.spin_auto_val.value()

        if mode_idx == 1:
            # Fixed N pages per output file
            chunk_size = max(1, val)
            for i in range(0, total, chunk_size):
                self.stitch_blocks.append({
                    "name": self._next_default_block_name(),
                    "paths": all_paths[i:i + chunk_size]
                })

        elif mode_idx == 2:
            # Fit total pages into at most `val` output files (e.g. 150 pages -> 100 files)
            target_files = max(1, min(total, val))
            base_size = total // target_files
            remainder = total % target_files
            idx = 0
            for i in range(target_files):
                step = base_size + (1 if i < remainder else 0)
                self.stitch_blocks.append({
                    "name": self._next_default_block_name(),
                    "paths": all_paths[idx:idx + step]
                })
                idx += step

        self._refresh_queue_ui()

    def rename_selected_block(self):
        row = self.block_list.currentRow()
        if not (0 <= row < len(self.stitch_blocks)):
            return

        curr_name = self.stitch_blocks[row]["name"]
        new_name, ok = QInputDialog.getText(
            self,
            tr("stitcher.rename_stitched_output_file"),
            tr("stitcher.enter_custom_output_filename_without_ext"),
            QLineEdit.Normal,
            curr_name
        )
        if ok and new_name.strip():
            # Sanitize illegal filename characters
            clean_name = re.sub(r'[\\/*?:"<>|]', "_", new_name.strip())
            clean_name = os.path.splitext(clean_name)[0] or curr_name
            self.stitch_blocks[row]["name"] = clean_name
            self._refresh_queue_ui()
            self.block_list.setCurrentRow(row)

    def remove_selected_block(self):
        row = self.block_list.currentRow()
        if 0 <= row < len(self.stitch_blocks):
            self.stitch_blocks.pop(row)
            self._refresh_queue_ui()

    def clear_blocks(self):
        self.stitch_blocks.clear()
        self._refresh_queue_ui()
        self.refresh_file_combos()

    def _load_or_get_session_image(self, path: str) -> np.ndarray:
        """
        Fetches the latest cleaned + typesetted image from Studio RAM if modified/loaded,
        or decodes it losslessly from disk if untouched.
        """
        if path == self.mw.current_img_path and self.mw.canvas.cv_img is not None:
            return self.mw.canvas.get_composited_image()

        if path in self.mw.image_sessions:
            return self.mw._get_final_img_for_path(path)

        return read_rgb_image(path)

    def execute_stitch_export(self):
        if not self.stitch_blocks:
            QMessageBox.information(
                self,
                tr("stitcher.queue_empty"),
                tr("stitcher.add_at_least_one_block_to")
            )
            return

        # Warn if any page inside the queued blocks still has unplaced [ + ] dialogues
        all_target_paths = [p for block in self.stitch_blocks for p in block["paths"]]
        if hasattr(self.mw, "_confirm_unplaced_texts") and not self.mw._confirm_unplaced_texts(all_target_paths):
            return

        # Save current active canvas session first so latest edits/texts are included
        if self.mw.current_img_path and self.mw.canvas.cv_img is not None:
            self.mw.image_sessions[self.mw.current_img_path] = {
                "img": self.mw.canvas.cv_img.copy(),
                "mask": self.mw.canvas.mask.copy(),
                "history": self.mw.history,
                "texts": self.mw.canvas.get_texts_data()
            }

        out_dir = QFileDialog.getExistingDirectory(self, tr("stitcher.select_output_folder_for_stitched_images"))
        if not out_dir:
            return

        fmt = self.fmt_combo.currentData()
        max_h = self.spin_max_h.value() if self.chk_height_guard.isChecked() else 0

        progress = QProgressDialog(tr("stitcher.stitching_blocks_losslessly"), tr("common.cancel"), 0, len(self.stitch_blocks), self)
        progress.setWindowTitle(tr("stitcher.lossless_stitcher"))
        progress.setWindowModality(Qt.WindowModal)
        progress.setMinimumDuration(0)

        saved_count = 0
        names = [block["name"].casefold() for block in self.stitch_blocks]
        if len(names) != len(set(names)):
            QMessageBox.warning(self, tr("stitcher.stitcher_error"),
                                tr("stitcher.an_error_occurred_while_stitching_e", e="Duplicate output names."))
            return

        try:
            for b_idx, block in enumerate(self.stitch_blocks):
                progress.setValue(b_idx)
                QCoreApplication.processEvents()
                if progress.wasCanceled():
                    break

                base_name = block["name"]
                block_paths = block["paths"]

                pages = []
                for p in block_paths:
                    img = self._load_or_get_session_image(p)
                    if img is None:
                        raise OSError(f"Could not read image: {p}")
                    pages.append((p, img.shape[0], img.shape[1], img.shape[2]))
                    del img

                if not pages:
                    continue

                target_w = max(page[2] for page in pages)
                target_c = max(page[3] for page in pages)
                parts = StitchEngine.plan_parts(pages, target_w, max_h)
                for part_idx, part in enumerate(parts, start=1):
                    if progress.wasCanceled():
                        progress.close()
                        return
                    # Allocate only the current output part; release each source page
                    # after copying it, even when the block contains many pages.
                    stitched = np.empty((sum(height for _, height in part), target_w, target_c), dtype=np.uint8)
                    offset = 0
                    for path, height in part:
                        img = self._load_or_get_session_image(path)
                        if img is None:
                            raise OSError(f"Could not read image: {path}")
                        aligned = StitchEngine.align_image(img, target_w, target_c)
                        if aligned.shape[0] != height:
                            raise OSError(f"Image dimensions changed during export: {path}")
                        stitched[offset:offset + height] = aligned
                        offset += height
                        del img, aligned
                    if len(parts) > 1:
                        out_name = f"{base_name}_part{part_idx:02d}.{fmt}"
                    else:
                        out_name = f"{base_name}.{fmt}"
                    out_path = os.path.join(out_dir, out_name)
                    if StitchEngine.save_image(stitched, out_path, fmt):
                        saved_count += 1
                    del stitched

            progress.setValue(len(self.stitch_blocks))
            logger.info(f"[STITCHER] Successfully exported {saved_count} stitched files to {out_dir}")
            QMessageBox.information(
                self,
                tr("stitcher.stitch_complete"),
                tr("stitcher.successfully_exported_saved_count_lossle", saved_count=saved_count, out_dir=out_dir)
            )
        except Exception as e:
            logger.error(f"[STITCHER] Error during stitch export: {e}")
            QMessageBox.critical(self, tr("stitcher.stitcher_error"), tr("stitcher.an_error_occurred_while_stitching_e", e=e))
