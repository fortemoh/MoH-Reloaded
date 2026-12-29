#!/bin/bash
# The release zips, ad-hoc signed (no Developer ID, no notarization). The game's, mohreloaded-<version>-mac.zip, from
# an installed build, with the sealed mohreloaded.app (game.v<API>.dylib and cgame.dylib inside it), MoHAA Launcher's
# mohlauncher.app (launcher/macos, built here), COPYING.txt, the licenses of the libraries built into it, the install
# text (port/release/INSTALL.txt) and the source commit. The dedicated server's, mohreloaded-server-<version>-mac.zip,
# when the install has it (CI configures with -DBUILD_SERVER=ON; port/build.sh doesn't): mohreloaded-server and the
# game.v<API>.dylib installed beside it (cmake/basegame.cmake), each signed ad hoc, COPYING.txt and port/release/INSTALL-server.txt (zlib and Recast & Detour,
# the libraries in those two, ask for no notice there). Never game data.
#   port/release.sh [install dir] [output dir]
# The install dir is the one that holds mohreloaded.app: `cmake --install`'s <prefix>/lib/mohreloaded (CI,
# .github/workflows/macos-metal.yml), default build.noindex/metal-install/lib/mohreloaded (port/build.sh metal). The
# output dir (default build.noindex/release) gets the zips and their .sha256. The version is the app's
# CFBundleShortVersionString (PROJECT_VERSION, cmake/identity.cmake). The build must be of HEAD in a clean tree.
# Needs no port/env.sh, so CI runs it as is.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
INSTALL="${1:-$ROOT/build.noindex/metal-install/lib/mohreloaded}"
OUT="${2:-$ROOT/build.noindex/release}"
APP="$INSTALL/mohreloaded.app"
# The libraries built into the binaries and their license texts in code/thirdparty: <name in the zip>:<file>
LICENSES=(
	libmad:libmad/COPYING libmad:libmad/COPYRIGHT
	jpeg:jpeg-9f/README
	libogg:libogg-1.3.6/COPYING
	libvorbis:libvorbis-1.3.7/COPYING
	opus:opus-1.5.2/COPYING
	opusfile:opusfile-0.12/COPYING
	zlib:zlib-1.3.1/LICENSE
	recastnavigation:recastnavigation/License.txt
)

die() { echo "release.sh: $*" >&2; exit 1; }

GAME_API_LINES="$(sed -nE 's/^#define[[:space:]]+GAME_API_VERSION[[:space:]]+([0-9]+)[[:space:]]*$/\1/p' "$ROOT/code/qcommon/module_api.h")"
[ -n "$GAME_API_LINES" ] && [ "$(printf '%s\n' "$GAME_API_LINES" | wc -l | tr -d ' ')" -eq 1 ] \
	|| die "expected a single GAME_API_VERSION definition in code/qcommon/module_api.h"
GAME_LIB="game.v${GAME_API_LINES}.dylib"

for f in "$APP" "$APP/Contents/MacOS/$GAME_LIB" "$APP/Contents/MacOS/cgame.dylib"; do
	[ -e "$f" ] || die "$f is missing"
done
codesign --verify --deep --strict "$APP" || die "mohreloaded.app's seal doesn't verify"

# The source commit: the tree must be clean, and the binaries must say they were built from it (version.cmake puts
# the abbreviated hash into the version string at configure time).
git -C "$ROOT" diff --quiet HEAD -- || die "the work tree has changes: commit them and rebuild"
COMMIT="$(git -C "$ROOT" rev-parse HEAD)"
BUILT="$(strings "$APP/Contents/MacOS/mohreloaded" | sed -n 's/^MoHAA Reloaded [^ ]*+[0-9]*\.\([0-9a-f]*\) .*/\1/p')"
BUILT="${BUILT%%$'\n'*}"
[ -n "$BUILT" ] && [ "${COMMIT#"$BUILT"}" != "$COMMIT" ] || die "mohreloaded.app was built from '${BUILT:-?}', not HEAD ($COMMIT): rebuild"

VERSION="$(/usr/libexec/PlistBuddy -c 'Print CFBundleShortVersionString' "$APP/Contents/Info.plist")"
NAME="mohreloaded-$VERSION-mac"
STAGE="$OUT/$NAME"
ZIP="$OUT/$NAME.zip"

rm -rf "$STAGE" "$ZIP" "$ZIP.sha256"
mkdir -p "$STAGE/licenses"
ditto "$APP" "$STAGE/mohreloaded.app"
# MoHAA Launcher, beside the game: built and signed ad hoc here (Swift's build files in the output dir)
MOHL_SCRATCH="$OUT/mohlauncher-build" "$ROOT/launcher/macos/bundle.sh" "$STAGE" > /dev/null
# the updater's test hooks never go out (MOHL_TEST_HOOKS, launcher/macos/bundle.sh), and neither does a launcher that
# can't say which source it came from: the updater would replace it every time
# (grep on the file: `strings | grep -q` under pipefail would let a hooked build through when grep stops early)
! grep -aq 'mohl-test-hooks' "$STAGE/mohlauncher.app/Contents/MacOS/mohlauncher" || die "mohlauncher has the test hooks"
/usr/libexec/PlistBuddy -c 'Print MOHLauncherSource' "$STAGE/mohlauncher.app/Contents/Info.plist" > /dev/null || die "mohlauncher has no source stamp"
cp "$ROOT/COPYING.txt" "$STAGE/"
cp "$ROOT/assets/main/ui/outlines/glyphs/PHOSPHOR-LICENSE.txt" "$STAGE/licenses/"
for l in "${LICENSES[@]}"; do
	mkdir -p "$STAGE/licenses/${l%%:*}"
	cp "$ROOT/code/thirdparty/${l#*:}" "$STAGE/licenses/${l%%:*}/"
