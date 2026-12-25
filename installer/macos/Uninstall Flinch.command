#!/bin/bash
# Removes Flinch from every After Effects. Presets and projects stay as they are.
found=()
for f in "/Applications/Adobe After Effects"*/Plug-ins/Flinch "/Applications/Adobe After Effects"*/Plug-ins/Flinch.plugin \
  "/Library/Application Support/Flinch"; do
  [ -e "$f" ] && found+=("$f")
done
if [ ${#found[@]} -eq 0 ]; then
  echo "Flinch is not installed."
  exit 0
fi
echo "This will remove:"
printf '  %s\n' "${found[@]}"
echo "Quit After Effects first. macOS will ask for your password."
sudo rm -rf "${found[@]}" || exit 1
sudo pkgutil --forget com.xjfx.Flinch.pkg >/dev/null 2>&1
echo "Flinch is uninstalled."
