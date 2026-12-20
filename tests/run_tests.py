#!/usr/bin/env python3
"""Integration tests for the rime-aime plugin.

Drives the headless harness (build/ai_candidate_test) against a mock LLM server.
Run `make plugin test-runtime tests` first.
"""
from __future__ import annotations

import os
import fcntl
import importlib.machinery
import importlib.util
import json
import pty
import select
import shutil
import struct
import subprocess
import sys
import tempfile
import termios
import time
import traceback
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(Path(__file__).resolve().parent))

from mock_llm_server import MockLLMServer  # noqa: E402

TEST_BIN = ROOT / "build" / "ai_candidate_test"
MEMORY_TEST_BIN = ROOT / "build" / "memory_test"
RECIPE_FILES = ["rime_aime.schema.yaml", "rime_aime.dict.yaml"]
SHARED_DIR = os.environ.get(
    "AIC_SHARED_DIR", "/Library/Input Methods/Squirrel.app/Contents/SharedSupport"
)


def write_config(user_dir: Path, server: MockLLMServer, **overrides) -> None:
    provider = overrides.get("provider", "openai")
    if provider == "anthropic":
        default_url = f"http://{server.host}:{server.port}/v1/messages"
    else:
        default_url = f"http://{server.host}:{server.port}/v1/chat/completions"
    values = {
        "enabled": True,
        "provider": provider,
        "api_url": overrides.get("api_url", default_url),
        "api_key": overrides.get("api_key", "test-key"),
        "model": overrides.get("model", "mock-model"),
        "debounce_ms": overrides.get("debounce_ms", 120),
        "min_input_length": overrides.get("min_input_length", 2),
        "max_input_length": overrides.get("max_input_length", 120),
        "timeout_ms": overrides.get("timeout_ms", 5000),
        "connect_timeout_ms": 1000,
        "max_tokens": 64,
        "temperature": 0.2,
        "context_chars": overrides.get("context_chars", 0),
        "position": overrides.get("position", "first"),
        "result_count": overrides.get("result_count", 1),
        "multi_min_input_length": overrides.get("multi_min_input_length", 12),
        "comment": "✨ AI",
        "debug": True,
    }
    for key in (
        "auto_learn",
        "ai_profile",
        "ai_profile_min_commits",
        "ai_profile_interval_minutes",
    ):
        if key in overrides:
            values[key] = overrides[key]
    if overrides.get("thinking") is not None:
        values["thinking"] = overrides["thinking"]
    if overrides.get("reasoning_effort"):
        values["reasoning_effort"] = overrides["reasoning_effort"]
    lines = []
    for key, value in values.items():
        if isinstance(value, bool):
            rendered = "true" if value else "false"
        elif isinstance(value, str):
            rendered = value
        else:
            rendered = str(value)
        lines.append(f"{key}: {rendered}")
    (user_dir / "ai_candidate.yaml").write_text(
        "\n".join(lines) + "\n", encoding="utf-8"
    )
    # Standalone recipe schema/dictionary: nothing is patched onto luna_pinyin.
    for rel in RECIPE_FILES:
        shutil.copy2(ROOT / rel, user_dir / rel)
    (user_dir / "default.custom.yaml").write_text(
        "patch:\n"
        "  schema_list:\n"
        "    - schema: rime_aime\n"
        "    - schema: luna_pinyin\n"
        "    - schema: luna_pinyin_simp\n",
        encoding="utf-8",
    )


def parse_harness_output(text: str) -> dict:
    result = {"contexts": {}, "notifications": [], "stderr": ""}
    for line in text.splitlines():
        parts = line.split("\x1f")
        if parts[0] == "PREEDIT":
            result["contexts"].setdefault(parts[1], {"preedit": parts[2], "candidates": []})
            result["contexts"][parts[1]]["preedit"] = parts[2]
        elif parts[0] == "CAND":
            result["contexts"].setdefault(parts[1], {"preedit": "", "candidates": []})
            result["contexts"][parts[1]]["candidates"].append(
                {"index": int(parts[2]), "text": parts[3], "comment": parts[4]}
            )
        elif parts[0] == "NOTIFY":
            result["notifications"].append((parts[1], parts[2]))
    return result


