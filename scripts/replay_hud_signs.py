#!/usr/bin/env python3
"""Replay TSD events and timed HUD observations from local files."""

import argparse
from dataclasses import dataclass
from decimal import Decimal
import re
import time
from pathlib import Path


TIMESTAMP = r"\d{2,}:\d{2}:\d{2}\.\d{3}"
SIGN = re.compile(
    rf"^(?P<timestamp>{TIMESTAMP}) .*?\bTSDSign(?P<slot>[1-5])"
    r" valid=(?P<valid>\d+) (?:null|TSDSignFct\(sign=(?P<sign>\d+),"
    r"signDynamicValue=(?P<value>\d+),(?P<details>.*)\))$"
)
OBSERVATION = re.compile(rf"^(?P<timestamp>{TIMESTAMP})\t(?P<note>\S.*)$")
SOURCE_FIELDS = {
    "sourceIsCamera": "camera",
    "sourceIsDatabase": "database",
    "sourceIsFusion": "fusion",
}


@dataclass(frozen=True)
class Event:
    timestamp: str
    description: str

    @property
    def seconds(self):
        hours, minutes, seconds = self.timestamp.split(":")
        return int(hours) * 3600 + int(minutes) * 60 + Decimal(seconds)


def load_events(log, observations=None):
    events = []
    for line in log:
        match = SIGN.match(line.strip())
        if match is None:
            continue
        fields = match.groupdict()
        if fields["sign"] is None:
            events.append(Event(fields["timestamp"], f'TSD{fields["slot"]} sign=null valid={fields["valid"]}'))
            continue
        flags = dict(re.findall(r"(\w+)=(true|false)", fields["details"]))
        sources = [label for key, label in SOURCE_FIELDS.items() if flags.get(key) == "true"]
        units = {"true": "mph", "false": "km/h"}.get(flags.get("mph"), "units unknown")
        description = (
            f'TSD{fields["slot"]} sign={fields["sign"]} valid={fields["valid"]} '
            f'value={fields["value"]} {units} source={",".join(sources) or "unspecified"} '
            f'effective={flags.get("signEffective", "unknown")}'
        )
        events.append(Event(fields["timestamp"], description))
    if not events:
        raise ValueError("The log contains no TSD sign events.")
    if any(first.seconds > second.seconds for first, second in zip(events, events[1:])):
        raise ValueError("Pass a chronological log from a single MMI boot.")
    if observations is not None:
        for line_number, line in enumerate(observations, 1):
            line = line.rstrip("\r\n")
            if not line or line.startswith("#"):
                continue
            match = OBSERVATION.fullmatch(line)
            if match is None:
                raise ValueError(f"Observation line {line_number} must be HH:MM:SS.mmm<TAB>note.")
            events.append(Event(match["timestamp"], f'HUD observation: {match["note"]}'))
    return sorted(events, key=lambda event: event.seconds)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path, help="Local carplay_java.log from one MMI boot")
    parser.add_argument("--hud", type=Path, help="Optional TSV with MMI timestamps and HUD observations")
    parser.add_argument("--realtime", action="store_true", help="Replay at the original pace")
    args = parser.parse_args()
    try:
        with args.log.open(encoding="utf-8", errors="replace") as log:
            if args.hud is None:
                events = load_events(log)
            else:
                with args.hud.open(encoding="utf-8") as observations:
                    events = load_events(log, observations)
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")

    previous = events[0].seconds
    for event in events:
        if args.realtime:
            time.sleep(float(event.seconds - previous))
        print(f"{event.timestamp}  {event.description}", flush=True)
        previous = event.seconds


if __name__ == "__main__":
    main()
