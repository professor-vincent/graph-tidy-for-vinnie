#pragma once

#include "CoreMinimal.h"

class UEdGraph;
class UEdGraphNode;
class SGraphPanel;

namespace GraphTidyForVinnie
{
	struct FReport
	{
		int32 NodesMoved = 0;
		int32 NodesPushed = 0;   // unselected nodes moved down to make room (Format Selected Chain)
		int32 Chains = 0;
		int32 GettersSplit = 0;
		int32 CommentsRefit = 0;
		int32 CommentsSkipped = 0;
		int32 ReroutesAdded = 0;
		int32 ReroutesRemoved = 0;   // old reroute nodes in the formatted chains, replaced by the ones this run needs
		bool bReroutesChanged = false; // false when the reroutes put back are the same as the ones removed
		int32 Overlaps = 0;
		int32 EstimatedSizes = 0;
		double Milliseconds = 0.0;   // time spent in this pass
		FString ToString() const;
	};

	/**
	 * Formats a graph. Seeds == nullptr: the whole graph, chains placed in columns from the graph's top-left.
	 * Otherwise only the chains that contain the seed nodes; each chain's first node stays where it is.
	 * Panel may be null: node sizes are then estimated.
	 */
	FReport FormatGraph(UEdGraph* Graph, const TSharedPtr<SGraphPanel>& Panel, const TArray<UEdGraphNode*>* Seeds);

	/**
	 * Moves nodes up or down only, never sideways, so wires run level: each exec node lines up with the exec wire
	 * that reaches it, each data node with the pin it feeds. A node that would land on another node stays where it is.
	 * Seeds == nullptr: the whole graph. Otherwise the chains that contain the seed nodes.
	 */
	FReport StraightenGraph(UEdGraph* Graph, const TSharedPtr<SGraphPanel>& Panel, const TArray<UEdGraphNode*>* Seeds);

	/** Pairs of overlapping nodes (comments excluded). */
	int32 CountOverlaps(UEdGraph* Graph, const TSharedPtr<SGraphPanel>& Panel);

	/** The editor panel that shows this graph in a visible tab, if any. */
	TSharedPtr<SGraphPanel> FindVisiblePanel(const UEdGraph* Graph);

	/** Every graph panel in a visible tab whose graph passes Match. */
	TArray<TSharedRef<SGraphPanel>> FindVisiblePanels(TFunctionRef<bool(const UEdGraph*)> Match);

	/** Blueprint graphs (event graphs, functions, macros, anim graphs) and material graphs (materials, functions). */
	bool IsSupportedGraph(const UEdGraph* Graph);

	enum class ERunMode : uint8
	{
		Chain,      // the chains that hold the selected nodes
		Graph,      // the whole graph
		Straighten, // level the wires of the selected chains (or the whole graph), no sideways moves
	};

	/**
	 * Entry point for the hotkeys and menus. Node widgets shrink when the view is zoomed far out (pin names and titles
	 * collapse), so the panel is zoomed to 1:1 for a few frames first, measured, formatted, and the view is restored.
	 */
	void RunFromPanel(const TSharedRef<SGraphPanel>& Panel, ERunMode Mode);
}
