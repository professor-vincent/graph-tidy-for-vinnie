# GraphTidyForVinnie

Editor plugin for Unreal Engine 5.8 that formats Blueprint, Anim Blueprint and material graphs with one hotkey. It only moves nodes and (optionally)
splits shared variable getters, so it never changes what a graph does. It is editor only: nothing from it ships in a
packaged game.

## Install

The repository is the plugin folder, with the compiled editor DLL for UE 5.8 (Win64) included.
It works in Blueprint-only and C++ projects, and no compiler is needed.

1. Close the editor.
2. Get the files, either way:
   - **Download:** Code > Download ZIP, then unzip it into `<YourProject>/Plugins/`.
   - **Clone:** `git clone <repository url> "<YourProject>/Plugins/GraphTidyForVinnie"`
3. Check that you have `<YourProject>/Plugins/<folder>/GraphTidyForVinnie.uplugin`. Create the `Plugins` folder if it
   does not exist. The folder name does not matter (`GraphTidyForVinnie-main` from a download works).
4. Open the project. The plugin is enabled by default. Check under Edit > Plugins > Editor > GraphTidyForVinnie.

To install it for every project, put the folder in `<Engine>/Engine/Plugins/Marketplace/` instead.

Another engine version: open a C++ project and accept the rebuild prompt, or run `Scripts/Build.ps1` (below).

## Use

Hover the mouse over a graph (event graph, function, macro, anim graph, material, material function), then:

| Shortcut | Action |
|---|---|
| Alt+F | Format the chains that hold the selected nodes. The top chain's first node stays where it is. The other selected chains stack below it with a gap. |
| Alt+Shift+F | Format the whole graph. Chains are packed into columns of about equal height, in their old order. |
| Alt+Q | Straighten Only. Nodes move up or down so wires run level, never sideways. Works on the selected chains, or the whole graph when nothing is selected. |

The same three commands are in the **Tidy** button on the Blueprint, material and material function editor toolbars
(it acts on the graph you last clicked in) and in the right-click menu of a node.

A notification reports how many nodes moved. Ctrl+Z undoes a format in one step.
Change the shortcuts in Editor Preferences > General > Keyboard Shortcuts > GraphTidyForVinnie.

## Layout rules

- An exec chain runs left to right. Each node lines up with the exec wire that enters it.
- Branches (Branch, Sequence, Switch, ...) stack downward in pin order.
- Data (pure) nodes sit to the left of the node they feed, on their own level below the exec wire, so the exec line
  stays clear and a variable that feeds several pins shows its fan-out. Inside a data group, each node lines up with
  the pin it feeds. Turn the level off with Data Below Exec Line, or change its depth with Data Level Offset Y.
- A node reached by several exec wires of the same chain (Branch paths joining again) is placed right of all of them,
  so every exec wire runs forward. Turn this off with Merge Aware Placement.
- Comment boxes are resized to wrap the nodes they held before; the plugin never creates or deletes one. A box that
  held part of a chain wraps that part. A box that held a chain's first node, and is the only box on that chain, wraps
  the whole formatted chain (Comment Follows Chain). A box that held several chains keeps them next to each other and
  wraps all of them; it is left as it was only if the new box would cover nodes it did not hold. A box inside another
  box is fitted first, and the outer box grows around it. Reroute nodes on wires inside a box stay inside it.
- `[NoTidy]`: nodes inside a comment box whose text contains `[NoTidy]` are never moved, by any command, and the box
  is left as it is. Format Whole Graph places the other chains around it. Change the tag with No Tidy Tag.
- Snap To Grid (off by default): node left edges land on the editor's snap grid, and each chain moves as one so its
  first node's top edge does too. Wires inside a chain stay straight.
- Blueprint graphs: a wire that would run backward, or straight through another node, is routed around the nodes
  along a free horizontal lane, with a reroute node next to each pin. Several wires from one output share their first
  reroute node. Reroute nodes already in the formatted chains are taken out first and only the ones the new layout
  needs are put back, so hand-placed reroutes inside a formatted chain are replaced. Turn this off with Add Reroutes.
- Wire rows: a data wire that passes over a column of data nodes keeps its source pin's row, and the data nodes of
  that column move down below it. All wires from one output pin share one lane. A long wire that is not level runs
  straight from its pin and bends just before its target (Straighten Long Wires, Long Wire Length).
- Blueprint graphs: a pure variable getter or Self node used by several chains is split into one copy per chain, so no
  wire runs from one chain to another. Inside one chain it stays a single shared getter. Turn this off with Split
  Shared Getters in the settings.
- Format Whole Graph packs the chains into columns of about equal height, so the graph is about Pack Aspect Ratio
  times as wide as it is tall. Turn this off with Pack Chains to get one tall column.
