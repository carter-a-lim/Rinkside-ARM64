"""Run an offline CPU vs CPU camera test with an isolated Mac profile."""
import argparse
import os
from pathlib import Path
import re
import shutil
import statistics
import subprocess
import tempfile
import time


def sustained_play(match):
    """Group live frames by elapsed match time, keeping stoppages on the clock."""
    minute = 60_000_000
    elapsed = 0
    windows = []
    # Keep the thermal readings in log order. Their five-second samples
    # cover the whole window, whereas only live frames enter the FPS.
    for live, total, thermal in re.findall(
            r'MacFrame \d+ live=([01]) .*?total=(\d+)|Metal4 \d+p swaps/s=.*?thermal=(\w+)', match):
        if thermal:
            if windows and thermal not in windows[-1][1]:
                windows[-1][1].append(thermal)
            continue
        while len(windows) <= elapsed // minute:
            windows.append(([], []))
        if live == '1':
            windows[-1][0].append(int(total))
        elapsed += int(total)
    for i, (times, states) in enumerate(windows):
        start = i * minute
        end = min(start + minute, elapsed)
        line = f'{start / 1e6:.0f}–{end / 1e6:.1f}s  '
        seconds = sum(times) / 1e6
        if seconds:
            times.sort()
            line += (f'{seconds:.1f}s live  {len(times)} frames  {len(times) / seconds:.1f} FPS  '
                     f'p99 {times[int(.99 * len(times))] / 1000:.1f} ms  '
                     f'{sum(us > 50000 for us in times)} over 50 ms')
        else:
            line += 'no live play'
        if states:
            line += '  thermal ' + ', '.join(states)
        yield line


def check_system_fit(text):
    # A stale SDK presenter can reduce 1080p to 720p before macOS enlarges it.
    if 'Live Metal4 Direct ready 1080p' not in text:
        return
    for size in re.findall(r'system fit drawable (\d+)x(\d+) for (\d+)x(\d+)', text):
        width, height, window_w, window_h = map(int, size)
        if window_w >= 1920 and window_h >= 1080 and (width < 1920 or height < 1080):
            raise ValueError(f'1080p reduced to {width}x{height}. Rebuild the patched Metal presenter.')


