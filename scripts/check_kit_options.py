#!/usr/bin/env python3
"""Shared with the other ports: port-common/kit/check_kit_options.py (thypirate/psx-port-common), run here.

    py -3 scripts/check_kit_options.py [--table] [REPO ...]
"""
import os
import runpy
import sys

sys.argv[0] = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "port-common", "kit",
                           "check_kit_options.py")
runpy.run_path(sys.argv[0], run_name="__main__")
