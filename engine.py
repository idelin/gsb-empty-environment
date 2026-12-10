"""Convenience top-level entry point.

The canonical package is :mod:`hftbook`; this shim lets harnesses that add the
workspace root to ``sys.path`` and ``import engine`` use the same API.
"""

from hftbook import (  # noqa: F401
    FeatureMatrix,
    __version__,
    build_native,
    edge_scenario,
    generate_events,
    load_native,
    replay,
    replay_reference,
)
from hftbook.schema import FEATURE_NAMES, N_FEATURES, TOP_N  # noqa: F401


def run_replay(events, sample_indices, **kwargs):
    """Alias for :func:`hftbook.replay`."""
    return replay(events, sample_indices, **kwargs)


if __name__ == "__main__":
    import sys

    from hftbook.bench import main as bench_main

    raise SystemExit(bench_main(sys.argv[1:]))
