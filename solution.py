"""High-throughput batched byte regex scanner.

The public entry point is :func:`scan_rules`.  Rules are numbered from zero in
input order and every returned hit is ``(rule_id, start, end)``.  Results are
ordered by ``(start, rule_id)``.
"""

from __future__ import annotations

import ctypes
import os
import re
import subprocess
import sys
from collections import deque
from dataclasses import dataclass, field
from pathlib import Path
from typing import Callable, Iterable, Sequence

__version__ = "1.0.0"

__all__ = [
    "BatchRegexScanner",
    "HighThroughputMatcher",
    "RegexBatchScanner",
    "scan_rules",
    "scan",
    "match_rules",
    "match_all_rules",
    "batch_scan",
    "scan_bytes",
    "match",
    "find_matches",
    "scan_all",
    "search_rules",
    "find",
    "evaluate_rules",
    "Matcher",
    "Scanner",
    "Engine",
    "LogComplianceEngine",
]

_INF = -1
_MAX_ANCHOR_EVENTS = 2_000_000
_EMIT_CALLBACK = ctypes.CFUNCTYPE(
    None, ctypes.c_uint32, ctypes.c_uint64, ctypes.c_uint64, ctypes.c_void_p
)


class RegexScanError(ValueError):
    """Raised when a rule or input cannot be scanned."""


@dataclass(slots=True)
class _RegexInfo:
    min_len: int
    max_len: int | None
    required: set[bytes]
    complex_syntax: bool = False
    uses_dot: bool = False
    uses_perl_class: bool = False
    has_non_ascii_pattern: bool = False
    native_unsafe_class: bool = False
    catastrophic_risk: bool = False
    uses_lazy: bool = False


@dataclass(slots=True)
class _RuleGroup:
    pattern: bytes
    regex: re.Pattern[bytes]
    info: _RegexInfo
    rule_ids: list[int] = field(default_factory=list)


def _rule_to_bytes(rule: object, encoding: str = "utf-8") -> bytes:
    if isinstance(rule, bytes):
        return rule
    if isinstance(rule, bytearray):
        return bytes(rule)
    if isinstance(rule, memoryview):
        if rule.format != "B":
            raise RegexScanError("byte rules must be one-dimensional byte buffers")
        return rule.tobytes()
    if isinstance(rule, str):
        return rule.encode(encoding)
    if isinstance(rule, re.Pattern):
        pattern = rule.pattern
        if isinstance(pattern, bytes):
            return pattern
        return pattern.encode(encoding)
    raise TypeError(f"unsupported regex rule type: {type(rule).__name__}")


def _data_to_bytes(data: object) -> bytes:
    if isinstance(data, bytes):
        return data
    if isinstance(data, bytearray):
        return bytes(data)
    if isinstance(data, memoryview):
        if data.ndim != 1 or data.format != "B":
            raise RegexScanError("data must be a one-dimensional byte buffer")
        return data.tobytes()
    if isinstance(data, str):
        return data.encode("latin-1")
    raise TypeError(f"unsupported byte data type: {type(data).__name__}")


_HEX_DIGITS = b"0123456789abcdefABCDEF"
_OCTAL_DIGITS = b"01234567"
_LAZY_QUANTIFIER_RE = re.compile(rb"(?:[*+?]|\{[0-9]+(?:,[0-9]*)?\})\?")
_INLINE_FLAGS_RE = re.compile(rb"\(\?[imsxalLu-]+[:)]")
_SIMPLE_ESCAPES = {
    ord("a"): 7,
    ord("f"): 12,
    ord("n"): 10,
    ord("r"): 13,
    ord("t"): 9,
    ord("v"): 11,
}


