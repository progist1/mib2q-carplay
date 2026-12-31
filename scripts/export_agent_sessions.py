#!/usr/bin/env python3
"""Export local Codex, OpenCode 2, Kimi Code CLI and agy sessions as two Markdown files per agent."""

from __future__ import annotations

import argparse
import json
import os
import re
import shlex
import sqlite3
import sys
import tempfile
from contextlib import closing
from dataclasses import dataclass, field
from datetime import datetime, timezone
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
SHELL_TOOLS = {"bash", "shell", "terminal", "exec_command"}


@dataclass
class Message:
    role: str
    text: str
    time: str


@dataclass
class Command:
    text: str
    time: str
    cwd: str = ""
    status: str = "unknown"
    exit_code: int | None = None
    output: str | None = None


@dataclass
class Session:
    source: str
    id: str
    cwd: str = ""
    messages: list[Message] = field(default_factory=list)
    commands: list[Command] = field(default_factory=list)
    title: str = ""

    def message(self, role, text, time):
        if text.strip():
            self.messages.append(Message(role, text, time))


def timestamp(value):
    if isinstance(value, (int, float)):
        return datetime.fromtimestamp(value / 1000, timezone.utc).isoformat(timespec="milliseconds")
    return value or ""


def text_parts(parts, kinds=("text",)):
    if isinstance(parts, str):
        return parts
    return "\n\n".join(
        part["text"]
        for part in parts or []
        if part.get("type") in kinds and isinstance(part.get("text"), str)
    )


def json_lines(path):
    # A running session can append a partial record after we open its log.
    with path.open(encoding="utf-8") as log:
        for number, line in enumerate(log, 1):
            if not line.strip():
                continue
            try:
                yield json.loads(line)
            except json.JSONDecodeError as error:
                if not line.endswith("\n"):
                    print(f"{path}:{number}: skipped an unfinished final record", file=sys.stderr)
                    break
                raise ValueError(f"{path}:{number}: {error.msg}") from error


def find_log(paths, source, session_id):
    matches = sorted({path.resolve() for path in paths if path.is_file()})
    if len(matches) != 1:
        detail = "not found" if not matches else f"ambiguous ({len(matches)} logs)"
        raise ValueError(f"{source} session {session_id}: {detail}")
    return matches[0]


def codex_session(home, session_id):
    paths = (
        path
        for folder in ("sessions", "archived_sessions")
        for path in (home / folder).rglob(f"rollout-*{session_id}.jsonl")
    )
    log = find_log(paths, "Codex", session_id)
    session = Session("Codex", session_id)
    response_messages = []
    started_commands = []
    seen_items = set()
    cwd = ""
    for row in json_lines(log):
        data = row.get("payload", {})
        kind = data.get("type")
        when = timestamp(row.get("timestamp"))
        if row["type"] == "session_meta":
            session.cwd = cwd = data.get("cwd", "")
        elif row["type"] == "turn_context":
            cwd = data.get("cwd", session.cwd)
        elif row["type"] == "event_msg" and kind == "item_completed":
            item = data["item"]
            if item["id"] in seen_items:
                continue
            seen_items.add(item["id"])
            if item["type"] == "UserMessage":
                session.message("User", text_parts(item.get("content")), when)
            elif item["type"] == "AgentMessage":
                role = "Assistant · commentary" if item.get("phase") == "commentary" else "Assistant"
                session.message(role, text_parts(item.get("content"), ("Text", "text")), when)
            elif item["type"] == "CommandExecution":
                command = item["command"]
                if isinstance(command, list):
                    command = shlex.join(command)
                started = timestamp(data.get("started_at_ms")) or when
                session.commands.append(Command(
                    command, started, item.get("cwd") or cwd, item.get("status", "unknown"),
                    item.get("exit_code"), item.get("aggregated_output"),
                ))
        elif row["type"] == "response_item" and kind == "message":
            if data.get("role") in ("user", "assistant"):
                response_messages.append((data, when))
        elif row["type"] == "response_item":
            # Older rollouts record exec_command directly instead of CommandExecution events.
            if kind in ("function_call", "function_call_output"):
                started_commands.append((data, when, cwd))

    if not session.messages:
        for data, when in response_messages:
            text = text_parts(data.get("content"), ("input_text", "output_text"))
            if data["role"] == "user":
                if not text.lstrip().startswith("<environment_context>"):
                    session.message("User", text, when)
            else:
                role = "Assistant · commentary" if data.get("phase") == "commentary" else "Assistant"
                session.message(role, text, when)
    if not session.commands:
        commands = {}
        for data, when, cwd in started_commands:
            if data["type"] == "function_call" and data.get("name") in SHELL_TOOLS:
                args = json.loads(data["arguments"])
                command = Command(args["cmd"], when, args.get("workdir") or cwd)
                commands[data["call_id"]] = command
                session.commands.append(command)
            elif data["type"] == "function_call_output" and data["call_id"] in commands:
                command = commands[data["call_id"]]
                command.output = text_parts(data.get("output"), ("text", "input_text", "output_text"))
                command.status = "result recorded"
                exit_code = re.search(r"(?m)^(?:Process exited with code|Exit code:) (-?\d+)\b", command.output)
                if exit_code:
                    command.exit_code = int(exit_code[1])
    session.commands.sort(key=lambda command: command.time)
    return session


