#!/usr/bin/env bash
set -euo pipefail

# Verifies a packaged macOS .dmg/.app bundle can actually boot on a clean Mac
# (no leaked /opt/homebrew or /usr/local dylib references, valid launch,
# cold-start CLI render, and offscreen GUI startup).

DMG_PATH="${1:-}"
PROJECT_FILE="${2:-tests/emptyproject.mmp}"

if [[ -z "$DMG_PATH" ]]; then
	echo "Usage: $0 <path-to-lmms.dmg> [path-to-project.mmp]" >&2
	exit 1
fi

if [[ ! -f "$DMG_PATH" ]]; then
	echo "ERROR: DMG not found: $DMG_PATH" >&2
	exit 1
fi

TMP_DIR="$(mktemp -d)"
MOUNT_DIR="$TMP_DIR/mnt"
mkdir -p "$MOUNT_DIR"

cleanup() {
	if mount | grep -q "$MOUNT_DIR"; then
		hdiutil detach "$MOUNT_DIR" -force >/dev/null 2>&1 || true
	fi
	rm -rf "$TMP_DIR"
}
trap cleanup EXIT

echo "==> Mounting $DMG_PATH"
hdiutil attach "$DMG_PATH" -nobrowse -readonly -mountpoint "$MOUNT_DIR" >/dev/null

APP_BUNDLE="$(find "$MOUNT_DIR" -maxdepth 2 -name '*.app' -print -quit)"
if [[ -z "$APP_BUNDLE" ]]; then
	echo "ERROR: No .app bundle found inside $DMG_PATH" >&2
	exit 1
fi
echo "==> Found bundle: $APP_BUNDLE"

LMMS_BIN="$APP_BUNDLE/Contents/MacOS/lmms"
if [[ ! -x "$LMMS_BIN" ]]; then
	echo "ERROR: Executable not found: $LMMS_BIN" >&2
	exit 1
fi

echo "==> Auditing bundled Mach-O binaries for non-portable dylib paths"
LEAKS=0
while IFS= read -r -d '' bin; do
	if ! file "$bin" | grep -q "Mach-O"; then
		continue
	fi
	BAD_DEPS="$(otool -L "$bin" | tail -n +2 | awk '{print $1}' | grep -E '^(/opt/homebrew/|/usr/local/|/Users/)' || true)"
	if [[ -n "$BAD_DEPS" ]]; then
		echo "ERROR: Non-bundled dependency in $bin:" >&2
		echo "$BAD_DEPS" >&2
		LEAKS=$((LEAKS + 1))
	fi
done < <(find "$APP_BUNDLE/Contents" -type f \( -perm +111 -o -name '*.dylib' -o -name '*.so' \) -print0)

if [[ "$LEAKS" -gt 0 ]]; then
	echo "ERROR: Found $LEAKS Mach-O file(s) referencing non-bundled Homebrew/local libraries." >&2
	echo "This causes immediate crashes on launch on other Macs." >&2
	exit 1
fi
echo "OK: No leaked /opt/homebrew, /usr/local, or /Users dylib references found."

echo "==> Checking code signature (informational if ad-hoc)"
if ! codesign --verify --deep --strict "$APP_BUNDLE" 2>&1; then
	echo "WARNING: codesign --verify --deep --strict reported issues on $APP_BUNDLE" >&2
fi

export HOME="$TMP_DIR/home"
export QT_QPA_PLATFORM=offscreen
mkdir -p "$HOME" "$TMP_DIR/work"

echo "==> Testing packaged --version"
"$LMMS_BIN" --version

echo "==> Testing packaged cold-start CLI render"
OUT_WAV="$TMP_DIR/rendered.wav"
"$LMMS_BIN" -c "$TMP_DIR/fresh.xml" render "$PROJECT_FILE" -f wav -o "$OUT_WAV"
if [[ ! -s "$OUT_WAV" ]]; then
	echo "ERROR: Packaged render did not produce output WAV" >&2
	exit 1
fi

echo "==> Testing packaged full offscreen GUI boot"
cat > "$TMP_DIR/lmmsrc.xml" <<EOF
<?xml version="1.0"?>
<lmms version="1.3.0-alpha">
  <app configured="1" nommpz="0"/>
  <audioengine audiodev="Dummy (no sound output)"/>
  <paths workingdir="$TMP_DIR/work/"/>
  <ui enableautosave="0"/>
</lmms>
EOF

cat > "$TMP_DIR/smoke.py" <<'EOF'
import lmms
song = lmms.song
song.new(empty=True)
song.tempo = 128
assert song.tempo == 128
track = song.add_instrument_track("tripleoscillator", name="MacSmoke")
clip = track.add_midi_clip(start=0, length=lmms.bars(1))
clip.add_notes([("C4", 0, 1), ("G4", 1, 1)])
print("MACOS_BUNDLE_BOOT_OK")
EOF

BOOT_OUT="$("$LMMS_BIN" -c "$TMP_DIR/lmmsrc.xml" --script "$TMP_DIR/smoke.py" --exit-after-script)"
echo "$BOOT_OUT"
if ! grep -q "MACOS_BUNDLE_BOOT_OK" <<<"$BOOT_OUT"; then
	echo "ERROR: Packaged GUI boot smoke script did not complete" >&2
	exit 1
fi

echo "==> macOS bundle verification PASSED!"