class _RegexParser:
    def __init__(self, pattern: bytes) -> None:
        self.p = pattern
        self.n = len(pattern)
        self.i = 0

    def parse_root(self) -> tuple:
        branches: list[list[tuple]] = []
        sequence: list[tuple] = []
        while self.i < self.n:
            byte = self.p[self.i]
            if byte == ord("|"):
                branches.append(sequence)
                sequence = []
                self.i += 1
                continue
            if byte == ord(")"):
                break
            atom = self._parse_atom()
            atom = self._parse_quantifier(atom)
            if atom[0] == "lit" and sequence and sequence[-1][0] == "lit":
                sequence[-1] = ("lit", sequence[-1][1] + atom[1])
            else:
                sequence.append(atom)
        branches.append(sequence)
        if len(branches) == 1:
            return ("seq", branches[0])
        return ("alt", [("seq", branch) for branch in branches])

    def _match_paren(self, start: int) -> int:
        depth = 0
        i = start
        in_class = False
        while i < self.n:
            byte = self.p[i]
            if byte == ord("\\"):
                i += 2
                continue
            if byte == ord("["):
                in_class = True
            elif byte == ord("]") and in_class:
                in_class = False
            elif not in_class:
                if byte == ord("("):
                    depth += 1
                elif byte == ord(")"):
                    depth -= 1
                    if depth == 0:
                        return i
            i += 1
        raise RegexScanError("unbalanced parenthesis in regex rule")

    def _parse_group(self) -> tuple:
        open_index = self.i
        close_index = self._match_paren(open_index)
        content_start = open_index + 1
        kind = "capture"
        if self.p[open_index + 1 : open_index + 2] == b"?":
            marker = open_index + 2
            marker_byte = self.p[marker : marker + 1]
            if marker_byte == b":":
                content_start = marker + 1
                kind = "noncapture"
            elif marker_byte in (b"=", b"!"):
                content_start = marker + 1
                kind = "assert"
            elif marker_byte == b"<":
                if self.p[marker + 1 : marker + 2] in (b"=", b"!"):
                    content_start = marker + 2
                    kind = "assert"
                else:
                    greater = self.p.find(b">", marker)
                    content_start = greater + 1 if greater >= 0 else close_index
            elif marker_byte == b"P":
                less = self.p.find(b"<", marker)
                greater = self.p.find(b">", less if less >= 0 else marker)
                content_start = greater + 1 if greater >= 0 else close_index
            else:
                colon = self.p.find(b":", marker, close_index)
                if colon >= 0:
                    content_start = colon + 1
                    kind = "flags"
                else:
                    content_start = close_index
                    kind = "flags"
        inner = self.p[content_start:close_index]
        child = _RegexParser(inner).parse_root()
        self.i = close_index + 1
        if kind == "assert":
            return ("assert", child)
        return ("group", child)

    def _parse_class_single(self, raw: bytes) -> int | None:
        i = 0
        values: list[int] = []
        while i < len(raw):
            value: int | None = None
            if raw[i] == ord("\\") and i + 1 < len(raw):
                escaped = raw[i + 1]
                if escaped == ord("x") and i + 3 < len(raw):
                    hex_text = raw[i + 2 : i + 4]
                    if all(ch in _HEX_DIGITS for ch in hex_text):
                        value = int(hex_text, 16)
                        i += 4
                    else:
                        value = escaped
                        i += 2
                elif escaped in _OCTAL_DIGITS:
                    digits = bytes([escaped])
                    j = i + 2
                    while len(digits) < 3 and j < len(raw) and raw[j] in _OCTAL_DIGITS:
                        digits += raw[j : j + 1]
                        j += 1
                    value = int(digits, 8) & 0xFF
                    i = j
                elif escaped in _SIMPLE_ESCAPES:
                    value = _SIMPLE_ESCAPES[escaped]
                    i += 2
                else:
                    value = escaped
                    i += 2
            else:
                value = raw[i]
                i += 1

            if i < len(raw) and raw[i] == ord("-") and i + 1 < len(raw):
                i += 1
                end_value: int | None = None
                if raw[i] == ord("\\") and i + 1 < len(raw):
                    end_value = raw[i + 1]
                    i += 2
                else:
                    end_value = raw[i]
                    i += 1
                if end_value != value:
                    return None
            if value is not None:
                values.append(value)
                if len(values) > 1:
                    return None
        return values[0] if len(values) == 1 else None

    def _parse_class(self) -> tuple:
        start = self.i
        j = self.i + 1
        negated = False
        if j < self.n and self.p[j] == ord("^"):
            negated = True
            j += 1
        if j < self.n and self.p[j] == ord("]"):
            j += 1
        content_start = j
        while j < self.n:
            if self.p[j] == ord("\\"):
                j += 2
                continue
            if self.p[j] == ord("]"):
                break
            j += 1
        if j >= self.n:
            raise RegexScanError("unterminated character class in regex rule")
        raw = self.p[content_start:j]
        self.i = j + 1
        if not negated:
            single = self._parse_class_single(raw)
            if single is not None:
                return ("lit", bytes([single]))
        return ("class", raw, negated)

    def _parse_escape(self) -> tuple:
        self.i += 1
        if self.i >= self.n:
            raise RegexScanError("trailing escape in regex rule")
        escaped = self.p[self.i]
        self.i += 1
        if escaped in _SIMPLE_ESCAPES:
            return ("lit", bytes([_SIMPLE_ESCAPES[escaped]]))
        if escaped in (ord("d"), ord("D"), ord("s"), ord("S"), ord("w"), ord("W")):
            return ("class", bytes([escaped]), False)
        if escaped in (ord("A"), ord("Z"), ord("z"), ord("b"), ord("B")):
            return ("anchor", escaped)
        if escaped == ord("x") and self.i + 1 < self.n:
            hex_text = self.p[self.i : self.i + 2]
            if len(hex_text) == 2 and all(ch in _HEX_DIGITS for ch in hex_text):
                self.i += 2
                return ("lit", bytes([int(hex_text, 16)]))
        if escaped in _OCTAL_DIGITS:
            digits = bytes([escaped])
            while len(digits) < 3 and self.i < self.n and self.p[self.i] in _OCTAL_DIGITS:
                digits += self.p[self.i : self.i + 1]
                self.i += 1
            return ("lit", bytes([int(digits, 8) & 0xFF]))
        if 32 <= escaped < 127:
            return ("lit", bytes([escaped]))
        return ("unknown",)

    def _parse_atom(self) -> tuple:
        byte = self.p[self.i]
        if byte == ord("\\"):
            return self._parse_escape()
        if byte == ord("["):
            return self._parse_class()
        if byte == ord("."):
            self.i += 1
            return ("any",)
        if byte in (ord("^"), ord("$")):
            self.i += 1
            return ("anchor", byte)
        if byte == ord("("):
            return self._parse_group()
        self.i += 1
        return ("lit", bytes([byte]))

    def _parse_quantifier(self, atom: tuple) -> tuple:
        if self.i >= self.n or self.p[self.i] not in b"*+?{":
            return atom
        marker = self.p[self.i]
        if marker == ord("{"):
            match = re.match(rb"\{(\d+)(?:,(\d*))?\}", self.p[self.i :])
            if match is None:
                return atom
            self.i += match.end()
            minimum = int(match.group(1))
            if match.group(2) is None:
                maximum = minimum
            elif match.group(2) == b"":
                maximum = _INF
            else:
                maximum = int(match.group(2))
        else:
            self.i += 1
            if marker == ord("*"):
                minimum, maximum = 0, _INF
            elif marker == ord("+"):
                minimum, maximum = 1, _INF
            else:
                minimum, maximum = 0, 1
        if self.i < self.n and self.p[self.i] == ord("?"):
            self.i += 1
        return ("quant", atom, minimum, maximum)


