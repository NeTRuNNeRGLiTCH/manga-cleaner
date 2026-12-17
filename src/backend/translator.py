import json
import os
import re
import time
import unicodedata
import uuid
from PySide6.QtWidgets import (
    QApplication, QDialog, QDialogButtonBox, QWidget, QVBoxLayout, QHBoxLayout, QLabel,
    QPushButton, QListWidget, QListWidgetItem, 
    QFileDialog, QMessageBox, QCheckBox
)
from PySide6.QtCore import Qt, QTimer
from PySide6.QtNetwork import QLocalServer, QLocalSocket
from src.utils.config import Config
from src.utils.paths import Paths
from src.utils.logger import logger
from src.utils.i18n import tr
from src.backend import cleaner_bridge


def _nfc(s: str) -> str:
    """Normalizes Unicode strings to NFC so decomposed NFD filenames/Hangul/Kana match byte-for-byte."""
    return unicodedata.normalize("NFC", s) if s else ""


#/////////////////////////////////#
#    SCRIPT PARSER & GENERATOR    #
#/////////////////////////////////#

class TranslationScriptEngine:
    """Generates and parses structured <translation> .txt templates for scanlation teams."""

    @staticmethod
    def generate_template(project_paths: list) -> str:
        header = (
            "# =====================================================================\n"
            "# MANGA CLEANER - TRANSLATION SCRIPT TEMPLATE\n"
            "# =====================================================================\n"
            "# Instructions:\n"
            "# 1. DO NOT MODIFY OR DELETE the <translation> ... </translation> tags.\n"
            "#    Only text strictly inside those tags will be read.\n"
            "# 2. Each '-' represents a dialogue bubble / text box on that image.\n"
            "# 3. Empty '-' lines are automatically ignored (leave as-is if page has no text).\n"
            "# 4. Add as many '-' lines under an image as needed. Use '//' for manual line breaks.\n"
            "# 5. If 'Match pages by [filename]' is unchecked in the UI, the [brackets] are\n"
            "#    ignored and dialogues are loaded strictly by image order (Image 1, Image 2...).\n"
            "# 6. You may add as many optional notes or comments as desired outside the\n"
            "#    <translation> ... </translation> tags; Manga Cleaner will ignore them.\n"
            "# =====================================================================\n\n"
            "### SERIES TITLE: \n"
            "### CHAPTER: \n\n"
            "<translation>\n\n"
        )

        body_blocks = []
        for idx, path in enumerate(project_paths, start=1):
            filename = _nfc(os.path.basename(path))
            block = f"Image {idx} [{filename}]\n-\n-\n"
            body_blocks.append(block)

        footer = "\n</translation>\n"
        return header + "\n".join(body_blocks) + footer

    @staticmethod
    def parse_script(raw_text: str) -> list:
        non_comment_lines = [
            line for line in raw_text.splitlines()
            if not line.strip().startswith("#")
        ]
        cleaned_text = "\n".join(non_comment_lines)

        tag_pattern = re.compile(
            r"^\s*<translation>\s*$(.*?)^\s*</translation>\s*$",
            re.IGNORECASE | re.DOTALL | re.MULTILINE
        )
        match = tag_pattern.search(cleaned_text)

        if not match:
            fallback_pattern = re.compile(r"<translation>(.*?)</translation>", re.IGNORECASE | re.DOTALL)
            match = fallback_pattern.search(cleaned_text)

        if not match:
            raise ValueError(
                tr("translator.tags_not_found")
            )

        inner_content = match.group(1)
        entries = []
        current_entry = None

        img_header_re = re.compile(r"^\s*image\s+(\d+)(?:\s*\[([^\]]+)\])?", re.IGNORECASE)

        for raw_line in inner_content.splitlines():
            line = raw_line.strip()

            if not line or (line.startswith("(") and not line.startswith("-")):
                continue

            header_match = img_header_re.match(line)
            if header_match:
                img_idx = int(header_match.group(1))
                bracket_name = _nfc(header_match.group(2).strip()) if header_match.group(2) else None
                current_entry = {
                    "index": img_idx,
                    "filename": bracket_name,
                    "lines": []
                }
                entries.append(current_entry)
                continue

            if line.startswith("-") and current_entry is not None:
                dialogue = _nfc(line[1:].strip())
                if dialogue:
                    dialogue = dialogue.replace("//", "\n")
                    current_entry["lines"].append(dialogue)

        return entries


#/////////////////////////////////#
#    TRANSLATOR UI WORKSPACE      #
#/////////////////////////////////#

