#!/bin/sh
set -eu
cd "$(dirname "$0")"
if ! command -v python3 >/dev/null 2>&1 || ! python3 -c 'import sys; sys.exit(sys.version_info < (3, 9))'; then
  echo '启动需要 Python 3.9 或更新版本。'
  exit 1
fi
exec python3 start.py
