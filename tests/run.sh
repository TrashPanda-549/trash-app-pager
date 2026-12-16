#!/bin/sh
# Builds and runs the host-side tests with memory and undefined-behaviour checking.
# On Windows run it under WSL:  wsl bash -c "cd /mnt/c/Users/<you>/wardrive-pager/tests && bash run.sh"
set -e
cd "$(dirname "$0")"
g++ -std=c++17 -Wall -Wextra -fsanitize=address,undefined -g test_core.cpp ../src/detect_signatures.cpp -o /tmp/pager_tests
/tmp/pager_tests
