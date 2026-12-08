#!/usr/bin/env bash
# Co-op release assets from a finished Windows build (after build-ci.sh):
#   release/Dekui-coop-<tag>-Windows-x64.zip         (Dekui + DekuiLauncher.exe + release-tag.txt)
#   release/Dekui-coop-<tag>-Windows-x64.zip.sha256  (checked by the launcher before installing)
#   release/DekuiLauncher.exe                        (the launcher alone, for a first install)
# Usage: bash tools/mm3d/windows/release-assets.sh <tag like v0.1.0> <path to DekuiLauncher.exe>
set -euo pipefail
tag="$1"
launcher="$2"
if [[ ! "$tag" =~ ^v[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.]+)?$ ]]; then
  echo "Release tag must look like v1.2.3 or v1.2.3-beta.1, got '$tag'" >&2
  exit 1
fi
name="Dekui-coop-${tag}-Windows-x64.zip"
rm -rf release
mkdir -p release
python tools/mm3d/package_windows.py build-windows/bundle "release/$name" \
  --python-archive build-windows/python-embed.zip --launcher "$launcher" --release-tag "$tag"
python tools/mm3d/windows/smoke_setup.py "release/$name"
# Nothing personal or proprietary may ship: no ROM, keys, saves or user folder.
if python - "release/$name" <<'EOF'
import re, sys, zipfile
bad = [n for n in zipfile.ZipFile(sys.argv[1]).namelist()
       if re.search(r'(^|/)user/|\.(3ds|cci|cia|cxi|app|sav|state|key|keys)$|aes_keys|seeddb|movable\.sed|boot9|boot11', n, re.I)]
print('\n'.join(bad))
sys.exit(1 if bad else 0)
EOF
then :; else echo "Forbidden files in the package (above)" >&2; exit 1; fi
cp "$launcher" release/DekuiLauncher.exe
(cd release && sha256sum "$name" > "$name.sha256")
ls -l release
cat "release/$name.sha256"
