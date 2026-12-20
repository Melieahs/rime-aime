#!/bin/zsh
# Installs the rime-aime recipe into ~/Library/Rime and builds/installs the
# native async engine (librime-aime.dylib) into Squirrel's rime-plugins dir.
#
# Usage:
#   ./install.sh              # build + install engine + install recipe files
#   ./install.sh --uninstall  # remove the engine dylib from Squirrel.app
set -euo pipefail

ROOT="${0:A:h}"
SQUIRREL_APP="${SQUIRREL_APP:-/Library/Input Methods/Squirrel.app}"
PLUGIN_DIR="$SQUIRREL_APP/Contents/Frameworks/rime-plugins"
DYLIB="$ROOT/build/librime-aime.dylib"

if [[ "${1:-}" == "--uninstall" ]]; then
  echo "==> removing $(basename "$DYLIB") from $PLUGIN_DIR (sudo required)"
  sudo rm -f "$PLUGIN_DIR/librime-aime.dylib"
  echo "removed. Redeploy Rime / restart Squirrel to unload the engine."
  exit 0
fi

if [[ ! -f "$ROOT/.deps/librime/src/rime/translator.h" || ! -d "$ROOT/.deps/boost/boost" ]]; then
  echo "==> fetching build headers (librime 1.16 + Boost 1.86)"
  "$ROOT/scripts/setup_deps.sh"
fi

echo "==> building native async engine"
make -C "$ROOT" plugin

if [[ ! -d "$PLUGIN_DIR" ]]; then
  echo "error: plugin directory not found: $PLUGIN_DIR" >&2
  echo "This Squirrel build may not support external librime plugins." >&2
  exit 1
fi

echo "==> installing $DYLIB -> $PLUGIN_DIR (sudo required)"
sudo cp -f "$DYLIB" "$PLUGIN_DIR/.librime-aime.new"
sudo chmod 755 "$PLUGIN_DIR/.librime-aime.new"
sudo mv -f "$PLUGIN_DIR/.librime-aime.new" "$PLUGIN_DIR/librime-aime.dylib"

echo "==> installing recipe files"
"$ROOT/tools/rime-ai-config" install-schema
if [[ -x "$SQUIRREL_APP/Contents/MacOS/Squirrel" ]]; then
  "$ROOT/tools/rime-ai-config" reload || true
fi

echo ""
echo "Installed. Next steps:"
echo "  1. configure: $ROOT/tools/rime-ai-config init --provider openai \\"
echo "       --api-url https://api.deepseek.com/chat/completions \\"
echo "       --api-key sk-xxx --model deepseek-flash"
echo "     or run: rime-ai-config tui"
echo "  2. restart Squirrel (or click 重新部署 in its menu)"
echo "  3. pick 'AI 拼音' (rime_aime); type pinyin and pause — AI candidates appear automatically"
