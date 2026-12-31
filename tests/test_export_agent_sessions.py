import json
import sqlite3
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


SCRIPT = Path(__file__).resolve().parents[1] / "scripts" / "export_agent_sessions.py"


def write_jsonl(path, records):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("".join(json.dumps(record) + "\n" for record in records), encoding="utf-8")


def codex_item(item):
    return {"type": "event_msg", "payload": {"type": "item_completed", "item": item}}


def kimi_event(kind, **fields):
    return {"type": "context.append_loop_event", "time": 1798450629763, "event": {"type": kind, **fields}}


def varint(number):
    encoded = bytearray()
    while number > 127:
        encoded.append((number & 127) | 128)
        number >>= 7
    encoded.append(number)
    return bytes(encoded)


def field(number, value):
    if isinstance(value, int):
        return varint(number * 8) + varint(value)
    return varint(number * 8 + 2) + varint(len(value)) + value


def agy_fixture(home):
    session_id = "00000000-0000-0000-0000-000000000001"
    (home / "conversations").mkdir(parents=True)
    summaries = home / "conversation_summaries.db"
    with sqlite3.connect(summaries) as db:
        db.execute("CREATE TABLE conversation_summaries(conversation_id TEXT, title TEXT)")
        db.execute("INSERT INTO conversation_summaries VALUES (?, 'GPS')", (session_id,))
    conversation = home / "conversations" / f"{session_id}.db"
    metadata = field(1, field(1, 1798450629))
    run_command = field(4, field(2, b"run_command"))
    terminal = field(1, b"printf agy") + field(2, b"/agy") + field(3, 0) + field(4, b"agy-result")
    result = field(5, b"Ran") + field(10, field(3, terminal))
    with sqlite3.connect(conversation) as db:
        db.execute("CREATE TABLE steps(idx, step_type, metadata, step_payload, step_format)")
        db.executemany("INSERT INTO steps VALUES (?, ?, ?, ?, 0)", [
            (0, 14, metadata, field(19, field(3, field(1, b"agy prompt")))),
            (1, 15, metadata, field(20, field(1, b"agy answer") + field(3, b"agy-secret"))),
            (2, 132, metadata + run_command, field(140, field(2, field(3, result)))),
            (3, 132, metadata + run_command, field(140, b"")),
        ])
    return summaries, conversation


class ExportAgentSessionsTest(unittest.TestCase):
    def test_exports_separate_agent_files_without_modifying_inputs(self):
        with tempfile.TemporaryDirectory() as name:
            root = Path(name)
            codex = root / "codex" / "archived_sessions" / "rollout-date-codex-id.jsonl"
            write_jsonl(codex, [
                codex_item({"id": "u1", "type": "UserMessage", "content": [{"type": "text", "text": "Codex prompt"}]}),
                codex_item({"id": "a1", "type": "AgentMessage", "phase": "commentary",
                            "content": [{"type": "Text", "text": "Codex commentary with ```"}]}),
                codex_item({"id": "r1", "type": "Reasoning", "raw_content": ["codex-secret"]}),
                codex_item({"id": "c1", "type": "CommandExecution", "command": ["echo", "two words"],
                            "status": "completed", "exit_code": 0, "aggregated_output": "codex-result"}),
            ])
            kimi = root / "kimi" / "sessions" / "wd" / "session_kimi-id" / "agents" / "main" / "wire.jsonl"
            write_jsonl(kimi, [
                {"type": "turn.prompt", "origin": {"kind": "user"}, "input": [{"type": "text", "text": "Kimi prompt"}]},
                kimi_event("content.part", uuid="r1", part={"type": "think", "think": "kimi-secret"}),
                kimi_event("tool.call", toolCallId="c1", name="Bash", args={"command": "ls", "cwd": "/work"}),
                kimi_event("tool.call", toolCallId="c2", name="Bash", args={"command": "pwd"}),
                kimi_event("tool.result", toolCallId="c2", result={"output": "kimi-pwd", "isError": False}),
                kimi_event("tool.result", toolCallId="c1", result={"output": "kimi-ls", "isError": True}),
                kimi_event("content.part", uuid="a1", part={"type": "text", "text": "Kimi answer"}),
            ])
            database = root / "opencode.db"
            with sqlite3.connect(database) as db:
                db.executescript("""
                    CREATE TABLE session_v2(id, directory);
                    CREATE TABLE session_message(id, session_id, type, time_created, seq, data);
                    CREATE TABLE session_part(message_id, session_id, type, time_created, ordinal, data);
                    INSERT INTO session_v2 VALUES ('ses_test', '/opencode');
                    INSERT INTO session_message VALUES
                        ('u1', 'ses_test', 'user', 1000, 1, '{"text":"OpenCode prompt"}'),
                        ('a1', 'ses_test', 'assistant', 2000, 2, '{}');
                """)
                for ordinal, data in enumerate([
                    {"type": "reasoning", "text": "opencode-secret"},
                    {"type": "text", "text": "OpenCode answer"},
                    {"type": "tool", "name": "shell", "state": {
                        "status": "completed", "input": {"command": "false"},
                        "content": [{"type": "text", "text": "opencode-result"}],
                        "metadata": {"exit": 1, "truncated": True},
                    }},
                ]):
                    db.execute("INSERT INTO session_part VALUES ('a1', 'ses_test', ?, 2000, ?, ?)",
                               (data["type"], ordinal, json.dumps(data)))

            agy_home = root / "agy"
            paths = [codex, kimi, database, *agy_fixture(agy_home)]
            before = {path: path.read_bytes() for path in paths}
            output = root / "output"
            result = subprocess.run([
                sys.executable, str(SCRIPT), "--codex", "codex-id", "--kimi", "kimi-id",
                "--opencode", "ses_test", "--codex-home", str(root / "codex"),
                "--kimi-home", str(root / "kimi"), "--opencode-db", str(database),
                "--agy", "GPS", "--agy-home", str(agy_home),
                "--out-dir", str(output),
            ], check=True, capture_output=True, text=True)
            self.assertIn("2 messages, 2 commands", result.stdout)
            self.assertIn("skipped 1 tool calls with no terminal result", result.stderr)
            agents = ("agy", "codex", "kimi", "opencode")
            self.assertEqual(sorted(path.name for path in output.iterdir()), list(agents))
            for agent in agents:
                self.assertEqual(sorted(path.name for path in (output / agent).iterdir()),
                                 ["commands.md", "transcript.md"])
                self.assertIn(f"{agent} prompt", (output / agent / "transcript.md").read_text().lower())
            transcript = "".join((output / agent / "transcript.md").read_text(encoding="utf-8") for agent in agents)
            commands = "".join((output / agent / "commands.md").read_text(encoding="utf-8") for agent in agents)
            for name in ("Codex prompt", "Kimi prompt", "Kimi answer", "OpenCode prompt", "OpenCode answer",
                         "agy prompt", "agy answer"):
                self.assertIn(name, transcript)
                self.assertNotIn(name, commands)
            self.assertIn("````text\nCodex commentary with ```\n````", transcript)
            self.assertNotIn("-secret", transcript + commands)
            self.assertIn("echo 'two words'", commands)
            self.assertIn("exit code: 1", commands)
            self.assertIn("Output truncated by OpenCode", commands)
            self.assertIn("Session title: GPS", transcript)
            self.assertIn("printf agy\n", commands)
            self.assertIn("agy-result", commands)
            self.assertLess(commands.index("kimi-ls"), commands.index("kimi-pwd"))
            self.assertEqual({path: path.read_bytes() for path in paths}, before)


if __name__ == "__main__":
    unittest.main()
