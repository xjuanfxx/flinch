#!/bin/bash
# Tests the installer on a Mac without After Effects, for GitHub Actions: it installs and
# deletes things in /Applications. Usage: test.sh <Flinch.pkg> <folder for the pictures>
set -uo pipefail
[ -n "${CI:-}" ] || { echo "Only for GitHub Actions."; exit 2; }
pkg=$1 out=$2
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$out"
fail=0
check() { # check <what> <command…>
  local what=$1 said; shift
  if said=$("$@" 2>&1); then echo "ok    $what"; else echo "FAIL  $what"; echo "$said"; fail=1; fi
}
not() { ! "$@"; }
install_it() { sudo installer -pkg "$pkg" -target /; }
echo "macOS $(sw_vers -productVersion) $(uname -m)"

check "without After Effects it does not install" not install_it

apps="/Applications/Adobe After Effects"
shared="/Library/Application Support/Adobe/Common/Plug-ins/7.0/MediaCore"
for name in 2020 2024 2026 "(Beta)"; do sudo mkdir -p "$apps $name/Plug-ins"; done
sudo mkdir -p "$apps 2024/Plug-ins/Flinch.plugin/Contents" "$apps 2026/Plug-ins/Old/Flinch.plugin/Contents" \
  "$apps 2026/Plug-ins/Other.plugin" "$shared/Flinch.plugin/Contents" "$shared/Other.plugin"

check "it installs" install_it
check "it installs again on top" install_it
for name in 2024 2026 "(Beta)"; do
  plugin="$apps $name/Plug-ins/Flinch/Flinch.plugin"
  check "$name: the plugin is there" test -x "$plugin/Contents/MacOS/Flinch"
  check "$name: with its resources" test -s "$plugin/Contents/Resources/Flinch.rsrc"
  check "$name: the signature is still valid" codesign --verify --strict "$plugin"
  check "$name: everyone can read it" test "$(stat -f %Lp "$plugin/Contents/Info.plist" 2>/dev/null)" = 644
  check "$name: there is only one" test "$(find "$apps $name/Plug-ins" -name '*Flinch*.plugin' | wc -l | tr -d ' ')" = 1
  check "$name: nothing is left behind" test -z "$(find "$apps $name/Plug-ins" -name '.Flinch*')"
done
check "2020 is too old" test -z "$(ls "$apps 2020/Plug-ins")"
check "the copy in the shared folder is gone" test ! -e "$shared/Flinch.plugin"
check "other plugins stay" test -e "$apps 2026/Plug-ins/Other.plugin" -a -e "$shared/Other.plugin"

# How it looks: the first page, and the last one put in its place.
last="$RUNNER_TEMP/last"
rm -rf "$last"
pkgutil --expand "$pkg" "$last"
check "the pages carry the logo" test -s "$last/Resources/welcome.rtfd/hero.png" -a -s "$last/Resources/conclusion.rtfd/hero.png"
check "the backgrounds are inside" test -s "$last/Resources/background-light.png" -a -s "$last/Resources/background-dark.png"
rm -rf "$last/Resources/welcome.rtfd"
cp -R "$last/Resources/conclusion.rtfd" "$last/Resources/welcome.rtfd"
pkgutil --flatten "$last" "$RUNNER_TEMP/last.pkg"
for dark in false true; do
  osascript -e "tell application \"System Events\" to tell appearance preferences to set dark mode to $dark" || true
  for page in "$pkg" "$RUNNER_TEMP/last.pkg"; do
    open "$page"
    sleep 6
    screencapture -x "$out/$(basename "$page" .pkg)-dark-$dark.png" || true
    killall Installer 2>/dev/null
    sleep 1
  done
done

check "it uninstalls" bash "$here/Uninstall Flinch.command"
check "no plugin is left" test -z "$(find /Applications/Adobe* -iname '*flinch*')"
check "no copy is left" test ! -e "/Library/Application Support/Flinch"
check "the Mac forgets it" not pkgutil --pkg-info com.xjfx.Flinch.pkg
check "other plugins still stay" test -e "$apps 2026/Plug-ins/Other.plugin"
exit $fail
