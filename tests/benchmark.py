"""Compare the default pnix, bare static Nix and nix-portable on two offline workloads."""
import hashlib
import json
import os
from pathlib import Path
import random
import shutil
import statistics
import subprocess
import tempfile
import time

evaluate = ["eval", "--offline", "--expr", "6*7"]
run = ["run", "--offline", "--impure", "--expr", """{ app = derivation {
  name = "echo"; system = builtins.currentSystem;
  builder = ./busybox; bb = ./busybox;
  args = [ "sh" "-c" ''"$bb" mkdir -p "$out/bin"; "$bb" cp "$bb" "$out/bin/echo"'' ];
}; }""", "app", "--", "42"]


def measure(command, env, args):
    start = time.perf_counter_ns()
    output = subprocess.check_output(command + args, cwd=work, env=env, timeout=90)
    elapsed = (time.perf_counter_ns() - start) / 1e6
    if output != b"42\n":
        raise ValueError((command, args, output))
    return elapsed


Path(".build").mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=".build") as tmp:
    work = Path(tmp).resolve()
    # The private /nix hides inputs in the host store.
    shutil.copy(os.environ["PNIX_TEST_BUSYBOX"], work / "busybox")
    portable = work / "nix-portable"
    shutil.copyfile(os.environ["PNIX_TEST_PORTABLE"], portable)
    portable.chmod(0o700)
    commands = {
        "pnix": [os.environ["PNIX_TEST_BIN"]],
        "static": [os.environ["PNIX_TEST_NIX"]],
        "nix-portable": [str(portable), "nix"],
    }
    envs, rows = {}, {}
    for name, command in commands.items():
        home = work / ("home-" + name)
        home.mkdir()
        env = envs[name] = dict(HOME=str(home), PATH=os.environ["PATH"])
        if name == "static":
            env.update(NIX_REMOTE=str(home/"root"), NIX_CONF_DIR=str(home/"conf"),
                       NIX_CONFIG="extra-experimental-features = nix-command flakes")
        if name == "nix-portable":
            env.update(NP_LOCATION=str(home), NP_GIT=shutil.which("git"))
        rows[name] = {
            "first_ms": measure(command, env, evaluate),
            "sha256": hashlib.sha256(Path(command[0]).read_bytes()).hexdigest(),
            "eval_ms": [], "run_ms": [],
        }
        measure(command, env, run)  # Populate the cache before timing it.

    rng = random.Random(42)
    for i in range(30):
        for name in rng.sample(list(commands), len(commands)):
            rows[name]["eval_ms"].append(measure(commands[name], envs[name], evaluate))
            if i < 10:
                rows[name]["run_ms"].append(measure(commands[name], envs[name], run))

print("                    First eval  Warm eval  Cached run (ms)")
for name, row in rows.items():
    print(f"{name:18} {row['first_ms']:11.2f} {statistics.median(row['eval_ms']):10.2f} "
          f"{statistics.median(row['run_ms']):11.2f}")
with tempfile.NamedTemporaryFile("w", dir=".build", prefix="timings-", suffix=".json", delete=False) as log:
    json.dump(rows, log, indent=2)
    print("Samples saved to", log.name)
