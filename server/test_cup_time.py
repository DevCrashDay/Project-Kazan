"""Unit tests for Berlin timezone handling, fallback, and DST transitions."""
import datetime
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(__file__))

from cup_time import (
    BerlinFallbackTz,
    format_berlin_time,
    get_berlin_tz,
    get_weekend_schedule_for_date,
)

try:
    import zoneinfo
except ImportError:
    zoneinfo = None


class TestCupTime(unittest.TestCase):
    def test_march_dst_transition_fallback(self):
        # 2026 March transition is on Sunday, 2026-03-29 at 01:00 UTC
        tz = BerlinFallbackTz()
        # 1 minute before: 00:59 UTC -> 01:59 CET (+01:00)
        t_before = datetime.datetime(2026, 3, 29, 0, 59, 0, tzinfo=datetime.timezone.utc)
        dt_before = t_before.astimezone(tz)
        self.assertEqual(dt_before.utcoffset(), datetime.timedelta(hours=1))
        self.assertEqual(dt_before.strftime("%Z"), "CET")
        self.assertEqual(dt_before.hour, 1)
        self.assertEqual(dt_before.minute, 59)

        # 1 minute after: 01:01 UTC -> 03:01 CEST (+02:00)
        t_after = datetime.datetime(2026, 3, 29, 1, 1, 0, tzinfo=datetime.timezone.utc)
        dt_after = t_after.astimezone(tz)
        self.assertEqual(dt_after.utcoffset(), datetime.timedelta(hours=2))
        self.assertEqual(dt_after.strftime("%Z"), "CEST")
        self.assertEqual(dt_after.hour, 3)
        self.assertEqual(dt_after.minute, 1)

    def test_october_dst_transition_fallback(self):
        # 2026 October transition is on Sunday, 2026-10-25 at 01:00 UTC
        tz = BerlinFallbackTz()
        # 1 minute before: 00:59 UTC -> 02:59 CEST (+02:00)
        t_before = datetime.datetime(2026, 10, 25, 0, 59, 0, tzinfo=datetime.timezone.utc)
        dt_before = t_before.astimezone(tz)
        self.assertEqual(dt_before.utcoffset(), datetime.timedelta(hours=2))
        self.assertEqual(dt_before.strftime("%Z"), "CEST")
        self.assertEqual(dt_before.hour, 2)
        self.assertEqual(dt_before.minute, 59)

        # 1 minute after: 01:01 UTC -> 02:01 CET (+01:00)
        t_after = datetime.datetime(2026, 10, 25, 1, 1, 0, tzinfo=datetime.timezone.utc)
        dt_after = t_after.astimezone(tz)
        self.assertEqual(dt_after.utcoffset(), datetime.timedelta(hours=1))
        self.assertEqual(dt_after.strftime("%Z"), "CET")
        self.assertEqual(dt_after.hour, 2)
        self.assertEqual(dt_after.minute, 1)

    @unittest.skipIf(zoneinfo is None, "zoneinfo not installed")
    def test_zoneinfo_matches_fallback(self):
        tz_zi = get_berlin_tz(force_fallback=False)
        tz_fb = get_berlin_tz(force_fallback=True)

        sample_times = [
            datetime.datetime(2026, 1, 15, 12, 0, tzinfo=datetime.timezone.utc),
            datetime.datetime(2026, 3, 29, 0, 59, tzinfo=datetime.timezone.utc),
            datetime.datetime(2026, 3, 29, 1, 1, tzinfo=datetime.timezone.utc),
            datetime.datetime(2026, 7, 15, 12, 0, tzinfo=datetime.timezone.utc),
            datetime.datetime(2026, 10, 25, 0, 59, tzinfo=datetime.timezone.utc),
            datetime.datetime(2026, 10, 25, 1, 1, tzinfo=datetime.timezone.utc),
            datetime.datetime(2026, 12, 25, 12, 0, tzinfo=datetime.timezone.utc),
        ]

        for t in sample_times:
            dt_zi = t.astimezone(tz_zi)
            dt_fb = t.astimezone(tz_fb)
            self.assertEqual(dt_zi.utcoffset(), dt_fb.utcoffset())
            self.assertEqual(dt_zi.hour, dt_fb.hour)
            self.assertEqual(dt_zi.minute, dt_fb.minute)

    def test_weekend_schedule_dst_transitions(self):
        # March transition weekend (Friday 2026-03-27 18:00 to Sunday 2026-03-29 21:00)
        # Friday is still CET (UTC+1), Sunday 21:00 is CEST (UTC+2)
        sched_mar = get_weekend_schedule_for_date(2026, 3, 27, 18, 0, force_fallback=True)
        # Friday 18:00 CET = 17:00 UTC
        dt_start = datetime.datetime.fromtimestamp(sched_mar["starts"], datetime.timezone.utc)
        self.assertEqual(dt_start.hour, 17)
        # Sunday 21:00 CEST = 19:00 UTC
        dt_end = datetime.datetime.fromtimestamp(sched_mar["ends"], datetime.timezone.utc)
        self.assertEqual(dt_end.hour, 19)

        # October transition weekend (Friday 2026-10-23 18:00 to Sunday 2026-10-25 21:00)
        # Friday is CEST (UTC+2), Sunday 21:00 is CET (UTC+1)
        sched_oct = get_weekend_schedule_for_date(2026, 10, 23, 18, 0, force_fallback=True)
        # Friday 18:00 CEST = 16:00 UTC
        dt_start_oct = datetime.datetime.fromtimestamp(sched_oct["starts"], datetime.timezone.utc)
        self.assertEqual(dt_start_oct.hour, 16)
        # Sunday 21:00 CET = 20:00 UTC
        dt_end_oct = datetime.datetime.fromtimestamp(sched_oct["ends"], datetime.timezone.utc)
        self.assertEqual(dt_end_oct.hour, 20)

    def test_format_berlin_time(self):
        # Summer time (July)
        t_summer = datetime.datetime(2026, 7, 1, 16, 0, 0, tzinfo=datetime.timezone.utc).timestamp()
        str_summer = format_berlin_time(t_summer, "%H:%M %Z", force_fallback=True)
        self.assertEqual(str_summer, "18:00 CEST")

        # Winter time (December)
        t_winter = datetime.datetime(2026, 12, 1, 17, 0, 0, tzinfo=datetime.timezone.utc).timestamp()
        str_winter = format_berlin_time(t_winter, "%H:%M %Z", force_fallback=True)
        self.assertEqual(str_winter, "18:00 CET")


if __name__ == "__main__":
    unittest.main()
