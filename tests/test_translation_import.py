"""Regression tests for dialogue routing and replacement."""

import unittest
from types import SimpleNamespace

from src.backend.translator import TranslationScriptEngine, TranslatorPanel


class TranslationImportTests(unittest.TestCase):
    def test_ambiguous_stem_is_not_silently_assigned(self):
        entries = [{"index": 1, "filename": "page.webp", "lines": ["Hello"]}]
        resolved, unmatched = TranslatorPanel._resolve_entries_to_paths(
            None, ["a/page.png", "b/page.jpg"], entries, True
        )
        self.assertEqual(resolved, {})
        self.assertEqual(len(unmatched), 1)

    def test_exact_name_wins_over_ambiguous_stem(self):
        entries = [{"index": 1, "filename": "page.png", "lines": ["Hello"]}]
        resolved, unmatched = TranslatorPanel._resolve_entries_to_paths(
            None, ["a/page.png", "b/page.jpg"], entries, True
        )
        self.assertEqual(resolved, {"a/page.png": ["Hello"]})
        self.assertEqual(unmatched, [])

    def test_replace_only_changes_matched_pages(self):
        canvas = SimpleNamespace(pending_texts=[])
        window = SimpleNamespace(
            pending_page_texts={"first": ["old"], "second": ["keep"]},
            canvas=canvas, current_img_path=None, _pending_dialogue_previous_states={},
        )
        panel = SimpleNamespace(mw=window)
        self.assertEqual(TranslatorPanel.queue_script_across_project(panel, {"first": ["new"]}, True), 1)
        self.assertEqual(window.pending_page_texts, {"first": ["new"], "second": ["keep"]})

    def test_template_round_trip(self):
        template = TranslationScriptEngine.generate_template(["漫画.png"])
        entries = TranslationScriptEngine.parse_script(template.replace("-\n-\n", "- Hola//mundo\n"))
        self.assertEqual(entries[0]["filename"], "漫画.png")
        self.assertEqual(entries[0]["lines"], ["Hola\nmundo"])


if __name__ == "__main__":
    unittest.main()