- Functions and macros: all Return nodes of a chain line up in one column on the right (Align Return Nodes).
- Graphs with no exec wires (materials, material functions, anim graphs) and data trees with no exec consumer are
  laid out in columns from their end node (Material output, Output Pose, a function output) to the left. A node's
  column is its longest path to the end node, so every wire runs forward, even from a node used in several places.
  Each node lines up with the pin it feeds in the nearest column; nodes in one column never overlap.
- Materials: the new positions are written to the material's expressions and comments too, so they are kept after
  Apply and Save, and the material editor shows the change as unsaved.
- Alt+F makes room: when the formatted chains grow over nodes that were not selected, those nodes and every node below
  them in the same columns move down together, below the chains. Their own layout stays as it was, and comment boxes
  around them move with them. Turn this off with Push Aside Unselected in the settings.

## Settings

Editor Preferences > Plugins > GraphTidyForVinnie:

- spacing between exec nodes, branches, data nodes, chains and chain columns;
- chain packing and its aspect ratio;
- return node alignment;
- snap to grid, the NoTidy tag;
- node margin;
- comment padding, comment refit, comment follows chain;
- merge-aware placement;
- data level below the exec wire, and its offset;
- reroutes on or off, their distance from the pin, the spacing between lanes, straighten long wires;
- getter split;
- push aside unselected nodes.

## Known limits

- Reroute nodes are added in Blueprint graphs only (event graphs, functions, macros, anim graphs), not in materials.
  In a material, a wire that skips columns can pass behind a node. Wires are checked
  as straight lines, so a strongly curved wire can still brush a node. A wire with no free lane is left as it was.
- Real node sizes come from the open editor tab. Every node, on screen or not, is laid out again at full detail and
  1:1 scale before it is measured. When the view is zoomed in or out, the plugin zooms to 1:1 for a few frames,
  formats, re-checks the result once or twice, and restores the view. The view briefly jumps while this happens.
- State machine graphs (states and transitions) and other graph types (Behavior Trees, Niagara, Sound Cues, ...) are
  not supported. The commands show a message there and change nothing. The graphs inside a state, and transition
  rules, are anim graphs and are supported.
- Alt+F keeps the chains it stacks clear of `[NoTidy]` boxes, but the first chain grows from where it is and can still
  reach one. Nodes that Push Aside Unselected moves down can land on one too.

## Script access

The same code is available from editor Python and Editor Utility Blueprints:

```python
graph = unreal.BlueprintEditorLibrary.find_event_graph(blueprint)
unreal.GraphTidyForVinnieLibrary.format_graph(graph)                 # whole graph, returns a report string
unreal.GraphTidyForVinnieLibrary.format_chains(graph, ["K2Node_Event_0"])
unreal.GraphTidyForVinnieLibrary.straighten_graph(graph)
unreal.GraphTidyForVinnieLibrary.make_stress_test_graph(graph, 20, 25, 1)  # about 1100 random nodes, for testing
unreal.GraphTidyForVinnieLibrary.count_overlaps(graph)
unreal.GraphTidyForVinnieLibrary.is_graph_visible(graph)             # True when real node sizes are available
```

Each report ends with `ms=`, the time the format took.

## Regression test

`Scripts/regression_test.py` checks that formatting is stable (a second format moves nothing) and leaves no
overlapping nodes, and prints how long each format took. Run it in the editor's Output Log (Python mode):

```
py "<plugin folder>/Scripts/regression_test.py" /Game/Path/BP_A /Game/Path/BP_B
py "<plugin folder>/Scripts/regression_test.py" --stress
```

It formats copies in `/Game/__GraphTidyTest` and deletes them at the end (`--keep` keeps them), so your assets are
never changed. `--stress` also builds and formats a random graph of about 1100 nodes (`--stress 40 25` for more).

## Rebuild the binaries

```
powershell -ExecutionPolicy Bypass -File Scripts\Build.ps1 -EnginePath "C:\Program Files\Epic Games\UE_5.8"
```

The script runs `RunUAT BuildPlugin` for Win64 and copies the new DLL into `Binaries/Win64`.

## Repository layout

```
GraphTidyForVinnie.uplugin   plugin descriptor (the repository root is the plugin folder)
Binaries/Win64/              compiled editor DLL for UE 5.8
Source/GraphTidyForVinnie/   editor module
  Private/...Formatter.*     layout engine
  Private/...Module.cpp      hotkeys (input pre-processor), commands, toolbar button and right-click menu
  Public/...Settings.h       Editor Preferences page
  Public/...Library.h        script functions
Config/FilterPlugin.ini      extra files for packaging
Scripts/Build.ps1            rebuilds Binaries/Win64
Scripts/regression_test.py   regression and speed test (editor Python)
```

## License

MIT. Free to use, change and share, in personal and commercial projects. See [LICENSE](LICENSE).
