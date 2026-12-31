#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""The scene renderer's command (anim/scene): playplay-studio scene ... runs this."""
import os, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from scene.cli import main  # noqa: E402

if __name__ == "__main__":
    main()