def run_harness(user_dir: Path, **env_overrides) -> tuple[dict, str, float]:
    env = os.environ.copy()
    env.update(
        {
            "AIC_USER_DIR": str(user_dir),
            "AIC_SHARED_DIR": SHARED_DIR,
            "AIC_SCHEMA": env_overrides.get("schema", "rime_aime"),
            "AIC_KEYS": env_overrides.get("keys", "zhegewentixuyaozaitaoluyixia"),
            "AIC_WAIT_MS": str(env_overrides.get("wait_ms", 4000)),
            "AIC_PAUSE_MS": str(env_overrides.get("pause_ms", 0)),
            "AIC_EXTRA_KEYS": env_overrides.get("extra_keys", ""),
            "AIC_COMMIT_KEYS": env_overrides.get("commit_keys", ""),
            "AIC_COMMIT_WAIT_MS": str(env_overrides.get("commit_wait_ms", 0)),
        }
    )
    started = time.time()
    proc = subprocess.run(
        [str(TEST_BIN)], env=env, capture_output=True, text=True, timeout=60
    )
    elapsed = time.time() - started
    parsed = parse_harness_output(proc.stdout)
    parsed["stderr"] = proc.stderr
    parsed["returncode"] = proc.returncode
    if proc.returncode != 0:
        raise AssertionError(
            f"harness exited {proc.returncode}\nstdout:\n{proc.stdout}\nstderr:\n{proc.stderr}"
        )
    return parsed, proc.stdout, elapsed


def candidate_texts(ctx: dict) -> list[str]:
    return [c["text"] for c in ctx.get("candidates", [])]


def ai_candidates(ctx: dict) -> list[dict]:
    return [c for c in ctx.get("candidates", []) if c["comment"] == "✨ AI"]


def log_text(user_dir: Path) -> str:
    log = user_dir / "ai_candidate.log"
    return log.read_text(encoding="utf-8", errors="replace") if log.exists() else ""


# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------


def test_openai_async_candidate():
    with MockLLMServer() as server:
        server.state.mapping = {"zhegewentixuyaozaitaoluyixia": "这个问题需要再讨论一下"}
        tmp = Path(tempfile.mkdtemp(prefix="aic-openai-"))
        try:
            write_config(tmp, server, debounce_ms=150, min_input_length=6)
            result, stdout, elapsed = run_harness(tmp)
            initial = result["contexts"].get("initial", {})
            final = result["contexts"].get("final", {})
            assert ai_candidates(initial) == [], f"AI candidate should not be present initially: {initial}"
            ai = ai_candidates(final)
            assert len(ai) == 1, f"expected one AI candidate in final context: {final}\nstdout:\n{stdout}\nlog:\n{log_text(tmp)}"
            assert ai[0]["text"] == "这个问题需要再讨论一下", ai
            assert final["candidates"][0]["text"] == ai[0]["text"], f"AI should be first: {final}"
            assert ("property", "_refresh_ui=1") in result["notifications"], result["notifications"]
            requests = server.requests
            assert len(requests) == 1, requests
            req = requests[0]
            assert req["path"] == "/v1/chat/completions", req["path"]
            assert req["headers"].get("authorization") == "Bearer test-key", req["headers"]
            assert req["body"]["model"] == "mock-model"
            assert req["body"]["messages"][0]["role"] == "system"
            assert "中文拼音输入法的整句候选引擎" in req["body"]["messages"][0]["content"]
            assert "zhegewentixuyaozaitaoluyixia" in req["body"]["messages"][1]["content"]
            assert "音节：" in req["body"]["messages"][1]["content"]
            print(f"  ok ({elapsed:.2f}s, 1 request)")
        finally:
            shutil.rmtree(tmp, ignore_errors=True)


