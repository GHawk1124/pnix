"""List the Nix options that take arguments, as C initializers for artifacts.c."""
import json
import subprocess
import sys

def query(*args):
    return json.loads(subprocess.check_output([sys.argv[1], *args]))

root = query("__dump-cli")["args"]
settings = query("--extra-experimental-features", "nix-command", "config", "show", "--json")
build = root["commands"]["build"]["flags"]
# The dump repeats nothing, so a name with two arities means the format changed.
arity = {}
for flags in (root["flags"], build):
    for name, flag in flags.items():
        names = ["--" + name] + (["-" + flag["shortName"]] if flag.get("shortName") else [])
        for option in names:
            count = len(flag.get("labels", []))
            if arity.setdefault(option, count) != count:
                raise ValueError(f"conflicting argument counts for {option}")
# The dump leaves out old setting names and the -j shorthand.
for name, setting in settings.items():
    for alias in setting["aliases"]:
        for prefix in ("--", "--extra-"):
            if prefix + name in arity:
                arity[prefix + alias] = arity[prefix + name]
arity["-j"] = arity["--max-jobs"]
expected = {"--build-cores": 1, "-j": 1, "--option": 2, "--store": 1, "--out-link": 1, "-o": 1, "-f": 1, "--arg": 2, "-L": 0}
for option, count in expected.items():
    if arity.get(option) != count:
        raise ValueError(f"unexpected argument count for {option}: {arity.get(option)}")
for option, count in sorted(arity.items()):
    if count:
        print(f'{{"{option}", {count}}},')
