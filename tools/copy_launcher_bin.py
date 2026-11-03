"""Post-build: copy the app-only binary to dist/ for installing via Launcher."""
import os
import shutil

Import("env")


def copy_bin(source, target, env):
    dist = os.path.join(env.subst("$PROJECT_DIR"), "dist")
    os.makedirs(dist, exist_ok=True)
    dest = os.path.join(dist, "wardrive-pager.bin")
    shutil.copyfile(str(target[0]), dest)
    print("Launcher binary: " + dest)


env.AddPostAction("$BUILD_DIR/${PROGNAME}.bin", copy_bin)