def test_anthropic_protocol():
    with MockLLMServer() as server:
        server.state.mode = "anthropic"
        server.state.mapping = {"woshizhongguoren": "我是中国人。"}
        tmp = Path(tempfile.mkdtemp(prefix="aic-anthropic-"))
        try:
            write_config(tmp, server, provider="anthropic", min_input_length=5)
            result, stdout, elapsed = run_harness(tmp, keys="woshizhongguoren")
            final = result["contexts"].get("final", {})
            ai = ai_candidates(final)
            assert len(ai) == 1 and ai[0]["text"] == "我是中国人。", f"{final}\n{stdout}\nlog:\n{log_text(tmp)}"
            requests = server.requests
            assert len(requests) == 1, requests
            req = requests[0]
            assert req["path"] == "/v1/messages", req["path"]
            assert req["headers"].get("x-api-key") == "test-key", req["headers"]
            assert req["headers"].get("anthropic-version") == "2023-06-01"
            assert "system" in req["body"] and req["body"]["messages"][0]["role"] == "user"
            print(f"  ok ({elapsed:.2f}s)")
        finally:
            shutil.rmtree(tmp, ignore_errors=True)


def test_http_error_shows_no_candidate():
    with MockLLMServer() as server:
        server.state.status = 500
        tmp = Path(tempfile.mkdtemp(prefix="aic-error-"))
        try:
            write_config(tmp, server, min_input_length=5)
            result, stdout, elapsed = run_harness(tmp, wait_ms=1500)
            final = result["contexts"].get("final", {})
            assert ai_candidates(final) == [], f"error should not produce candidate: {final}"
            assert len(server.requests) == 1, server.requests
            text = log_text(tmp)
            assert "request failed" in text and "HTTP 500" in text, text
            assert "test-key" not in text, "API key must never be logged"
            print(f"  ok ({elapsed:.2f}s)")
        finally:
            shutil.rmtree(tmp, ignore_errors=True)


def test_debounce_coalesces_typing():
    with MockLLMServer() as server:
        server.state.mapping = {"zhegewentixuyao": "这个问题需要"}
        tmp = Path(tempfile.mkdtemp(prefix="aic-debounce-"))
        try:
            write_config(tmp, server, debounce_ms=300, min_input_length=5)
            # 80ms pause is shorter than the 300ms debounce: only one request.
            result, stdout, elapsed = run_harness(
                tmp,
                keys="zhegewenti",
                pause_ms=80,
                extra_keys="xuyao",
                wait_ms=3000,
            )
            final = result["contexts"].get("final", {})
            ai = ai_candidates(final)
            assert len(ai) == 1 and ai[0]["text"] == "这个问题需要", f"{final}\n{stdout}\n{log_text(tmp)}"
            requests = server.requests
            assert len(requests) == 1, f"debounce should coalesce to one request, got {len(requests)}"
            assert "zhegewentixuyao" in requests[0]["body"]["messages"][-1]["content"]
            print(f"  ok ({elapsed:.2f}s)")
        finally:
            shutil.rmtree(tmp, ignore_errors=True)


def test_new_input_supersedes_inflight_request():
    with MockLLMServer() as server:
        server.state.delay = 0.8
        server.state.mapping = {
            "zhegewenti": "整个问题",
            "zhegewentixuyao": "这个问题需要",
        }
        tmp = Path(tempfile.mkdtemp(prefix="aic-cancel-"))
        try:
            write_config(tmp, server, debounce_ms=150, min_input_length=5, timeout_ms=5000)
            # pause > debounce, so the first request is in flight when extra keys arrive
            result, stdout, elapsed = run_harness(
                tmp,
                keys="zhegewenti",
                pause_ms=450,
                extra_keys="xuyao",
                wait_ms=4000,
            )
            final = result["contexts"].get("final", {})
            ai = ai_candidates(final)
            assert len(ai) == 1 and ai[0]["text"] == "这个问题需要", f"{final}\n{stdout}\nlog:\n{log_text(tmp)}"
            requests = server.requests
            assert len(requests) == 2, f"expected first request + superseding request, got {len(requests)}"
            assert "zhegewentixuyao" in requests[-1]["body"]["messages"][-1]["content"]
            print(f"  ok ({elapsed:.2f}s, {len(requests)} requests)")
        finally:
            shutil.rmtree(tmp, ignore_errors=True)


