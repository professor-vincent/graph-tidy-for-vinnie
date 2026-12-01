# GraphTidyForVinnie

Editor plugin for Unreal Engine 5.8 that formats Blueprint graphs with one hotkey. It only moves nodes and (optionally)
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

Hover the mouse over a graph (event graph, function, macro), then:

| Shortcut | Action |
|---|---|
| Alt+F | Format the chains that hold the selected nodes. The top chain's first node stays where it is. The other selected chains stack below it with a gap. |
| Alt+Shift+F | Format the whole graph. Chains are packed into columns of about equal height, in their old order. |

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
- Comment boxes are resized to wrap the nodes they held before. A comment that held a chain's first node, and is the
  only comment on that chain, wraps the whole formatted chain (Comment Follows Chain). A comment box that held nodes
  from several chains is left as it was, because the chains now sit apart.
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
- Alt+F makes room: when the formatted chains grow over nodes that were not selected, those nodes and every node below
  them in the same columns move down together, below the chains. Their own layout stays as it was, and comment boxes
  around them move with them. Turn this off with Push Aside Unselected in the settings.

## Settings

Editor Preferences > Plugins > GraphTidyForVinnie:

- spacing between exec nodes, branches, data nodes, chains and chain columns;
- chain packing and its aspect ratio;
- return node alignment;
- node margin;
- comment padding, comment refit, comment follows chain;
- merge-aware placement;
- data level below the exec wire, and its offset;
- reroutes on or off, their distance from the pin, the spacing between lanes, straighten long wires;
- getter split;
- push aside unselected nodes.

## Known limits

- Reroute nodes are added in Blueprint graphs only (event graphs, functions, macros, anim graphs). Wires are checked
  as straight lines, so a strongly curved wire can still brush a node. A wire with no free lane is left as it was.
- Real node sizes come from the open editor tab. Every node, on screen or not, is laid out again at full detail and
  1:1 scale before it is measured. When the view is zoomed in or out, the plugin zooms to 1:1 for a few frames,
  formats, re-checks the result once or twice, and restores the view. The view briefly jumps while this happens.
- Anim graphs, material graphs and other graph types use the same data-node rules. They were not tuned.

## Script access

The same code is available from editor Python and Editor Utility Blueprints:

```python
graph = unreal.BlueprintEditorLibrary.find_event_graph(blueprint)
unreal.GraphTidyForVinnieLibrary.format_graph(graph)                 # whole graph, returns a report string
unreal.GraphTidyForVinnieLibrary.format_chains(graph, ["K2Node_Event_0"])
unreal.GraphTidyForVinnieLibrary.count_overlaps(graph)
unreal.GraphTidyForVinnieLibrary.is_graph_visible(graph)             # True when real node sizes are available
```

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
  Private/...Module.cpp      hotkeys (input pre-processor) and commands
  Public/...Settings.h       Editor Preferences page
  Public/...Library.h        script functions
Config/FilterPlugin.ini      extra files for packaging
Scripts/Build.ps1            rebuilds Binaries/Win64
```

## License

MIT. Free to use, change and share, in personal and commercial projects. See [LICENSE](LICENSE).
