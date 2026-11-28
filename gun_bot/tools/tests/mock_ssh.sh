#!/usr/bin/env bash
# Mock `ssh` for the offline tests -- see mock_board.py.
export MOCK_MODE=ssh
exec python3 "$(dirname "${BASH_SOURCE[0]}")/mock_board.py" "$@"
