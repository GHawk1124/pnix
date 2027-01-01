# pnix

Run Nix on x86-64 Linux from a single executable. pnix uses a private store
and needs no system Nix installation, daemon or root access.

[Build a container image](docs/containers.md) · [How pnix works](docs/architecture.md) · [Development and testing](docs/development.md)

## Quick start

To build pnix from source, run these commands in the project root on a
machine with Nix and the `nix-command` and `flakes` features enabled.

```sh
nix build
install -m755 result/bin/pnix ./pnix
```

Copy just `pnix` to an executable filesystem on the target machine.
The first command prints `42` offline. Running `hello` needs network
access on first use.

```sh
./pnix eval --offline --expr '6*7'
./pnix run nixpkgs#hello
./pnix nix-instantiate --eval --expr '6*7'
```

## Use a build result on the host

If your own flake has an `image` package that produces a tar archive,
choose a link into the private store or an independent copy. For a
runnable example in this repository, see the [container guide](docs/containers.md).

```sh
./pnix build .#image
tar -tf result

./pnix export .#image -o "simulation image.tar"
tar -tf "simulation image.tar"
```

- **Build** creates a host-readable symlink. Use `-o PATH` to name it or
  `--no-link` to skip it. Rebuilding updates the link. Keep the private
  store in place. Run `pnix store gc` to release roots for removed or
  replaced links. `--print-out-paths` still prints logical Nix paths.
- **Export** copies one regular file. The destination must be new and its
  parent must exist, support hard links and have space for the copy. The
  umask applies. Select a single output with `'.#package^dev'` when needed.

These behaviors apply to the default pnix store. An explicit `build --store`
uses Nix's own link behavior. Directory contents may refer to paths inside
the private store. Export copies only the selected file and leaves embedded
store paths unchanged.

## Runtime and storage

pnix selects native Nix, Bubblewrap or PRoot, in that order, before
starting your command. A failed user command is never retried.
Legacy `nix-shell` needs Bubblewrap or PRoot. PRoot requires ptrace and can
report success after a signal kills a child. For `build` and `export`,
pnix also checks for a missing result.

| Setting | Effect |
|---|---|
| `PNIX_HOME` | Absolute, private, executable data directory. Defaults to `$XDG_DATA_HOME/pnix` or `$HOME/.local/share/pnix`. |
| `PNIX_RUNTIME` | Choose `auto`, `nix`, `bwrap` or `proot`. `NP_RUNTIME` also works. |
| `PNIX_DEBUG=1` | Print the selected runtime and any NVIDIA driver paths. |
| `PNIX_GIT=1` | Force bundled Git. Native mode normally prefers Git on PATH. |
| `PNIX_MEMFD=1` | Experimentally unpack Nix in memory for native `eval` and `--version`. Store state and helpers can still use disk. |

All modes share `$PNIX_HOME/root/nix`. Keep the launcher and its data
directory trusted. User configuration and caches can still apply.
SSH requires a host client and credentials.

**Use trusted inputs.** Bubblewrap and PRoot disable Nix build sandboxing.
They also hide the host's `/nix`. On NixOS this can break DNS when
`/etc/resolv.conf` points into the host store. Prefer native mode there.
pnix supplies CA roots when a wrapper hides the configured certificates.
PRoot can also encounter permission errors reading a fetched Git tree in a
writable container root with no existing `/nix`.

## NVIDIA compute

With a visible device, `shell`, `run`, `develop` and `nix-shell` look for
`libcuda.so.1` in the NixOS driver profile, standard NVIDIA and Linux
directories, then `LD_LIBRARY_PATH`. pnix prepends a directory of host
compute libraries to the existing loader path. It preserves scheduler
permissions and `CUDA_VISIBLE_DEVICES`.

| Setting | Effect |
|---|---|
| `PNIX_NVIDIA=auto` | Skip setup when no device or driver is found. This is the default. |
| `PNIX_NVIDIA=on` | Require a driver even without a visible device node. |
| `PNIX_NVIDIA=off` | Disable pnix driver setup. Existing host settings still apply. |
| `PNIX_NVIDIA_LIB_DIR` | Require a particular directory containing `libcuda.so.1` unless disabled. |

The [driver cache](docs/architecture.md#nvidia-compute-libraries) can use
hundreds of MiB per driver version. On clusters with tight home quotas,
set `PNIX_HOME` to a private directory on executable node-local storage.

The host supplies the driver and device access. pnix does not configure
graphics or inject libraries into isolated builds. Commands that clear the
loader environment may need separate setup.

## License

Original pnix code is available under the [MIT License](LICENSE). Bundled
software retains its own licenses and redistribution requirements.
