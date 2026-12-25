"""Running a key press: the fast lane, the slow lane for actions that wait, and double taps."""
import contextlib
import json
import threading
import time

from daemon_display import banner_text

BLOCKING_ACTIONS = ('shell', 'script', 'http', 'delay')  # run on the slow lane so key input stays responsive
DOUBLE_PRESS_SECONDS = 0.35  # a key with double_actions waits this long for a second tap
FAILURE_BANNER_SECONDS = 6  # how long the panel shows why a key failed


def action_list_name(hold, double=False):
    return 'hold_actions' if hold else 'double_actions' if double else 'actions'


def is_pinned(button):
    return (button.get('_from') or ('page',))[0] == 'pinned'


class PressMixin:
    """Methods of the Daemon; they use its state."""

    def give_feedback(self, button_id, ok):
        """Tell the panel how a press went. A dimmed panel stays dim: it only gets the flash, not a wake.
        A key the panel does not show (a hidden key another key pressed) has no slot to flash."""
        panel = self.panel  # the main loop sets it to None on a reconnect without the state lock
        if panel is not None and type(button_id) is int:
            panel.feedback(button_id, ok, **({'wake': False} if self.dimmed else {}))

    @contextlib.contextmanager
    def input_turn(self):
        """Hold input_lock. When slow typing holds it, wait with state_lock released.

        Otherwise the worker would hold the state lock for minutes, and the main loop, reconnects,
        slow keys and every queued press would wait behind it.
        """
        if not self.input_lock.acquire(blocking=False):
            if threading.get_ident() == self.worker_ident:
                # the worker runs every press in turn: waiting here leaves all later presses to go stale
                raise RuntimeError('Another key is still typing. Press this key again when it is done.')
            with self.waiting():
                self.input_lock.acquire()
        try:
            yield
        finally:
            self.input_lock.release()

    @contextlib.contextmanager
    def waiting(self):
        """Release state_lock for a wait, and count it when another thread changed the page or profile meanwhile.

        dispatch_press reads the count: a page step of the key itself is not a change made while it waited.
        """
        where = (self.profile, self.page)
        with self.state_lock.suspended():
            yield
        if (self.profile, self.page) != where:
            self.local.page_moves = getattr(self.local, 'page_moves', 0) + 1

    def is_slow(self, target, hold, double=False):
        button = self.find_button(target)
        if button is None:
            return False
        return self.waits(self.resolved_button(button).get(action_list_name(hold, double), []), pinned=is_pinned(button))

    def waits(self, actions, depth=0, pinned=False):
        """Whether the list waits (shell, script, HTTP, delay, slow typing), following presses of other keys.
        `pinned`: the list belongs to a pinned key, whose press numbers count in the pinned grid."""
        for action in actions:
            if action.get('type') in BLOCKING_ACTIONS or (action.get('type') == 'text' and action.get('delay_ms')):
                return True
            if action.get('type') == 'press' and depth < 8 and type(action.get('id')) is int:
                # depth: a loop of presses is refused when it runs
                target = self.find_button(self.action_target(action['id'], action.get('_timer_pinned', pinned)))
                if target and self.waits(self.resolved_button(target).get('actions', []), depth + 1, is_pinned(target)):
                    return True
        return False

    def claim_slow_lane(self, identity):
        """Reserve a place for `identity`. False when the same work still runs or the lane is full."""
        with self.slow_lock:
            claimed = identity not in self.slow_running and self.slow_slots.acquire(blocking=False)
            if claimed:
                self.slow_running.add(identity)
        return claimed

    @contextlib.contextmanager
    def slow_lane(self, identity):
        """Run claimed work on its own thread: under state_lock, its place given back at the end."""
        try:
            with self.state_lock:
                yield
        except Exception as exc:
            self.log(f'Action failed: {exc}')
        finally:
            with self.slow_lock:
                self.slow_running.discard(identity)
            self.slow_slots.release()

    def start_press(self, button_id, hold=False, double=False):
        """Run a press now, or on the slow lane when it waits (shell, script, HTTP, delay) so other keys keep working.

        A button that is still running ignores further presses instead of running twice.
        """
        if not self.is_slow(button_id, hold, double):
            return self.dispatch_press(button_id, hold=hold, double=double)
        identity = (self.profile, self.page, button_id)
        if not self.claim_slow_lane(identity):
            self.log(f'Button {button_id} is still running or the slow lane is full; press ignored')
            self.give_feedback(button_id, False)
            return False
        threading.Thread(target=self.run_slow_press, args=(button_id, hold, identity, double),
                         name=f'slow-button-{button_id}', daemon=True).start()
        return True

    def run_slow_press(self, button_id, hold, identity, double=False):
        with self.slow_lane(identity):
            # The worker may have changed page before this thread got the lock: the id now names another key
            if (self.profile, self.page) != identity[:2]:
                self.log(f'Button {button_id} did not run: the page changed before it started')
                self.give_feedback(button_id, False)
                return
            self.dispatch_press(button_id, hold=hold, double=double)

    def start_actions(self, actions):
        """Trigger and timer actions: a list that waits (shell, script, HTTP, delay) runs on the slow lane, like a slow key.

        Otherwise one slow trigger would hold up every key press behind it. A list that is still running is skipped.
        """
        if not self.waits(actions):
            for action in actions:
                self.run_action(action)
            return
        identity = ('actions', json.dumps(actions, sort_keys=True))
        if not self.claim_slow_lane(identity):
            self.log('A trigger is still running or the slow lane is full; this run was skipped')
            return
        threading.Thread(target=self.run_slow_actions, args=(actions, identity), name='slow-actions', daemon=True).start()

    def run_slow_actions(self, actions, identity):
        with self.slow_lane(identity):
            for action in actions:
                if self.stop.is_set():
                    break
                self.run_action(action)

    def try_actions(self, actions):
        """Run a list once on the caller's thread and raise what went wrong, so the editor can say it."""
        identity, failed = ('try', json.dumps(actions, sort_keys=True)), []
        if not self.claim_slow_lane(identity):
            raise ValueError('This key is still running.')
        with self.slow_lane(identity):
            try:
                for action in actions:
                    self.run_action(action)
            except Exception as exc:
                failed.append(str(exc) or type(exc).__name__)
                raise  # the slow lane writes it to the host log
        if failed:
            raise ValueError(failed[0])

    def dispatch_press(self, target, hold=False, double=False):
        """Run a key's actions. `target` is a panel slot, or a stored key (see find_button) when an action presses it."""
        button = self.find_button(target)
        button_id = button['id'] if button is not None else target if type(target) is int else None
        if button is None:
            self.last_action = {'id': button_id, 'label': 'Unknown button', 'ok': False,
                                'error': 'The button does not exist on the active page', 'at': time.time()}
            self.give_feedback(button_id, False)
            self.publish_runtime(True, force=True)
            return False
        state_key = self.state_key(button)
        identity = state_key + (button_id,)  # (profile, page or '*' for a pinned key, stored id, panel slot or None)
        if any(entry[:3] == state_key for entry in self.active_press) or len(self.active_press) >= 16:
            raise ValueError('Circular button action')
        if not self.active_press:
            self.state_set_by_action.clear()
        self.active_press.append(identity)
        resolved = self.resolved_button(button)
        ok, error = False, ''
        try:
            name = button_id if button_id is not None else f'{state_key[2]} (hidden)'
            self.log(f'Button {name}: {button["label"]}' + (' (hold)' if hold else ' (double)' if double else ''))
            steps, done = resolved.get(action_list_name(hold, double), []), 0
            moves = getattr(self.local, 'page_moves', 0)
            for action in steps:
                if self.stop.is_set():
                    raise RuntimeError('Stopping')
                # a wait releases the state lock, and another thread may have changed page or profile meanwhile
                # (waiting() counts it, also inside a key this one pressed). Only press and state steps pick keys of
                # the current page, so only they would reach the wrong key; a hotkey or typing after "open app,
                # delay" must still run when auto switching followed that app
                if action['type'] in ('press', 'state') and getattr(self.local, 'page_moves', 0) != moves:
                    raise RuntimeError('The page changed while this key waited. Open its page and press it again.')
                self.run_action(action)
                done += 1
            if (button.get('states') and not hold and not double and not button.get('bind')
                    and state_key not in self.state_set_by_action):
                self.button_states[state_key] = (self.button_states.get(state_key, 0) + 1) % len(button['states'])
                self.push_page()
            ok = True
        except Exception as exc:
            # with several steps, which one: "There is no such window" alone does not say where a macro stopped
            error = (f'Step {done + 1}: {exc}' if len(steps) > 1 else str(exc))[:180]
            self.log(f'Action failed: {error}')
        finally:
            self.active_press.pop()
            self.last_action = {'id': button_id, 'label': button['label'], 'ok': ok,
                                'error': error or None, 'at': time.time()}
            self.events.add('press', button=button_id, label=button['label'], profile=self.profile, page=self.page,
                            ok=ok, hold=hold, double=double)
            try:
                self.give_feedback(button_id, ok)
                # the reason on the panel too, from the outermost key only (it carries a child key's reason), and never
                # more than the editor's toast shows; without a banner it stays quiet, no Windows notification
                reason = banner_text(error)
                if reason and not self.active_press and not self.stop.is_set():
                    self.panel_notice(reason, 'error', FAILURE_BANNER_SECONDS)
            finally:
                self.publish_runtime(True, force=True)
        return ok

    def tap_with_double(self, button_id, at=None):
        """A tap on a key with double_actions: a second tap in time runs them, otherwise the single actions run late.

        at is when the panel sent the tap. A busy worker can handle two taps made seconds apart back to back,
        so the gap is measured between the taps, not between handling them.
        """
        at = time.monotonic() if at is None else at
        identity = (self.profile, self.page, button_id)
        pending = self.pending_single.pop(identity, None)
        if pending is not None:
            if at - pending[1] <= DOUBLE_PRESS_SECONDS:
                self.start_press(button_id, double=True)
                return
            self.start_press(button_id)  # too far apart: the first tap was a single tap, and this one starts over
        token = next(self.single_tokens)
        self.pending_single[identity] = (token, at)
        self.schedule_job(('single-due', identity, token), DOUBLE_PRESS_SECONDS)
