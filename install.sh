#!/bin/sh
# Installs huz on macOS and Linux: curl -fsSL https://raw.githubusercontent.com/HuzaifaChaudary/huz/main/install.sh | sh
# It downloads one file, checks it, and puts it into ~/.local/bin, or the folder that HUZ_BIN names. No sudo.
set -eu

case "$(uname -s)" in
Darwin) system=macos ;;
Linux) system=linux ;;
*) echo "huz: there is no download for $(uname -s). On Windows use install.ps1." >&2 && exit 1 ;;
esac
case "$(uname -m)" in
arm64 | aarch64) processor=arm64 ;;
x86_64 | amd64) processor=x86_64 ;;
*) echo "huz: there is no download for the processor $(uname -m)." >&2 && exit 1 ;;
esac

file=huz-$system-$processor
from=${HUZ_FROM:-https://github.com/HuzaifaChaudary/huz/releases/latest/download}
bin=${HUZ_BIN:-$HOME/.local/bin}
folder=$(mktemp -d)
trap 'rm -r "$folder"' EXIT

curl -fsSL "$from/$file" -o "$folder/$file"
curl -fsSL "$from/SHA256SUMS" -o "$folder/SHA256SUMS"
sum=$(if command -v sha256sum >/dev/null; then sha256sum "$folder/$file"; else shasum -a 256 "$folder/$file"; fi | cut -d' ' -f1)
if ! grep -q "^$sum  $file\$" "$folder/SHA256SUMS"; then
  echo "huz: the download is damaged, please try again." >&2
  exit 1
fi

mkdir -p "$bin"
chmod 755 "$folder/$file"
mv -f "$folder/$file" "$bin/huz"
"$bin/huz" --version >/dev/null
echo "$("$bin/huz" --version) is now in $bin"
case ":$PATH:" in
*":$bin:"*) ;;
*) echo "Add this folder to your PATH, for example: echo 'export PATH=\"$bin:\$PATH\"' >> ~/.profile" ;;
esac
