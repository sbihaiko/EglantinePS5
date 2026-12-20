#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of the loading screen's status line lettering (#219).

The shader draws only the glyphs baked by tools/launcher/bake-loading-text.py, and a character
without a glyph draws nothing. These tests check, on the host, that every label of the status line
is baked and that the lines the shader names keep their indexes.
"""

import importlib.util
import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
BAKE = ROOT / "tools" / "launcher" / "bake-loading-text.py"

spec = importlib.util.spec_from_file_location("bake_loading_text", BAKE)
bake = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bake)

ORIGINAL_LINES = ["EGLANTINEPS5", "READING THE GAME", "STARTING GRAPHICS", "BUILDING SHADERS",
                  "STARTING THE GAME", "LOADING", "S"]
# The step labels in the order of the lines the shader names (kLineStatusGame and on).
STEP_LABELS = ["Preparando o jogo", "Carregando o jogo", "Preparando gráficos", "Iniciando"]
WORDS = ["etapa", "de"]


class StatusLineLettering(unittest.TestCase):
    def test_existing_lines_keep_their_indexes(self):
        self.assertEqual(bake.LINES[:len(ORIGINAL_LINES)], ORIGINAL_LINES)

    def test_step_labels_follow_the_existing_lines(self):
        self.assertEqual(bake.LINES[7:7 + len(STEP_LABELS)], STEP_LABELS)

    def test_words_follow_the_step_labels(self):
        self.assertEqual(bake.LINES[11:11 + len(WORDS)], WORDS)

    def test_every_character_of_a_label_is_baked(self):
        characters = set("".join(STEP_LABELS + WORDS)) - {" "}
        missing = sorted(characters - set(bake.GLYPHS))
        self.assertEqual(missing, [], f"no glyph for {missing}")


if __name__ == "__main__":
    unittest.main()