def test_short_input_gets_candidate():
    with MockLLMServer() as server:
        server.state.mapping = {"zhege": "这个"}
        tmp = Path(tempfile.mkdtemp(prefix="aic-short-ok-"))
        try:
            write_config(tmp, server, debounce_ms=100)
            result, stdout, elapsed = run_harness(tmp, keys="zhege", wait_ms=2500)
            final = result["contexts"].get("final", {})
            ai = ai_candidates(final)
            assert len(ai) == 1 and ai[0]["text"] == "这个", f"{final}\n{stdout}\n{log_text(tmp)}"
            assert len(server.requests) == 1, server.requests
            print(f"  ok ({elapsed:.2f}s)")
        finally:
            shutil.rmtree(tmp, ignore_errors=True)


def test_deepseek_thinking_auto_disabled():
    with MockLLMServer() as server:
        server.state.mapping = {"zhege": "这个"}
        tmp = Path(tempfile.mkdtemp(prefix="aic-ds-off-"))
        try:
            write_config(tmp, server, model="deepseek-flash", debounce_ms=100)
            result, stdout, elapsed = run_harness(tmp, keys="zhege", wait_ms=2500)
            final = result["contexts"].get("final", {})
            ai = ai_candidates(final)
            assert len(ai) == 1 and ai[0]["text"] == "这个", f"{final}\n{stdout}\n{log_text(tmp)}"
            req = server.requests[0]
            assert req["body"].get("thinking") == {"type": "disabled"}, req["body"]
            assert "reasoning_effort" not in req["body"], req["body"]
            print(f"  ok ({elapsed:.2f}s)")
        finally:
            shutil.rmtree(tmp, ignore_errors=True)


def test_deepseek_thinking_enabled_override():
    with MockLLMServer() as server:
        server.state.mapping = {"zhege": "这个"}
        tmp = Path(tempfile.mkdtemp(prefix="aic-ds-on-"))
        try:
            write_config(
                tmp,
                server,
                model="deepseek-flash",
                thinking="enabled",
                reasoning_effort="high",
                debounce_ms=100,
            )
            result, stdout, elapsed = run_harness(tmp, keys="zhege", wait_ms=2500)
            final = result["contexts"].get("final", {})
            ai = ai_candidates(final)
            assert len(ai) == 1 and ai[0]["text"] == "这个", f"{final}\n{stdout}\n{log_text(tmp)}"
            req = server.requests[0]
            assert req["body"].get("thinking") == {"type": "enabled"}, req["body"]
            assert req["body"].get("reasoning_effort") == "high", req["body"]
            print(f"  ok ({elapsed:.2f}s)")
        finally:
            shutil.rmtree(tmp, ignore_errors=True)


def test_multiple_ai_candidates():
    pinyin = "nihaozheshishenme"
    with MockLLMServer() as server:
        server.state.mapping = {pinyin: "候选一\n候选二\n候选三"}
        tmp = Path(tempfile.mkdtemp(prefix="aic-multi-"))
        try:
            write_config(tmp, server, result_count=3, debounce_ms=100)
            result, stdout, elapsed = run_harness(tmp, keys=pinyin, wait_ms=2500)
            final = result["contexts"].get("final", {})
            ai = ai_candidates(final)
            assert [c["text"] for c in ai] == ["候选一", "候选二", "候选三"], (
                f"{final}\n{stdout}\n{log_text(tmp)}"
            )
            assert [c["text"] for c in final["candidates"][:3]] == [
                "候选一",
                "候选二",
                "候选三",
            ], f"AI candidates should be first: {final}"
            assert len(server.requests) == 1, server.requests
            req = server.requests[0]
            assert "最多 3 个真正合理且互不相同的候选" in req["body"]["messages"][0]["content"]
            assert req["body"]["max_tokens"] >= 140, req["body"]
            print(f"  ok ({elapsed:.2f}s, {len(ai)} candidates)")
        finally:
            shutil.rmtree(tmp, ignore_errors=True)


