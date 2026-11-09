#
# lv_conf_path.py - force LVGL to use the project's own lv_conf.h
#
# LVGL finds lv_conf.h by searching the include path, and LilyGoLib ships its
# own lv_conf.h on that path. Depending on include order (and on whatever a
# `pio pkg` reinstall last wrote into LilyGoLib), that conf can win and it has
# LV_USE_SNAPSHOT disabled, which breaks the screen-mirror build
# (lv_snapshot_take undeclared in main.cpp).
#
# Pointing LVGL at an explicit LV_CONF_PATH removes the search entirely: lvgl's
# lv_conf_internal.h does `#include LV_CONF_PATH` before anything else, so our
# copy (include/lv_conf.h, snapshot enabled) is the only conf used, in every
# translation unit, on every machine and in CI.
#
# The path is emitted with forward slashes so the string literal is valid for
# the compiler's preprocessor on Windows too (backslashes would be escapes).
#
import os

Import("env")  # noqa: F821  (injected by PlatformIO/SCons)

conf = os.path.join(env["PROJECT_DIR"], "include", "lv_conf.h").replace("\\", "/")
# StringifyMacro wraps the value in quotes with the right per-platform escaping,
# so the compiler sees LV_CONF_PATH as the string literal "<path>" and
# `#include LV_CONF_PATH` resolves to our file.
env.Append(CPPDEFINES=[("LV_CONF_PATH", env.StringifyMacro(conf))])
print("lv_conf_path.py: LV_CONF_PATH -> %s" % conf)