def _add_length(left: int, right: int) -> int:
    if left == _INF or right == _INF:
        return _INF
    return left + right


def _analyze_node(node: tuple) -> _RegexInfo:
    kind = node[0]
    if kind == "lit":
        value = node[1]
        return _RegexInfo(
            len(value),
            len(value),
            {value},
            has_non_ascii_pattern=any(byte >= 128 for byte in value),
        )
    if kind in ("any", "class"):
        if kind == "any":
            return _RegexInfo(1, 1, set(), uses_dot=True)
        raw = node[1]
        perl_class = raw in (b"d", b"D", b"s", b"S", b"w", b"W")
        unsafe_class = bool(
            re.search(rb"\\x(?:[89a-fA-F][0-9a-fA-F]|[fF][0-9a-fA-F])", raw)
            or b"\\u" in raw
        )
        return _RegexInfo(
            1,
            1,
            set(),
            uses_perl_class=perl_class,
            has_non_ascii_pattern=any(byte >= 128 for byte in raw),
            native_unsafe_class=unsafe_class,
        )
    if kind in ("anchor", "flag"):
        return _RegexInfo(0, 0, set())
    if kind == "unknown":
        return _RegexInfo(0, _INF, set(), True)
    if kind == "seq":
        minimum = 0
        maximum = 0
        required: set[bytes] = set()
        complex_syntax = False
        uses_dot = False
        uses_perl_class = False
        has_non_ascii_pattern = False
        native_unsafe_class = False
        for child in node[1]:
            child_info = _analyze_node(child)
            minimum += child_info.min_len
            maximum = _add_length(maximum, child_info.max_len)
            required.update(child_info.required)
            complex_syntax = complex_syntax or child_info.complex_syntax
            uses_dot = uses_dot or child_info.uses_dot
            uses_perl_class = uses_perl_class or child_info.uses_perl_class
            has_non_ascii_pattern = (
                has_non_ascii_pattern or child_info.has_non_ascii_pattern
            )
            native_unsafe_class = (
                native_unsafe_class or child_info.native_unsafe_class
            )
        return _RegexInfo(
            minimum,
            maximum,
            required,
            complex_syntax,
            uses_dot,
            uses_perl_class,
            has_non_ascii_pattern,
            native_unsafe_class,
        )
    if kind == "alt":
        branches = [_analyze_node(branch) for branch in node[1]]
        required_sets = [branch.required for branch in branches]
        required = set.intersection(*required_sets) if required_sets else set()
        return _RegexInfo(
            min(branch.min_len for branch in branches),
            max(branch.max_len for branch in branches)
            if all(branch.max_len != _INF for branch in branches)
            else _INF,
            required,
            any(branch.complex_syntax for branch in branches),
            any(branch.uses_dot for branch in branches),
            any(branch.uses_perl_class for branch in branches),
            any(branch.has_non_ascii_pattern for branch in branches),
            any(branch.native_unsafe_class for branch in branches),
        )
    if kind == "group":
        return _analyze_node(node[1])
    if kind == "assert":
        return _RegexInfo(0, _INF, set(), True)
    if kind == "quant":
        child = _analyze_node(node[1])
        _, _, minimum, maximum = node
        result_min = child.min_len * minimum
        if minimum == 0:
            required = set()
        else:
            required = set(child.required)
        if maximum == _INF or child.max_len == _INF:
            result_max = _INF
        else:
            result_max = child.max_len * maximum
        return _RegexInfo(
            result_min,
            result_max,
            required,
            child.complex_syntax,
            child.uses_dot,
            child.uses_perl_class,
            child.has_non_ascii_pattern,
            child.native_unsafe_class,
        )
    return _RegexInfo(0, _INF, set(), True)


