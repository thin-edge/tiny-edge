# SPDX-License-Identifier: Apache-2.0
# Without its D-Bus service, RAUC runs only during an update: the board has
# little memory.
PACKAGECONFIG:luckfox-pico-plus-ab = "network streaming nocreate"
