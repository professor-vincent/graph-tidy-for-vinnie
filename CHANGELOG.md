# Changelog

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
