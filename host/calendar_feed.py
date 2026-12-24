"""The calendar widget: the next meeting from the iCal address of a Google, Outlook or iCloud calendar.

The address is the calendar's own secret iCal link (Google: Settings -> the calendar -> "Secret address in iCal
format"; Outlook: Settings -> Calendar -> Shared calendars -> Publish a calendar -> ICS). Tessera reads it in the
background every few minutes, only when an address is set, and never sends anything to it.

Times with a time zone (TZID) are read as local time: Windows Python has no time zone database, and a calendar
someone looks at on their own desk is nearly always in the PC's zone. UTC times (ending in Z) are converted.
"""
from __future__ import annotations

from datetime import date, datetime, timedelta, timezone
import re
import threading
import time
import urllib.parse
import urllib.request

REFRESH_SECONDS = 300
RETRY_SECONDS = 60
MAX_BYTES = 16 * 1024 * 1024  # a calendar kept for years lists every past event, several MB
MAX_URL = 500
LOOK_AHEAD = timedelta(days=2)
# Repeat periods (days, weeks, months, years) one feed may walk in total: a hostile invite or feed cannot keep the host busy for minutes.
MAX_STEPS = 100_000
MAX_PERIODS = 5000  # and one event
FREQUENCIES = ('DAILY', 'WEEKLY', 'MONTHLY', 'YEARLY')
DAYS = ('MO', 'TU', 'WE', 'TH', 'FR', 'SA', 'SU')
DURATION = re.compile(r'([+-])?P(?:(\d+)W)?(?:(\d+)D)?(?:T(?:(\d+)H)?(?:(\d+)M)?(?:(\d+)S)?)?$')


def fetch_url(url: str) -> str:
    """webcal:// is https:// with another name; anything but a web address is refused."""
    if url.lower().startswith('webcal://'):
        url = 'https://' + url[9:]
    parsed = urllib.parse.urlparse(url)
    if parsed.scheme not in ('http', 'https') or not parsed.netloc:
        raise ValueError('The calendar address must start with https://, http:// or webcal://')
    return url


def check_settings(settings) -> None:
    """Validate the `calendar` block of the configuration."""
    if not isinstance(settings, dict) or set(settings) - {'url'} or not isinstance(settings.get('url'), str):
        raise ValueError('calendar needs a url')
    if not 0 < len(settings['url']) <= MAX_URL:
        raise ValueError(f'The calendar address must be 1-{MAX_URL} characters')
    fetch_url(settings['url'])


# --- reading an iCal file ----------------------------------------------------------------------------------------

def _lines(text: str):
    """Unfolded property lines: a line that starts with a space or a tab continues the one before."""
    lines: list[list[str]] = []  # joined at the end: an attachment is folded into many thousands of pieces
    for raw in text.replace('\r\n', '\n').replace('\r', '\n').split('\n'):
        if raw[:1] in (' ', '\t') and lines:
            lines[-1].append(raw[1:])
        elif raw:
            lines.append([raw])
    return [''.join(pieces) for pieces in lines]


def _property(line: str):
    """'DTSTART;TZID=Europe/Oslo:20261113T090000' -> ('DTSTART', {'TZID': 'Europe/Oslo'}, '20261113T090000')."""
    # The value starts at the first ':' outside double quotes: Outlook writes TZID="(UTC+01:00) Amsterdam ...".
    split = line.find(':')
    if split < 0:
        split = len(line)
    elif '"' in line[:split]:
        quoted, split = False, len(line)
        for index, char in enumerate(line):
            if char == '"':
                quoted = not quoted
            elif char == ':' and not quoted:
                split = index
                break
    head, value = line[:split], line[split + 1:]
    name, *params = head.split(';')
    return name.upper(), dict(param.partition('=')[::2] for param in params), value


def _local(moment: datetime) -> datetime:
    """A naive UTC datetime as local time, with the offset that applies on that date."""
    return moment.replace(tzinfo=timezone.utc).astimezone().replace(tzinfo=None)


