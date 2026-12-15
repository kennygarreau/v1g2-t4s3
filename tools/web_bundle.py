"""Build web.tar: the web pages in data/, for the Update page's "Web Files Update".

Installing web.tar replaces the web pages without erasing saved logs or lockouts, unlike
littlefs.bin. The device takes a plain ustar archive of web files only (.html .js .css .ico
.woff2 .png .svg .jpg), so anything else in data/ is refused here, before it gets that far.

Text files (.html .js .css .svg .ico) go in gzipped, as <name>.gz, when that makes them smaller: the device serves them with
Content-Encoding: gzip and removes the plain copy it had. Already-compressed formats go in as is.

From PlatformIO:  pio run -e t4s3 -t webbundle   (writes .pio/build/t4s3/web.tar)
On its own:       python3 tools/web_bundle.py [data dir] [output file]
"""
import gzip
import io
import os
import re
import sys
import tarfile

ALLOWED_EXTENSIONS = ('.html', '.js', '.css', '.ico', '.woff2', '.png', '.svg', '.jpg')
MAX_FILES = 64        # BUNDLE_MAX_FILES in web.cpp
MAX_PATH = 48         # isAllowedWebPath in web.cpp, with the leading "/"
REQUIRED = ('update.html', 'update.js')
GZIP_EXTENSIONS = ('.html', '.js', '.css', '.svg', '.ico')


def collect(data_dir):
    files = []
    for root, dirs, names in os.walk(data_dir):
        dirs[:] = sorted(d for d in dirs if not d.startswith('.'))
        for name in sorted(names):
            if name.startswith('.'):
                continue  # .DS_Store and the like
            full = os.path.join(root, name)
            rel = os.path.relpath(full, data_dir).replace(os.sep, '/')
            if not rel.endswith(ALLOWED_EXTENSIONS):
                sys.exit(f'web_bundle: {rel} is not a web file type the device accepts')
            stored = rel + '.gz' if rel.endswith(GZIP_EXTENSIONS) else rel
            if len('/' + stored) > MAX_PATH or not re.fullmatch(r'[A-Za-z0-9._/-]+', rel):
                sys.exit(f'web_bundle: {rel}: the device accepts paths of at most {MAX_PATH} '
                         'characters made of letters, digits, . _ - and /')
            files.append((full, rel))
    if len(files) > MAX_FILES:
        sys.exit(f'web_bundle: {len(files)} files; the device accepts at most {MAX_FILES}')
    names = {rel for _, rel in files}
    for required in REQUIRED:
        if required not in names:
            sys.exit(f'web_bundle: {required} is missing; the device refuses a bundle without it')
    return files


def build(data_dir, out_path):
    files = collect(data_dir)
    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
    plain_total = stored_total = 0
    # The same input gives the same bytes: fixed order, times and owners, gzip without a name or time.
    with tarfile.open(out_path, 'w', format=tarfile.USTAR_FORMAT) as tar:
        for full, rel in files:
            with open(full, 'rb') as f:
                data = f.read()
            plain_total += len(data)
            if rel.endswith(GZIP_EXTENSIONS):
                buf = io.BytesIO()
                with gzip.GzipFile(filename='', mode='wb', compresslevel=9, fileobj=buf, mtime=0) as gz:
                    gz.write(data)
                if len(buf.getvalue()) < len(data):  # some files (favicon.ico) do not shrink
                    data, rel = buf.getvalue(), rel + '.gz'
            stored_total += len(data)
            info = tarfile.TarInfo(rel)
            info.size = len(data)
            info.mtime = 0
            info.uid = info.gid = 0
            info.uname = info.gname = ''
            info.mode = 0o644
            tar.addfile(info, io.BytesIO(data))
    print(f'web_bundle: {plain_total // 1024} KB of web files, {stored_total // 1024} KB after gzip')
    size = os.path.getsize(out_path)
    print(f'web_bundle: {out_path}: {len(files)} files, {size / 1024:.0f} KB')


try:
    Import('env')  # noqa: F821  (only defined when PlatformIO runs this as an extra script)
except NameError:
    env = None

if env is not None:
    def _build_action(*args, **kwargs):
        build(env.subst('$PROJECT_DATA_DIR'), os.path.join(env.subst('$BUILD_DIR'), 'web.tar'))

    env.AddCustomTarget(
        name='webbundle',
        dependencies=None,
        actions=[_build_action],
        title='Web bundle',
        description='Build web.tar, the web pages update that keeps logs and lockouts',
    )
elif __name__ == '__main__':
    here = os.path.dirname(os.path.abspath(__file__))
    data = sys.argv[1] if len(sys.argv) > 1 else os.path.join(here, '..', 'data')
    out = sys.argv[2] if len(sys.argv) > 2 else os.path.join(here, '..', '.pio', 'build', 't4s3', 'web.tar')
    build(data, out)
