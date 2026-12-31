#!/usr/bin/env python3
"""Exercise a HUD model with synthetic CAN frames over a local socket pair."""

import argparse
import socket
import struct


# Lab-only IDs and payloads. These are unrelated to the vehicle's protocol.
MOTION_ID = 0x701
SIGN_ID = 0x702
FRAME = struct.Struct("=IB3x8s")
DEFAULT_STEPS = ((0, 50), (2, 50), (2, None), (2, 100))


def parse_step(text):
    motion, separator, sign = text.partition(":")
    try:
        if not separator:
            raise ValueError()
        speed = int(motion)
        limit = None if sign == "-" else int(sign)
        if not 0 <= speed <= 255 or (limit is not None and not 1 <= limit <= 255):
            raise ValueError()
    except ValueError:
        raise argparse.ArgumentTypeError("Use SPEED:LIMIT or SPEED:- to clear the sign.") from None
    return speed, limit


class HudModel:
    def __init__(self, min_speed):
        self.min_speed = min_speed
        self.speed = 0
        self.sign = None

    def receive(self, packet):
        if len(packet) != FRAME.size:
            raise ValueError("Invalid lab frame size.")
        can_id, length, data = FRAME.unpack(packet)
        if length != 1 or can_id not in (MOTION_ID, SIGN_ID):
            raise ValueError("Unsupported lab frame.")
        if can_id == MOTION_ID:
            self.speed = data[0]
        else:
            self.sign = data[0] or None

    @property
    def display(self):
        if self.speed < self.min_speed:
            return None
        return self.sign


def run(steps, min_speed):
    model = HudModel(min_speed)
    sender, receiver = socket.socketpair(type=socket.SOCK_DGRAM)
    with sender, receiver:
        for speed, limit in steps:
            for can_id, value in ((MOTION_ID, speed), (SIGN_ID, limit or 0)):
                sender.sendall(FRAME.pack(can_id, 1, bytes([value])))
                model.receive(receiver.recv(FRAME.size + 1))
            yield speed, model.sign, model.display


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--step", action="append", type=parse_step, metavar="SPEED:LIMIT")
    parser.add_argument("--min-speed", type=int, default=2, help="Model display threshold in km/h")
    args = parser.parse_args()
    if not 0 <= args.min_speed <= 255:
        parser.error("--min-speed must be between 0 and 255")

    print("Synthetic HUD model | speed, decoded sign, displayed sign (km/h)")
    for speed, sign, display in run(args.step or DEFAULT_STEPS, args.min_speed):
        print(f"{speed:>3}  {sign or '-':>3}  {display or '-':>3}")


if __name__ == "__main__":
    main()