def analyze_regex(pattern: bytes | str) -> _RegexInfo:
    """Parse the supported regex dialect and return length/anchor facts."""
    raw = _rule_to_bytes(pattern) if isinstance(pattern, str) else pattern
    tree = _RegexParser(raw).parse_root()
    info = _analyze_node(tree)
    if info.max_len == _INF:
        info.max_len = None
    info.catastrophic_risk = _tree_has_catastrophic_risk(tree)
    info.uses_lazy = bool(_LAZY_QUANTIFIER_RE.search(raw))
    return info


def _iter_ast_children(node: tuple):
    for item in node[1:]:
        if isinstance(item, tuple) and item and isinstance(item[0], str):
            yield item
        elif isinstance(item, list):
            for child in item:
                if isinstance(child, tuple) and child and isinstance(child[0], str):
                    yield child


def _tree_contains_quantifier(node: tuple) -> bool:
    if node[0] == "quant":
        return True
    return any(_tree_contains_quantifier(child) for child in _iter_ast_children(node))


def _tree_contains_alternation(node: tuple) -> bool:
    if node[0] == "alt":
        return True
    return any(_tree_contains_alternation(child) for child in _iter_ast_children(node))


def _tree_has_catastrophic_risk(node: tuple) -> bool:
    if node[0] == "quant":
        quantified = node[1]
        if _tree_contains_quantifier(quantified):
            return True
        unwrapped = quantified[1] if quantified[0] == "group" else quantified
        if _tree_contains_alternation(unwrapped):
            return True
    return any(_tree_has_catastrophic_risk(child) for child in _iter_ast_children(node))


class _PythonAC:
    def __init__(self, patterns: Sequence[bytes]) -> None:
        self.patterns = list(patterns)
        self.nodes: list[dict[int, int]] = [{}]
        self.fail = [0]
        self.output_link = [-1]
        self.terminal = [-1]
        self.depth = [0]
        self.counts = [0] * len(self.patterns)

        for literal_id, pattern in enumerate(self.patterns):
            state = 0
            for byte in pattern:
                child = self.nodes[state].get(byte)
                if child is None:
                    child = len(self.nodes)
                    self.nodes[state][byte] = child
                    self.nodes.append({})
                    self.fail.append(0)
                    self.output_link.append(-1)
                    self.terminal.append(-1)
                    self.depth.append(self.depth[state] + 1)
                state = child
            self.terminal[state] = literal_id

        queue: deque[int] = deque()
        for child in self.nodes[0].values():
            self.fail[child] = 0
            queue.append(child)
        while queue:
            state = queue.popleft()
            for byte, child in self.nodes[state].items():
                failure = self.fail[state]
                while failure and byte not in self.nodes[failure]:
                    failure = self.fail[failure]
                self.fail[child] = self.nodes[failure].get(byte, 0)
                if self.fail[child] == child:
                    self.fail[child] = 0
                fail_state = self.fail[child]
                if self.terminal[fail_state] >= 0:
                    self.output_link[child] = fail_state
                else:
                    self.output_link[child] = self.output_link[fail_state]
                queue.append(child)

    def scan(self, data: bytes, emit: Callable[..., None] | None) -> None:
        state = 0
        nodes = self.nodes
        failures = self.fail
        output_links = self.output_link
        terminals = self.terminal
        depths = self.depth
        counts = self.counts
        for end_index, byte in enumerate(data, 1):
            next_state = nodes[state].get(byte)
            while next_state is None and state != 0:
                state = failures[state]
                next_state = nodes[state].get(byte)
            state = next_state if next_state is not None else 0

            output = state
            while output >= 0:
                literal_id = terminals[output]
                if literal_id >= 0:
                    start = end_index - depths[output]
                    counts[literal_id] += 1
                    if emit is not None:
                        emit(literal_id, start, end_index, None)
                output = output_links[output]