done
sed -e "s/@VERSION@/$VERSION/g" -e "s/@COMMIT@/$COMMIT/g" "$ROOT/port/release/INSTALL.txt" > "$STAGE/INSTALL.txt"
! grep -q '@[A-Z]*@' "$STAGE/INSTALL.txt" || die "INSTALL.txt has an unfilled placeholder"
codesign --verify --deep --strict "$STAGE/mohreloaded.app" || die "the staged mohreloaded.app's seal doesn't verify"
codesign --verify --deep --strict "$STAGE/mohlauncher.app" || die "the staged mohlauncher.app's seal doesn't verify"

# --norsrc: no extended attributes in the zip (ditto would store them as ._ files, such as this machine's
# com.apple.provenance, which xattr can't remove); the code signatures don't use any
ditto -c -k --norsrc --keepParent "$STAGE" "$ZIP"
! zipinfo -1 "$ZIP" | grep '/\._' || die "the zip holds AppleDouble ._ files"
(cd "$OUT" && shasum -a 256 "$NAME.zip" > "$NAME.zip.sha256")

# Unzip copies as players would (Archive Utility's ditto, and unzip) and check them: the seal, exactly the
# expected files, and the executables still executable
CHECK="$OUT/check-$NAME"
rm -rf "$CHECK"
mkdir -p "$CHECK/ditto" "$CHECK/unzip"
ditto -x -k "$ZIP" "$CHECK/ditto"
unzip -q "$ZIP" -d "$CHECK/unzip"
for c in ditto unzip; do
	codesign --verify --deep --strict "$CHECK/$c/$NAME/mohreloaded.app" || die "mohreloaded.app unzipped by $c: its seal doesn't verify"
	codesign --verify --deep --strict "$CHECK/$c/$NAME/mohlauncher.app" || die "mohlauncher.app unzipped by $c: its seal doesn't verify"
	diff <(cd "$STAGE" && find . | sort) <(cd "$CHECK/$c/$NAME" && find . | sort) || die "unzipped by $c: the files differ"
	[ -x "$CHECK/$c/$NAME/mohreloaded.app/Contents/MacOS/mohreloaded" ] || die "unzipped by $c: not executable"
	[ -x "$CHECK/$c/$NAME/mohlauncher.app/Contents/MacOS/mohlauncher" ] || die "unzipped by $c: the launcher isn't executable"
done
rm -rf "$CHECK" "$STAGE"

echo "release.sh: $ZIP"
echo "release.sh: $(cut -d' ' -f1 "$ZIP.sha256")  version $VERSION, commit $COMMIT"

SERVER="$INSTALL/mohreloaded-server"
[ -e "$SERVER" ] || { echo "release.sh: no mohreloaded-server in $INSTALL: no server zip"; exit 0; }
BUILT="$(strings "$SERVER" | sed -n 's/^MoHAA Reloaded [^ ]*+[0-9]*\.\([0-9a-f]*\) .*/\1/p')"
BUILT="${BUILT%%$'\n'*}"
[ -n "$BUILT" ] && [ "${COMMIT#"$BUILT"}" != "$COMMIT" ] || die "mohreloaded-server was built from '${BUILT:-?}', not HEAD ($COMMIT): rebuild"
NAME="mohreloaded-server-$VERSION-mac"
STAGE="$OUT/$NAME"
ZIP="$OUT/$NAME.zip"
rm -rf "$STAGE" "$ZIP" "$ZIP.sha256"
mkdir -p "$STAGE"
ditto "$SERVER" "$STAGE/mohreloaded-server"
[ -e "$INSTALL/$GAME_LIB" ] || die "no $GAME_LIB beside mohreloaded-server in $INSTALL"
ditto "$INSTALL/$GAME_LIB" "$STAGE/$GAME_LIB"
# outside the app's seal: each its own ad-hoc signature (arm64 runs nothing unsigned)
codesign --force --sign - "$STAGE/mohreloaded-server" "$STAGE/$GAME_LIB"
cp "$ROOT/COPYING.txt" "$STAGE/"
sed -e "s/@VERSION@/$VERSION/g" -e "s/@COMMIT@/$COMMIT/g" "$ROOT/port/release/INSTALL-server.txt" > "$STAGE/INSTALL.txt"
! grep -q '@[A-Z]*@' "$STAGE/INSTALL.txt" || die "the server's INSTALL.txt has an unfilled placeholder"
ditto -c -k --norsrc --keepParent "$STAGE" "$ZIP"
! zipinfo -1 "$ZIP" | grep '/\._' || die "the server zip holds AppleDouble ._ files"
(cd "$OUT" && shasum -a 256 "$NAME.zip" > "$NAME.zip.sha256")

CHECK="$OUT/check-$NAME"
rm -rf "$CHECK"
mkdir -p "$CHECK"
ditto -x -k "$ZIP" "$CHECK"
codesign --verify --strict "$CHECK/$NAME/mohreloaded-server" || die "mohreloaded-server unzipped: its signature doesn't verify"
codesign --verify --strict "$CHECK/$NAME/$GAME_LIB" || die "the server's $GAME_LIB unzipped: its signature doesn't verify"
diff <(cd "$STAGE" && find . | sort) <(cd "$CHECK/$NAME" && find . | sort) || die "the server unzipped: the files differ"
[ -x "$CHECK/$NAME/mohreloaded-server" ] || die "the server unzipped: not executable"
rm -rf "$CHECK" "$STAGE"

echo "release.sh: $ZIP"
echo "release.sh: $(cut -d' ' -f1 "$ZIP.sha256")  the dedicated server, version $VERSION, commit $COMMIT"
