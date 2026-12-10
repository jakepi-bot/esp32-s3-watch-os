"""Summarising a transcript with the user's own model.

`ctx.llm` is Hermes's supported plugin LLM lane: host-owned credentials, and the call
follows whatever provider the user is signed into. A model override only works when
the user granted the plugin that capability, so this module tries the configured
model first and quietly falls back to the active model if it is refused - a memo is
worth more than a strict model choice.
"""

from __future__ import annotations

import re
from dataclasses import dataclass
from typing import Any

STYLES = {
    "bullets": "3-5 short bullets, each one idea, no bullet nesting",
    "prose": "one short paragraph of 2-4 sentences",
    "actions": "a one-line summary, then a 'Next steps' list of concrete actions, or 'none'",
}


@dataclass
class Summary:
    title: str
    body: str
    model: str
    fallback: bool = False
    error: str = ""


def _prompt(transcript: str, style: str, words: int) -> list[dict[str, str]]:
    shape = STYLES.get(style, STYLES["bullets"])
    return [
        {
            "role": "system",
            "content": (
                "You file voice memos for a person who will read this weeks later. "
                "Reply in exactly this shape and nothing else:\n"
                "TITLE: <at most 6 words, no quotes, no trailing period>\n"
                "<the summary>\n\n"
                f"Summary shape: {shape}. Stay under {words} words. "
                "Keep names, numbers, dates and decisions exactly as spoken. "
                "If the transcript is empty, garbled or only noise, reply "
                "'TITLE: Unusable recording' and then 'No speech was recognised.'"
            ),
        },
        {"role": "user", "content": transcript.strip() or "(silence)"},
    ]


def _split_title(text: str) -> tuple[str, str]:
    """Pull `TITLE: ...` off the front; tolerate a model that forgets the label."""
    lines = [ln for ln in text.strip().splitlines() if ln.strip()]
    if not lines:
        return "Voice memo", ""
    m = re.match(r"^\s*(?:#+\s*)?TITLE\s*:\s*(.+)$", lines[0], re.I)
    if m:
        return m.group(1).strip().strip('"*').rstrip(".")[:80], "\n".join(lines[1:]).strip()
    return "Voice memo", text.strip()


def summarize(ctx: Any, transcript: str, model: str = "", style: str = "bullets", words: int = 90) -> Summary:
    messages = _prompt(transcript, style, words)
    used_model = model

    def call(model_name: str):
        kwargs: dict[str, Any] = {
            "messages": messages,
            "max_tokens": 400,
            "temperature": 0.2,
            "purpose": "hermes-watch.memo-summary",
        }
        if model_name:
            kwargs["model"] = model_name
        return ctx.llm.complete(**kwargs)

    try:
        result = call(model)
        text = (getattr(result, "text", "") or "").strip()
        title, body = _split_title(text)
        return Summary(title, body, used_model or "active", error="")
    except Exception as first:  # noqa: BLE001 - refusal or provider failure both land here
        if model:
            try:
                result = call("")
                text = (getattr(result, "text", "") or "").strip()
                title, body = _split_title(text)
                return Summary(title, body, "active",
                               fallback=True,
                               error=f"model override refused, used the active model ({first})")
            except Exception as second:  # noqa: BLE001
                return Summary("Voice memo", "", "none", error=f"{second}")
        return Summary("Voice memo", "", "none", error=f"{first}")
