#!/usr/bin/env python3
"""Turn pex/modules/swd/Kconfig + defconfig/.config into swd_autoconf.h + swd_config.cmake."""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
sys.path.insert(0, os.path.join(REPO_ROOT, "third_party"))

from kconfiglib import BOOL, HEX, INT, Kconfig, STRING, TRISTATE


def main():
    if len(sys.argv) != 4:
        sys.exit("usage: gen_swd_config.py <swd_dir> <defconfig> <outdir>")
    swd_dir = os.path.abspath(sys.argv[1])
    defconfig = os.path.abspath(sys.argv[2])
    outdir = os.path.abspath(sys.argv[3])
    os.environ["srctree"] = swd_dir
    os.chdir(swd_dir)

    kconf = Kconfig("Kconfig", warn_to_stderr=True)
    dotconfig = os.path.join(outdir, ".config")

    if os.path.exists(dotconfig):
        kconf.load_config(dotconfig)
    elif os.path.exists(defconfig):
        kconf.load_config(defconfig)
    else:
        kconf.load_allnoconfig()

    os.makedirs(outdir, exist_ok=True)
    kconf.write_config(dotconfig)
    kconf.write_autoconf(os.path.join(outdir, "swd_autoconf.h"))

    with open(os.path.join(outdir, "swd_config.cmake"), "w") as f:
        f.write("# Generated from pex/modules/swd/Kconfig -- do not edit.\n")
        for sym in kconf.unique_defined_syms:
            val = sym.str_value
            if sym.orig_type in (BOOL, TRISTATE):
                f.write(f'set(CONFIG_{sym.name} {"ON" if val == "y" else "OFF"})\n')
            elif sym.orig_type in (INT, HEX):
                f.write(f"set(CONFIG_{sym.name} {val or 0})\n")
            elif sym.orig_type is STRING:
                f.write(f'set(CONFIG_{sym.name} "{val}")\n')

    print(f"swd kconfig: {dotconfig} -> swd_autoconf.h + swd_config.cmake")


if __name__ == "__main__":
    main()
