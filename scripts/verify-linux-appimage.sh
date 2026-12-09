#!/usr/bin/env bash
set -euo pipefail

# Verifies a packaged Linux .AppImage extracts and boots cleanly
# (without requiring FUSE), renders a project on cold start, and boots the GUI offscreen.

APPIMAGE_PATH="${1:-}"
PROJECT_FILE="${2:-tests/emptyproject.mmp}"

if [[ -z "$APPIMAGE_PATH" ]]; then
	echo "Usage: $0 <path-to-lmms.AppImage> [path-to-project.mmp]" >&2
	exit 1
fi

if [[ ! -f "$APPIMAGE_PATH" ]]; then
	echo "ERROR: AppImage not found: $APPIMAGE_PATH" >&2
	exit 1
fi

ABS_APPIMAGE="$(readlink -f "$APPIMAGE_PATH")"
ABS_PROJECT="$(readlink -f "$PROJECT_FILE")"

TMP_DIR="$(mktemp -d)"
cleanup() {
	rm -rf "$TMP_DIR"
}
trap cleanup EXIT

chmod +x "$ABS_APPIMAGE"

echo "==> Extracting $ABS_APPIMAGE"
(cd "$TMP_DIR" && "$ABS_APPIMAGE" --appimage-extract >/dev/null)

APPRUN="$TMP_DIR/squashfs-root/AppRun"
if [[ ! -x "$APPRUN" ]]; then
	echo "ERROR: AppRun not found after extraction" >&2
	exit 1
fi

export HOME="$TMP_DIR/home"
export XDG_CONFIG_HOME="$TMP_DIR/xdg_config"
export XDG_DATA_HOME="$TMP_DIR/xdg_data"
export QT_QPA_PLATFORM=offscreen
mkdir -p "$HOME" "$TMP_DIR/work"

echo "==> Testing packaged AppImage --version"
"$APPRUN" --version

echo "==> Testing packaged AppImage cold-start CLI render"
OUT_WAV="$TMP_DIR/rendered.wav"
"$APPRUN" -c "$TMP_DIR/fresh.xml" render "$ABS_PROJECT" -f wav -o "$OUT_WAV"
if [[ ! -s "$OUT_WAV" ]]; then
	echo "ERROR: Packaged AppImage render did not produce output WAV" >&2
	exit 1
fi

echo "==> Testing packaged AppImage full offscreen GUI boot"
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
track = song.add_instrument_track("tripleoscillator", name="LinuxSmoke")
clip = track.add_midi_clip(start=0, length=lmms.bars(1))
clip.add_notes([("C4", 0, 1), ("G4", 1, 1)])
print("LINUX_APPIMAGE_BOOT_OK")
EOF

BOOT_OUT="$("$APPRUN" -c "$TMP_DIR/lmmsrc.xml" --script "$TMP_DIR/smoke.py" --exit-after-script)"
echo "$BOOT_OUT"
if ! grep -q "LINUX_APPIMAGE_BOOT_OK" <<<"$BOOT_OUT"; then
	echo "ERROR: Packaged AppImage GUI boot smoke script did not complete" >&2
	exit 1
fi

echo "==> Linux AppImage verification PASSED!"