def opencode_session(path, session_id):
    session = Session("OpenCode", session_id)
    with closing(sqlite3.connect(path.resolve().as_uri() + "?mode=ro", uri=True)) as db:
        db.execute("BEGIN")
        row = db.execute("SELECT directory FROM session_v2 WHERE id = ?", (session_id,)).fetchone()
        if row is None:
            raise ValueError(f"OpenCode session {session_id}: not found in {path}")
        session.cwd = row[0]
        rows = db.execute("""
            SELECT m.type, m.time_created, m.data, p.type, p.time_created, p.data
            FROM session_message AS m
            LEFT JOIN session_part AS p
              ON m.type = 'assistant' AND p.message_id = m.id AND p.session_id = m.session_id
            WHERE m.session_id = ?
              AND (m.type = 'user' OR p.type IN ('text', 'tool'))
            ORDER BY m.seq, p.ordinal
        """, (session_id,))
        for role, message_time, message_json, part_kind, part_time, part_json in rows:
            if role == "user":
                message = json.loads(message_json)
                session.message("User", message.get("text", ""), timestamp(message_time))
                continue
            part = json.loads(part_json)
            if part_kind == "text":
                session.message("Assistant", part["text"], timestamp(part_time))
            elif part.get("name") in SHELL_TOOLS:
                state = part["state"]
                args = state.get("input") or {}
                command = args.get("command") or args.get("cmd")
                if not command:
                    continue
                meta = state.get("metadata") or {}
                output = state.get("error") or text_parts(state.get("content", state.get("output")))
                if meta.get("truncated"):
                    output += "\n[Output truncated by OpenCode.]"
                started = part.get("time", {}).get("ran") or part_time
                session.commands.append(Command(
                    command, timestamp(started), args.get("workdir") or args.get("cwd") or session.cwd,
                    meta.get("status") or state["status"], meta.get("exit"), output,
                ))
    return session


def kimi_session(home, session_id):
    if not session_id.startswith("session_"):
        session_id = "session_" + session_id
    paths = (home / "sessions").glob(f"*/{session_id}/agents/main/wire.jsonl")
    log = find_log(paths, "Kimi", session_id)
    session = Session("Kimi", session_id)
    commands = {}
    seen_parts = set()
    for row in json_lines(log):
        when = timestamp(row.get("time"))
        if row["type"] == "turn.prompt" and row.get("origin", {}).get("kind") == "user":
            session.message("User", text_parts(row.get("input")), when)
        elif row["type"] == "context.append_loop_event":
            event = row["event"]
            kind = event["type"]
            call_id = event.get("toolCallId")
            if kind == "content.part" and event["part"]["type"] == "text":
                if event["uuid"] not in seen_parts:
                    seen_parts.add(event["uuid"])
                    session.message("Assistant", event["part"]["text"], when)
            elif kind == "tool.call" and event["name"].lower() in SHELL_TOOLS:
                args = event.get("args") or {}
                display = event.get("display") or {}
                command_text = args.get("command") or display.get("command")
                if command_text and call_id not in commands:
                    command = Command(command_text, when, args.get("cwd") or display.get("cwd") or "")
                    commands[call_id] = command
                    session.commands.append(command)
            elif kind == "tool.result" and call_id in commands:
                result = event["result"]
                command = commands[call_id]
                command.status = {True: "error", False: "completed"}.get(result.get("isError"), "result recorded")
                command.output = text_parts(result.get("output"))
    return session


def protobuf_varint(data, offset):
    value = 0
    for shift in range(0, 70, 7):
        if offset == len(data):
            break
        byte = data[offset]
        offset += 1
        value |= (byte & 127) << shift
        if byte < 128:
            return value, offset
    raise ValueError("invalid varint in agy data")