def test_short_input_caps_multi_candidates():
    with MockLLMServer() as server:
        server.state.mapping = {"zhege": "这个\n这个个\n这个歌"}
        tmp = Path(tempfile.mkdtemp(prefix="aic-cap-"))
        try:
            write_config(tmp, server, result_count=3, debounce_ms=100)
            result, stdout, elapsed = run_harness(tmp, keys="zhege", wait_ms=2500)
            final = result["contexts"].get("final", {})
            ai = ai_candidates(final)
            assert [c["text"] for c in ai] == ["这个"], (
                f"short input should keep only top candidate: {final}\n{stdout}\n{log_text(tmp)}"
            )
            req = server.requests[0]
            assert "只输出一个最佳候选" in req["body"]["messages"][0]["content"], req["body"]
            assert req["body"]["max_tokens"] < 140, req["body"]
            print(f"  ok ({elapsed:.2f}s, capped to 1 candidate)")
        finally:
            shutil.rmtree(tmp, ignore_errors=True)


def test_multi_candidate_dedup_and_punctuation():
    pinyin = "nihaozheshishenme"
    with MockLLMServer() as server:
        server.state.mapping = {pinyin: "这个\n这个\n这个，\n这个个"}
        tmp = Path(tempfile.mkdtemp(prefix="aic-dedupe-"))
        try:
            write_config(tmp, server, result_count=3, debounce_ms=100)
            result, stdout, elapsed = run_harness(tmp, keys=pinyin, wait_ms=2500)
            final = result["contexts"].get("final", {})
            ai = ai_candidates(final)
            assert [c["text"] for c in ai] == ["这个", "这个个"], (
                f"{final}\n{stdout}\n{log_text(tmp)}"
            )
            print(f"  ok ({elapsed:.2f}s, dedupe works)")
        finally:
            shutil.rmtree(tmp, ignore_errors=True)


def test_learning_memory_unit():
    tmp = Path(tempfile.mkdtemp(prefix="aic-memory-"))
    try:
        proc = subprocess.run(
            [str(MEMORY_TEST_BIN), str(tmp)], capture_output=True, text=True, timeout=10
        )
        assert proc.returncode == 0, f"{proc.stdout}\n{proc.stderr}"
        print(f"  ok ({proc.stdout.strip()})")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def _load_cli_module():
    path = ROOT / "tools" / "rime-ai-config"
    loader = importlib.machinery.SourceFileLoader("rime_ai_config_mod", str(path))
    spec = importlib.util.spec_from_loader("rime_ai_config_mod", loader)
    module = importlib.util.module_from_spec(spec)
    loader.exec_module(module)
    return module


def test_memory_prompt_python():
    tmp = Path(tempfile.mkdtemp(prefix="aic-memprompt-"))
    old_env = os.environ.get("RIME_USER_DIR")
    try:
        (tmp / "ai_memory.json").write_text(
            json.dumps(
                {
                    "version": 1,
                    "terms": [
                        {"pinyin": "zhetian", "text": "遮天", "count": 3, "source": "learned"},
                        {"pinyin": "fandai", "text": "反代", "count": 1, "source": "manual"},
                    ],
                    "memories": [
                        {"id": 1, "category": "表达口吻", "text": "常用“说实话”作转折"}
                    ],
                    "auto_memories": [
                        {"category": "标点习惯", "text": "句末通常不加标点"}
                    ],
                    "ai_memories": [
                        {"category": "表达口吻", "text": "表达简洁直接，常用“说实话”作转折"}
                    ],
                    "stats": {"commits": 10},
                },
                ensure_ascii=False,
            ),
            encoding="utf-8",
        )
        os.environ["RIME_USER_DIR"] = str(tmp)
        mod = _load_cli_module()
        prompt = mod.memory_prompt_for_request("wozaikanzhetian")
        assert "遮天" in prompt and "zhetian" in prompt, prompt
        assert "反代" not in prompt, prompt
        assert "说实话" in prompt and "只读参考" in prompt, prompt
        assert "句末通常不加标点" not in prompt, prompt
        unrelated = mod.memory_prompt_for_request("suibianxie")
        assert "优先词库" not in unrelated and "说实话" in unrelated, unrelated
        assert "句末通常不加标点" not in unrelated, unrelated
        print("  ok (python prompt injection, AI profile priority)")
    finally:
        if old_env is None:
            os.environ.pop("RIME_USER_DIR", None)
        else:
            os.environ["RIME_USER_DIR"] = old_env
        shutil.rmtree(tmp, ignore_errors=True)


