"""Compatibility alias for :mod:`cross_shard_ssm`."""

from cross_shard_ssm import *  # noqa: F401,F403
from cross_shard_ssm import (  # noqa: F401
    CrossShardSelectiveSSM,
    ScanResult,
    ShardPlan,
    cross_shard_scan,
    cross_shard_state_scan,
    scan_shard,
)

CrossShardSSM = CrossShardSelectiveSSM
CrossShardScanner = CrossShardSelectiveSSM
cross_shard_ssm_scan = cross_shard_scan
