import os

from PySide6.QtWidgets import QDialog, QDialogButtonBox, QLabel, QVBoxLayout

from src.utils.config import Config
from src.utils.i18n import tr
from src.utils.paths import Paths
from src.frontend.option_card_group import OptionCardGroup


class ExportFormatDialog(QDialog):
    """Choose one export format using selectable option cards."""

    FORMATS = (
        ("png", "main.png"),
        ("jpg", "main.jpg"),
        ("photoshop", "main.photoshop"),
        ("photopea", "main.photopea"),
    )

    def __init__(self, parent=None):
        super().__init__(parent)
        self.setWindowTitle(tr("main.export_2"))
        self.setMinimumWidth(620)
        self.setStyleSheet(f"background-color: {Config.COLOR_PANEL}; color: {Config.COLOR_TEXT};")

        layout = QVBoxLayout(self)
        layout.addWidget(QLabel(tr("main.export_format")))
        self.format_options = OptionCardGroup(
            tuple(
                (format_id, tr(label_key), os.path.join(Paths.ASSETS, icon_name))
                for (format_id, label_key), icon_name in zip(
                    self.FORMATS,
                    (
                        "icon_export_image.svg",
                        "icon_export_image.svg",
                        "icon_export_photoshop.svg",
                        "icon_export_photopea.svg",
                    ),
                )
            )
        )
        layout.addWidget(self.format_options)

        self.buttons = QDialogButtonBox(
            QDialogButtonBox.Ok | QDialogButtonBox.Cancel
        )
        self.buttons.accepted.connect(self.accept)
        self.buttons.rejected.connect(self.reject)
        self.buttons.setStyleSheet(
            f"QPushButton {{ background-color: {Config.COLOR_BG}; "
            "border: 1px solid #2a2a32; padding: 6px; }"
        )
        self.ok_button = self.buttons.button(QDialogButtonBox.Ok)
        self.ok_button.setEnabled(False)
        self.format_options.button_group.buttonToggled.connect(self._update_ok_enabled)
        layout.addWidget(self.buttons)

    def _update_ok_enabled(self, _button, _checked):
        self.ok_button.setEnabled(self.format_options.selected_value() is not None)

    def get_format(self):
        return self.format_options.selected_value()
