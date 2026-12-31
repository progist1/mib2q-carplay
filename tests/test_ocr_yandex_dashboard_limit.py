import subprocess
import unittest
from unittest.mock import patch

from PIL import Image, ImageDraw

from scripts.ocr_yandex_dashboard_limit import badge_crop, read_limit


class YandexDashboardLimitTest(unittest.TestCase):
    def setUp(self):
        self.frame = Image.new("RGB", (1280, 480), "#30211c")

    def draw_badge(self, rim):
        draw = ImageDraw.Draw(self.frame)
        draw.ellipse((141, 15, 232, 88), fill="black")
        draw.ellipse((217, 15, 307, 88), fill=rim)
        draw.ellipse((226, 23, 298, 80), fill="white")

    def mock_ocr(self, text, confidence):
        tsv = f"conf\ttext\n{confidence}\t{text}\n".encode()
        return patch(
            "scripts.ocr_yandex_dashboard_limit.subprocess.run",
            return_value=subprocess.CompletedProcess([], 0, stdout=tsv),
        )

    def test_reads_blue_or_red_badge(self):
        for rim in ("#565aff", "#eb3122"):
            with self.subTest(rim=rim):
                self.draw_badge(rim)
                with self.mock_ocr("20", 85):
                    self.assertEqual(read_limit(self.frame), 20)

    def test_skips_ocr_when_badge_is_absent(self):
        ImageDraw.Draw(self.frame).ellipse((141, 15, 232, 88), fill="black")
        with patch("scripts.ocr_yandex_dashboard_limit.subprocess.run") as ocr:
            self.assertIsNone(read_limit(self.frame))
            ocr.assert_not_called()

    def test_inverts_white_digits_on_a_red_badge(self):
        draw = ImageDraw.Draw(self.frame)
        draw.ellipse((217, 15, 307, 88), fill="#eb3122")
        draw.rectangle((258, 46, 266, 58), fill="white")
        crop = badge_crop(self.frame)
        self.assertIsNotNone(crop)
        self.assertLess(crop.getpixel((120, 84)), crop.getpixel((60, 84)))

    def test_rejects_unclear_or_invalid_text(self):
        self.draw_badge("#565aff")
        for text, confidence in (("20", 32), ("0", 99), ("200", 99), ("", 99)):
            with self.subTest(text=text, confidence=confidence):
                with self.mock_ocr(text, confidence):
                    self.assertIsNone(read_limit(self.frame))


if __name__ == "__main__":
    unittest.main()
