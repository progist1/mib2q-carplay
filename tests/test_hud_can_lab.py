import sys
from pathlib import Path
import unittest


sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import hud_can_lab as lab


class HudCanLabTest(unittest.TestCase):
    def test_decoded_and_displayed_sequences(self):
        self.assertEqual(
            list(lab.run(lab.DEFAULT_STEPS, min_speed=2)),
            [(0, 50, None), (2, 50, 50), (2, None, None), (2, 100, 100)],
        )

    def test_zero_threshold_shows_a_sign_at_rest(self):
        self.assertEqual(list(lab.run([(0, 40)], min_speed=0)), [(0, 40, 40)])

    def test_rejects_unknown_frame_without_changing_sign(self):
        model = lab.HudModel(min_speed=0)
        model.receive(lab.FRAME.pack(lab.SIGN_ID, 1, bytes([50])))
        with self.assertRaisesRegex(ValueError, "Unsupported lab frame"):
            model.receive(lab.FRAME.pack(0x700, 1, bytes([100])))
        self.assertEqual(model.display, 50)


if __name__ == "__main__":
    unittest.main()
