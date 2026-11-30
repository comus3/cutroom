"""Make the workers importable without installing anything."""

import os
import sys

WORKERS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
if WORKERS not in sys.path:
    sys.path.insert(0, WORKERS)
