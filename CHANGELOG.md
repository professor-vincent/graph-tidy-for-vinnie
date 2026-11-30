# Changelog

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
