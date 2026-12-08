#!/usr/bin/env python3
"""Package a clean Windows bundle with allowlisted setup files, never local user data."""
from bundle_restoration import copy_restoration
from windows_python import install as install_python
import argparse
from layout_migration import policy as verify_layout_policy
from pathlib import Path
import shutil
import tempfile
import zipfile
from package_deck import ROOT, SCRIPTS


def package(bundle, output, python_archive, launcher=None, release_tag=None):
    verify_layout_policy(ROOT / 'resources/mm3d')
    if output.exists():
        raise ValueError('Refusing to overwrite package')
    if not (bundle / 'azahar.exe').is_file():
        raise ValueError('Missing bundled azahar.exe')
    if not (bundle / 'plugins/platforms/qwindows.dll').is_file():
        raise ValueError('Missing Qt Windows platform plugin')
    # sdl2-compat's SDL2.dll loads SDL3.dll at runtime ("Failed loading SDL3 library").
    sdl2 = bundle / 'SDL2.dll'
    if sdl2.is_file() and b'SDL3.dll' in sdl2.read_bytes() and not (bundle / 'SDL3.dll').is_file():
        raise ValueError('SDL2.dll is sdl2-compat but SDL3.dll is missing from the bundle')
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp) / 'dekui'; root.mkdir()
        shutil.copy2(bundle / 'azahar.exe', root / 'Dekui.exe')
        install_python(python_archive, root / 'runtime/python')
        # The CI bundle is clean; only deployment files are accepted here.
        for p in bundle.rglob('*'):
            rel = p.relative_to(bundle)
            allowed = (len(rel.parts) == 1 and (p.suffix.lower() == '.dll' or p.name == 'qt.conf'))
            allowed |= rel.parts[0] == 'plugins' and p.suffix.lower() == '.dll'
            if p.is_file() and allowed:
                target = root / rel; target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(p, target)
        scripts = root / 'tools/mm3d'; scripts.mkdir(parents=True)
        for name in SCRIPTS:
            shutil.copy2(ROOT / 'tools/mm3d' / name, scripts / name)
        resources = root / 'resources/mm3d'; resources.mkdir(parents=True)
        for name in ('supported-rom.json', 'setup-fingerprints.json', 'layout-migration.json'):
            shutil.copy2(ROOT / 'resources/mm3d' / name, resources / name)
        shutil.copytree(ROOT / 'resources/mm3d/defaults', resources / 'defaults')
        copy_restoration(ROOT, root / 'resources/mm3d/project-restoration')
        shutil.copy2(ROOT / 'resources/mm3d/release-docs/README.md', root / 'README.md')
        for name in ('CHANGELOG.md', 'CREDITS.md', 'KNOWN_ISSUES.md', 'INSTALL.md'):
            shutil.copy2(ROOT / 'resources/mm3d/release-docs' / name, root / name)
        shutil.copy2(ROOT / 'license.txt', root / 'LICENSE.txt')
        # The co-op launcher (updates from GitHub releases) and the release it belongs to.
        if launcher is not None:
            shutil.copy2(launcher, root / 'DekuiLauncher.exe')
        if release_tag:
            (root / 'release-tag.txt').write_text(release_tag + '\n', encoding='utf-8')
            # What this release installed: the launcher's first update removes what a later release drops.
            files = sorted(p.relative_to(root).as_posix() for p in root.rglob('*') if p.is_file())
            (root / 'release-files.txt').write_text('\n'.join(files + ['release-files.txt']) + '\n', encoding='utf-8')
        for p in (ROOT / 'externals').rglob('*'):
            if p.is_file() and p.name.lower().startswith(('license', 'copying', 'copyright')) and p.stat().st_size < 2_000_000:
                dest = root / 'licenses' / p.relative_to(ROOT / 'externals')
                dest.parent.mkdir(parents=True, exist_ok=True); shutil.copy2(p, dest)
        # System toolchain packages carry their own dependency notices.
        notices = bundle / 'licenses'
        if notices.is_dir():
            shutil.copytree(notices, root / 'licenses/toolchain')
        output.parent.mkdir(parents=True, exist_ok=True)
        with zipfile.ZipFile(output, 'w', zipfile.ZIP_DEFLATED) as archive:
            for p in sorted(root.rglob('*')):
                if p.is_file(): archive.write(p, p.relative_to(root.parent).as_posix())


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('bundle', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument("--python-archive", type=Path, required=True)
    parser.add_argument('--launcher', type=Path, help='DekuiLauncher.exe to ship beside Dekui.exe')
    parser.add_argument('--release-tag', help='release tag the launcher compares with GitHub (release-tag.txt)')
    args = parser.parse_args()
    package(args.bundle, args.output, args.python_archive, args.launcher, args.release_tag)