class TranslatorPanel(QWidget):
    """Self-contained UI workspace for the TRANSLATOR (.txt script) category."""

    def __init__(self, main_window):
        super().__init__()
        self.mw = main_window
        self.loaded_script_path = None
        self.parsed_entries = []
        self.path_dialogues_map = {}  # { full_path: ["line1", "line2"] }
        
        # Base translations path (shared with MangaTranslate)
        self.translations_root = getattr(Paths, "TRANSLATIONS", os.path.join(Paths.BUNDLE_DIR, "translations"))
        os.makedirs(self.translations_root, exist_ok=True)
        self.favorite_folder_config_path = os.path.join(Paths.CACHE, "MC_traslate.json")
        self.favorite_txt_folder = self._load_favorite_txt_folder()
        self.bridge_config_path = os.path.join(Paths.CACHE, "MC_bridge_settings.json")
        self.bridge_server = None
        self._bridge_seen_requests = {}
        self._bridge_confirmation_open = False
        self._bridge_buffers = {}
        self._bridge_socket_timers = {}
        self.bridge_listening_enabled = self._load_bridge_listening_setting()
        
        self.init_ui()
        self.chk_bridge_listening.toggled.connect(self.set_bridge_listening)
        self.chk_bridge_listening.setChecked(self.bridge_listening_enabled)
        self._set_bridge_status(self.bridge_listening_enabled)
        app = QApplication.instance()
        if app is not None:
            app.aboutToQuit.connect(self._shutdown_bridge_listener)

    def init_ui(self):
        lay = QVBoxLayout(self)
        lay.setContentsMargins(4, 6, 4, 4)
        lay.setSpacing(6)

        title = QLabel(tr("translator.script_generator_importer"))
        title.setStyleSheet(f"color: {Config.COLOR_ACCENT}; font-size: 11px; font-weight: bold;")
        lay.addWidget(title)

        # --- SECTION 1: GENERATE TEMPLATE ---
        lbl_gen = QLabel(tr("translator.1_template_generator_txt"))
        lbl_gen.setStyleSheet(f"color: {Config.COLOR_TEXT_DIM}; font-size: 9px; font-weight: bold;")
        lay.addWidget(lbl_gen)

        desc_gen = QLabel(tr("translator.generates_a_structured_txt_file_matching"))
        desc_gen.setWordWrap(True)
        desc_gen.setStyleSheet(f"color: {Config.COLOR_TEXT_DIM}; font-size: 10px;")
        lay.addWidget(desc_gen)

        self.btn_gen_txt = QPushButton(tr("translator.generate_txt_template"))
        self.btn_gen_txt.setObjectName("ActionBtn")
        self.btn_gen_txt.clicked.connect(self.on_generate_template)
        lay.addWidget(self.btn_gen_txt)

        # --- SECTION 2: IMPORT A TRANSLATION SCRIPT ---
        lbl_imp = QLabel(tr("translator.2_translation_script_source"))
        lbl_imp.setStyleSheet(f"color: {Config.COLOR_TEXT_DIM}; font-size: 9px; font-weight: bold; margin-top: 6px;")
        lay.addWidget(lbl_imp)

        row_import = QHBoxLayout()
        self.btn_browse_txt = QPushButton(tr("translator.browse_txt"))
        self.btn_browse_txt.setToolTip(tr("translator.open_file_dialog_to_import_a"))
        self.btn_browse_txt.setFixedHeight(34)
        self.btn_browse_txt.clicked.connect(self.on_import_script_dialog)
        row_import.addWidget(self.btn_browse_txt, 1)

        self.btn_choose_favorite_folder = QPushButton("📁")
        self.btn_choose_favorite_folder.setToolTip(tr("translator.choose_favorite_txt_folder"))
        self.btn_choose_favorite_folder.setFixedSize(34, 34)
        self.btn_choose_favorite_folder.clicked.connect(self.on_choose_favorite_txt_folder)
        row_import.addWidget(self.btn_choose_favorite_folder)
        lay.addLayout(row_import)

        self.lbl_favorite_folder = QLabel()
        self.lbl_favorite_folder.setWordWrap(True)
        self.lbl_favorite_folder.setStyleSheet(f"color: {Config.COLOR_TEXT_DIM}; font-size: 9px;")
        lay.addWidget(self.lbl_favorite_folder)
        self._refresh_favorite_folder_label()

        self.chk_bridge_listening = QCheckBox(tr("translator.bridge_listen"))
        self.chk_bridge_listening.setToolTip(tr("translator.bridge_listen_tooltip"))
        self.chk_bridge_listening.setStyleSheet(f"color: {Config.COLOR_TEXT}; font-size: 10px;")
        lay.addWidget(self.chk_bridge_listening)
        self.lbl_bridge_status = QLabel()
        self.lbl_bridge_status.setStyleSheet(f"color: {Config.COLOR_TEXT_DIM}; font-size: 9px;")
        lay.addWidget(self.lbl_bridge_status)

        # Options Checkboxes
        self.chk_match_brackets = QCheckBox(tr("translator.match_pages_by_filename_brackets"))
        self.chk_match_brackets.setChecked(True)
        self.chk_match_brackets.setToolTip(
            tr("translator.when_checked_attaches_dialogues_strictly")
        )
        self.chk_match_brackets.setStyleSheet(f"color: {Config.COLOR_TEXT}; font-size: 10px;")
        lay.addWidget(self.chk_match_brackets)

        self.chk_clear_existing = QCheckBox(tr("translator.replace_existing_pending_layers_on_impor"))
        self.chk_clear_existing.setChecked(True)
        self.chk_clear_existing.setStyleSheet(f"color: {Config.COLOR_TEXT}; font-size: 10px;")
        lay.addWidget(self.chk_clear_existing)

        # Unload / Clear Script from Memory Button
        self.btn_unload_script = QPushButton(tr("translator.unload_script_from_memory"))
        self.btn_unload_script.setToolTip(tr("translator.removes_all_pending_dialogue_queues_from"))
        self.btn_unload_script.setStyleSheet(
            "background-color: #241418; color: #ff5566; border: 1px solid #441e22; font-size: 10px; font-weight: bold; padding: 4px;"
        )
        self.btn_unload_script.clicked.connect(self.on_unload_script)
        lay.addWidget(self.btn_unload_script)

        self.lbl_script_status = QLabel(tr("common.loaded_script_none"))
        self.lbl_script_status.setStyleSheet(f"color: {Config.COLOR_TEXT_DIM}; font-size: 10px;")
        self.lbl_script_status.setWordWrap(True)
        lay.addWidget(self.lbl_script_status)

        # --- SECTION 3: ACTIVE PAGE DIALOGUE PREVIEW ---
        self.lbl_page_lines = QLabel(tr("translator.3_active_page_queued_dialogues_0"))
        self.lbl_page_lines.setStyleSheet(f"color: {Config.COLOR_TEXT_DIM}; font-size: 9px; font-weight: bold; margin-top: 6px;")
        lay.addWidget(self.lbl_page_lines)

        self.dialogue_list = QListWidget()
        self.dialogue_list.setMinimumHeight(130)
        self.dialogue_list.setStyleSheet(f"background: {Config.COLOR_BG}; border: 1px solid #2a2a32; font-size: 11px;")
        self.dialogue_list.itemDoubleClicked.connect(self.on_spawn_single_dialogue)
        lay.addWidget(self.dialogue_list, 1)

        row_actions = QHBoxLayout()
        self.btn_spawn_sel = QPushButton(tr("translator.send_to_canvas"))
        self.btn_spawn_sel.setToolTip(tr("translator.spawns_the_selected_queued_line_onto"))
        self.btn_spawn_sel.clicked.connect(self.on_spawn_selected_button)

        self.btn_go_typeset = QPushButton(tr("translator.go_to_typesetter"))
        self.btn_go_typeset.clicked.connect(lambda: self.mw.set_category("TYPESETTER"))

        row_actions.addWidget(self.btn_spawn_sel, 1)
        row_actions.addWidget(self.btn_go_typeset, 1)
        lay.addLayout(row_actions)

    def _load_bridge_listening_setting(self) -> bool:
        try:
            with open(self.bridge_config_path, "r", encoding="utf-8") as file:
                value = json.load(file).get("listen_enabled", False)
            return value if isinstance(value, bool) else False
        except (OSError, json.JSONDecodeError, AttributeError):
            return False

    def _save_bridge_listening_setting(self, enabled: bool):
        try:
            os.makedirs(os.path.dirname(self.bridge_config_path), exist_ok=True)
            temporary_path = self.bridge_config_path + ".tmp"
            with open(temporary_path, "w", encoding="utf-8") as file:
                json.dump({"listen_enabled": bool(enabled)}, file, indent=2)
            os.replace(temporary_path, self.bridge_config_path)
        except OSError as error:
            logger.warning(f"[TRANSLATOR] Could not save bridge setting: {error}")

    def _set_bridge_status(self, enabled: bool):
        self.lbl_bridge_status.setText(
            tr("translator.bridge_listening") if enabled
            else tr("translator.bridge_not_listening")
        )

    def set_bridge_listening(self, enabled: bool):
        enabled = bool(enabled)
        if enabled:
            server = QLocalServer(self)
            try:
                server.setSocketOptions(QLocalServer.UserAccessOption)
            except (AttributeError, TypeError):
                pass
            server.newConnection.connect(self._accept_bridge_connections)
            if not server.listen(cleaner_bridge.ENDPOINT_NAME):
                error_text = server.errorString()
                server.deleteLater()
                self.chk_bridge_listening.blockSignals(True)
                self.chk_bridge_listening.setChecked(False)
                self.chk_bridge_listening.blockSignals(False)
                self.bridge_listening_enabled = False
                self._set_bridge_status(False)
                self._save_bridge_listening_setting(False)
                QMessageBox.warning(
                    self,
                    tr("translator.bridge_title"),
                    tr("translator.bridge_listen_error", error=error_text),
                )
                return
            self.bridge_server = server
        else:
            self._shutdown_bridge_listener()

        self.bridge_listening_enabled = enabled
        self._set_bridge_status(enabled)
        self._save_bridge_listening_setting(enabled)

    def _shutdown_bridge_listener(self):
        server = self.bridge_server
        self.bridge_server = None
        if server is None:
            return
        server.close()
        for socket in server.findChildren(QLocalSocket):
            socket.disconnectFromServer()
        server.deleteLater()

    def _accept_bridge_connections(self):
        if self.bridge_server is None:
            return
        while self.bridge_server.hasPendingConnections():
            socket = self.bridge_server.nextPendingConnection()
            if socket is None:
                continue
            if len(self._bridge_buffers) >= 4:
                socket.disconnected.connect(socket.deleteLater)
                self._reply_to_bridge(socket, False, "server_busy")
                continue
            self._bridge_buffers[id(socket)] = bytearray()
            timer = QTimer(socket)
            timer.setSingleShot(True)
            timer.timeout.connect(lambda s=socket: self._expire_bridge_connection(s))
            timer.start(10_000)
            self._bridge_socket_timers[id(socket)] = timer
            socket.readyRead.connect(lambda s=socket: self._read_bridge_message(s))
            socket.disconnected.connect(lambda s=socket: self._cleanup_bridge_socket(s))

    def _expire_bridge_connection(self, socket):
        if id(socket) not in self._bridge_buffers:
            return
        self._reply_to_bridge(socket, False, "request_timeout")

    def _cleanup_bridge_socket(self, socket):
        self._bridge_buffers.pop(id(socket), None)
        timer = self._bridge_socket_timers.pop(id(socket), None)
        if timer is not None:
            timer.stop()
        socket.deleteLater()

    @staticmethod
    def _reply_to_bridge(socket, ok: bool, status: str):
        response = json.dumps({"ok": ok, "status": status}, separators=(",", ":"))
        socket.write((response + "\n").encode("utf-8"))
        socket.flush()
        QTimer.singleShot(100, socket.disconnectFromServer)

    def _read_bridge_message(self, socket):
        buffer = self._bridge_buffers.get(id(socket))
        if buffer is None:
            return
        timer = self._bridge_socket_timers.get(id(socket))
        if timer is not None:
            timer.start(10_000)
        buffer.extend(bytes(socket.readAll()))
        if len(buffer) > cleaner_bridge.MAX_MESSAGE_BYTES:
            self._reply_to_bridge(socket, False, "message_too_large")
            socket.disconnectFromServer()
            return
        newline_index = buffer.find(b"\n")
        if newline_index < 0:
            return
        raw_message = bytes(buffer[:newline_index])
        if bytes(buffer[newline_index + 1:]).strip():
            self._reply_to_bridge(socket, False, "multiple_messages_rejected")
            return
        if timer is not None:
            timer.stop()
        try:
            message = json.loads(raw_message.decode("utf-8"))
            self._process_bridge_message(socket, message)
        except (UnicodeDecodeError, json.JSONDecodeError, TypeError, ValueError) as error:
            logger.warning(f"[TRANSLATOR] Rejected malformed local bridge request: {error}")
            self._reply_to_bridge(socket, False, "invalid_request")
            socket.disconnectFromServer()

    def _process_bridge_message(self, socket, message):
        expected_fields = {
            "source_app", "action", "format", "protocol", "request_id", "created_at",
            "series", "chapter", "suggested_name", "script", "signature",
        }
        if not isinstance(message, dict) or set(message) != expected_fields:
            self._reply_to_bridge(socket, False, "invalid_request")
            return
        if (
            message.get("source_app") != cleaner_bridge.SOURCE_APP
            or message.get("action") != cleaner_bridge.ACTION
            or message.get("format") != cleaner_bridge.FORMAT
            or message.get("protocol") != cleaner_bridge.PROTOCOL_VERSION
            or not cleaner_bridge.verify_message(message)
        ):
            self._reply_to_bridge(socket, False, "unauthorized_request")
            return

        now = int(time.time())
        created_at = message.get("created_at")
        request_id = message.get("request_id")
        if not isinstance(created_at, int) or abs(now - created_at) > cleaner_bridge.MAX_CLOCK_SKEW_SECONDS:
            self._reply_to_bridge(socket, False, "expired_request")
            return
        try:
            request_id = str(uuid.UUID(request_id))
        except (ValueError, TypeError, AttributeError):
            self._reply_to_bridge(socket, False, "invalid_request")
            return
        self._bridge_seen_requests = {
            key: timestamp for key, timestamp in self._bridge_seen_requests.items()
            if now - timestamp <= cleaner_bridge.MAX_CLOCK_SKEW_SECONDS
        }
        if request_id in self._bridge_seen_requests:
            self._reply_to_bridge(socket, False, "duplicate_request")
            return

        script = message.get("script")
        series = message.get("series")
        chapter = message.get("chapter")
        suggested_name = message.get("suggested_name")
        if (
            not isinstance(script, str)
            or not isinstance(series, str)
            or not isinstance(chapter, str)
            or not isinstance(suggested_name, str)
            or not suggested_name.lower().endswith(".txt")
            or os.path.basename(suggested_name) != suggested_name
            or len(script.encode("utf-8")) > cleaner_bridge.MAX_MESSAGE_BYTES
        ):
            self._reply_to_bridge(socket, False, "invalid_content")
            return
        if not self._get_all_project_paths():
            self._reply_to_bridge(socket, False, "no_project_loaded")
            return
        try:
            entries = TranslationScriptEngine.parse_script(script)
        except ValueError:
            self._reply_to_bridge(socket, False, "invalid_script")
            return
        if not any(entry.get("lines") for entry in entries):
            self._reply_to_bridge(socket, False, "empty_script")
            return

        if self._bridge_confirmation_open:
            self._reply_to_bridge(socket, False, "server_busy")
            return
        self._bridge_seen_requests[request_id] = now
        self._reply_to_bridge(socket, True, "request_received")
        self._bridge_confirmation_open = True
        try:
            self.import_script_text(
                script,
                display_name=suggested_name,
                source_path=None,
                confirm_import=True,
                parsed_entries=entries,
                series=series,
                chapter=chapter,
            )
        finally:
            self._bridge_confirmation_open = False

    # --- FAVORITE TRANSLATION SCRIPT FOLDER ---
    def _load_favorite_txt_folder(self) -> str:
        """Loads the saved TXT browsing folder or initializes it to translations/."""
        folder = self.translations_root
        try:
            if os.path.isfile(self.favorite_folder_config_path):
                with open(self.favorite_folder_config_path, "r", encoding="utf-8") as f:
                    data = json.load(f)
                saved_folder = data.get("favorite_txt_folder")
                if isinstance(saved_folder, str) and saved_folder and os.path.isdir(saved_folder):
                    folder = os.path.abspath(saved_folder)
        except (OSError, json.JSONDecodeError, AttributeError) as exc:
            logger.warning(f"[TRANSLATOR] Could not load favorite TXT folder: {exc}")

        self.favorite_txt_folder = folder
        self._save_favorite_txt_folder()
        return folder

    def _save_favorite_txt_folder(self):
        try:
            with open(self.favorite_folder_config_path, "w", encoding="utf-8") as f:
                json.dump(
                    {"favorite_txt_folder": self.favorite_txt_folder},
                    f,
                    indent=2,
                    ensure_ascii=False,
                )
        except OSError as exc:
            logger.warning(f"[TRANSLATOR] Could not save favorite TXT folder: {exc}")

    def _refresh_favorite_folder_label(self):
        favorite_path = os.path.normcase(os.path.normpath(os.path.abspath(self.favorite_txt_folder)))
        translations_path = os.path.normcase(os.path.normpath(os.path.abspath(self.translations_root)))
        if favorite_path == translations_path:
            folder_display = tr("translator.root_translations")
        else:
            folder_display = os.path.basename(os.path.normpath(self.favorite_txt_folder))
            if not folder_display:
                folder_display = os.path.splitdrive(os.path.normpath(self.favorite_txt_folder))[0] or os.path.sep

        self.lbl_favorite_folder.setText(
            tr("translator.favorite_txt_folder_label", path=folder_display)
        )

    def on_choose_favorite_txt_folder(self):
        folder = QFileDialog.getExistingDirectory(
            self,
            tr("translator.select_favorite_txt_folder"),
            self.favorite_txt_folder,
        )
        if not folder:
            return

        self.favorite_txt_folder = os.path.abspath(folder)
        self._save_favorite_txt_folder()
        self._refresh_favorite_folder_label()

    # --- PROJECT RESOLUTION HELPERS ---
    def _get_all_project_paths(self) -> list:
        return [self.mw.file_list.item(i).data(Qt.UserRole) for i in range(self.mw.file_list.count())]

    def _resolve_entries_to_paths(self, project_paths: list, entries: list, use_brackets: bool) -> tuple:
        resolved = {}
        unmatched = []
        # Ambiguous names must never silently route dialogue to the last page.
        basename_to_paths = {}
        stem_to_paths = {}
        for path in project_paths:
            basename = _nfc(os.path.basename(path)).casefold()
            stem = _nfc(os.path.splitext(os.path.basename(path))[0]).casefold()
            basename_to_paths.setdefault(basename, []).append(path)
            stem_to_paths.setdefault(stem, []).append(path)

        for entry in entries:
            lines = entry.get("lines", [])
            if not lines:
                continue

            target_path = None
            if use_brackets:
                raw_fname = entry.get("filename")
                if raw_fname:
                    fname_key = _nfc(raw_fname.strip()).casefold()
                    candidates = basename_to_paths.get(fname_key, [])
                    if not candidates:
                        candidates = stem_to_paths.get(os.path.splitext(fname_key)[0], [])
                    if len(candidates) == 1:
                        target_path = candidates[0]
                    if target_path is None:
                        unmatched.append(tr("translator.unmatched_image_named", index=entry.get('index'), fname=raw_fname))
                else:
                    unmatched.append(tr("translator.unmatched_missing_brackets", index=entry.get('index')))
            else:
                idx = entry.get("index", 0) - 1
                if 0 <= idx < len(project_paths):
                    target_path = project_paths[idx]
                else:
                    unmatched.append(f"Image {entry.get('index')}")

            if target_path:
                if target_path not in resolved:
                    resolved[target_path] = []
                resolved[target_path].extend(lines)

        return resolved, unmatched

    # --- SCRIPT OPERATIONS ---
    def on_generate_template(self):
        paths = self._get_all_project_paths()
        if not paths:
            QMessageBox.warning(
                self,
                tr("translator.no_images_loaded"),
                tr("translator.please_import_a_folder_with_at")
            )
            return

        default_file = os.path.join(self.translations_root, "translation_script.txt")
        save_path, _ = QFileDialog.getSaveFileName(
            self, tr("translator.save_translation_template"), default_file, tr("translator.text_files_txt")
        )
        if not save_path:
            return

        if not save_path.lower().endswith(".txt"):
            save_path += ".txt"

        try:
            content = TranslationScriptEngine.generate_template(paths)
            with open(save_path, "w", encoding="utf-8") as f:
                f.write(content)
            logger.info(f"[TRANSLATOR] Generated template for {len(paths)} images: {save_path}")
            QMessageBox.information(
                self,
                tr("translator.template_generated"),
                tr("translator.created_translation_template_for_count_i", count=len(paths), save_path=save_path)
            )
        except Exception as e:
            logger.error(f"[TRANSLATOR] Failed to generate template: {e}")
            QMessageBox.critical(self, tr("translator.error"), tr("translator.could_not_save_template_e", e=e))

    def on_import_script_dialog(self):
        paths = self._get_all_project_paths()
        if not paths:
            QMessageBox.warning(
                self,
                tr("translator.no_images_loaded"),
                tr("translator.please_import_a_folder_with_at_2")
            )
            return

        target_dir = self.favorite_txt_folder
        if not os.path.isdir(target_dir):
            target_dir = self.translations_root
        open_path, _ = QFileDialog.getOpenFileName(
            self, tr("translator.import_translation_script_txt"), target_dir, tr("translator.text_files_txt")
        )
        if not open_path:
            return

        self.favorite_txt_folder = os.path.dirname(os.path.abspath(open_path))
        self._save_favorite_txt_folder()
        self._refresh_favorite_folder_label()
        self.import_script_from_path(open_path)

    def import_script_from_path(self, open_path: str):
        try:
            with open(open_path, "r", encoding="utf-8-sig") as f:
                raw_text = f.read()
        except Exception as e:
            logger.error(f"[TRANSLATOR] Script import error: {e}")
            QMessageBox.critical(self, tr("translator.script_import_error"), str(e))
            return
        self.import_script_text(
            raw_text,
            display_name=os.path.basename(open_path),
            source_path=open_path,
        )

    def import_script_text(
        self, raw_text: str, display_name: str, source_path=None,
        confirm_import=False, parsed_entries=None, series="", chapter="",
    ):
        """Parse and queue script text from disk or the authenticated local bridge."""
        paths = self._get_all_project_paths()
        if not paths:
            QMessageBox.warning(self, tr("translator.no_images_loaded"), tr("translator.please_import_an_image_folder_first"))
            return False

        try:
            entries = parsed_entries or TranslationScriptEngine.parse_script(raw_text)
            use_brackets = self.chk_match_brackets.isChecked()
            replace_existing = self.chk_clear_existing.isChecked()

            if confirm_import:
                choices = self._confirm_bridge_import(
                    display_name, series, chapter, paths, entries,
                    use_brackets, replace_existing,
                )
                if choices is None:
                    return False
                use_brackets, replace_existing = choices

            resolved, unmatched = self._resolve_entries_to_paths(paths, entries, use_brackets)
            total_lines = sum(len(lines) for lines in resolved.values())
            pages_with_text = len(resolved)

            self.loaded_script_path = source_path
            self.parsed_entries = entries
            self.path_dialogues_map = resolved
            mode_str = tr("translator.mode_filename") if use_brackets else tr("translator.mode_order")
            self.lbl_script_status.setText(
                tr("translator.loaded_mode_str_basename_total_lines", mode_str=mode_str, basename=display_name, total_lines=total_lines, pages_with_text=pages_with_text)
            )

            queued_pages = self.queue_script_across_project(
                self.path_dialogues_map, replace_existing=replace_existing
            )
            self.refresh_active_page_preview()

            unmatched_msg = ""
            if unmatched:
                preview_unmatched = ", ".join(unmatched[:5])
                if len(unmatched) > 5:
                    preview_unmatched += tr("translator.n_more", n=len(unmatched) - 5)
                unmatched_msg = tr("translator.unmatched_pages", count=len(unmatched), preview=preview_unmatched)

            QMessageBox.information(
                self,
                tr("translator.script_queued_in_layers"),
                tr("translator.matched_by_choice_queued_total_lines",
                   choice=tr("translator.match_by_brackets") if use_brackets else tr("translator.match_by_order"),
                   total_lines=total_lines, queued_pages=queued_pages, unmatched_msg=unmatched_msg)
            )
            return True
        except Exception as e:
            logger.error(f"[TRANSLATOR] Script import error: {e}")
            QMessageBox.critical(self, tr("translator.script_import_error"), str(e))
            return False

    def _confirm_bridge_import(
        self, display_name, series, chapter, paths, entries,
        initial_match_by_filename, initial_replace_pending,
    ):
        """Ask for per-import matching and replacement choices before mutating queues."""
        dialog = QDialog(self)
        dialog.setWindowTitle(tr("translator.bridge_import_title"))
        dialog.setMinimumWidth(540)
        layout = QVBoxLayout(dialog)

        intro = QLabel(tr(
            "translator.bridge_import_intro",
            name=display_name,
            series=series or tr("translator.bridge_unknown"),
            chapter=chapter or tr("translator.bridge_unknown"),
        ))
        intro.setWordWrap(True)
        layout.addWidget(intro)

        match_checkbox = QCheckBox(tr("translator.match_pages_by_filename_brackets"))
        match_checkbox.setChecked(initial_match_by_filename)
        match_checkbox.setToolTip(tr("translator.when_checked_attaches_dialogues_strictly"))
        layout.addWidget(match_checkbox)

        replace_checkbox = QCheckBox(tr("translator.replace_existing_pending_layers_on_impor"))
        replace_checkbox.setChecked(initial_replace_pending)
        layout.addWidget(replace_checkbox)

        summary = QLabel()
        summary.setWordWrap(True)
        layout.addWidget(summary)

        question = QLabel(tr("translator.bridge_import_question"))
        layout.addWidget(question)

        def update_summary(*_):
            match_by_filename = match_checkbox.isChecked()
            replace_pending = replace_checkbox.isChecked()
            resolved, unmatched = self._resolve_entries_to_paths(
                paths, entries, match_by_filename
            )
            total_lines = sum(len(lines) for lines in resolved.values())
            match_mode = (
                tr("translator.bridge_match_filename")
                if match_by_filename else tr("translator.bridge_match_order")
            )
            replace_mode = (
                tr("translator.bridge_replace")
                if replace_pending else tr("translator.bridge_append")
            )
            unmatched_preview = ", ".join(unmatched[:5]) if unmatched else tr("translator.bridge_none")
            if len(unmatched) > 5:
                unmatched_preview += tr("translator.n_more", n=len(unmatched) - 5)
            summary.setText(tr(
                "translator.bridge_import_summary",
                pages=len(resolved),
                lines=total_lines,
                match_mode=match_mode,
                replace_mode=replace_mode,
                unmatched_count=len(unmatched),
                unmatched_preview=unmatched_preview,
            ))

        match_checkbox.toggled.connect(update_summary)
        replace_checkbox.toggled.connect(update_summary)
        update_summary()

        buttons = QDialogButtonBox(QDialogButtonBox.Ok | QDialogButtonBox.Cancel)
        buttons.button(QDialogButtonBox.Ok).setText(tr("translator.bridge_import_accept"))
        buttons.button(QDialogButtonBox.Cancel).setText(tr("common.cancel"))
        buttons.accepted.connect(dialog.accept)
        buttons.rejected.connect(dialog.reject)
        layout.addWidget(buttons)

        if dialog.exec() != QDialog.Accepted:
            return None
        return match_checkbox.isChecked(), replace_checkbox.isChecked()

    def on_unload_script(self):
        """Clears all queued [ + ] lines across all loaded pages and frees in-memory translation mappings."""
        if not self.mw.pending_page_texts and not self.mw.canvas.pending_texts and not self.path_dialogues_map:
            QMessageBox.information(self, tr("translator.notice"), tr("translator.there_are_no_queued_script_dialogues"))
            return

        ans = QMessageBox.question(
            self,
            tr("translator.unload_script"),
            tr("translator.are_you_sure_you_want_to"),
            QMessageBox.Yes | QMessageBox.No,
            QMessageBox.No
        )
        if ans != QMessageBox.Yes:
            return

        # 1. Clear memory caches
        self.loaded_script_path = None
        self.parsed_entries.clear()
        self.path_dialogues_map.clear()
        self.mw.pending_page_texts.clear()
        self.mw.canvas.pending_texts.clear()
        for warned_path in list(self.mw._pending_dialogue_previous_states):
            self.mw._sync_pending_dialogue_state(warned_path)

        # 2. Reset the status label
        self.lbl_script_status.setText(tr("common.loaded_script_none"))

        # 3. Synchronize both Translator and Typesetter layer lists
        self.refresh_active_page_preview()
        self.mw.refresh_page_text_list()

        QMessageBox.information(
            self,
            tr("translator.script_unloaded"),
            tr("translator.the_translation_script_has_been_unloaded")
        )

    def queue_script_across_project(self, path_dialogues_map: dict, replace_existing: bool = True) -> int:
        queued_count = 0
        for path, lines in path_dialogues_map.items():
            if not lines:
                continue

            if replace_existing or path not in self.mw.pending_page_texts:
                self.mw.pending_page_texts[path] = list(lines)
            else:
                self.mw.pending_page_texts[path].extend(lines)

            queued_count += 1

        if self.mw.current_img_path:
            self.mw.canvas.pending_texts = list(self.mw.pending_page_texts.get(self.mw.current_img_path, []))
            self.mw.refresh_page_text_list()

        for warned_path in list(self.mw._pending_dialogue_previous_states):
            self.mw._sync_pending_dialogue_state(warned_path)

        return queued_count

    def refresh_active_page_preview(self):
        """Displays the remaining queued lines for the active page so Translator & Typesetter stay 100% synced."""
        self.dialogue_list.clear()
        curr_path = self.mw.current_img_path
        if not curr_path:
            self.lbl_page_lines.setText(tr("translator.3_active_page_queued_dialogues_0"))
            return

        lines = self.mw.canvas.pending_texts
        fname = os.path.basename(curr_path)
        self.lbl_page_lines.setText(tr("translator.3_fname_queued_count", fname=fname, count=len(lines)))

        for i, line in enumerate(lines):
            preview = line.replace("\n", " // ")
            item = QListWidgetItem(f"[ + ] {i + 1}. {preview}")
            item.setData(Qt.UserRole, i)
            self.dialogue_list.addItem(item)

    def on_spawn_selected_button(self):
        curr = self.dialogue_list.currentItem()
        if curr:
            self.on_spawn_single_dialogue(curr)

    def on_spawn_single_dialogue(self, list_item):
        if self.mw.canvas.cv_img is None or self.mw.canvas.is_locked:
            return
        p_idx = list_item.data(Qt.UserRole)
        if p_idx is not None:
            self.mw.spawn_pending_text_by_index(int(p_idx))
