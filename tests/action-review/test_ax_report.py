import unittest

import ax_report


class ReportTest(unittest.TestCase):
    def setUp(self):
        self.data = dict(trusted=False, locked=False, display_count=1,
                         width_points=1440, height_points=900,
                         width_pixels=2880, height_pixels=1800)

    def test_denied_access_is_a_result(self):
        self.assertEqual(ax_report.validate(self.data), self.data)

    def test_reject_bad_types_missing_and_extra_fields(self):
        for change in (dict(title="private"), dict(trusted=1), dict(locked="no"),
                       dict(display_count=False), dict(width_points=0),
                       dict(height_pixels=-1)):
            with self.assertRaises(ValueError):
                ax_report.validate(dict(self.data, **change))
        del self.data["trusted"]
        with self.assertRaises(ValueError):
            ax_report.validate(self.data)