def test_ai_profile_reflection_integration():
    with MockLLMServer() as server:
        reflection = json.dumps(
            {
                "memories": [
                    {"category": "表达口吻", "text": "表达简洁直接"},
                    {"category": "常用词", "text": "经常讨论性能优化"},
                ]
            },
            ensure_ascii=False,
        )
        server.state.reply = reflection
        tmp = Path(tempfile.mkdtemp(prefix="aic-reflect-"))
        try:
            write_config(
                tmp,
                server,
                auto_learn=True,
                ai_profile=True,
                ai_profile_min_commits=1,
                ai_profile_interval_minutes=0,
            )
            run_harness(
                tmp,
                keys="zhegewenti",
                wait_ms=2500,
                commit_keys="{space}",
                commit_wait_ms=2500,
            )
            deadline = time.time() + 5
            data = None
            while time.time() < deadline:
                try:
                    data = json.loads((tmp / "ai_memory.json").read_text("utf-8"))
                except Exception:
                    data = None
                if data and data.get("ai_memories"):
                    break
                time.sleep(0.1)
            assert data and data.get("ai_memories"), (
                f"ai_memories not written\nrequests={len(server.state.requests)}\n"
                f"log={log_text(tmp)}"
            )
            texts = [m.get("text", "") for m in data["ai_memories"]]
            assert "表达简洁直接" in texts, texts
            reflect_reqs = [
                r for r in server.state.requests
                if "当前 AI 画像" in r["raw"] or "当前 AI 画像" in json.dumps(r["body"], ensure_ascii=False)
            ]
            assert reflect_reqs, f"no reflection request logged: {len(server.state.requests)}"
            assert data.get("profile_meta", {}).get("reflections", 0) >= 1, data
            print(f"  ok ({len(data['ai_memories'])} ai memories, {len(server.state.requests)} requests)")
        finally:
            shutil.rmtree(tmp, ignore_errors=True)


def test_tui_edits_result_count_and_position():
    tmp = Path(tempfile.mkdtemp(prefix="aic-tui-"))
    (tmp / "ai_candidate.yaml").write_text(
        "provider: openai\n"
        "api_url: https://api.deepseek.com/chat/completions\n"
        "model: deepseek-flash\n"
        "api_key: test-key\n"
        "thinking: disabled\n"
        "result_count: 1\n"
        "position: first\n",
        encoding="utf-8",
    )
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 30, 100, 0, 0))
    env = dict(
        os.environ,
        RIME_USER_DIR=str(tmp),
        TERM="xterm-256color",
    )
    proc = subprocess.Popen(
        [sys.executable, str(ROOT / "tools" / "rime-ai-config"), "tui"],
        stdin=slave,
        stdout=slave,
        stderr=slave,
        env=env,
        close_fds=True,
    )
    os.close(slave)

    def drain(seconds: float) -> bytes:
        end = time.time() + seconds
        data = b""
        while time.time() < end:
            ready, _, _ = select.select([master], [], [], 0.05)
            if not ready:
                continue
            try:
                chunk = os.read(master, 65536)
            except OSError:
                break
            if not chunk:
                break
            data += chunk
        return data

    try:
        drain(0.8)
        # 6 fields down to result_count; Enter, clear "1", type 3, Enter;
        # down past multi_min_input_length to position; Enter toggles first -> last;
        # s saves and exits.
        for keys in (b"jjjjjj", b"\r", b"\x7f3\r", b"jj", b"\r", b"s"):
            os.write(master, keys)
            drain(0.35)
        proc.wait(timeout=5)
        drain(0.2)
    finally:
        if proc.poll() is None:
            proc.kill()
        os.close(master)
        text = (tmp / "ai_candidate.yaml").read_text(encoding="utf-8")
        shutil.rmtree(tmp, ignore_errors=True)
    assert proc.returncode == 0, f"tui exited {proc.returncode}"
    assert "result_count: 3" in text, text
    assert 'position: "last"' in text or "position: last" in text, text
    print("  ok (result_count=3, position=last saved)")


