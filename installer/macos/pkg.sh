#!/bin/bash
# Makes the macOS installer. Usage: pkg.sh <Flinch.plugin> <Flinch.pkg to write>
# The package leaves the plugin in Application Support, and its postinstall script copies it
# into every After Effects.
set -euo pipefail
plugin=$(cd "$1" && pwd)
out=$2
cd "$(dirname "$0")/../.."
here=installer/macos
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

value() { sed -n "s/^#define $1 *\"\{0,1\}\([^\"]*[^\" ]\)\"\{0,1\} *$/\1/p" plugin/Flinch.h; }
version="$(value FLINCH_MAJOR_VERSION).$(value FLINCH_MINOR_VERSION).$(value FLINCH_BUG_VERSION)"
repo=$(value FLINCH_REPO_URL)
author=$(value FLINCH_AUTHOR)
author_url=$(value FLINCH_AUTHOR_URL)
[[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ && -n "$author" && "$repo" == https://* &&
  "$author_url" == https://* ]] ||
  { echo "Could not read the version, author and addresses in plugin/Flinch.h"; exit 1; }

base="$work/root/Library/Application Support/Flinch"
mkdir -p "$base" "$work/scripts" "$work/resources"
ditto "$plugin" "$base/Flinch.plugin"
install -m 755 "$here/Uninstall Flinch.command" "$base/"
install -m 755 "$here/scripts/postinstall" "$work/scripts/"

# Not relocatable: otherwise the installer would "update" a copy it finds in another folder.
cat > "$work/component.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<array>
	<dict>
		<key>RootRelativeBundlePath</key><string>Library/Application Support/Flinch/Flinch.plugin</string>
		<key>BundleIsRelocatable</key><false/>
		<key>BundleIsVersionChecked</key><false/>
		<key>BundleHasStrictIdentifier</key><true/>
		<key>BundleOverwriteAction</key><string>upgrade</string>
	</dict>
</array>
</plist>
PLIST
pkgbuild --root "$work/root" --component-plist "$work/component.plist" --scripts "$work/scripts" \
  --identifier com.xjfx.Flinch.pkg --version "$version" --ownership recommended "$work/component.pkg"

for page in welcome conclusion; do
  sed -e "s|@VERSION@|$version|g" -e "s|@REPO@|$repo|g" -e "s|@AUTHOR@|$author|g" -e "s|@AUTHOR_URL@|$author_url|g" "$here/$page.rtf" > "$work/resources/$page.rtf"
done
cp "$here"/background-*.png "$work/resources/"
sed "s/@VERSION@/$version/g" "$here/distribution.xml" > "$work/distribution.xml"
mkdir -p "$(dirname "$out")"
productbuild --distribution "$work/distribution.xml" --resources "$work/resources" --package-path "$work" "$work/plain.pkg"

# The pages become rich text with the logo inside, which productbuild does not take. (In an
# HTML page the installer leaves pictures out.)
pkgutil --expand "$work/plain.pkg" "$work/product"
for page in welcome conclusion; do
  mkdir "$work/product/Resources/$page.rtfd"
  mv "$work/product/Resources/$page.rtf" "$work/product/Resources/$page.rtfd/TXT.rtf"
  cp "$here/hero.png" "$work/product/Resources/$page.rtfd/"
  sed "s|\"$page\.rtf\"|\"$page.rtfd\"|" "$work/product/Distribution" > "$work/Distribution"
  mv "$work/Distribution" "$work/product/Distribution"
done
pkgutil --flatten "$work/product" "$out"
ls -lh "$out"
