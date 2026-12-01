# Changelog

## 1.0.0 (2026-12-01)

First stable release.

- Alt+F keeps the chains it stacks clear of `[NoTidy]` comment boxes, as Format Whole Graph already did.
- Reports include the time each format took (`ms=`), in the Output Log and from script functions.
- Regression test: `Scripts/regression_test.py` formats copies of your Blueprints twice and checks that the second
  format moves nothing and that no nodes overlap. `--stress` adds a random graph of about 1100 nodes.
- New script function Make Stress Test Graph, for building large test graphs.
- The plugin is no longer marked beta.

## 0.7.0 (2026-12-01)

- Materials and anim graphs. Graphs with no exec wires are laid out in columns from their end node (Material output,
  Output Pose, a material function output) to the left. A node's column is its longest path to the end node, so every
  wire runs forward, even from a node used in several places. Each node lines up with the pin it feeds; nodes in a
  column never overlap. Loose data trees in Blueprints use the same layout.
- Materials keep the layout. New positions are written to the material's expressions, comments and output node, so
  they survive Apply and Save, and the material editor shows the change as unsaved. One Ctrl+Z undoes it.
- Tidy button on the material and material function editor toolbars too, and the right-click entries in material
  graphs.
- Whole graph: connected trees are placed first, loose nodes after them.
- Unsupported graphs (state machines, Behavior Trees, Niagara, Sound Cues, ...) now show a message and change nothing,
  instead of being laid out with rules made for other graphs.

## 0.6.0 (2026-12-01)

- Straighten Only (Alt+Q). Nodes move up or down so wires run level, never sideways. Works on the selected chains, or
  the whole graph when nothing is selected. A node that would land on another node stays where it is.
- Tidy button on the Blueprint editor toolbar, and a GraphTidyForVinnie section in a node's right-click menu, with all
  three commands.
- `[NoTidy]` comment tag. Nodes inside a comment box whose text contains the tag are never moved, and the box is left
  as it is. Format Whole Graph places the other chains around it. Setting: No Tidy Tag.
- Snap To Grid (off). Node left edges land on the snap grid; each chain moves as one so wires stay straight.
- Comment boxes stretch more often. A box that held several chains keeps them together and wraps all of them, instead
  of being left as it was; it is skipped only when the new box would cover nodes it did not hold. Nested boxes are
  fitted inside out, and reroute nodes between wrapped nodes stay inside the box. The plugin still never creates or
  deletes a comment box.
- A comment box that did not change is no longer counted as refitted, so a press needs fewer settle passes.

## 0.5.0 (2026-12-01)

- Packed whole graph. Alt+Shift+F puts the chains in several columns of about equal height instead of one tall column,
  so a big event graph comes out about twice as wide as tall. Chains keep their old order, down the first column, then
  down the next. Settings: Pack Chains (on), Pack Aspect Ratio (2), Chain Spacing X (320).
- Return nodes in one column. In functions and macros, every Return node of a chain moves right, with the data nodes in
  front of it, to the column of the rightmost one. Setting: Align Return Nodes (on).

## 0.4.1 (2026-12-01)

- Wire rows. Data wires that pass over a column of data nodes (an event's pins wired to a node far to the right) keep
  their source pin's row: the data nodes in that column move down below those rows, so the wires leave their pins
  straight instead of looping above or below the whole chain.
- One lane per output. All wires from one output pin that need a route share one lane, with a reroute node in front
  of each target, so a value used by several nodes reads as one wire that splits.
- Straighten Long Wires (on). A long wire that is not level runs straight from its source pin and bends just before
  its target. Setting: Long Wire Length (400).
- Reroute nodes stacked on neighbouring pin rows no longer block each other.

## 0.4.0 (2026-12-01)

- Reroute nodes. A wire that would run backward, or straight through another node, is routed around the nodes along a
  free horizontal lane, with a reroute node next to each pin. Lanes keep their distance from nodes and from each
  other. Several wires from one output share their first reroute node, so the split is visible. Blueprint graphs only.
- Reroute nodes in the formatted chains are rebuilt on every format: old ones are taken out of their wires first, and
  only the ones the new layout needs are put back. Formatting a tidy graph again changes nothing.
- Settings: Add Reroutes (on), Reroute Offset X (32), Reroute Lane Spacing (20).
- The notification reports how many reroute nodes the graph now has.

## 0.3.0 (2026-11-30)

- Overlaps fixed at the root. The editor only lays out nodes that are on screen, so off-screen nodes kept an old size,
  often from a zoomed-out view where pin names are hidden. Every node is now laid out again at full detail and 1:1
  scale before it is measured, on screen or not.
- Merge-aware placement. A node reached by several exec wires of the same chain is placed right of all of them, so no
  exec wire loops backward. Setting: Merge Aware Placement (on).
- Comment follows its chain. A comment that held a chain's first node, and is the only comment on that chain, now wraps
  the whole formatted chain. Setting: Comment Follows Chain (on).

## 0.2.2 (2026-11-30)

- Fewer overlaps. Node sizes are always measured at 1:1 zoom; before, formatting while zoomed out measured text too
  narrow, and nodes collided once you zoomed back in.
- Settle passes. After formatting, the plugin waits a few frames, re-measures and formats again (up to 3 passes in
  total), so one press gives the result that used to need two or three. All passes are one undo step.
- More room. New defaults: Exec Spacing X 80, Data Spacing X 80 (data wires are always visible, getters no longer
  touch the pin they feed), Data Spacing Y 24. New Node Margin setting (12) adds room around every node.

## 0.2.1 (2026-11-30)

- Data nodes go on their own level below the exec wire instead of on the exec line. The exec line stays clear, and a
  variable that feeds several pins shows its fan-out. Settings: Data Below Exec Line (on), Data Level Offset Y (60).
- Shared getters are split per chain instead of per user. Inside one chain a variable stays one getter wired to all
  its pins; it is only copied when another chain uses it too.

## 0.2.0 (2026-11-30)

- Alt+F now makes room. When the formatted chains grow over nodes that were not selected, those nodes and every node
  below them in the same columns move down together, below the chains, with their own layout kept. Comment boxes
  around only those nodes move with them. Setting: Push Aside Unselected (on by default).
- The notification reports how many nodes were pushed down.
- Straight wires on the first pass. Pin heights are now read from each node widget's own layout, so nodes that were
  off screen line up as well. Before, they used estimated pin heights and needed a second format to straighten.

## 0.1.0 (2026-11-30)

First release, Unreal Engine 5.8, Win64.

- Alt+F formats the chains that hold the selected nodes. Several selected chains stack vertically with a gap.
- Alt+Shift+F formats the whole graph.
- Exec chains run left to right, branches stack downward, data nodes sit left of the pin they feed.
- Real node sizes from the open editor tab, with a 1:1 zoom pass when the view is zoomed far out.
- Comment boxes are refitted around their nodes. A comment that held several chains is left as it was.
- Shared pure getters and Self nodes are split into one copy per user (Blueprint graphs, optional).
- One undo step per format.
- Editor Preferences page for spacing and options. Script functions for editor Python.
- Compiled DLL for UE 5.8 Win64 included. MIT license.