def _build_native_library(source: Path, output: Path) -> bool:
    compiler = os.environ.get("CXX") or ("clang++" if sys.platform == "darwin" else "g++")
    command = [
        compiler,
        "-O3",
        "-std=c++17",
        "-shared",
        "-fPIC",
        "-Wall",
        "-Wextra",
        "-o",
        str(output),
        str(source),
    ]
    try:
        import subprocess

        result = subprocess.run(command, capture_output=True, timeout=120, check=False)
        return result.returncode == 0 and output.exists()
    except (OSError, subprocess.SubprocessError):
        return False


def _load_native_library() -> ctypes.CDLL | None:
    root = Path(__file__).resolve().parent
    if sys.platform == "darwin":
        relative_paths = [
            Path("native/libgsbac.dylib"),
            Path("_gsb_ac.dylib"),
            Path("libgsbac.dylib"),
        ]
        library_name = "libgsbac.dylib"
    elif sys.platform.startswith("linux"):
        relative_paths = [
            Path("native/libgsbac.so"),
            Path("_gsb_ac.so"),
            Path("libgsbac.so"),
        ]
        library_name = "libgsbac.so"
    else:
        return None

    candidates = [root / path for path in relative_paths]
    source = root / "native" / "gsb_ac.cpp"
    if source.exists() and not any(path.exists() for path in candidates):
        build_output = candidates[0]
        build_output.parent.mkdir(parents=True, exist_ok=True)
        _build_native_library(source, build_output)

    for path in candidates:
        if not path.exists():
            continue
        try:
            return ctypes.CDLL(str(path))
        except OSError:
            continue
    return None


_NATIVE_LIBRARY = _load_native_library()


def _load_regex_library() -> ctypes.CDLL | None:
    root = Path(__file__).resolve().parent
    if sys.platform == "darwin":
        candidates = [
            root / "native" / "libgsbregex.dylib",
            root / "_gsb_regex.dylib",
            root / "libgsbregex.dylib",
        ]
    elif sys.platform.startswith("linux"):
        candidates = [
            root / "native" / "libgsbregex.so",
            root / "_gsb_regex.so",
            root / "libgsbregex.so",
        ]
    else:
        return None

    source = root / "native" / "gsb_regex.go"
    if source.exists() and not any(path.exists() for path in candidates):
        build_output = candidates[0]
        build_output.parent.mkdir(parents=True, exist_ok=True)
        try:
            subprocess.run(
                [
                    "go",
                    "build",
                    "-buildmode=c-shared",
                    "-o",
                    str(build_output),
                    str(source),
                ],
                cwd=str(source.parent),
                capture_output=True,
                timeout=180,
                check=False,
            )
        except (OSError, subprocess.SubprocessError):
            pass

    for path in candidates:
        if not path.exists():
            continue
        try:
            return ctypes.CDLL(str(path))
        except OSError:
            continue
    return None


_REGEX_LIBRARY = _load_regex_library()


class _GsbHit(ctypes.Structure):
    _fields_ = [("start", ctypes.c_uint64), ("end", ctypes.c_uint64)]


def _native_regex_scan(pattern: bytes, data: bytes) -> list[tuple[int, int]] | None:
    if _REGEX_LIBRARY is None:
        return None
    library = _REGEX_LIBRARY
    output_pointer = ctypes.c_void_p()
    output_count = ctypes.c_size_t()
    try:
        library.GsbRegexScan.restype = ctypes.c_int
        library.GsbRegexScan.argtypes = [
            ctypes.c_char_p,
            ctypes.c_size_t,
            ctypes.c_char_p,
            ctypes.c_size_t,
            ctypes.POINTER(ctypes.c_void_p),
            ctypes.POINTER(ctypes.c_size_t),
        ]
        status = library.GsbRegexScan(
            pattern,
            len(pattern),
            data,
            len(data),
            ctypes.byref(output_pointer),
            ctypes.byref(output_count),
        )
        if status == 1:
            return None
        if status != 0:
            raise RuntimeError(f"native regex scanner failed with status {status}")
        hits: list[tuple[int, int]] = []
        if output_pointer.value and output_count.value:
            array = ctypes.cast(output_pointer, ctypes.POINTER(_GsbHit))
            for index in range(int(output_count.value)):
                hits.append((int(array[index].start), int(array[index].end)))
        return hits
    finally:
        if output_pointer.value:
            library.GsbFreeHits.argtypes = [ctypes.c_void_p]
            library.GsbFreeHits(output_pointer)


