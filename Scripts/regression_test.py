"""
GraphTidyForVinnie regression test. Run it inside the Unreal Editor (Output Log, Python mode, or Tools > Execute
Python Script):

    py "<plugin folder>/Scripts/regression_test.py" /Game/Path/BP_A /Game/Path/BP_B
    py "<plugin folder>/Scripts/regression_test.py" --stress
    py "<plugin folder>/Scripts/regression_test.py" --stress 40 25 /Game/Path/BP_A

Each Blueprint is copied to /Game/__GraphTidyTest first; only the copies are formatted, and the folder is deleted at
the end (pass --keep to look at the results). Your assets are never changed.

--stress [chains nodes_per_chain] also builds a throwaway Blueprint with a large random event graph (default 20 x 25,
about 1100 nodes) and formats it.

For every event graph the test checks:
  - a second format moves nothing (the layout is stable),
  - no two nodes overlap,
and prints the time each format took. Graphs that are not open in an editor tab are measured with estimated node
sizes, which is enough for these checks.
"""

import sys

import unreal

TEST_FOLDER = "/Game/__GraphTidyTest"
LIB = unreal.GraphTidyForVinnieLibrary


def parse(report):
    values = {}
    for part in report.split():
        if "=" in part:
            key, value = part.split("=", 1)
            try:
                values[key] = float(value)
            except ValueError:
                values[key] = value
    return values


def check(name, graph):
    first = parse(LIB.format_graph(graph))
    second = parse(LIB.format_graph(graph))
    problems = []
    if second.get("moved", 0) != 0:
        problems.append("second format moved {} nodes".format(int(second["moved"])))
    if second.get("overlaps", 0) != 0:
        problems.append("{} overlapping pairs".format(int(second["overlaps"])))
    status = "PASS" if not problems else "FAIL"
    unreal.log("{}  {}  chains={} moved={} reroutes={} first={:.0f} ms second={:.0f} ms estimated_sizes={}  {}".format(
        status, name, int(first.get("chains", 0)), int(first.get("moved", 0)), int(second.get("reroutes_added", 0)),
        first.get("ms", 0), second.get("ms", 0), int(first.get("estimated_sizes", 0)), "; ".join(problems)))
    return not problems


def make_blueprint(name):
    factory = unreal.BlueprintFactory()
    factory.set_editor_property("parent_class", unreal.Actor)
    tools = unreal.AssetToolsHelpers.get_asset_tools()
    return tools.create_asset(name, TEST_FOLDER, unreal.Blueprint, factory)


def main(args):
    keep = "--keep" in args
    args = [a for a in args if a != "--keep"]
    stress = None
    if args and args[0] == "--stress":
        args = args[1:]
        chains, per_chain = 20, 25
        if len(args) >= 2 and args[0].isdigit() and args[1].isdigit():
            chains, per_chain = int(args[0]), int(args[1])
            args = args[2:]
        stress = (chains, per_chain)

    if unreal.EditorAssetLibrary.does_directory_exist(TEST_FOLDER):
        unreal.EditorAssetLibrary.delete_directory(TEST_FOLDER)

    passed = 0
    failed = 0
    if stress:
        blueprint = make_blueprint("BP_GraphTidyStress")
        graph = unreal.BlueprintEditorLibrary.find_event_graph(blueprint)
        added = LIB.make_stress_test_graph(graph, stress[0], stress[1], 1)
        unreal.log("stress graph: {} nodes".format(added))
        if check("stress {}x{}".format(*stress), graph):
            passed += 1
        else:
            failed += 1

    for path in args:
        copy_path = "{}/{}".format(TEST_FOLDER, path.rstrip("/").split("/")[-1].split(".")[0])
        copy = unreal.EditorAssetLibrary.duplicate_asset(path, copy_path)
        if not isinstance(copy, unreal.Blueprint):
            unreal.log_warning("SKIP  {}: not a Blueprint".format(path))
            continue
        graph = unreal.BlueprintEditorLibrary.find_event_graph(copy)
        if not graph:
            unreal.log_warning("SKIP  {}: no event graph".format(path))
            continue
        if check(path, graph):
            passed += 1
        else:
            failed += 1

    if not keep and unreal.EditorAssetLibrary.does_directory_exist(TEST_FOLDER):
        unreal.EditorAssetLibrary.delete_directory(TEST_FOLDER)
    unreal.log("GraphTidyForVinnie regression: {} passed, {} failed".format(passed, failed))


main(sys.argv[1:])