def summarize(log, fps, resolution, vsync=False, four_officials=False):
    dimensions = f"{resolution * 16 // 9}x{resolution}"
    text = log.read_text(errors='replace')
    frames = [(int(n), int(live), int(us)) for n, live, us in
              re.findall(r'MacFrame (\d+) live=(\d+) .*?total=(\d+)', text)]
    start = next(i for i, frame in enumerate(frames) if frame[1])
    # Report the pre-faceoff segment separately. Menu and team selection
    # swaps must not dilute the match or intro measurements.
    after_hub = text.partition('loading hub left')[2]
    first = re.search(r'MacFrame (\d+) ', after_hub)
    intro = [row for row in frames[:start] if first and row[0] >= int(first[1])]
    frames = frames[start:]
    if any(f'first faceoff team {n}: no humans' not in text for n in (0, 1)):
        raise ValueError('Controller assigned to a team')
    cap = {-1: 'uncapped', 0: 'Mac default'}.get(fps, f'{fps} FPS cap')
    pacing = 'Render frame cap' not in text if fps <= 0 else f'Render frame cap {fps} fps' in text
    sync = 'on' if vsync else 'off'
    if not pacing or f'display sync {sync}' not in text or f'guest output {dimensions}' not in text:
        raise ValueError(f'Expected {resolution}p, sync {sync}, {cap}')
    check_system_fit(text)
    if any(error in text for error in ('Metal4 Direct warning', 'Metal4 present failed', 'Metal GPU FAULT')):
        raise ValueError('Rendering error in ' + str(log))
    if any(re.search(r'missed=[1-9]|bad=[1-9]|ok=0|#(?!1 )\d+ shown=0', line)
           for line in text.splitlines() if line.startswith('IssueSwap #')):
        raise ValueError('Rendering error in ' + str(log))
    waits = [(int(n), int(us)) for n, us in re.findall(r'DirectTime (\d+) .*?pipeline=(\d+)', text)
             if int(n) >= frames[0][0] - 3]
    summary = [f'{log.name} at {resolution}p, {cap}, V-Sync {sync}. Both teams have no humans.']
    if four_officials:
        poses = set(re.findall(r'\[officials-feet\] key=\d+ id=(\d+)', text))
        if '[metal-officials] enabled=true' not in text or poses != {'0', '1', '2', '3'}:
            raise ValueError(f'Expected four skating officials, saw IDs {sorted(poses)}')
        summary.append('Four officials enabled, all four skating poses updated')
    if 'team-for-side setter first called (side 0, team 218,' in text:
        summary.append('2011 Winter Classic, Washington at Pittsburgh')
    if '[pwhl] rules:' in text:
        summary.append('PWHL Play Now')
    for label, group in [('pre-faceoff', intro), ('whole sample', frames), ('live', [f for f in frames if f[1]]),
                         ('stoppages', [f for f in frames if not f[1]])]:
        times = sorted(us for _, _, us in group)
        if not times:
            summary.append(f'{label} not observed')
            continue
        summary.append(f'{label}  {len(times)} frames  {1e6 / statistics.mean(times):.1f} FPS  '
                       f'p99 {times[int(.99 * len(times))] / 1000:.1f} ms  '
                       f'worst {times[-1] / 1000:.1f} ms  '
                       f'{sum(us > 50000 for us in times)} over 50 ms')
        if label in ('live', 'stoppages'):
            # CPU games have different numbers and lengths of stoppages.
            # Normalize the tail by time in each state, including slow frames.
            seconds = sum(times) / 1e6
            over = sum(us > 25000 for us in times)
            if seconds:
                summary.append(f'  {seconds:.1f}s sampled, {over} over 25 ms ({over * 60 / seconds:.1f} per minute)')
    if intro:
        costs = [int(us) for n, us in re.findall(r'DirectTime (\d+) .*?pipeline=(\d+)', after_hub)
                 if intro[0][0] <= int(n) < frames[0][0] - 3 and int(us)]
        if costs:
            summary.append(f'Pre-faceoff pipeline waits total {sum(costs) / 1000:.1f} ms, '
                           f'longest {max(costs) / 1000:.1f} ms')
    # Core Animation reports a zero timestamp for an unpresented drawable.
    # Ignore the first second after puck drop to let pre-match callbacks drain.
    match = text[text.index(f'MacFrame {frames[0][0]} live=1 '):]
    leads = [int(us) for us in re.findall(r'Metal4 early scene frame=\d+ lead_us=(\d+)', match)]
    if leads:
        summary.append(f'Early scene submissions  {len(leads)}  '
                       f'median time before swap {statistics.median(leads) / 1000:.1f} ms')
    events = [(int(sent), int(shown)) for sent, shown in
              re.findall(r'MacPresent submit=(\d+) shown=(\d+)', match)]
    count = re.search(r'Metal 4 drawable count (\d+)', text)
    if count:
        summary.append(f'Metal 4 uses {count[1]} drawables')
    if 'Live Metal4 Direct ready' in text and not events:
        raise ValueError('No presentation callbacks after puck drop')
    if events:
        cutoff = min(sent for sent, _ in events) + 1_000_000
        events = [(sent, shown) for sent, shown in events if sent >= cutoff]
        displayed = sorted(shown for sent, shown in events if shown >= sent)
        latency = sorted(shown - sent for sent, shown in events if shown >= sent)
        gaps = sorted(b - a for a, b in zip(displayed, displayed[1:]))
        if not gaps:
            raise ValueError('No usable Metal presentation times')
        if displayed[-1] > displayed[0]:
            rate = 1e6 * len(gaps) / (displayed[-1] - displayed[0])
            summary.append(f'Metal presentations per second  {rate:.1f}')
        summary.append(f'Metal submission to presentation  {len(latency)} samples  '
                       f'median {statistics.median(latency) / 1000:.1f} ms  '
                       f'p95 {latency[int(.95 * len(latency))] / 1000:.1f} ms  '
                       f'{len(events) - len(latency)} without a valid timestamp')
        slow = sum(t > 25000 for t in gaps)
        summary.append(f'Presentation intervals  p95 {gaps[int(.95 * len(gaps))] / 1000:.1f} ms  '
                       f'p99 {gaps[int(.99 * len(gaps))] / 1000:.1f} ms  '
                       f'{slow} over 25 ms ({slow / len(gaps):.1%})')
    if waits:
        summary.append(f'Pipeline waits total {sum(t for _, t in waits) / 1000:.1f} ms, '
                       f'longest {max(t for _, t in waits) / 1000:.1f} ms')
    summary.append('Transitions between live play and stoppages ' +
                   str(sum(a[1] != b[1] for a, b in zip(frames, frames[1:]))))
    if sum(us for _, _, us in frames) >= 120_000_000:
        summary.append('Live play by minute since puck drop')
        summary.extend(sustained_play(match))
    report = '\n'.join(summary) + '\n'
    log.with_suffix('.txt').write_text(report)
    print(report, flush=True)