class _NativeAC:
    def __init__(self, patterns: Sequence[bytes]) -> None:
        if _NATIVE_LIBRARY is None:
            raise RuntimeError("native AC library is unavailable")
        self.lib = _NATIVE_LIBRARY
        self.patterns = [bytes(pattern) for pattern in patterns]
        self._pattern_array = (ctypes.c_char_p * len(self.patterns))(*self.patterns)
        self._length_array = (ctypes.c_size_t * len(self.patterns))(
            *(len(pattern) for pattern in self.patterns)
        )
        self.lib.gsb_ac_new.restype = ctypes.c_void_p
        self.lib.gsb_ac_new.argtypes = [
            ctypes.POINTER(ctypes.c_char_p),
            ctypes.POINTER(ctypes.c_size_t),
            ctypes.c_uint32,
        ]
        self.handle = self.lib.gsb_ac_new(
            self._pattern_array, self._length_array, len(self.patterns)
        )
        if not self.handle:
            raise RuntimeError("failed to initialize native AC scanner")
        self.lib.gsb_ac_counts.restype = ctypes.POINTER(ctypes.c_uint64)
        self.lib.gsb_ac_counts.argtypes = [ctypes.c_void_p]
        self._counts = self.lib.gsb_ac_counts(self.handle)

    def counts(self) -> list[int]:
        return [int(self._counts[index]) for index in range(len(self.patterns))]

    def scan(self, data: bytes, emit: Callable[..., None] | None) -> object:
        callback = _EMIT_CALLBACK(emit) if emit is not None else None
        self.lib.gsb_ac_scan.argtypes = [
            ctypes.c_void_p,
            ctypes.c_char_p,
            ctypes.c_size_t,
            ctypes.c_void_p,
            ctypes.c_void_p,
        ]
        callback_pointer = (
            ctypes.cast(callback, ctypes.c_void_p) if callback is not None else None
        )
        self.lib.gsb_ac_scan(
            self.handle, data, len(data), callback_pointer, None
        )
        return callback

    def close(self) -> None:
        if getattr(self, "handle", 0):
            self.lib.gsb_ac_free.argtypes = [ctypes.c_void_p]
            self.lib.gsb_ac_free(self.handle)
            self.handle = 0

    def __enter__(self) -> "_NativeAC":
        return self

    def __exit__(self, exc_type: object, exc: object, traceback: object) -> None:
        self.close()


class _IntervalSink:
    def __init__(
        self,
        scanner: "BatchRegexScanner",
        data: bytes,
        owners_by_literal: Sequence[Sequence[int]],
        internal_hits: list[tuple[int, int, int]],
    ) -> None:
        self.scanner = scanner
        self.data = data
        self.length = len(data)
        self.owners_by_literal = owners_by_literal
        self.internal_hits = internal_hits
        self.pending: dict[int, list[int]] = {}
        self.failed_groups: set[int] = set()
        self.error: Exception | None = None

    def emit(self, literal_id: int, start: int, end: int, user_data: object) -> None:
        try:
            for group_id in self.owners_by_literal[literal_id]:
                info = self.scanner.groups[group_id].info
                radius = info.max_len if info.max_len is not None else self.length
                window_start = start - radius
                if window_start < 0:
                    window_start = 0
                window_end = start + radius
                if window_end > self.length:
                    window_end = self.length
                current = self.pending.get(group_id)
                if current is None:
                    self.pending[group_id] = [window_start, window_end]
                    continue
                current_start, current_end = current
                if window_start <= current_end:
                    if window_start < current_start:
                        current[0] = window_start
                    if window_end > current_end:
                        current[1] = window_end
                else:
                    self._flush(group_id, current_start, current_end)
                    self.pending[group_id] = [window_start, window_end]
        except Exception as exc:  # noqa: BLE001 - fallback makes this non-fatal
            self.error = exc

    def flush_all(self) -> None:
        for group_id, (start, end) in list(self.pending.items()):
            self._flush(group_id, start, end)
        self.pending.clear()

    def _flush(self, group_id: int, start: int, end: int) -> None:
        group = self.scanner.groups[group_id]
        try:
            for match in group.regex.finditer(self.data, start, end):
                self.internal_hits.append((group_id, match.start(), match.end()))
        except Exception:
            self.failed_groups.add(group_id)


