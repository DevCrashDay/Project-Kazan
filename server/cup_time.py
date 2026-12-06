"""Timezone and scheduling helpers for Tekken Dojo Cup.

Standard library only. Handles Europe/Berlin time and DST transitions (CET/CEST).
Falls back to a fixed rule for Windows systems without tzdata.
"""
import datetime
from typing import Any, Dict, Optional, Tuple

try:
    import zoneinfo
except ImportError:
    zoneinfo = None


class BerlinFallbackTz(datetime.tzinfo):
    """Fallback timezone for Europe/Berlin when zoneinfo or tzdata is unavailable.
    
    CET (Central European Time) is UTC+1.
    CEST (Central European Summer Time) is UTC+2.
    Daylight Saving Time rules:
      - Starts on the last Sunday of March at 01:00 UTC (02:00 CET -> 03:00 CEST).
      - Ends on the last Sunday of October at 01:00 UTC (03:00 CEST -> 02:00 CET).
    """

    def utcoffset(self, dt: Optional[datetime.datetime]) -> datetime.timedelta:
        return datetime.timedelta(hours=2 if self._is_dst(dt) else 1)

    def tzname(self, dt: Optional[datetime.datetime]) -> str:
        return "CEST" if self._is_dst(dt) else "CET"

    def dst(self, dt: Optional[datetime.datetime]) -> datetime.timedelta:
        return datetime.timedelta(hours=1) if self._is_dst(dt) else datetime.timedelta(0)

    def _is_dst(self, dt: Optional[datetime.datetime]) -> bool:
        if dt is None:
            return False
        year = dt.year
        d31_mar = datetime.date(year, 3, 31)
        last_sun_mar = d31_mar - datetime.timedelta(days=(d31_mar.weekday() + 1) % 7)
        dst_start = datetime.datetime(year, 3, last_sun_mar.day, 2, 0, 0)

        d31_oct = datetime.date(year, 10, 31)
        last_sun_oct = d31_oct - datetime.timedelta(days=(d31_oct.weekday() + 1) % 7)
        dst_end = datetime.datetime(year, 10, last_sun_oct.day, 3, 0, 0)

        naive = dt.replace(tzinfo=None)
        if dst_start <= naive < dst_end:
            # Ambiguous hour in autumn (02:00-03:00 CEST and CET)
            if naive >= datetime.datetime(year, 10, last_sun_oct.day, 2, 0, 0) and getattr(dt, "fold", 0) == 1:
                return False
            return True
        return False

    def fromutc(self, dt: datetime.datetime) -> datetime.datetime:
        year = dt.year
        d31_mar = datetime.date(year, 3, 31)
        last_sun_mar = d31_mar - datetime.timedelta(days=(d31_mar.weekday() + 1) % 7)
        dst_start_utc = datetime.datetime(year, 3, last_sun_mar.day, 1, 0, 0)

        d31_oct = datetime.date(year, 10, 31)
        last_sun_oct = d31_oct - datetime.timedelta(days=(d31_oct.weekday() + 1) % 7)
        dst_end_utc = datetime.datetime(year, 10, last_sun_oct.day, 1, 0, 0)

        naive_utc = dt.replace(tzinfo=None)
        is_dst = dst_start_utc <= naive_utc < dst_end_utc
        offset = datetime.timedelta(hours=2 if is_dst else 1)
        res = (naive_utc + offset).replace(tzinfo=self)
        if not is_dst and (naive_utc >= dst_end_utc):
            if (naive_utc - dst_end_utc) < datetime.timedelta(hours=1):
                res = res.replace(fold=1)
        return res


def get_berlin_tz(force_fallback: bool = False) -> datetime.tzinfo:
    """Return the Europe/Berlin timezone, falling back to BerlinFallbackTz if needed."""
    if not force_fallback and zoneinfo is not None:
        try:
            return zoneinfo.ZoneInfo("Europe/Berlin")
        except Exception:
            pass
    return BerlinFallbackTz()


def format_berlin_time(ts: float, fmt: str = "%Y-%m-%d %H:%M %Z", force_fallback: bool = False) -> str:
    """Format a UTC timestamp in Europe/Berlin local time."""
    tz = get_berlin_tz(force_fallback=force_fallback)
    dt_utc = datetime.datetime.fromtimestamp(ts, datetime.timezone.utc)
    dt_berlin = dt_utc.astimezone(tz)
    return dt_berlin.strftime(fmt)


def get_weekend_schedule_for_date(
    year: int,
    month: int,
    day: int,
    hour: int = 18,
    minute: int = 0,
    force_fallback: bool = False,
) -> Dict[str, float]:
    """Calculate the freeze/start, round deadlines and final end for a given Friday.
    
    Friday 18:00 Berlin: teams freeze and cup starts.
    Sunday 18:00 Berlin: final starts.
    Sunday 21:00 Berlin: final ends.
    All returned values are UTC timestamps.
    """
    tz = get_berlin_tz(force_fallback=force_fallback)
    freeze_dt = datetime.datetime(year, month, day, hour, minute, 0, tzinfo=tz)
    sunday_dt = freeze_dt + datetime.timedelta(days=2)
    final_start_dt = datetime.datetime(sunday_dt.year, sunday_dt.month, sunday_dt.day, 18, 0, 0, tzinfo=tz)
    final_end_dt = datetime.datetime(sunday_dt.year, sunday_dt.month, sunday_dt.day, 21, 0, 0, tzinfo=tz)

    return {
        "freeze": freeze_dt.timestamp(),
        "starts": freeze_dt.timestamp(),
        "final_start": final_start_dt.timestamp(),
        "ends": final_end_dt.timestamp(),
    }
