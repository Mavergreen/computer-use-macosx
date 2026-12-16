import unittest

import ax_guest
import ax_report


class GuestTest(unittest.TestCase):
    def setUp(self):
        self.geometry = dict(width=1280, height=800, display_id=1, origin_x=0,
                             origin_y=0, display_width=1280, display_height=800)
        self.trace = dict(self.geometry, eligible=True, masked=False,
                          trusted=False, locked=False, buttons=True)
        self.image = dict(type="image", mimeType="image/jpeg", data="cGl4ZWxz")
        self.reply = dict(id=2, result=dict(isError=False, content=[self.image]))

    def test_require_untrusted_eligible_and_correct_geometry(self):
        ax_guest.check_trace(self.trace, self.geometry, True)
        for field in self.trace:
            bad = dict(self.trace)
            bad[field] = not bad[field] if type(bad[field]) is bool else bad[field]+1
            with self.assertRaises(ValueError):
                ax_guest.check_trace(bad, self.geometry, True)
        ax_guest.check_trace(dict(self.trace, buttons=False, eligible=False), self.geometry, False)

    def test_reject_hint_or_error_even_with_an_image(self):
        self.assertEqual(ax_guest.image_only(self.reply), b"pixels")
        self.reply["result"]["isError"] = True
        with self.assertRaises(ValueError):
            ax_guest.image_only(self.reply)
        self.reply["result"]["isError"] = False
        self.reply["result"]["content"].append(dict(type="text", text='[42,42] "Show preview"'))
        with self.assertRaises(ValueError):
            ax_guest.image_only(self.reply)

    def test_only_exact_unhosted_session_notice_can_follow_image(self):
        note = dict(type="text", text="No host app was found (no app among the ancestors), "
                    "so the app running this session is not hidden or guarded.")
        self.reply["result"]["content"].append(note)
        self.assertEqual(ax_guest.image_only(self.reply), b"pixels")
        note["text"] += " Show preview"
        with self.assertRaises(ValueError):
            ax_guest.image_only(self.reply)

    def test_reject_unexpected_metadata(self):
        self.reply["result"]["structuredContent"] = {"hints": ["unexpected"]}
        with self.assertRaises(ValueError):
            ax_guest.image_only(self.reply)
        del self.reply["result"]["structuredContent"]
        note = dict(type="text", text="1 other app not granted for this session is hidden.")
        self.reply["result"]["content"].insert(0, note)
        self.assertEqual(ax_guest.image_only(self.reply), b"pixels")
        note["extra"] = "unexpected"
        with self.assertRaises(ValueError):
            ax_guest.image_only(self.reply)

    def test_publish_only_numeric_paired_metrics(self):
        pair = dict(off_us=5, on_us=10, off_bytes=100, on_bytes=100, identical=True)
        data = dict(pairs=[pair]*10, width=1280, height=800, trusted=False)
        self.assertEqual(ax_report.validate_run(data), data)
        for bad in [dict(pair, image="pixels"), dict(pair, on_us=False),
                    dict(pair, identical=1), dict(pair, off_bytes=-1)]:
            with self.assertRaises(ValueError):
                ax_report.validate_run(dict(data, pairs=[bad]*10))
        for bad in [dict(data, pairs=[]), dict(data, trusted=True), dict(data, extra="title")]:
            with self.assertRaises(ValueError):
                ax_report.validate_run(bad)