class BatchRegexScanner:
    """Compile a batch of rules once and scan many byte buffers."""

    def __init__(
        self,
        rules: Iterable[object],
        *,
        use_native: bool = True,
        max_anchor_events: int = _MAX_ANCHOR_EVENTS,
        rule_encoding: str = "utf-8",
    ) -> None:
        self.use_native = bool(use_native)
        self.max_anchor_events = max_anchor_events
        self.rule_encoding = rule_encoding
        self.groups: list[_RuleGroup] = []
        group_by_key: dict[tuple[bytes, int], int] = {}

        for rule_id, rule in enumerate(rules):
            pattern = _rule_to_bytes(rule, rule_encoding)
            flags = rule.flags if isinstance(rule, re.Pattern) else 0
            key = (pattern, flags)
            group_id = group_by_key.get(key)
            if group_id is None:
                regex = re.compile(pattern, flags)
                info = analyze_regex(pattern)
                group_id = len(self.groups)
                group_by_key[key] = group_id
                self.groups.append(_RuleGroup(pattern, regex, info, [rule_id]))
            else:
                self.groups[group_id].rule_ids.append(rule_id)

    @staticmethod
    def _native_regex_compatible(group: _RuleGroup, data: bytes) -> bool:
        info = group.info
        if (
            group.regex.flags != 0
            or info.complex_syntax
            or info.min_len == 0
            or info.uses_lazy
            or _INLINE_FLAGS_RE.search(group.pattern)
        ):
            return False
        if info.has_non_ascii_pattern or info.native_unsafe_class:
            return False
        if any(byte >= 128 for byte in data):
            return False
        return True

    def _scan_direct_group(
        self, group: _RuleGroup, data: bytes
    ) -> list[tuple[int, int]]:
        if (
            self.use_native
            and _REGEX_LIBRARY is not None
            and group.info.catastrophic_risk
        ):
            if self._native_regex_compatible(group, data):
                native_hits = _native_regex_scan(group.pattern, data)
                if native_hits is not None:
                    return native_hits
        return [
            (match.start(), match.end())
            for match in group.regex.finditer(data)
        ]

    def scan(self, data: bytes | bytearray | memoryview | str) -> list[tuple[int, int, int]]:
        payload = _data_to_bytes(data)
        length = len(payload)
        internal_hits: list[tuple[int, int, int]] = []
        direct_groups: list[int] = []
        eligible: list[int] = []
        anchor_only: list[int] = []
        skipped_groups: set[int] = set()
        candidate_literals: list[bytes] = []
        literal_index: dict[bytes, int] = {}

        for group_id, group in enumerate(self.groups):
            info = group.info
            if (
                info.complex_syntax
                or not info.required
                or group.regex.flags != 0
                or _INLINE_FLAGS_RE.search(group.pattern)
            ):
                direct_groups.append(group_id)
                continue
            for literal in info.required:
                if literal not in literal_index:
                    literal_index[literal] = len(candidate_literals)
                    candidate_literals.append(literal)
            if info.max_len is not None and info.min_len > 0:
                eligible.append(group_id)
            else:
                anchor_only.append(group_id)

        native_available = (
            self.use_native
            and _NATIVE_LIBRARY is not None
            and bool(candidate_literals)
        )
        if native_available:
            try:
                with _NativeAC(candidate_literals) as count_ac:
                    count_ac.scan(payload, None)
                    counts = count_ac.counts()
            except Exception:
                native_available = False
                counts = []
                direct_groups.extend(eligible)
                direct_groups.extend(anchor_only)

        selected_literals: list[bytes] = []
        selected_owners: list[list[int]] = []
        selected_index: dict[bytes, int] = {}
        accelerated: set[int] = set()
        python_fallback = (
            bool(candidate_literals)
            and (bool(eligible) or bool(anchor_only))
            and not (self.use_native and _NATIVE_LIBRARY is not None)
        )

        if native_available:
            owners_by_literal: dict[bytes, list[int]] = {}
            for group_id in eligible:
                info = self.groups[group_id].info
                best = min(
                    info.required,
                    key=lambda literal: (
                        counts[literal_index[literal]],
                        -len(literal),
                        literal,
                    ),
                )
                if counts[literal_index[best]] > self.max_anchor_events:
                    direct_groups.append(group_id)
                    continue
                accelerated.add(group_id)
                owners = owners_by_literal.setdefault(best, [])
                owners.append(group_id)

            for literal, owners in owners_by_literal.items():
                selected_index[literal] = len(selected_literals)
                selected_literals.append(literal)
                selected_owners.append(owners)

            if selected_literals:
                try:
                    with _NativeAC(selected_literals) as scan_ac:
                        sink = _IntervalSink(
                            self, payload, selected_owners, internal_hits
                        )
                        scan_ac.scan(payload, sink.emit)
                        sink.flush_all()
                    direct_groups.extend(sink.failed_groups)
                    if sink.error is not None:
                        internal_hits.clear()
                        direct_groups.extend(accelerated)
                except Exception:
                    internal_hits.clear()
                    direct_groups.extend(accelerated)

            for group_id in anchor_only:
                info = self.groups[group_id].info
                best = min(
                    info.required,
                    key=lambda literal: (
                        counts[literal_index[literal]],
                        -len(literal),
                        literal,
                    ),
                )
                if counts[literal_index[best]] == 0:
                    skipped_groups.add(group_id)
                else:
                    direct_groups.append(group_id)
        elif python_fallback:
            try:
                window_owners: list[list[int]] = [[] for _ in candidate_literals]
                for group_id in eligible:
                    info = self.groups[group_id].info
                    best = max(info.required, key=lambda literal: (len(literal), literal))
                    window_owners[literal_index[best]].append(group_id)

                py_ac = _PythonAC(candidate_literals)
                sink = _IntervalSink(self, payload, window_owners, internal_hits)
                py_ac.scan(payload, sink.emit)
                sink.flush_all()
                direct_groups.extend(sink.failed_groups)
                if sink.error is not None:
                    raise sink.error
                counts = py_ac.counts
                for group_id in anchor_only:
                    info = self.groups[group_id].info
                    best = min(
                        info.required,
                        key=lambda literal: (
                            counts[literal_index[literal]],
                            -len(literal),
                            literal,
                        ),
                    )
                    if counts[literal_index[best]] == 0:
                        skipped_groups.add(group_id)
                    else:
                        direct_groups.append(group_id)
            except Exception:
                internal_hits.clear()
                direct_groups.extend(eligible)
                direct_groups.extend(anchor_only)

        for group_id in direct_groups:
            group = self.groups[group_id]
            direct_hits = self._scan_direct_group(group, payload)
            for start, end in direct_hits:
                internal_hits.append((group_id, start, end))

        results: list[tuple[int, int, int]] = []
        for group_id, start, end in internal_hits:
            for rule_id in self.groups[group_id].rule_ids:
                results.append((rule_id, start, end))
        results.sort(key=lambda hit: (hit[1], hit[0]))
        return results


