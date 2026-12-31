import importlib.util
from pathlib import Path
import unittest


SCRIPT = Path(__file__).resolve().parents[1] / "scripts" / "replay_hud_signs.py"
SPEC = importlib.util.spec_from_file_location("replay_hud_signs", SCRIPT)
REPLAY = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(REPLAY)


def sign_event(timestamp, slot, sign, value, flags):
    return (
        f"{timestamp} [CP/I][Vehicle] TSD TSDSign{slot} valid=1 "
        f"TSDSignFct(sign={sign},signDynamicValue={value},signInfo=TSDSignInfo({flags}))"
    )


class ReplayHudSignsTest(unittest.TestCase):
    def test_orders_observations_and_preserves_input_flags(self):
        blank = sign_event("00:00:28.669", 1, 0, 0, "mph=false,signEffective=false")
        limit = sign_event(
            "00:00:32.001", 2, 1, 50, "mph=false,sourceIsDatabase=true,signEffective=true"
        )
        events = REPLAY.load_events([blank, "ignored", limit], ["00:00:29.005\tHUD blank\n"])
        self.assertIn("TSD1 sign=0 valid=1 value=0", events[0].description)
        self.assertEqual(events[1].description, "HUD observation: HUD blank")
        self.assertIn("value=50 km/h source=database effective=true", events[2].description)

    def test_preserves_null_and_populated_extended_slots(self):
        events = REPLAY.load_events([
            "00:00:28.672 [CP/I][Vehicle] TSD TSDSign4 valid=2 null",
            "00:00:28.673 [CP/I][Vehicle] TSD TSDSign5 valid=2 null",
            sign_event("00:00:33.001", 5, 1, 50, "mph=false"),
        ])
        self.assertEqual(events[0].description, "TSD4 sign=null valid=2")
        self.assertEqual(events[1].description, "TSD5 sign=null valid=2")
        self.assertIn("TSD5 sign=1 valid=1 value=50", events[2].description)

    def test_rejects_mixed_boots(self):
        older = sign_event("00:00:01.000", 1, 0, 0, "")
        newer = sign_event("00:10:01.000", 1, 1, 50, "")
        with self.assertRaisesRegex(ValueError, "single MMI boot"):
            REPLAY.load_events([newer, older])

    def test_rejects_observations_without_an_mmi_timestamp(self):
        event = sign_event("00:00:01.000", 1, 0, 0, "")
        with self.assertRaisesRegex(ValueError, "Observation line 1"):
            REPLAY.load_events([event], ["HUD blank"])


if __name__ == "__main__":
    unittest.main()
