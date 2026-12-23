"""Render the C++14 transition table and TLC model from one Jacquard machine."""
import argparse
from pathlib import Path
import subprocess
import tempfile

here = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--jacquard", required=True, type=Path)
parser.add_argument("--jar", required=True, type=Path)
parser.add_argument("--cxx", default="c++")
parser.add_argument("--update", action="store_true")
args = parser.parse_args()
jac = args.jacquard.resolve()

with tempfile.TemporaryDirectory() as tmp:
    work = Path(tmp)
    source = work / "emit.cpp"
    source.write_text(r"""
#define SM_DEF "dynamic_group.inc"
#include "jacquard/machine.hpp"
#include <cstdio>
int main() {
    using M = jacquard::DynamicGroup;
    std::puts("// Generated from test/model/dynamic_group.inc by check_dynamic_group.py");
    std::puts("#ifndef FLUX_FOUNDRY_DYNAMIC_GROUP_GRAPH_H\n#define FLUX_FOUNDRY_DYNAMIC_GROUP_GRAPH_H");
    std::puts("namespace flux_foundry { namespace detail {\nstruct dynamic_group_graph {");
    std::printf("    enum class phase { ");
    for (unsigned i = 0; i < M::NS; ++i)
        std::printf("%s, ", M::state_name(static_cast<M::State>(i)));
    std::puts("Invalid };");
    std::printf("    enum class event { ");
    for (unsigned i = 0; i < M::NE; ++i)
        std::printf("%s%s", i ? ", " : "", M::event_name(static_cast<M::Event>(i)));
    std::puts(" };");
    std::printf("    static constexpr phase initial = phase::%s;\n", M::state_name(M::kInitial));
    std::puts("    static constexpr phase next(phase p, event e) noexcept {");
    for (unsigned i = 0; i < M::kNumEdges; ++i) {
        auto edge = M::edges()[i];
        std::printf("        if (p == phase::%s && e == event::%s) return phase::%s;\n",
                    M::state_name(edge.from), M::event_name(edge.event), M::state_name(edge.to));
    }
    std::puts("        return phase::Invalid;\n    }\n};\n}}\n#endif");
}
""")
    common = [args.cxx, "-std=c++14", "-I", jac / "include", "-I", here]
    subprocess.run([*common, source, "-o", work / "table"], check=True)
    subprocess.run([*common, '-DSM_DEF="dynamic_group.inc"', jac / "tools/emit_tla.cpp",
                    "-o", work / "emit"], check=True)
    for path, cmd in [(here.parents[1] / "flow/dynamic_group_graph.h", ["table"]),
                      (here / "DynamicGroup.tla", ["emit"]), (here / "DynamicGroup.cfg", ["emit", "cfg"])]:
        expected = subprocess.check_output([work / cmd[0], *cmd[1:]], text=True)
        if args.update:
            path.write_text(expected)
        if path.read_text() != expected:
            raise SystemExit(f"Stale generated file {path}")
    for module in ("DynamicGroup", "DynamicGroupSafety"):
        support = [] if module == "DynamicGroup" else ["--support-module", here / "DynamicGroup.tla"]
        subprocess.run(["python3", jac / "tools/tla.py", "check", "--module", here / (module + ".tla"),
                        "--jar", args.jar.resolve(), "--output", work / module, "--workers", "1",
                        "--heap", "256m", "--timeout", "90", *support], check=True)
