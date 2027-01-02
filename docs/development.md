# Developing pnix

Use Nix with `nix-command` and `flakes` enabled on x86-64 Linux. Run these
commands from the project root.

```sh
nix build
nix flake check
nix develop -c ./test.sh
```

The executable is `result/bin/pnix`. The development shell selects the
launcher built from the current source, even if a local `./pnix` is older.

## Linux CI and releases

[Linux CI](../.github/workflows/ci.yml) runs on pull requests to `main`,
pushes to `main` and manual runs. It builds for x86-64 Linux with the locked
inputs, runs the flake checks and tests a standalone copy of the executable
with the full offline suite. On GitHub's Ubuntu VM, the test step temporarily
allows unprivileged user namespaces if AppArmor restricts them. A manual run
can exercise these checks without creating a release.

**Before tagging**, review the licenses, notices and corresponding source
for the bundled software. The release jobs pass the binary and checksum
through a one-day [Actions artifact](https://docs.github.com/en/actions/how-tos/manage-workflow-runs/download-workflow-artifacts).
Signed-in readers can download that artifact while the release is a draft.

Choose a tested commit on `main` and push a new tag of the form
`vMAJOR.MINOR.PATCH`, for example `v0.1.0`. The
[release workflow](../.github/workflows/release.yml) checks that the commit
is in the history of `main` and repeats Linux CI at that tag. A separate job
verifies the checksum and checks that the tag still points to the tested
commit before creating a draft GitHub Release with two assets.

Download both assets into an empty directory and check the draft there.

```sh
sha256sum --check SHA256SUMS
chmod +x pnix-linux-x86_64
./pnix-linux-x86_64 eval --offline --expr '6*7'
```

Expect `42`. Review the release notes and assets, then publish the draft
manually.

## What the checks cover

`nix flake check` runs a version check, evaluates `6*7` offline, tests
NVIDIA library filtering with synthetic files and compares the generated
driver table with the pinned sources. It needs no GPU.

The [full suite](../test.sh) exercises all three runtimes, automatic
fallback, concurrent extraction, legacy commands and the cases below.
After the shell inputs are available it runs offline. It needs nested
user namespaces, `ptrace`, loopback networking and several GiB of temporary
disk. The interrupted export test builds a 1,500 MiB file and starts
copying it.

To isolate a failure, pass one runtime (`nix`, `bwrap` or `proot`) to a
script. Omit the argument to run all three.

```sh
nix develop -c ./tests/artifacts.sh nix
nix develop -c ./tests/git.sh bwrap
nix develop -c ./tests/failures.sh proot
```

- [Artifacts](../tests/artifacts.sh) checks host links, exports and garbage collection.
- [Git](../tests/git.sh) uses a temporary HTTPS server to check that Git
  rejects an untrusted certificate and accepts it with an explicit CA.
- [Failures](../tests/failures.sh) checks signal handling in each runtime.
  The full run also covers disk exhaustion, interrupted copies and root
  inside a user namespace.

## Optional integration tests

These fetch inputs and can use several GiB of disk.

- `nix develop .#containers -c ./tests/test-containers.sh` builds the
  [example image](containers.md) offline in each runtime after fetching
  dependencies. It compares archive bytes and runs the workload in
  rootless Podman and Apptainer. Supply Podman on the host. The shell
  provides Apptainer. Archives, SIFs and logs stay in `.build/images.*`.
- `nix develop -c ./tests/test-flox.sh` verifies signed Flox CUDA packages,
  JIT-compiles PTX and compares 65,536 GPU results with a CPU reference
  per runtime. It needs a CUDA 13.5 compatible driver. Append
  `--cache-only` to check substitution and signatures without a GPU.
- `nix develop -c ./tests/test-vim.sh` builds Vim from source offline
  after fetching inputs and checks a headless edit under each runtime.

## Measuring startup

Run `nix develop -c python3 tests/benchmark.py` to compare pnix, bare
static Nix and nix-portable. The [benchmark](../tests/benchmark.py)
checks each result against `42`. It measures the first evaluation with
a fresh home, then 30 warm evaluations and 10 cached runs per launcher in
shuffled order. It saves samples and executable hashes in
`.build/timings-*.json`. A fresh home can still benefit from the OS file
cache. The launchers can also contain different versions of Nix.

## Updating nixpkgs

The [flake](../flake.nix) pins nixpkgs through [flake.lock](../flake.lock).
Refresh the [driver table](../src/nvidia-libs.h) after changing the pin.

```sh
nix flake update nixpkgs
install -m644 "$(nix build --no-link --print-out-paths .#nvidia-libs)" src/nvidia-libs.h
nix flake check
```

Review the lock and header changes together. The [generator](../tools/nvidia.py)
reads the compute group, NVML and DXCore from libnvidia-container and
legacy NVVM from NVIDIA Container Toolkit. Both sources come from the
locked nixpkgs. Run the full suite and repeat the GPU test on a compatible
host before relying on a driver update.

## Packaging

The [package](../package.nix) builds the static launcher separately from
its compressed payloads. [pack.py](../tools/pack.py) checks for Bubblewrap
0.12.0 or later and rejects executables that need a dynamic loader.
Only PRoot comes from the hash-checked
[nix-portable v012 archive](https://github.com/DavHau/nix-portable/releases/tag/v012).
[options.py](../tools/options.py) asks the bundled Nix which options take
arguments so pnix can identify commands and output links.

[Bundled Git](../tools/git.nix) uses libcurl with GnuTLS. Its build checks
the HTTPS helper for GnuTLS and both Git executables for OpenSSL symbols
before stripping. Nix has its own TLS dependencies. The final package
rejects references to other Nix store paths.
