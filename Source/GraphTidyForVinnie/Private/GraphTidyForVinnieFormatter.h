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
		FString ToString() const;
	};

	/**
	 * Formats a graph. Seeds == nullptr: the whole graph, chains stacked in one column at the graph's top-left.
	 * Otherwise only the chains that contain the seed nodes; each chain's first node stays where it is.
	 * Panel may be null: node sizes are then estimated.
	 */
	FReport FormatGraph(UEdGraph* Graph, const TSharedPtr<SGraphPanel>& Panel, const TArray<UEdGraphNode*>* Seeds);

	/** Pairs of overlapping nodes (comments excluded). */
	int32 CountOverlaps(UEdGraph* Graph, const TSharedPtr<SGraphPanel>& Panel);

	/** The editor panel that shows this graph in a visible tab, if any. */
	TSharedPtr<SGraphPanel> FindVisiblePanel(const UEdGraph* Graph);

	/**
	 * Entry point for the hotkeys. Node widgets shrink when the view is zoomed far out (pin names and titles collapse),
	 * so the panel is zoomed to 1:1 for a few frames first, measured, formatted, and the view is restored.
	 */
	void RunFromPanel(const TSharedRef<SGraphPanel>& Panel, bool bWholeGraph);
}