def play(client, log, seconds, watch_intro, fps, winter_classic, pwhl):
    def seen(key):
        if client.poll() is not None:
            raise RuntimeError(f'Game exited unexpectedly, see {log}')
        text = log.read_text(errors='replace')
        if 'Direct could not start' in text:
            raise RuntimeError(f'Requested Direct renderer unavailable, see {log}')
        if 'Metal4 Direct warning' in text or 'Metal4 present failed' in text or 'Metal GPU FAULT' in text:
            raise RuntimeError(f'Renderer error, see {log}')
        check_system_fit(text)
        return key in text

    def wait(key, timeout, button=None, interval=0.3):
        deadline = time.monotonic() + timeout
        while not seen(key):
            if time.monotonic() >= deadline:
                raise RuntimeError(f'Timed out waiting for {key}, see {log}')
            if button:
                press(button)
            time.sleep(interval)

    def press(button):
        client.stdin.write((button + '\n').encode())
        client.stdin.flush()

    # Allow the same startup time at lower caps without delaying faster runs.
    startup_frames = 24 * min(fps, 120) if fps > 0 else 2880
    # Uncapped logos can pass 2,880 swaps in three seconds. The Winter
    # Classic menu sequence needs the same startup time as a capped game.
    if winter_classic:
        wait('MacFrame 2 ', 255)
        menu_ready = time.monotonic() + 24
    wait(f'MacFrame {startup_frames} ', 255)
    if winter_classic:
        time.sleep(max(0, menu_ready - time.monotonic()))
    press('start')
    time.sleep(2.5)
    press('start')
    time.sleep(7)
    if winter_classic:
        # Play > Quick Modes > Winter Classic, then move from Philadelphia
        # 2012 to Pittsburgh 2011. Use the original historical matchup.
        for button, delay in [('a', 3), ('down', .6), ('down', .6), ('a', 3),
                              ('down', .6), ('down', .6), ('a', 3), ('left', 1), ('a', 1)]:
            press(button)
            time.sleep(delay)
        wait('team-for-side native first called', 20)
    else:
        wait('team-for-side native first called', 65, 'a', 2.3)
    time.sleep(8)
    # The last league above NHL is PWHL. Change the home league, then
    # select Away and change its league too. Pick the next visiting club.
    if pwhl:
        for key in ('lt', 'up', 'a', 'left', 'left', 'lt', 'up', 'a', 'down'):
            press(key)
            time.sleep(1)
    # Always move to Away, then one slot right to the neutral position.
    for key, delay in [('left', .9), ('left', .9), ('right', 1.2)]:
        press(key)
        time.sleep(delay)
    press('a')
    time.sleep(1.8)
    if seen('team-for-side setter first called'):
        raise RuntimeError('Skipped the no-side prompt')
    press('up')
    time.sleep(.7)
    press('a')
    wait('team-for-side setter first called', 15)
    if winter_classic and not seen('team-for-side setter first called (side 0, team 218,'):
        raise RuntimeError('Expected the 2011 Winter Classic matchup')
    time.sleep(2.6)
    wait('[chat] match on (loading screen)', 70, 'a', 2.6)
    if pwhl and not seen('[pwhl] rules:'):
        raise RuntimeError('Expected a PWHL matchup')
    wait('loading hub ', 150)
    wait('loading hub left', 50, 'start', 2.5)
    time.sleep(2)
    wait('live=1 ', 180 if watch_intro else 110, None if watch_intro else 'a', 4)
    for team in (0, 1):
        wait(f'first faceoff team {team}: no humans', 5)
    print('Confirmed CPU vs CPU', flush=True)
    try:
        client.wait(timeout=seconds)
    except subprocess.TimeoutExpired:
        return
    raise RuntimeError('Game exited during the sample')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--app', required=True, type=Path)
    parser.add_argument('--game', required=True, type=Path)
    parser.add_argument('--user', required=True, type=Path, help='User folder with first-run prompts completed')
    parser.add_argument('--seconds', type=int, default=70)
    parser.add_argument('--mode', choices=['metal', 'metal4'], default='metal4')
    parser.add_argument('--repeat', action='store_true')
    parser.add_argument('--resolution', type=int, choices=[720, 1080, 1440], default=720)
    matchup = parser.add_mutually_exclusive_group()
    matchup.add_argument('--pwhl', action='store_true', help='Select the PWHL on both sides in Play Now')
    matchup.add_argument('--winter-classic', action='store_true', help='2011 Winter Classic, Washington at Pittsburgh')
    parser.add_argument('--watch-intro', action='store_true', help='Let the entire pre-faceoff presentation play')
    limit = parser.add_mutually_exclusive_group()
    limit.add_argument('--uncapped', dest='fps', action='store_const', const=-1)
    limit.add_argument('--fps', type=int, choices=[0, 30, 60, 90, 120, 144, 165, 240],
                       help='Frame cap (default 120, 0 for Mac default)')
    parser.set_defaults(fps=120)
    parser.add_argument('--borderless', action='store_true', help='Fill the desktop instead of using a window')
    parser.add_argument('--vsync', action='store_true', help='Enable Metal display sync')
    parser.add_argument('--legacy-pacing', action='store_true', help='Compare against the other Metal 4 drawable count')
    parser.add_argument('--metal4-profile', type=Path, help='Reuse just the Metal 4 inventory from an earlier test')
    parser.add_argument('--four-officials', action='store_true', help='Enable and trace both referees and linesmen')
    parser.add_argument('--capture', help='Comma-separated frame numbers for guest output screenshots')
    args = parser.parse_args()
    if args.resolution == 1080 and args.mode != 'metal4':
        parser.error('1080p requires --mode metal4')
    if args.legacy_pacing and args.mode != 'metal4':
        parser.error('--legacy-pacing requires --mode metal4')
    if args.metal4_profile and args.mode != 'metal4':
        parser.error('--metal4-profile requires --mode metal4')
    if args.seconds < 5:
        parser.error('--seconds must be at least 5')
    game = args.game.resolve(strict=True)
    app = args.app.resolve() / 'Contents'
    if (app / 'Helpers/RinkSide.app').is_dir():
        helpers = app / 'Helpers'
        if args.mode == 'metal4':
            app = helpers / 'RinkSide Metal 4.app/Contents'
        else:
            app = helpers / 'RinkSide.app/Contents'
    if not (app / 'MacOS/RinkSide').is_file():
        parser.error(f'Missing {args.mode} game helper in {app}')
    profile = Path(tempfile.mkdtemp(prefix='rinkside-camera-'))
    print(profile, flush=True)
    env = {k: v for k, v in os.environ.items() if not k.startswith(('NHL_', 'RINKSIDE_', 'REX_', 'XE_METAL_', 'VK_'))}
    scale = str(args.resolution // 720)
    env.update(RINKSIDE_GAME=str(game), RINKSIDE_PROFILE=str(profile), NHL_VPAD_STDIN='1',
               RINKSIDE_METAL_SHADER_DIR=str(game / '_compiled/shaders'), RINKSIDE_FRAME_TIMES='1',
               SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS='1', NHL_PROFILE_NAME='PlayerTest', NHL_PROFILE_ID='SaveCheck',
               RINKSIDE_DISPLAY_MODE='1' if args.borderless else '0', RINKSIDE_WINDOW_WIDTH='1280', RINKSIDE_FPS_CAP=str(args.fps),
               XE_METAL_DISPLAY_SYNC='1' if args.vsync else '0', REX_GPU_RESOLUTION_SCALE_X=scale, REX_GPU_RESOLUTION_SCALE_Y=scale)
    if args.resolution == 1080:
        env['RINKSIDE_METAL4_1080P'] = '1'
    if args.legacy_pacing:
        env['RINKSIDE_METAL4_LEGACY_PACING'] = '1'
    if args.four_officials:
        env.update(NHL_FOUR_OFFICIALS='1', NHL_OFFICIALS_TRACE='1')
    if args.capture:
        env['REX_SCREENSHOT'] = args.capture
    if args.mode == 'metal4':
        if args.metal4_profile:
            inventory = Path('direct_shaders') / f'metal4-{args.resolution}-v1.bin'
            (profile / inventory.parent).mkdir()
            shutil.copyfile(args.metal4_profile / inventory, profile / inventory)
        env.update(RINKSIDE_MAC_DIRECT='Metal4', RINKSIDE_DIRECT_TIMES='1')
    for run in range(1 + int(args.repeat)):
        shutil.copytree(args.user, profile / 'user', dirs_exist_ok=True)
        log = profile / f'{args.mode}-{run}.log'
        with log.open('wb') as out, subprocess.Popen(
            [app / 'MacOS/RinkSide'], env=env, cwd=profile, stdin=subprocess.PIPE,
            stdout=out, stderr=subprocess.STDOUT,
        ) as client:
            try:
                play(client, log, args.seconds, args.watch_intro, args.fps, args.winter_classic, args.pwhl)
            finally:
                if client.poll() is None:
                    client.stdin.write(b'quit\n')
                    client.stdin.flush()
                    try:
                        client.wait(timeout=45)
                    except subprocess.TimeoutExpired:
                        client.kill()
                        raise
        if client.returncode:
            raise RuntimeError(f'Game exited with {client.returncode}')
        if args.mode == 'metal4':
            text = log.read_text(errors='replace')
            if f'Live Metal4 Direct ready {args.resolution}p' not in text:
                raise RuntimeError('Metal 4 Direct unavailable')
            counts = set(re.findall(r'Metal 4 drawable count (\d+)', text))
            expected = {'3' if args.vsync != args.legacy_pacing else '2'}
            if counts != expected:
                raise RuntimeError('Unexpected Metal 4 presentation mode')
            if args.metal4_profile and not re.search(r'Metal4 inventory [0-9]+ game, [1-9][0-9]* profile', text):
                raise RuntimeError('Missing profile warmup')
        summarize(log, args.fps, args.resolution, args.vsync, args.four_officials)


if __name__ == '__main__':
    main()
