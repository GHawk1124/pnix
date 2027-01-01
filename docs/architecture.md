# How pnix runs a command

The [launcher](../src/launcher.c) runs Nix against a private store.
Packages still use ordinary paths such as `/nix/store/<hash>-name` so
they can come from a binary cache. On the host, the same bytes live at
`$PNIX_HOME/root/nix/store/<hash>-name`.

## Runtime selection

With `PNIX_RUNTIME=auto`, pnix checks the host before starting the command.
A command can have side effects, so pnix never retries it in another runtime.

1. **Native Nix** uses a local chroot store rooted at `$PNIX_HOME/root`.
   A child tests namespace creation, user and group ID mappings and mounts.
   Legacy `nix-shell` skips this option because it cannot enter the private
   store's mount namespace.
2. **Bubblewrap** runs a bind-mount probe. If it succeeds, pnix maps
   `$PNIX_HOME/root/nix` onto `/nix` for the command.
3. **PRoot** uses `ptrace` for the same path mapping when the probe fails.
   This requires permission to trace child processes.

Both wrappers hide the host's `/nix` and disable Nix build sandboxing.
Use trusted inputs. On NixOS, tools and even `/etc/resolv.conf` may
depend on the hidden store. Set `PNIX_DEBUG=1` to see the runtime.
A supervisor forwards signals to wrapped commands. PRoot can lose the
exit status of a child killed by a signal, so pnix checks for the expected
output when it manages build links or exports.

## What pnix unpacks

The [package](../package.nix) embeds individually compressed tools and CA
certificates. pnix unpacks each file on demand under `$PNIX_HOME/runtime`,
verifies its SHA-256 digest, syncs it and renames it into place. Later
launches check the file type, owner, size and owner permissions and reuse
the file without hashing its contents again.

Use an absolute `PNIX_HOME` on an executable filesystem. You must own the
directory. It cannot be a symlink or writable by other users. Keep its
contents trusted. With `PNIX_MEMFD=1`, native `eval` and `--version` can
load Nix into memory while helpers and the store still use disk.

Native mode uses Git from the host when available. The wrappers and
`PNIX_GIT=1` select bundled Git, its HTTPS helper and a fallback shell.
pnix supplies CA roots when the configured files are unavailable. User
configuration, credentials and environment variables can still affect Nix.

## Build results and exports

A link to a logical `/nix/store` path can be broken on the host, or point
into a different store. [Artifact handling](../src/artifacts.c) runs a
parent process outside the selected runtime. Nix creates private output
links and registers them as garbage collection roots. After a successful
build, the parent uses those links to publish the requested result.

- **`pnix build`** creates host links to the physical outputs. pnix records
  the links under `$PNIX_HOME/links`. Removing or replacing a host link
  leaves a private root until `pnix store gc` prunes it. Use
  `pnix store gc --dry-run` to inspect what would be removed. A forced
  kill of the parent can leave a build or private roots behind.
- **`pnix export`** copies one regular file to a temporary file beside the
  destination, applies the umask and syncs the file. A hard link publishes
  the complete copy only if the destination is still free. pnix then
  removes the temporary name and private build link. Embedded store paths
  stay unchanged, so use a self-contained artifact such as a
  [container archive](containers.md) for transfer.

## NVIDIA compute libraries

Some CUDA helpers, including the PTX JIT compiler, load on demand and are
absent from the driver's direct ELF dependencies. pnix uses a
[generated library list](../src/nvidia-libs.h) from NVIDIA's compute group
plus NVML, DXCore and legacy NVVM. The [development guide](development.md#updating-nixpkgs)
explains how to refresh it.

[Driver setup](../src/nvidia.c) checks both library names and symlink
targets. It links visible files and copies files under the host's
`/nix/store` into `$PNIX_HOME/nvidia`, keyed by the resolved driver path.
Old entries remain after upgrades. One NixOS installation with driver
620.85.02 used 569 MiB. The host supplies the driver and controls access
to devices. pnix preserves `CUDA_VISIBLE_DEVICES`.
