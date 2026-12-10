"""Live check: real whisper transcription + the real filing path.

Not shipped with the plugin (it needs a speech sample and a working STT backend);
kept in the repo as the manual verification step for maintainers.
"""
import importlib.util
import sys
import tempfile
from pathlib import Path

PKG = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("hermes_watch", PKG / "__init__.py",
                                              submodule_search_locations=[str(PKG)])
pkg = importlib.util.module_from_spec(spec)
sys.modules["hermes_watch"] = pkg
spec.loader.exec_module(pkg)

from hermes_watch import config, pipeline, store

WAV = sys.argv[1] if len(sys.argv) > 1 else "/tmp/wt/t.wav"
VAULT = f"{tempfile.mkdtemp()}/vault/Memos"


class Llm:
    def complete(self, messages, **kw):
        class R:
            pass
        r = R()
        r.text = "TITLE: Dentist and stamps\n- Call the dentist at 9\n- Buy stamps"
        return r


class Ctx:
    llm = Llm.__new__(Llm)

    def get_config(self, k, default=None):
        return {"obsidian_dir": VAULT}.get(k, default)


ctx = Ctx()
ctx.llm = Llm()
s = config.load(ctx)
memo = store.store_recording(Path(WAV).read_bytes(),
                            {"device_id": "live-test", "recorded_at": "2026-12-10T18:30:00Z",
                             "duration_seconds": "6"})
out = pipeline.process(ctx, s, memo)
print("ok:", out.ok, "| problems:", out.problems)
print("note:", out.note)
print("TRANSCRIPT-->", out.transcript[:160])
print("---- NOTE ----")
print(Path(out.note).read_text()[:700])
