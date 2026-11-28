#!/usr/bin/env bash
# Mock `scp` for the offline tests -- see mock_board.py.
export MOCK_MODE=scp
exec python3 "$(dirname "${BASH_SOURCE[0]}")/mock_board.py" "$@"
