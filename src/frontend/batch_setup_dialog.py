import os

from PySide6.QtWidgets import QDialog, QDialogButtonBox, QLabel, QVBoxLayout

from src.utils.config import Config
from src.utils.i18n import tr
from src.utils.paths import Paths
from src.frontend.option_card_group import OptionCardGroup


class BatchSetupDialog(QDialog):
    """Choose the batch processing mode."""

    def __init__(self, parent=None):
        super().__init__(parent)
        self.setWindowTitle(tr("main.batch_setup"))
        self.setMinimumWidth(620)
        self.setStyleSheet(f"background-color: {Config.COLOR_PANEL}; color: {Config.COLOR_TEXT};")

        self.scan_mode = OptionCardGroup(
            (
                ("none", tr("main.none"), "○"),
                (
                    "Mask",
                    tr("main.mask_cleanup"),
                    os.path.join(Paths.ASSETS, "icon_process_mask.svg"),
                ),
                (
                    "OCR Scan",
                    tr("main.ocr_scan"),
                    os.path.join(Paths.ASSETS, "icon_process_ocr.svg"),
                ),
                (
                    "Transparency Scan",
                    tr("main.transparency_scan"),
                    os.path.join(Paths.ASSETS, "icon_process_transparency.svg"),
                ),
            ),
            selected_value="none",
        )

        buttons = QDialogButtonBox(QDialogButtonBox.Ok | QDialogButtonBox.Cancel)
        buttons.accepted.connect(self.accept)
        buttons.rejected.connect(self.reject)
        buttons.setStyleSheet(
            f"QPushButton {{ background-color: {Config.COLOR_BG}; "
            "border: 1px solid #2a2a32; padding: 6px; }"
        )

        layout = QVBoxLayout(self)
        layout.addWidget(QLabel(tr("main.processing_mode")))
        layout.addWidget(self.scan_mode)
        layout.addWidget(buttons)

    def get_result(self):
        return self.scan_mode.selected_value()
