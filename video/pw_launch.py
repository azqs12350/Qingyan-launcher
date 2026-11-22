"""Pick a working Chromium for Playwright, and self-heal when none is installed.

Order of attempts:
  1. installed Chrome (explicit executable_path)
  2. channel=chrome   (Playwright resolves the installed Chrome)
  3. channel=msedge   (Microsoft Edge, always present on Windows 10/11)
  4. bundled Playwright Chromium (default download location)
  5. auto-install bundled Chromium, then retry 4

Every log line is ASCII on purpose: it travels through pipes that the parent
process decodes as UTF-8, and a GBK-encoded Chinese line would turn to garbage.
Set PW_NO_AUTOINSTALL=1 to skip step 5.
"""
import os
import subprocess
import sys

CHROME_PATHS = [
    os.path.expandvars(r'%LOCALAPPDATA%\Google\Chrome\Bin\chromex.exe'),
    os.path.expandvars(r'%LOCALAPPDATA%\Google\Chrome\Bin\chrome.exe'),
    os.path.expandvars(r'%LOCALAPPDATA%\Google\Chrome\Application\chrome.exe'),
    r'C:\Program Files\Google\Chrome\Application\chrome.exe',
    r'C:\Program Files (x86)\Google\Chrome\Application\chrome.exe',
]

DEFAULT_ARGS = [
    '--no-sandbox',
    '--disable-blink-features=AutomationControlled',
    '--disable-web-security',
    '--disable-features=IsolateOrigins,site-per-process',
    '--autoplay-policy=no-user-gesture-required',
    '--mute-audio',
]


def _log(msg):
    print('[PW] ' + msg, file=sys.stderr, flush=True)


def _short(exc):
    text = str(exc).strip().splitlines()
    first = text[0] if text else exc.__class__.__name__
    return first[:200]


def _attempts():
    for path in CHROME_PATHS:
        if os.path.exists(path):
            yield 'Chrome (%s)' % os.path.basename(path), {'executable_path': path}
    yield 'channel=chrome', {'channel': 'chrome'}
    yield 'channel=msedge', {'channel': 'msedge'}
    yield 'bundled chromium', {}


def _install_chromium():
    env = dict(os.environ)
    env.setdefault('PLAYWRIGHT_DOWNLOAD_HOST', 'https://cdn.npmmirror.com/binaries/playwright')
    _log('no usable browser found, downloading Playwright Chromium (about 130MB, one time)')
    try:
        proc = subprocess.run(
            [sys.executable, '-m', 'playwright', 'install', 'chromium'],
            env=env, capture_output=True, text=True, timeout=1800,
        )
    except Exception as exc:  # noqa: BLE001 - surfaced to caller as text
        return 'install failed: %s' % _short(exc)
    if proc.returncode == 0:
        return None
    tail = (proc.stderr or proc.stdout or '').strip().splitlines()
    return 'install failed: %s' % (tail[-1] if tail else 'exit %s' % proc.returncode)


def launch(p, headless=True, extra_args=None):
    """Launch the first available Chromium and return the Browser object."""
    args = list(DEFAULT_ARGS)
    if extra_args:
        args.extend(extra_args)

    errors = []
    for label, kwargs in _attempts():
        try:
            browser = p.chromium.launch(headless=headless, args=args, **kwargs)
            _log('browser ready: ' + label)
            return browser
        except Exception as exc:  # noqa: BLE001 - try the next candidate
            errors.append('%s -> %s' % (label, _short(exc)))

    if os.environ.get('PW_NO_AUTOINSTALL') != '1':
        install_error = _install_chromium()
        if install_error is None:
            try:
                browser = p.chromium.launch(headless=headless, args=args)
                _log('browser ready: bundled chromium (just installed)')
                return browser
            except Exception as exc:  # noqa: BLE001
                errors.append('bundled chromium after install -> %s' % _short(exc))
        else:
            errors.append(install_error)

    raise RuntimeError('no usable browser: ' + ' | '.join(errors[-4:]))
