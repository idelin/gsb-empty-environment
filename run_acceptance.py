#!/usr/bin/env python3
"""Direct entry point for the shadow_gsb acceptance scenario.

Usage:
    python run_acceptance.py
    SHADOW_GSB_REPORT_JSON=report.json python run_acceptance.py
"""

from shadow_gsb.acceptance import main

if __name__ == "__main__":
    raise SystemExit(main())