def _when(value: str, params: dict, utc: bool = False):
    """A date (all day) or a local datetime without time zone. `utc` keeps a Z time as UTC."""
    value = value.strip()
    if params.get('VALUE') == 'DATE' or len(value) == 8:
        return date(int(value[:4]), int(value[4:6]), int(value[6:8]))
    moment = datetime(int(value[:4]), int(value[4:6]), int(value[6:8]), int(value[9:11]), int(value[11:13]),
                      int(value[13:15] or 0))
    if value.endswith('Z') and not utc:
        moment = _local(moment)
    return moment


def _duration(value: str) -> timedelta:
    match = DURATION.match(value.strip())
    if not match:
        raise ValueError(f'Unknown duration {value!r}')
    sign, weeks, days, hours, minutes, seconds = match.groups()
    length = timedelta(weeks=int(weeks or 0), days=int(days or 0), hours=int(hours or 0),
                       minutes=int(minutes or 0), seconds=int(seconds or 0))
    return -length if sign == '-' else length


def _as_datetime(value) -> datetime:
    return value if isinstance(value, datetime) else datetime(value.year, value.month, value.day)


def _events(text: str) -> list[dict]:
    events, current, alarm = [], None, False
    for line in _lines(text):
        name, params, value = _property(line)
        if name == 'BEGIN' and value.upper() == 'VEVENT':
            current, alarm = {'exdates': set()}, False
        elif name == 'END' and value.upper() == 'VEVENT' and current is not None:
            if 'start' in current:
                events.append(current)
            current = None
        elif current is None:
            continue
        elif name in ('BEGIN', 'END') and value.upper() == 'VALARM':
            alarm = name == 'BEGIN'  # an alarm has its own UID-less properties: SUMMARY, DURATION, ...
        elif alarm:
            continue
        elif name in ('DTSTART', 'DTEND', 'RECURRENCE-ID', 'DURATION', 'EXDATE'):
            try:
                if name == 'DURATION':
                    current['duration'] = _duration(value)
                elif name == 'EXDATE':
                    current['exdates'].update(_when(item, params) for item in value.split(',') if item.strip())
                else:
                    key = {'DTSTART': 'start', 'DTEND': 'end', 'RECURRENCE-ID': 'recurrence'}[name]
                    current[key] = _when(value, params)
                    if name == 'DTSTART' and value.strip().endswith('Z') and len(value.strip()) > 8:
                        current['utc'] = _when(value, params, utc=True)  # repeats are walked in UTC, then made local
            # one unreadable event is dropped, not the whole calendar. OSError: a UTC time before 1970 on Windows
            except (ValueError, IndexError, OSError, OverflowError):
                current = None
        elif name == 'SUMMARY':
            current['summary'] = value.replace('\\,', ',').replace('\\;', ';').replace('\\n', ' ').replace('\\\\', '\\').strip()
        elif name == 'RRULE':
            current['rrule'] = dict(part.partition('=')[::2] for part in value.split(';') if part)
        elif name in ('UID', 'STATUS'):
            current[name.lower()] = value.strip()
    return events


def _add_months(day: date, months: int) -> tuple[int, int]:
    index = day.year * 12 + day.month - 1 + months
    return index // 12, index % 12 + 1


