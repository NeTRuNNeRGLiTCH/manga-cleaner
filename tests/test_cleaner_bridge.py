"""Exercise bridge validation without opening a local socket or a dialog."""

import hashlib
import hmac
import time
import unittest
import uuid
from types import SimpleNamespace

from src.backend import cleaner_bridge
from src.backend.translator import TranslationScriptEngine, TranslatorPanel


class BridgeTests(unittest.TestCase):
    def setUp(self):
        self.replies = []
        self.imports = []
        self.panel = SimpleNamespace(
            _bridge_seen_requests={}, _bridge_confirmation_open=False,
            _reply_to_bridge=lambda socket, ok, status: self.replies.append((ok, status)),
            _get_all_project_paths=lambda: ["page.png"],
            import_script_text=lambda *args, **kwargs: self.imports.append((args, kwargs)),
        )
        self.message = {
            "source_app": cleaner_bridge.SOURCE_APP, "action": cleaner_bridge.ACTION,
            "format": cleaner_bridge.FORMAT, "protocol": cleaner_bridge.PROTOCOL_VERSION,
            "request_id": str(uuid.uuid4()), "created_at": int(time.time()),
            "series": "Series", "chapter": "1", "suggested_name": "chapter.txt",
            "script": TranslationScriptEngine.generate_template(["page.png"]).replace("-\n-\n", "- Hello\n"),
        }
        self.message["signature"] = hmac.new(
            cleaner_bridge._SIGNING_KEY, cleaner_bridge._canonical_bytes(self.message), hashlib.sha256
        ).hexdigest()

    def receive(self):
        TranslatorPanel._process_bridge_message(self.panel, None, self.message)

    def test_valid_request_and_replay(self):
        self.receive()
        self.assertEqual(self.replies[-1], (True, "request_received"))
        self.assertEqual(len(self.imports), 1)
        self.assertFalse(self.panel._bridge_confirmation_open)
        self.receive()
        self.assertEqual(self.replies[-1], (False, "duplicate_request"))

    def test_tampering_and_busy_are_rejected(self):
        self.panel._bridge_confirmation_open = True
        self.receive()
        self.assertEqual(self.replies[-1], (False, "server_busy"))
        self.assertEqual(self.imports, [])
        self.message["script"] += "tampered"
        self.receive()
        self.assertEqual(self.replies[-1], (False, "unauthorized_request"))


if __name__ == "__main__":
    unittest.main()
