# Build a container image with pnix

This example builds a Docker archive and runs it on the host. The
[image definition](../tests/container.nix) packages a small program that
sums the squares of the integers from 1 to its argument. The build needs
network access on first use. It needs no container daemon or registry.

## Build the archive

Start in the pnix repository with [`./pnix` ready](../README.md#quick-start).
Use the nixpkgs revision from [flake.lock](../flake.lock). The image
expression reads `PNIX_NIXPKGS` from the environment, so it needs `--impure`.

```sh
PNIX_NIXPKGS="$(./pnix eval --raw --impure --expr \
  '(builtins.getFlake (toString ./.)).inputs.nixpkgs.outPath')"
export PNIX_NIXPKGS
./pnix export --impure --cores 4 --max-jobs 2 -f tests/container.nix -o squares.tar
```

Keep the same `PNIX_HOME` for both commands. The export creates a new file
and refuses to overwrite one. You can copy `squares.tar` to another x86-64
Linux machine and run the following commands there without pnix.

## Run the image

Choose one of the following tools. Loading the archive into Podman or
Docker sets the local tag `localhost/pnix-squares:1`. Each example should
print `{"n":37,"sum":17575}`. Without an argument, the program defaults
to 100 and prints `{"n":100,"sum":338350}`.

### Rootless Podman

Use [podman load](https://docs.podman.io/en/latest/markdown/podman-load.1.html)
to import the archive into your local image store.

```sh
podman load -i squares.tar
podman run --rm --pull=never --network=none localhost/pnix-squares:1 37
```

### Apptainer

[Convert the archive to SIF](https://apptainer.org/docs/user/latest/docker_and_oci.html)
before moving it to a compute node. Choose a new SIF filename.

```sh
apptainer build squares.sif docker-archive:squares.tar
apptainer run --containall --cleanenv squares.sif 37
```

### Docker Engine

With a running Docker daemon, use [docker image load](https://docs.docker.com/reference/cli/docker/image/load/)
and [docker run](https://docs.docker.com/reference/cli/docker/container/run/).
The [integration test](../tests/test-containers.sh) covers Podman and Apptainer.
It does not exercise Docker Engine.

```sh
docker image load --input squares.tar
docker run --rm --pull=never --network=none localhost/pnix-squares:1 37
```

## Skip the copy for local use

If the consuming tool runs on the build host, a [result link](architecture.md#build-results-and-exports)
saves space. For example, with the same `PNIX_NIXPKGS` and `PNIX_HOME` as above,
load the image directly into Podman.

```sh
./pnix build --impure -f tests/container.nix -o result-image
podman load -i result-image
```

Keep the link and private store in place until the import finishes.