def protobuf_fields(data):
    fields = {}
    offset = 0
    while offset < len(data):
        tag, offset = protobuf_varint(data, offset)
        number, wire_type = divmod(tag, 8)
        if not number:
            raise ValueError("invalid field number in agy data")
        if wire_type == 0:
            value, offset = protobuf_varint(data, offset)
        else:
            if wire_type == 2:
                size, offset = protobuf_varint(data, offset)
            elif wire_type in (1, 5):
                size = 8 if wire_type == 1 else 4
            else:
                raise ValueError(f"unsupported agy protobuf wire type: {wire_type}")
            end = offset + size
            if end > len(data):
                raise ValueError("incomplete protobuf field in agy data")
            value = data[offset:end]
            offset = end
        fields.setdefault(number, []).append(value)
    return fields


def protobuf_field(data, *path, default=b""):
    for number in path:
        values = protobuf_fields(data).get(number)
        if not values:
            return default
        data = values[0]
    return data


def open_agy_db(path):
    # Agy stores checkpointed DBs without sidecars. Opening those as immutable
    # lets SQLite read them without trying to create its own WAL or SHM files.
    wal = path.with_name(path.name + "-wal")
    if not wal.exists():
        return sqlite3.connect(path.resolve().as_uri() + "?mode=ro&immutable=1", uri=True)
    if not path.with_name(path.name + "-shm").exists():
        raise ValueError(f"agy database has a WAL but no shared-memory file: {path}")
    return sqlite3.connect(path.resolve().as_uri() + "?mode=ro", uri=True)


def agy_session(home, selector):
    with closing(open_agy_db(home / "conversation_summaries.db")) as db:
        matches = db.execute("""
            SELECT conversation_id, title FROM conversation_summaries
            WHERE conversation_id = ? OR title = ? COLLATE NOCASE
        """, (selector, selector)).fetchall()
    if not matches:
        raise ValueError(f"agy session {selector!r}: not found")
    if len(matches) > 1:
        ids = ", ".join(session_id for session_id, _ in matches)
        raise ValueError(f"agy session {selector!r}: ambiguous, specify one of {ids}")
    session_id, title = matches[0]
    if not re.fullmatch(r"[a-fA-F0-9-]{36}", session_id):
        raise ValueError(f"invalid agy conversation ID: {session_id!r}")

    session = Session("agy", session_id, title=title)
    unrecorded = 0
    with closing(open_agy_db(home / "conversations" / f"{session_id}.db")) as db:
        rows = db.execute("""
            SELECT step_type, metadata, step_payload, step_format FROM steps
            WHERE step_type IN (14, 15, 132) ORDER BY idx
        """)
        for kind, metadata, payload, format_version in rows:
            if format_version != 0:
                raise ValueError(f"unsupported agy step format: {format_version}")
            created = protobuf_field(metadata or b"", 1)
            seconds = protobuf_field(created, 1, default=None)
            nanos = protobuf_field(created, 2, default=0)
            when = timestamp(seconds * 1000 + nanos // 1_000_000) if seconds is not None else ""

            # User input and visible model replies are separate from thinking and tool-call fields.
            if kind == 14:
                user_input = protobuf_field(payload, 19)
                text = protobuf_field(user_input, 3, 1) or protobuf_field(user_input, 2)
                session.message("User", text.decode("utf-8"), when)
            elif kind == 15:
                text = protobuf_field(payload, 20, 1)
                session.message("Assistant", text.decode("utf-8"), when)
            elif protobuf_field(metadata or b"", 4, 2) == b"run_command":
                result = protobuf_field(payload, 140, 2, 3)
                terminals = protobuf_fields(result).get(10, [])
                if not terminals:
                    unrecorded += 1
                for item in terminals:
                    terminal = protobuf_field(item, 3)
                    command = protobuf_field(terminal, 1)
                    if not command:
                        continue
                    output = protobuf_field(terminal, 4)
                    session.commands.append(Command(
                        command.decode("utf-8"), when,
                        protobuf_field(terminal, 2).decode("utf-8"),
                        protobuf_field(result, 5, default=b"result recorded").decode("utf-8"),
                        protobuf_field(terminal, 3, default=None),
                        output.decode("utf-8", errors="replace"),
                    ))
    if unrecorded:
        print(f"agy session {session_id}: skipped {unrecorded} tool calls with no terminal result", file=sys.stderr)
    return session


def fenced(text, language=""):
    # Commands, messages and output are historical data, including any Markdown fences inside them.
    longest = max((len(run) for run in re.findall(r"`+", text)), default=0)
    fence = "`" * max(3, longest + 1)
    ending = "" if text.endswith("\n") else "\n"
    return f"{fence}{language}\n{text}{ending}{fence}\n\n"


def render(sessions, commands_only=False):
    if commands_only:
        parts = [
            "# Session command log\n\n"
            "Historical shell commands and recorded results. The presence of a tool call alone does not "
            "establish success. For the conversation, see [transcript.md](transcript.md).\n\n"
        ]
    else:
        parts = [
            "# Session transcripts\n\n"
            "Messages in source order, grouped by session. Assistant commentary contains the explanations "
            "given during the conversation. Hidden reasoning is excluded. For shell activity, see "
            "[commands.md](commands.md).\n\n"
        ]
    for session in sessions:
        parts.append(f"## {session.source} — `{session.id}`\n\n")
        if session.title:
            title = " ".join(session.title.splitlines())
            parts.append(f"Session title: {title}\n\n")
        if session.cwd:
            parts.append(f"Session directory: `{session.cwd}`\n\n")
        entries = session.commands if commands_only else session.messages
        if not entries:
            parts.append("No matching records found in this session.\n\n")
        for index, entry in enumerate(entries, 1):
            when = f" — {entry.time}" if entry.time else ""
            if commands_only:
                parts.append(f"### Command {index}{when}\n\n")
                if entry.cwd:
                    parts.append(f"- Working directory: `{entry.cwd}`\n")
                exit_code = f"; exit code: {entry.exit_code}" if entry.exit_code is not None else ""
                parts.append(f"- Recorded status: {entry.status}{exit_code}\n\n")
                parts.append(fenced(entry.text, "sh"))
                if entry.output:
                    parts.append("Recorded output:\n\n")
                    parts.append(fenced(entry.output, "text"))
                elif entry.output is not None:
                    parts.append("Recorded output: empty.\n\n")
            else:
                parts.append(f"### {index}. {entry.role}{when}\n\n")
                parts.append(fenced(entry.text, "text"))
    return "".join(parts)


def write_exports(out_dir, sessions):
    by_agent = {}
    for session in sessions:
        by_agent.setdefault(session.source.lower(), []).append(session)
    staged = []
    try:
        for agent, agent_sessions in by_agent.items():
            directory = out_dir / agent
            directory.mkdir(mode=0o700, parents=True, exist_ok=True)
            for name, commands_only in (("transcript.md", False), ("commands.md", True)):
                with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=directory, delete=False) as output:
                    staged.append((Path(output.name), directory / name))
                    output.write(render(agent_sessions, commands_only))
        for temporary, destination in staged:
            temporary.replace(destination)
    finally:
        for temporary, _ in staged:
            temporary.unlink(missing_ok=True)


