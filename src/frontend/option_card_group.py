import os

from PySide6.QtCore import QSize, Qt
from PySide6.QtGui import QIcon
from PySide6.QtWidgets import QButtonGroup, QGridLayout, QToolButton, QWidget


class OptionCardGroup(QWidget):
    """Display mutually exclusive choices as selectable card buttons."""

    def __init__(self, options, columns=4, selected_value=None, parent=None):
        super().__init__(parent)
        self.button_group = QButtonGroup(self)
        self.button_group.setExclusive(True)
        self.buttons = {}

        layout = QGridLayout(self)
        layout.setContentsMargins(0, 0, 0, 0)
        layout.setHorizontalSpacing(8)
        layout.setVerticalSpacing(8)

        for index, (value, label, icon) in enumerate(options):
            button = QToolButton()
            button.setToolButtonStyle(Qt.ToolButtonTextUnderIcon)
            button.setText(self._wrap_label(label))
            if icon and os.path.isfile(icon):
                button.setIcon(QIcon(icon))
                button.setIconSize(QSize(42, 42))
            else:
                button.setText(f"{icon}\n{self._wrap_label(label)}")
            button.setObjectName("OptionCard")
            button.setCheckable(True)
            button.setMinimumSize(128, 88)
            button.setProperty("option_value", value)
            self.button_group.addButton(button)
            self.buttons[value] = button
            layout.addWidget(button, index // columns, index % columns)

        if selected_value in self.buttons:
            self.buttons[selected_value].setChecked(True)

        self.setStyleSheet(
            "QToolButton#OptionCard {"
            "background-color: #1c1d24; color: #d7d8df;"
            "border: 1px solid #383943; border-radius: 6px;"
            "padding: 8px; font-size: 10px; font-weight: 500;"
            "}"
            "QToolButton#OptionCard:hover { border: 1px solid #ef3340; }"
            "QToolButton#OptionCard:checked {"
            "background-color: #8f1d28; color: #ffffff;"
            "border: 2px solid #ef3340; font-weight: bold;"
            "}"
        )

    def selected_value(self):
        button = self.button_group.checkedButton()
        return button.property("option_value") if button else None

    @staticmethod
    def _wrap_label(label, max_line_length=17):
        lines = []
        current = ""
        for word in label.split():
            if current and len(current) + len(word) + 1 > max_line_length:
                lines.append(current)
                current = word
            else:
                current = f"{current} {word}".strip()
        if current:
            lines.append(current)
        return "\n".join(lines)
