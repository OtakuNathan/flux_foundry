"""Reconstruct the fixed inputs for the 2026-11-20 runner and drain comparison."""
import re
import subprocess
import sys
from pathlib import Path

root = Path(__file__).resolve().parents[4]
out = Path(sys.argv[1]).resolve()
current = "e70e30e52d565a668004417800253e6bb0a93ff1"
prior = "322ed72a08ce2ce07f556330d2b3a48af03d4bc0"
runner = "flow/flow_runner.h"


def git(*args):
    return subprocess.check_output(["git", "-C", root, *args])


for variant, revision in [("current", current), ("prior", prior), ("guard", current)]:
    tree = out / variant
    tree.mkdir(parents=True)
    headers = git("archive", revision, "base", "executor", "extension", "flow", "memory", "task", "utility")
    subprocess.run(["tar", "-x", "-C", tree], input=headers, check=True)

# Restore the previous lifecycle checks while retaining the new cancellation code.
(out / "guard" / runner).write_bytes(git("show", f"{prior}:{runner}"))
diff = git("diff", "--no-ext-diff", "--unified=3", prior, current, "--", runner).decode()
header, *hunks = re.split(r"(?=^@@ )", diff, flags=re.MULTILINE)
changes = [h for h in hunks if re.search(r"^\+.*(?:size_t cancel_state\(|const auto cs = self\.controller->cancel_state|LIKELY_IF \(cs\.load)", h, re.MULTILINE)]
assert len(changes) == 4
subprocess.run(["patch", "-s", "-p1"], cwd=out / "guard", input=header + "".join(changes), text=True, check=True)

# Keep the two synchronous lanes and use their iteration hints as fixed counts.
perf = git("show", f"{current}:test/flow_perf.cpp").decode()


def section(start, end):
    return perf[perf.index(start):perf.index(end)]


sync = (perf[:perf.index("struct immediate_plus_one_awaitable")]
        + section("struct sink_receiver", "    long long calib_ns")
        + section("    std::array<double, kBenchRounds> samples", "auto make_async_4_bp()")
        + "}\nint main(){\n    volatile long long sink=0;\n"
        + section("    auto bp_sync_std =", "    auto bp_async4 =")
        + '    std::printf("checksum=%lld\\n",sink);\n}\n')
(out / "sync.cpp").write_text(sync)
(out / "drain.cpp").write_bytes(git("show", f"{current}:bench/optimization_pass/simple_drain.cpp"))
