#!/usr/bin/env bash
# Builds the Linux and macOS installers into installer/bin. Needs Go, and codesign (on a Mac)
# or rcodesign (elsewhere) to seal the app: macOS calls an unsealed download "damaged".
set -euo pipefail
cd "$(dirname "$0")"
out=../bin
mkdir -p $out
build() { CGO_ENABLED=0 GOOS=$1 GOARCH=$2 go build -trimpath -ldflags '-s -w' -o "$3" .; }
for arch in amd64 arm64; do
  build linux $arch $out/AirTizen-Installer
  python3 - $out "$out/AirTizen-Installer-linux-${arch/amd64/x86_64}.tar.gz" <<'PY'
import sys, tarfile
def nobody(entry):  # not the name of whoever builds it
    entry.uid = entry.gid = 0
    entry.uname = entry.gname = ''
    return entry
with tarfile.open(sys.argv[2], 'w:gz') as out:
    out.add(sys.argv[1] + '/AirTizen-Installer', 'AirTizen-Installer', filter=nobody)
PY
  rm $out/AirTizen-Installer
done
work="$(mktemp -d)"
app="$work/AirTizen Installer.app/Contents"
mkdir -p "$app/MacOS" "$app/Resources"
build darwin amd64 "$work/amd64"
build darwin arm64 "$work/arm64"
cp Info.plist "$app/"
python3 - "$work" "$app" <<'PY'
import struct, sys
from pathlib import Path
work, app = map(Path, sys.argv[1:])
# One program for Intel and Apple silicon: the two builds behind a "fat" header, each on a 16 KB boundary.
parts, at = [], 1 << 14
for cpu, sub, name in ((0x01000007, 3, 'amd64'), (0x0100000C, 0, 'arm64')):
    data = (work / name).read_bytes()
    parts.append((cpu, sub, at, data))
    at = (at + len(data) + 0x3FFF) & ~0x3FFF
out = bytearray(struct.pack('>II', 0xCAFEBABE, len(parts)))
for cpu, sub, offset, data in parts:
    out += struct.pack('>5I', cpu, sub, offset, len(data), 14)
for cpu, sub, offset, data in parts:
    out += bytes(offset - len(out)) + data
program = app / 'MacOS/AirTizen-Installer'
program.write_bytes(out)
program.chmod(0o755)
# An .icns holds the PNG as it is ("ic09" is 512 x 512).
png = Path('icon.png').read_bytes()
(app / 'Resources/icon.icns').write_bytes(b'icns' + struct.pack('>I', len(png) + 16) + b'ic09' + struct.pack('>I', len(png) + 8) + png)
PY
if command -v codesign >/dev/null; then codesign --force --sign - "${app%/Contents}"; else rcodesign sign "${app%/Contents}"; fi
python3 - "$work" $out/AirTizen-Installer-macos.zip <<'PY'
import sys, zipfile
from pathlib import Path
work = Path(sys.argv[1])
with zipfile.ZipFile(sys.argv[2], 'w', zipfile.ZIP_DEFLATED) as out:
    for path in sorted((work / 'AirTizen Installer.app').rglob('*')):
        if path.is_file():
            out.write(path, path.relative_to(work))  # keeps the executable bit
PY
rm -rf "$work"
ls -l $out
