"""Exception types for the shadow gradient-accumulation coordination layer."""

from __future__ import annotations


class ShadowGSBError(Exception):
    """Base class for all errors raised by ``shadow_gsb``."""


class ConfigurationError(ShadowGSBError):
    """A coordinator/schedule configuration is invalid or inconsistent."""


class CheckpointFormatError(ShadowGSBError):
    """A checkpoint is missing fields, has an unsupported version, or is corrupt."""


class WindowAssemblyError(ShadowGSBError):
    """A microbatch cannot be assigned to a window or a window spec conflicts."""
