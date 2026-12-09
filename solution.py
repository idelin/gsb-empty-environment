"""Entry module for evaluators that import a conventional ``solution`` name."""

from cross_shard_ssm import (  # noqa: F401
    CrossShardSelectiveSSM,
    ScanResult,
    ShardPlan,
    cross_shard_scan,
    cross_shard_state_scan,
    scan_shard,
    serial_selective_scan,
)

solve = cross_shard_scan
CrossShardSSM = CrossShardSelectiveSSM