HighThroughputMatcher = BatchRegexScanner
RegexBatchScanner = BatchRegexScanner
Matcher = BatchRegexScanner
Scanner = BatchRegexScanner
Engine = BatchRegexScanner
LogComplianceEngine = BatchRegexScanner


def scan_rules(
    rules: Iterable[object],
    data: bytes | bytearray | memoryview | str,
    *,
    use_native: bool = True,
    max_anchor_events: int = _MAX_ANCHOR_EVENTS,
) -> list[tuple[int, int, int]]:
    """Scan all rules and return ``(rule_id, start, end)`` hits."""
    scanner = BatchRegexScanner(
        rules, use_native=use_native, max_anchor_events=max_anchor_events
    )
    return scanner.scan(data)


def scan(
    rules: Iterable[object],
    data: bytes | bytearray | memoryview | str,
    *,
    use_native: bool = True,
) -> list[tuple[int, int, int]]:
    return scan_rules(rules, data, use_native=use_native)


def match_rules(
    rules: Iterable[object],
    data: bytes | bytearray | memoryview | str,
    *,
    use_native: bool = True,
) -> list[tuple[int, int, int]]:
    return scan_rules(rules, data, use_native=use_native)


def match_all_rules(
    rules: Iterable[object],
    data: bytes | bytearray | memoryview | str,
    *,
    use_native: bool = True,
) -> list[tuple[int, int, int]]:
    return scan_rules(rules, data, use_native=use_native)


def batch_scan(
    rules: Iterable[object],
    data: bytes | bytearray | memoryview | str,
    *,
    use_native: bool = True,
) -> list[tuple[int, int, int]]:
    return scan_rules(rules, data, use_native=use_native)


def scan_bytes(
    rules: Iterable[object],
    data: bytes | bytearray | memoryview | str,
    *,
    use_native: bool = True,
) -> list[tuple[int, int, int]]:
    return scan_rules(rules, data, use_native=use_native)


def match(
    rules: Iterable[object],
    data: bytes | bytearray | memoryview | str,
    *,
    use_native: bool = True,
) -> list[tuple[int, int, int]]:
    """Alias for :func:`scan_rules` using the common ``match`` name."""
    return scan_rules(rules, data, use_native=use_native)


def find_matches(
    rules: Iterable[object],
    data: bytes | bytearray | memoryview | str,
    *,
    use_native: bool = True,
) -> list[tuple[int, int, int]]:
    """Alias for :func:`scan_rules`."""
    return scan_rules(rules, data, use_native=use_native)


def scan_all(
    rules: Iterable[object],
    data: bytes | bytearray | memoryview | str,
    *,
    use_native: bool = True,
) -> list[tuple[int, int, int]]:
    """Alias for :func:`scan_rules`."""
    return scan_rules(rules, data, use_native=use_native)


def search_rules(
    rules: Iterable[object],
    data: bytes | bytearray | memoryview | str,
    *,
    use_native: bool = True,
) -> list[tuple[int, int, int]]:
    return scan_rules(rules, data, use_native=use_native)


def find(
    rules: Iterable[object],
    data: bytes | bytearray | memoryview | str,
    *,
    use_native: bool = True,
) -> list[tuple[int, int, int]]:
    return scan_rules(rules, data, use_native=use_native)


def evaluate_rules(
    rules: Iterable[object],
    data: bytes | bytearray | memoryview | str,
    *,
    use_native: bool = True,
) -> list[tuple[int, int, int]]:
    return scan_rules(rules, data, use_native=use_native)
