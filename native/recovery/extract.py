"""Build small C++ probes from the actual v1.4.0 call sites in isolated copies."""

import hashlib
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile


# File hashes at 1e1e7e4d25a30110789b045b2261482610417873. Check the actual
# inputs so a dirty checkout cannot silently change the control group.
PINNED = {
    "tip_edit_session.cc": "e7786d7943ddd470a07a7efe8132cf9f5c5be4da09ae557dd80527c71c76b399",
    "tip_keyevent_handler.cc": "7a2590231320ae956f1c89e76e09be07fcc14add23610529b57b55e5266de68f",
    "tip_text_service.cc": "ab5018522d3ecfbe0d3e43a2a16cda3899e9a4c04e2e4360416db0867e6f8d21",
    "tip_text_service.h": "de9e2bd6fcea9276610a69d0c681314927c1cd06d80e9186fa09b24b7eda3b9e",
}
TIP = Path("src/win32/tip")
PATCHES = Path(__file__).resolve().parents[2]


def section(text, start, end):
    if text.count(start) != 1:
        raise ValueError(f"Expected exactly one {start}")
    first = text.index(start)
    return text[first:text.index(end, first)]


def probe(tip):
    service = (tip / "tip_text_service.cc").read_text(encoding="utf-8")
    access = section(service, "  TipPrivateContext* GetPrivateContext(",
                     "  TipThreadContext* GetThreadContext(")
    dispatch = section(service, "  HRESULT DispatchKeyWithDiagnostic(",
                       "  void StopFocusIndicatorMouseTimer(")
    contents = [access.replace(" override {", " {"), dispatch]
    keys = (tip / "tip_keyevent_handler.cc").read_text(encoding="utf-8")
    edit = (tip / "tip_edit_session.cc").read_text(encoding="utf-8")
    for name, code, signature in (
        ("TestKey", keys, "HRESULT OnTestKey("),
        ("Key", keys, "HRESULT OnKey("),
        ("Open", edit, "bool TipEditSession::SwitchInputModeAsync("),
    ):
        body = section(code, signature, "\n}")
        calls = re.findall(
            r"TipPrivateContext\* private_context =\s*text_service->"
            r"(Get(?:OrCreate)?PrivateContext)\(context(?:\.get\(\))?\);",
            body,
        )
        if len(calls) != 1:
            raise ValueError(f"Missing or ambiguous lookup in {signature}")
        contents.append(f"TipPrivateContext* {name}(ITfContext* c) {{ return {calls[0]}(c); }}")
        if name != "Open":
            # Preserve the real missing-context early return. Stop before
            # keyboard access, server IPC or any interaction with the IME.
            guard = section(body, "  TipPrivateContext* private_context =", "\n  }\n")
            contents.append(f"""
static HRESULT On{name}(TipTextService* text_service, ITfContext* context, WPARAM, LPARAM, BOOL* eaten) {{
{guard}
  }}
  return text_service->Process(private_context, eaten);
}}""")
    return "\n".join(contents)


def generate(source, output):
    with tempfile.TemporaryDirectory() as scratch:
        tip = Path(scratch) / TIP
        tip.mkdir(parents=True)
        for name, digest in PINNED.items():
            data = (source / TIP / name).read_bytes().replace(b"\r\n", b"\n")
            if hashlib.sha256(data).hexdigest() != digest:
                raise ValueError(f"Expected pinned Mozkey v1.4.0 source: {name}")
            (tip / name).write_bytes(data)
        files = (*PINNED, "tip_diagnostic_trace.h", "tip_diagnostic_trace.cc")
        filters = [f"--include={TIP.as_posix()}/{name}" for name in files]
        for variant, patch in (("baseline", "Mozkey-v1.4.0-diagnostics.patch"),
                               ("recovery", "Mozkey-545-focus.patch"),
                               ("producer", "native/recovery/producer/RecoveryProbe.patch")):
            # A build may set its temp directory inside the source checkout.
            # Keep git apply rooted at the disposable tree in that case too.
            env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(Path(scratch).parent))
            subprocess.run(["git", "apply", *filters, "--", PATCHES / patch],
                           cwd=scratch, env=env, check=True)
            trace = (tip / "tip_diagnostic_trace.h").read_text(encoding="utf-8")
            observation = section(trace, "class TipKeyObservation {", "\n};") + "\n};\n"
            directory = output / variant
            directory.mkdir(parents=True, exist_ok=True)
            if variant == "producer":
                window = section(trace, "class TipRecoveryWindow {", "void TraceRecoveredToggle(")
                (directory / "Observer.inc").write_text(window, encoding="utf-8")
            (directory / "Observation.inc").write_text(observation, encoding="utf-8")
            (directory / "Lookup.inc").write_text(probe(tip), encoding="utf-8")


if __name__ == "__main__":
    generate(Path(sys.argv[1]), Path(sys.argv[2]))
