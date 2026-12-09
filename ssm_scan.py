"""Compatibility alias for :mod:`cross_shard_ssm`."""

from cross_shard_ssm import *  # noqa: F401,F403
from cross_shard_ssm import (  # noqa: F401
    CrossShardSelectiveSSM,
    ScanResult,
    cross_shard_scan,
    cross_shard_state_scan,
    serial_selective_scan,
)

selective_ssm_scan = cross_shard_scan
ssm_scan = cross_shard_scan
cross_shard_selective_scan = cross_shard_scan