def _nth_weekday(year: int, month: int, weekday: int, nth: int) -> date | None:
    """The nth (1-5, or -1 for the last) weekday of a month."""
    first = date(year, month, 1)
    length = (date(year + month // 12, month % 12 + 1, 1) - first).days
    matches = range(1 + (weekday - first.weekday()) % 7, length + 1, 7)  # days of the month, arithmetic only
    try:
        return first.replace(day=matches[nth - 1] if nth > 0 else matches[nth])
    except IndexError:
        return None


def _until(rule: dict) -> datetime | None:
    if not rule.get('UNTIL'):
        return None
    end = _when(rule['UNTIL'], {})
    if isinstance(end, datetime):
        return end
    return _as_datetime(end) + timedelta(days=1) - timedelta(microseconds=1)  # a date includes that whole day


def _by_day(rule: dict) -> list[tuple[int, int]]:
    """BYDAY as (nth, weekday) pairs, duplicates dropped: thousands of items are still at most 77 pairs."""
    pairs = sorted({(int(item[:-2]) if item[:-2] else 0, DAYS.index(item[-2:]))
                    for item in rule.get('BYDAY', '').split(',') if item})
    if any(not -5 <= nth <= 5 for nth, _ in pairs):
        raise ValueError('BYDAY out of range')
    return pairs


def _numbers(rule: dict, name: str, most: int) -> list[int]:
    """BYMONTHDAY or BYSETPOS, duplicates dropped: however long the list is, few numbers are left for each month."""
    numbers = sorted({int(item) for item in rule.get(name, '').split(',') if item})
    if any(abs(number) > most for number in numbers):
        raise ValueError(f'{name} out of range')
    return numbers


def _month_days(by_day: list, month_days: list[int], positions: list[int], year: int, month: int) -> list[date]:
    """The days a monthly rule names in one month, in order: _starts stops at the first one past the window."""
    if not by_day:
        last = (date(year + month // 12, month % 12 + 1, 1) - timedelta(days=1)).day
        numbers = sorted({last + item + 1 if item < 0 else item for item in month_days})  # -1: the last day
        return [date(year, month, number) for number in numbers if 1 <= number <= last]
    # BYDAY=2TU is one day; a bare BYDAY=FR is every Friday, which BYSETPOS (-1: the last) narrows.
    found = {_nth_weekday(year, month, weekday, each) for nth, weekday in by_day for each in ([nth] if nth else range(1, 6))}
    days = sorted(day for day in found if day)
    if not positions:
        return days
    indexes = {position - 1 if position > 0 else position for position in positions if position}
    return sorted({days[index] for index in indexes if -len(days) <= index < len(days)})


def _periods_to_skip(frequency: str, interval: int, first: date, target: date, by_day: list, days: list, counted: bool) -> tuple[int, int]:
    """The periods before the window that need no walk, and the starts in them, which COUNT has used up."""
    if frequency in ('DAILY', 'WEEKLY'):
        skip = max(0, (target - first).days // (interval * (1 if frequency == 'DAILY' else 7)) - 1)
        if frequency == 'DAILY' and by_day:  # BYDAY drops days, and every 7 steps land on each weekday the same way
            skip -= skip % 7
            return skip, skip // 7 * sum((first + timedelta(days=step * interval)).weekday() in days for step in range(7))
        if frequency == 'DAILY' or not skip:
            return skip, skip
        return skip, skip * len(days) - sum(day < first.weekday() for day in days)
    if counted:  # months and years differ: COUNT needs the walk
        return 0, 0
    if frequency == 'MONTHLY':
        return max(0, ((target.year - first.year) * 12 + target.month - first.month) // interval - 1), 0
    if frequency == 'YEARLY':
        return max(0, (target.year - first.year) // interval - 1), 0
    return 0, 0


def _starts(event: dict, until: datetime, budget: list | None = None):
    """Every start of the event up to `until`, its repeat rule followed (daily, weekly, monthly, yearly).

    `budget` is a one-item list of repeat periods the whole feed may still walk; OverflowError when used up.
    """
    rule = event.get('rrule')
    if not rule:
        yield event['start']
        return
    utc = event.get('utc')  # a Z start repeats at the same UTC time, so its local time follows daylight saving
    start = utc or event['start']
    timed = isinstance(start, datetime)
    first = start.date() if timed else start
    frequency, interval = rule.get('FREQ', ''), max(1, int(rule.get('INTERVAL', 1) or 1))
    count = int(rule['COUNT']) if rule.get('COUNT', '').isdigit() else None
    end, by_day = _until(rule), _by_day(rule)
    days = sorted({weekday for _, weekday in by_day}) or [first.weekday()]
    monthly = frequency == 'MONTHLY'  # read once here, not again for each month
    month_days = _numbers(rule, 'BYMONTHDAY', 31) if monthly and not by_day else []
    positions = _numbers(rule, 'BYSETPOS', 366) if monthly and by_day else []
    work = 1 + len(by_day) + len(month_days) + len(positions)  # a month with many items is that much more work
    skip, made = _periods_to_skip(frequency, interval, first, (until - LOOK_AHEAD * 2).date(), by_day, days, count is not None)

    def period(step: int) -> list[date]:
        """The days of one repeat period; `step` counts intervals from the first."""
        if frequency == 'DAILY':
            day = first + timedelta(days=step * interval)
            return [day] if not by_day or day.weekday() in days else []  # DAILY;BYDAY=MO,TU,... is "every weekday"
        if frequency == 'WEEKLY':
            monday = first - timedelta(days=first.weekday()) + timedelta(weeks=step * interval)
            return [monday + timedelta(days=weekday) for weekday in days]
        if frequency == 'MONTHLY':
            return _month_days(by_day, month_days or [first.day], positions, *_add_months(first, step * interval))
        try:
            return [first.replace(year=first.year + step * interval)]
        except ValueError:  # 29 February
            return []

    def candidates():
        for step in range(skip, skip + MAX_PERIODS):
            if budget is not None:
                budget[0] -= work
                if budget[0] < 0:
                    raise OverflowError('The calendar repeats too much')
            if frequency not in FREQUENCIES:
                yield first
                return
            yield from period(step)

    for day in candidates():
        if day < first:
            continue
        moment = datetime.combine(day, start.time()) if timed else day
        if utc:
            moment = _local(moment)
        if _as_datetime(moment) > until or (end and _as_datetime(moment) > end):
            return
        made += 1
        if count is not None and made > count:
            return
        yield moment


def upcoming(calendar: str | list[dict], now: datetime) -> list[dict]:
    """The events from twelve hours ago to two days ahead, sorted, as {'start', 'end', 'summary', 'all_day'}.
    `calendar` is the iCal text, or what _events made of it."""
    until = now + LOOK_AHEAD
    events = _events(calendar) if isinstance(calendar, str) else calendar
    moved = {(event.get('uid'), event['recurrence']) for event in events if 'recurrence' in event}
    found, budget = [], [MAX_STEPS]
    for event in events:
        if event.get('status', '').upper() == 'CANCELLED':
            continue
        start = event['start']
        length = (_as_datetime(event['end']) - _as_datetime(start)) if 'end' in event else event.get('duration')
        if length is None:
            length = timedelta(days=1) if not isinstance(start, datetime) else timedelta()
        try:
            starts = list(_starts(event, until, budget))
        except (ValueError, KeyError, IndexError, OverflowError):  # a rule this reader does not understand
            starts = [start]
        for moment in starts:
            cancelled = moment in event['exdates'] or (isinstance(moment, datetime) and moment.date() in event['exdates'])
            if 'rrule' in event and (cancelled or (event.get('uid'), moment) in moved):
                continue
            begin = _as_datetime(moment)
            try:
                finish = begin + length
            except OverflowError:  # a length that ends after the year 9999
                continue
            if finish > now - timedelta(hours=12) and begin <= until:
                found.append({'start': begin, 'end': finish, 'summary': event.get('summary') or 'Busy',
                              'all_day': not isinstance(moment, datetime)})
    return sorted(found, key=lambda item: (item['start'], item['summary']))


# --- the widget --------------------------------------------------------------------------------------------------

def _wait(minutes: int) -> str:
    if minutes < 1:
        return 'now'
    if minutes < 60:
        return f'in {minutes} min'
    hours, rest = divmod(minutes, 60)
    return f'in {hours} h {rest} min' if rest else f'in {hours} h'


def _clock(moment: datetime, twelve: bool) -> str:
    """'14:30', or '2:30 PM' on a 12-hour clock, as the clock widget writes it."""
    if not twelve:
        return f'{moment:%H:%M}'
    return f'{moment.hour % 12 or 12}:{moment.minute:02d} {"AM" if moment.hour < 12 else "PM"}'


def content(events: list[dict] | None, now: datetime, error: str = '', twelve: bool = False) -> dict:
    """Title, second line and progress for a wide key: the meeting that runs now, else the next one."""
    if events is None:
        return {'label': 'Calendar', 'sub': error or 'Add your calendar in Program settings'}
    timed = [event for event in events if not event['all_day']]
    running = next((event for event in timed if event['start'] <= now < event['end']), None)
    if running:
        total = (running['end'] - running['start']).total_seconds() or 1
        return {'label': running['summary'], 'sub': f"Now · until {_clock(running['end'], twelve)}",
                'progress': max(0, min(100, round((now - running['start']).total_seconds() / total * 100)))}
    later = next((event for event in timed if event['start'] > now), None)
    if later and later['start'].date() == now.date():
        return {'label': later['summary'], 'sub': f"{_clock(later['start'], twelve)} · {_wait(int((later['start'] - now).total_seconds() // 60))}"}
    today = next((event for event in events if event['all_day'] and event['start'].date() <= now.date() < event['end'].date()), None)
    if today:
        return {'label': today['summary'], 'sub': 'All day'}
    if later and later['start'].date() == now.date() + timedelta(days=1):
        return {'label': later['summary'], 'sub': f"Tomorrow {_clock(later['start'], twelve)}"}
    return {'label': 'No meetings', 'sub': 'Nothing more today'}


class Feed:
    """Keeps the calendar fresh in the background, like the weather on the ambient screen."""

    def __init__(self, opener=urllib.request.urlopen, clock=time.monotonic):
        self._opener, self._clock = opener, clock
        self._lock = threading.Lock()
        self._url = None
        self._calendar: list[dict] | None = None  # every event of the last good read, taken apart on the refresh thread
        self._error = ''
        self._next = 0.0
        self._busy = False
        self._parsed = (None, None, None)  # (calendar, minute, upcoming events): worked out once a minute, not on every call

    def events(self, settings: dict | None, now: datetime) -> tuple[list[dict] | None, str]:
        """The upcoming events and an error text; (None, '') without an address. Starts a refresh when due."""
        url = (settings or {}).get('url')
        if not url:
            return None, ''
        with self._lock:
            if url != self._url:
                self._url, self._calendar, self._error, self._next = url, None, '', 0.0
            if self._clock() >= self._next and not self._busy:
                self._busy = True
                threading.Thread(target=self._refresh, args=(url,), name='calendar', daemon=True).start()
            calendar, error = self._calendar, self._error
        if calendar is None:
            return None, error or 'Reading the calendar …'
        minute = now.replace(second=0, microsecond=0)
        if self._parsed[0] is calendar and self._parsed[1] == minute:
            return self._parsed[2], ''
        try:
            found = upcoming(calendar, minute)
            self._parsed = (calendar, minute, found)
            return found, ''
        except (ValueError, KeyError, IndexError, OSError, OverflowError) as exc:
            return None, f'The calendar could not be read: {exc}'[:60]

    def _refresh(self, url: str) -> None:
        calendar, error = None, ''
        try:
            request = urllib.request.Request(fetch_url(url), headers={'User-Agent': 'Tessera'})
            with self._opener(request, timeout=10) as response:
                data = response.read(MAX_BYTES + 1)
            if len(data) > MAX_BYTES:
                error = f'The calendar is over {MAX_BYTES >> 20} MB'  # short: the panel cuts the text at 60 characters
            else:
                text = data.decode('utf-8', 'replace')
                if 'BEGIN:VCALENDAR' in text[:2000].upper():
                    calendar = _events(text)
                else:
                    error = 'That address is not an iCal calendar'
        except Exception as exc:  # any failure must clear _busy below, or the calendar would never refresh again
            error = f'Could not read the calendar: {exc}'[:60]
        with self._lock:
            if url == self._url:
                if calendar is not None:
                    self._calendar, self._error = calendar, ''
                elif self._calendar is None:
                    self._error = error
                self._next = self._clock() + (REFRESH_SECONDS if calendar is not None else RETRY_SECONDS)
            else:  # the address changed while this ran: fetch the new one on the next call, not in 5 minutes
                self._next = 0.0
            self._busy = False