def test_short_input_not_sent():
    with MockLLMServer() as server:
        tmp = Path(tempfile.mkdtemp(prefix="aic-short-"))
        try:
            write_config(tmp, server, debounce_ms=100, min_input_length=6)
            result, stdout, elapsed = run_harness(tmp, keys="nihao", wait_ms=700)
            final = result["contexts"].get("final", {})
            assert ai_candidates(final) == []
            assert server.requests == [], server.requests
            print(f"  ok ({elapsed:.2f}s)")
        finally:
            shutil.rmtree(tmp, ignore_errors=True)


def test_luna_pinyin_not_affected():
    with MockLLMServer() as server:
        server.state.mapping = {"zhegewentixuyao": "这个问题需要"}
        tmp = Path(tempfile.mkdtemp(prefix="aic-standalone-"))
        try:
            write_config(tmp, server, min_input_length=5)
            result, stdout, elapsed = run_harness(
                tmp, keys="zhegewentixuyao", schema="luna_pinyin_simp"
            )
            final = result["contexts"].get("final", {})
            assert ai_candidates(final) == [], f"luna_pinyin_simp must stay untouched: {final}"
            assert server.requests == [], server.requests
            print(f"  ok ({elapsed:.2f}s)")
        finally:
            shutil.rmtree(tmp, ignore_errors=True)


TESTS = [
    ("openai: async candidate appears in rime_aime", test_openai_async_candidate),
    ("standalone schema: luna_pinyin_simp stays untouched", test_luna_pinyin_not_affected),
    ("anthropic: request/response format", test_anthropic_protocol),
    ("http error: no error candidate, log sanitized", test_http_error_shows_no_candidate),
    ("debounce: fast typing coalesces to one request", test_debounce_coalesces_typing),
    ("cancel: new input supersedes in-flight request", test_new_input_supersedes_inflight_request),
    ("short input: 2 letters are enough for AI candidate", test_short_input_gets_candidate),
    ("deepseek: thinking auto-disabled in request", test_deepseek_thinking_auto_disabled),
    ("deepseek: thinking enabled + reasoning_effort override", test_deepseek_thinking_enabled_override),
    ("multiple: result_count=3 yields three AI candidates on top", test_multiple_ai_candidates),
    ("multiple: short input capped to best candidate", test_short_input_caps_multi_candidates),
    ("multiple: near-duplicate lines collapse (punctuation/space)", test_multi_candidate_dedup_and_punctuation),
    ("learning: commits produce terms/auto-memories and prompt injection", test_learning_memory_unit),
    ("learning: python prompt injection matches plugin", test_memory_prompt_python),
    ("learning: AI profile reflection runs on commit and updates ai_memories", test_ai_profile_reflection_integration),
    ("tui: edit result_count and position, then save", test_tui_edits_result_count_and_position),
    ("min length override: below threshold is ignored", test_short_input_not_sent),
]


def main() -> int:
    if not TEST_BIN.exists():
        print(
            f"missing {TEST_BIN}; run `make plugin test-runtime tests` first",
            file=sys.stderr,
        )
        return 2
    if not Path(SHARED_DIR).exists():
        print(f"shared data dir not found: {SHARED_DIR}", file=sys.stderr)
        return 2
    failed = 0
    for name, fn in TESTS:
        print(f"== {name}")
        try:
            fn()
        except Exception:
            failed += 1
            print("  FAIL")
            traceback.print_exc()
    print(f"\n{len(TESTS) - failed}/{len(TESTS)} passed")
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
