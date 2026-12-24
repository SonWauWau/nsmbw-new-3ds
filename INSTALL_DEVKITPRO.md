# devkitPro (3DS toolchain) on this machine

STATUS 2026-12-12: installed by Claude in ~/devkitpro, no sudo. Nothing for wauwau to do.

Why not the official script: devkitpro.org and pkg.devkitpro.org answer 403 "Sorry, you have been blocked"
(Cloudflare) to this machine's connection, from PowerShell, wget, curl and a browser user agent alike.
GitHub has no Linux installer any more (devkitPro/pacman v6.0.2 = macOS .pkg only). The block was not worked around.

What was done instead: devkitPro's official Docker image devkitpro/devkitarm:20260610 (linux/amd64) was
downloaded from Docker Hub with tools_fetch_devkitarm.py (registry API, no Docker needed): 4 layers, 537 MB,
SHA-256 of every layer checked against the manifest. Only opt/devkitpro from layers 2+3 was extracted into
~/devkitpro (625 MB). Contents: devkitARM r68 (gcc 16.1.0), libctru 2.7.0, citro3d 1.7.1, citro2d 1.7.0,
3dstools, picasso, tex3ds, 3dslink.
Downloaded layers are in ~/devkitpro_dl (can be deleted; re-run the script to get them again).

Use:    . ./devkit_env.sh        (sets DEVKITPRO, DEVKITARM, PATH for this terminal only)
Check:  arm-none-eabi-gcc --version   -> "arm-none-eabi-gcc (devkitARM) 16.1.0"
Verified: devkitPro's example graphics/gpu/simple_tri builds to a .3dsx (shader, compile, link, smdh).

Remove: rm -rf ~/devkitpro ~/devkitpro_dl   (nothing else was changed on the system)
If devkitpro.org works again (other network), the official way is their wiki: devkitpro.org/wiki/devkitPro_pacman.
