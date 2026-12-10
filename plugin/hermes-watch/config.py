"""Settings for the watch memo plugin.

Every value can be set by the user; every value has a default that is derived from
the Hermes install it lives in, so a fresh install works without editing anything.

    hermes watch setup          # asks the questions, writes plugins.hermes-watch.*
    hermes config set plugins.hermes-watch.obsidian_dir ~/obsidian/Memos

Nothing secret lives here. The device token is generated on first start and kept in
the plugin's data directory (see store.token_path()).
"""

from __future__ import annotations

import os
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

PLUGIN_NAME = "hermes-watch"

#: Candidate Obsidian vault locations, most common first. A vault is only accepted if
#: it looks like one (a .obsidian directory), so a plain ~/obsidian folder still works.
VAULT_HINTS = ("~/obsidian", "~/Obsidian", "~/Documents/Obsidian", "~/Documents/obsidian")

DEFAULT_PORT = 8766
DEFAULT_SUBFOLDER = "Memos"


@dataclass
class Settings:
    obsidian_dir: Path
    attachment_subdir: str = "attachments"
    stt_model: str = ""            # "" -> whatever Hermes is configured to use
    stt_language: str = ""
    summary_model: str = ""        # "" -> the model this Hermes is currently using
    summary_style: str = "bullets"  # bullets | prose | actions
    summary_words: int = 90
    host: str = "0.0.0.0"
    port: int = DEFAULT_PORT
    auto_start: bool = True
    keep_audio: bool = True
    hermes_defaults: dict[str, Any] = field(default_factory=dict)

    def as_dict(self) -> dict[str, Any]:
        d = {k: v for k, v in self.__dict__.items() if k != "hermes_defaults"}
        d["obsidian_dir"] = str(self.obsidian_dir)
        d["hermes_defaults"] = self.hermes_defaults
        return d


def _looks_like_vault(path: Path) -> bool:
    return (path / ".obsidian").is_dir()


def default_obsidian_dir() -> Path:
    """Where memos should go when the user has not said.

    Prefers a real Obsidian vault, then a plain folder called obsidian, then the
    user's Documents. Never invents a path outside the home directory.
    """
    for hint in VAULT_HINTS:
        p = Path(os.path.expanduser(hint))
        if p.is_dir():
            return p / DEFAULT_SUBFOLDER
    return Path.home() / DEFAULT_SUBFOLDER


def hermes_defaults() -> dict[str, Any]:
    """What this Hermes install is already configured to use.

    Read-only and best effort: an older or a heavily customised install may not have
    these keys, and the plugin still works with its own fallbacks.
    """
    out: dict[str, Any] = {}

    def dig(cfg: Any, *path: str) -> str:
        cur = cfg
        for key in path:
            if not isinstance(cur, dict) or key not in cur:
                return ""
            cur = cur[key]
        return cur if isinstance(cur, str) else ""

    try:
        # load_root_config() is a documented plugin surface: the root home's merged
        # config, whatever profile the caller runs in.
        from hermes_cli.config_effective import load_root_config  # type: ignore

        cfg = load_root_config()
        model = cfg.get("model") if isinstance(cfg, dict) else None
        out["model"] = dig(cfg, "model", "default") or (model if isinstance(model, str) else "")
        out["stt_provider"] = dig(cfg, "stt", "provider")
        out["stt_model"] = (dig(cfg, "stt", "local", "model")
                            or dig(cfg, "stt", "model")
                            or dig(cfg, "voice", "speech_server", "transcription_model"))
        out["profile"] = os.environ.get("HERMES_PROFILE", "") or ""
    except Exception as exc:  # noqa: BLE001 - never break registration over a default
        out["error"] = f"{type(exc).__name__}: {exc}"
    return out


def load(ctx: Any) -> Settings:
    """Build Settings from ctx.get_config(), filling gaps with install defaults."""
    defaults = hermes_defaults()

    def get(key: str, fallback: Any = "") -> Any:
        try:
            return ctx.get_config(key, default=fallback)
        except Exception:  # noqa: BLE001 - a missing key must not fail the plugin
            return fallback

    obs = get("obsidian_dir", "") or os.environ.get("WATCH_OBSIDIAN_DIR", "")
    obsidian_dir = Path(os.path.expanduser(str(obs))) if obs else default_obsidian_dir()

    return Settings(
        obsidian_dir=obsidian_dir,
        attachment_subdir=str(get("attachment_subdir", "attachments")),
        stt_model=str(get("stt_model", "") or ""),
        stt_language=str(get("stt_language", "") or ""),
        summary_model=str(get("summary_model", "") or ""),
        summary_style=str(get("summary_style", "bullets") or "bullets"),
        summary_words=int(get("summary_words", 90) or 90),
        host=str(get("host", "0.0.0.0") or "0.0.0.0"),
        port=int(get("port", DEFAULT_PORT) or DEFAULT_PORT),
        auto_start=bool(get("auto_start", True)),
        keep_audio=bool(get("keep_audio", True)),
        hermes_defaults=defaults,
    )


def describe(s: Settings) -> str:
    """Human-readable summary for `hermes watch status` and the watch_status tool."""
    stt = s.stt_model or s.hermes_defaults.get("stt_model") or "Hermes default"
    model = s.summary_model or s.hermes_defaults.get("model") or "Hermes active model"
    vault = s.obsidian_dir
    known = "vault" if _looks_like_vault(vault.parent if vault.name == DEFAULT_SUBFOLDER else vault) else "folder"
    return (
        f"memos folder : {vault} ({known})\n"
        f"speech-to-text: {stt}\n"
        f"summary model : {model}\n"
        f"style         : {s.summary_style}, about {s.summary_words} words\n"
        f"listening     : {s.host}:{s.port}\n"
    )
