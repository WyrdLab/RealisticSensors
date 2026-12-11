"""The context key and value rules exist twice: the C++ (USensorWorldSubsystem::CheckContextKey /
CheckContextValue) and validate_json.py. RS ADR-0047 ("Keys and values") says a test holds them equal:
this one reads the C++ source and fails when the Python constants differ. A parse that finds nothing
FAILS, never skips: the C++ moving or being reworded must be seen here."""
import importlib.util
import pathlib
import re

_RENDER_API = pathlib.Path(__file__).resolve().parents[1]
_RS = _RENDER_API.parents[1]
_HEADER = _RS / "Source/RealisticSensors/Public/Control/SensorWorldSubsystem.h"
_CONTEXT_CPP = _RS / "Source/RealisticSensors/Private/Control/SensorWorldContext.cpp"

spec = importlib.util.spec_from_file_location("validate_json", _RENDER_API / "validate_json.py")
vj = importlib.util.module_from_spec(spec); spec.loader.exec_module(vj)


def _constant(name):
    text = _HEADER.read_text(encoding="utf-8")
    found = re.findall(rf"\bstatic\s+constexpr\s+int32\s+{name}\s*=\s*(\d+)\s*;", text)
    assert len(found) == 1, f"{name} not found once in {_HEADER.name} (found {found}): update this test's parse"
    return int(found[0])


def _cpp_key_characters():
    """The characters CheckContextKey's `bAllowed` expression lets through, parsed from its ranges and singles."""
    text = _CONTEXT_CPP.read_text(encoding="utf-8")
    body = re.search(r"bool\s+USensorWorldSubsystem::CheckContextKey\s*\(.*?\n\}", text, re.S)
    assert body, f"CheckContextKey's body not found in {_CONTEXT_CPP.name}: update this test's parse"
    allowed = re.search(r"const\s+bool\s+bAllowed\s*=(.*?);", body.group(0), re.S)
    assert allowed, "CheckContextKey's `bAllowed` expression not found: update this test's parse"
    expr = allowed.group(1)
    ranges = re.findall(r"C\s*>=\s*TEXT\('(.)'\)\s*&&\s*C\s*<=\s*TEXT\('(.)'\)", expr)
    singles = re.findall(r"C\s*==\s*TEXT\('(.)'\)", expr)
    # Every comparison in the expression must be one of the two parsed shapes: a third shape (a function
    # call, a new operator) would otherwise be dropped silently.
    assert len(re.findall(r"\bC\b", expr)) == 2 * len(ranges) + len(singles), (
        f"CheckContextKey's `bAllowed` has a term this test does not parse: {expr.strip()!r}")
    assert ranges and singles, f"no ranges or no single characters parsed from {expr.strip()!r}"
    chars = {c for lo, hi in ranges for c in map(chr, range(ord(lo), ord(hi) + 1))}
    return chars | set(singles)


def test_the_max_key_length_is_the_cpp_one():
    assert vj.CONTEXT_KEY_MAX_LENGTH == _constant("MaxContextKeyLength")


def test_the_max_value_length_is_the_cpp_one():
    assert vj.CONTEXT_VALUE_MAX_LENGTH == _constant("MaxContextValueLength")


def test_the_key_characters_are_the_cpp_ones():
    cpp = _cpp_key_characters()
    # Every Basic Multilingual Plane character (the C++ loop reads UTF-16 units), surrogates aside.
    python = {c for c in map(chr, range(0x10000))
              if not 0xD800 <= ord(c) <= 0xDFFF and vj.check_context_key(c) is None}
    assert python == cpp, f"only in Python: {sorted(python - cpp)}; only in C++: {sorted(cpp - python)}"
