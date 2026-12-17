import os
import sys
import tempfile

#/////////////////////////////////#
#      FILESYSTEM ARCHITECT       #
#/////////////////////////////////#

class Paths:
    if getattr(sys, 'frozen', False):
        BASE_DIR = os.path.dirname(sys.executable)
        BUNDLE_DIR = getattr(sys, '_MEIPASS', BASE_DIR)  # Points specifically to the _internal folder
    else:
        BASE_DIR = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
        BUNDLE_DIR = BASE_DIR

    MODELS = os.path.join(BASE_DIR, "models")
    LOGS = os.path.join(BASE_DIR, "logs")
    CACHE = os.path.join(BASE_DIR, "cache")
    PROCESSED = os.path.join(BASE_DIR, "processed")
    TRANSLATIONS = os.path.join(BASE_DIR, "translations")
    ASSETS = os.path.join(BUNDLE_DIR, "assets")

    # Localization directories
    LOCALES_USER = os.path.join(BASE_DIR, "locales")        # Next to executable: community translations
    LOCALES_BUNDLED = os.path.join(BUNDLE_DIR, "locales")  # Inside bundle: packaged defaults

    @classmethod
    def initialize(cls):
        # Keep portable installations together when the application directory
        # is writable. Installed Linux applications may live under /opt or /usr.
        try:
            for directory in (cls.MODELS, cls.LOGS, cls.CACHE, cls.PROCESSED, cls.TRANSLATIONS):
                os.makedirs(directory, exist_ok=True)
                with tempfile.TemporaryFile(dir=directory):
                    pass
        except OSError:
            if os.name == "nt":
                data_root = os.environ.get("LOCALAPPDATA") or os.path.expanduser("~")
            else:
                data_root = os.environ.get("XDG_DATA_HOME") or os.path.expanduser("~/.local/share")
            data_root = os.path.join(data_root, "MangaCleanerStudio")
            cls.MODELS = os.path.join(data_root, "models")
            cls.LOGS = os.path.join(data_root, "logs")
            cls.CACHE = os.path.join(data_root, "cache")
            cls.PROCESSED = os.path.join(data_root, "processed")
            cls.TRANSLATIONS = os.path.join(data_root, "translations")
            cls.LOCALES_USER = os.path.join(data_root, "locales")

        for p in [cls.MODELS, cls.LOGS, cls.CACHE, cls.PROCESSED, cls.TRANSLATIONS, cls.LOCALES_USER]:
            os.makedirs(p, exist_ok=True)

    @staticmethod
    def get_model(name):
        return os.path.join(Paths.MODELS, name)

# Proactive directory initialization
Paths.initialize()