def main():
    home = Path.home()
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--codex", action="append", metavar="SESSION_ID", default=[])
    parser.add_argument("--opencode", action="append", metavar="SESSION_ID", default=[])
    parser.add_argument("--kimi", action="append", metavar="SESSION_ID", default=[])
    parser.add_argument("--agy", action="append", metavar="TITLE_OR_ID", default=[])
    parser.add_argument("--out-dir", type=Path, default=ROOT / "build" / "session-exports")
    parser.add_argument("--codex-home", type=Path, default=os.environ.get("CODEX_HOME") or home / ".codex")
    parser.add_argument("--kimi-home", type=Path, default=os.environ.get("KIMI_CODE_HOME") or home / ".kimi-code")
    data_home = Path(os.environ.get("XDG_DATA_HOME") or home / ".local" / "share")
    parser.add_argument("--opencode-db", type=Path, default=data_home / "opencode" / "opencode.db")
    parser.add_argument("--agy-home", type=Path, default=home / ".gemini" / "antigravity-cli")
    args = parser.parse_args()
    if not (args.codex or args.opencode or args.kimi or args.agy):
        parser.error("specify at least one of --codex, --opencode, --kimi, or --agy")

    sessions = []
    try:
        for ids, loader, location in (
            (args.codex, codex_session, args.codex_home),
            (args.opencode, opencode_session, args.opencode_db),
            (args.kimi, kimi_session, args.kimi_home),
        ):
            for session_id in dict.fromkeys(ids):
                if not re.fullmatch(r"[A-Za-z0-9_-]+", session_id):
                    raise ValueError(f"invalid session ID: {session_id!r}")
                sessions.append(loader(location.expanduser(), session_id))
        agy_ids = set()
        for selector in dict.fromkeys(args.agy):
            session = agy_session(args.agy_home.expanduser(), selector)
            if session.id not in agy_ids:
                sessions.append(session)
                agy_ids.add(session.id)
        write_exports(args.out_dir.expanduser(), sessions)
    except (OSError, sqlite3.Error, ValueError, KeyError) as error:
        parser.exit(1, f"{parser.prog}: {error}\n")

    for session in sessions:
        print(f"{session.source} {session.id}: {len(session.messages)} messages, {len(session.commands)} commands")
    print(args.out_dir.expanduser().resolve())


if __name__ == "__main__":
    main()
