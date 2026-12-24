# Source this (". ./devkit_env.sh") before 3DS builds. devkitPro lives in ~/devkitpro, unpacked from devkitPro's
# official Docker image devkitpro/devkitarm:20260610 (devkitpro.org blocks this machine; see INSTALL_DEVKITPRO.md).
export DEVKITPRO="${DEVKITPRO:-$HOME/devkitpro}"
export DEVKITARM="$DEVKITPRO/devkitARM"
export PATH="$DEVKITPRO/tools/bin:$DEVKITARM/bin:$PATH"
# makerom (CIA builder, not part of devkitPro): official release makerom-v0.19.0 ubuntu_x86_64 from
# github.com/3DSGuy/Project_CTR, zip sha256 287b809dec064e0ad597e3d272c49ecb7eed41693d5ee6fef9d8a8aa24c2497e.
export MAKEROM="${MAKEROM:-$(command -v makerom || echo "$HOME/ctrtools/makerom-v0.19.0/makerom")}"
