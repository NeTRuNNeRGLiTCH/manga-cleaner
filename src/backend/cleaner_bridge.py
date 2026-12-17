"""Local IPC protocol shared conceptually with Manga Translate Studio."""

import hashlib
import hmac
import json

PROTOCOL_VERSION = 1
ENDPOINT_NAME = "manga-cleaner-studio-bridge-v1"
SOURCE_APP = "Manga Translate Studio"
ACTION = "import_translation_script"
FORMAT = "manga_cleaner_txt"
MAX_MESSAGE_BYTES = 5 * 1024 * 1024
MAX_CLOCK_SKEW_SECONDS = 300

# Static shared key is an application-level filter, not protection from a
# hostile local process that can inspect either executable.
_SIGNING_KEY = bytes.fromhex(
    "8aa6ec427867374e10fe43f20eee1d6804cc8a267c95afca4357bac203cd0f44"
)


def _canonical_bytes(message: dict) -> bytes:
    unsigned = {key: value for key, value in message.items() if key != "signature"}
    return json.dumps(
        unsigned, ensure_ascii=False, sort_keys=True, separators=(",", ":")
    ).encode("utf-8")


def verify_message(message: dict) -> bool:
    signature = message.get("signature")
    if not isinstance(signature, str) or len(signature) != 64:
        return False
    expected = hmac.new(
        _SIGNING_KEY, _canonical_bytes(message), hashlib.sha256
    ).hexdigest()
    return hmac.compare_digest(signature, expected)
