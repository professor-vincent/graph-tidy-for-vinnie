#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "GraphTidyForVinnieSettings.generated.h"

/** Editor Preferences > Plugins > GraphTidyForVinnie. Spacing is in graph units (1 unit = 1 pixel at 1:1 zoom). */
UCLASS(config = EditorPerProjectUserSettings, meta = (DisplayName = "GraphTidyForVinnie"))
class GRAPHTIDYFORVINNIE_API UGraphTidyForVinnieSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	virtual FName GetCategoryName() const override { return TEXT("Plugins"); }

	/** Horizontal gap between an exec node and the next exec node (or the data nodes in front of it). */
	UPROPERTY(config, EditAnywhere, Category = "Spacing", meta = (ClampMin = "0", ClampMax = "400"))
	float ExecSpacingX = 80.f;

	/** Vertical gap between stacked branches of one chain. */
	UPROPERTY(config, EditAnywhere, Category = "Spacing", meta = (ClampMin = "0", ClampMax = "400"))
	float BranchSpacingY = 40.f;

	/** Horizontal gap between a data (pure) node and the node it feeds: the shortest data wire you will see. */
	UPROPERTY(config, EditAnywhere, Category = "Spacing", meta = (ClampMin = "0", ClampMax = "400"))
	float DataSpacingX = 80.f;

	/** Vertical gap between stacked data nodes. */
	UPROPERTY(config, EditAnywhere, Category = "Spacing", meta = (ClampMin = "0", ClampMax = "400"))
	float DataSpacingY = 24.f;

	/**
	 * Extra room added around every measured node (width, and half of it to the height). Covers small differences
	 * between the measured size and what the editor draws, so neighbours never touch.
	 */
	UPROPERTY(config, EditAnywhere, Category = "Spacing", meta = (ClampMin = "0", ClampMax = "100"))
	float NodeMargin = 12.f;

	/** Vertical gap between separate event chains when the whole graph is formatted. */
	UPROPERTY(config, EditAnywhere, Category = "Spacing", meta = (ClampMin = "0", ClampMax = "2000"))
	float ChainSpacingY = 160.f;

	/** Horizontal gap between columns of chains when Pack Chains is on. */
	UPROPERTY(config, EditAnywhere, Category = "Spacing", meta = (ClampMin = "0", ClampMax = "4000"))
	float ChainSpacingX = 320.f;

	/**
	 * Format Whole Graph: put the chains in several columns of about equal height instead of one tall column. Chains keep
	 * their old order, down the first column, then down the next.
	 */
	UPROPERTY(config, EditAnywhere, Category = "Layout")
	bool bPackChains = true;

	/** Packed graph shape: width divided by height. 2 is twice as wide as tall, about a wide screen. */
	UPROPERTY(config, EditAnywhere, Category = "Layout", meta = (ClampMin = "0.25", ClampMax = "8", EditCondition = "bPackChains"))
	float PackAspectRatio = 2.f;

	/** Functions and macros: all Return nodes of a chain line up in one column on the right. */
	UPROPERTY(config, EditAnywhere, Category = "Layout")
	bool bAlignReturnNodes = true;

	/**
	 * Node left edges land on the editor's snap grid, and each chain moves as one so its first node's top edge does too.
	 * Wires stay straight: nodes inside a chain keep their heights relative to each other.
	 */
	UPROPERTY(config, EditAnywhere, Category = "Layout")
	bool bSnapToGrid = false;

	/**
	 * Nodes inside a comment box whose text contains this tag are never moved, by any command. The box is left as it is.
	 * Matching ignores case. Empty: off.
	 */
	UPROPERTY(config, EditAnywhere, Category = "Layout")
	FString NoTidyTag = TEXT("[NoTidy]");

	/** Padding around nodes when a comment box is refitted. */
	UPROPERTY(config, EditAnywhere, Category = "Comments", meta = (ClampMin = "0", ClampMax = "200"))
	float CommentPadding = 30.f;

	/**
	 * Resize comment boxes so they wrap the nodes they held before formatting. Comment boxes are never created or
	 * deleted. A box that held several chains keeps them next to each other and wraps all of them; it is left as it
	 * was only when the new box would cover nodes it did not hold. A box inside another box is fitted first, and the
	 * outer one grows around it.
	 */
	UPROPERTY(config, EditAnywhere, Category = "Comments")
	bool bRefitComments = true;

	/**
	 * A comment box that held a chain's first node (usually the event), and is the only comment on that chain, is
	 * refitted around the whole formatted chain instead of only the nodes it covered before. A box that held only part
	 * of a chain is refitted around that part.
	 */
	UPROPERTY(config, EditAnywhere, Category = "Comments", meta = (EditCondition = "bRefitComments"))
	bool bCommentFollowsChain = true;

	/**
	 * A node with exec wires from several nodes (Branch paths joining again, a shared tail) is placed right of all of
	 * them, so every exec wire runs forward. Off: it is placed after the first wire only.
	 */
	UPROPERTY(config, EditAnywhere, Category = "Layout")
	bool bMergeAwarePlacement = true;

	/**
	 * Format Selected Chain: when the formatted chains grow over nodes that were not selected, move those nodes
	 * (and every node below them in the same columns) down by one shared amount, so nothing overlaps and their own
	 * layout is kept.
	 */
	UPROPERTY(config, EditAnywhere, Category = "Layout")
	bool bPushAsideUnselected = true;

	/**
	 * Data (pure) nodes go on their own level below the exec wire instead of on the exec line, so the exec line stays
	 * clear and a variable that feeds several pins shows its fan-out.
	 */
	UPROPERTY(config, EditAnywhere, Category = "Layout")
	bool bDataBelowExecLine = true;

	/** How far below the exec wire the data level starts. */
	UPROPERTY(config, EditAnywhere, Category = "Layout", meta = (ClampMin = "0", ClampMax = "400", EditCondition = "bDataBelowExecLine"))
	float DataLevelOffsetY = 60.f;

	/**
	 * Blueprint graphs only: a wire that would run backward, or through another node, is routed around the nodes with
	 * reroute nodes along a free horizontal lane. Reroute nodes already in the formatted chains are removed first and
	 * only the ones the new layout needs are put back. Logic is unchanged: a reroute node only passes its wire through.
	 */
	UPROPERTY(config, EditAnywhere, Category = "Reroutes")
	bool bAddReroutes = true;

	/** Horizontal distance from a pin to the reroute node next to it. */
	UPROPERTY(config, EditAnywhere, Category = "Reroutes", meta = (ClampMin = "16", ClampMax = "200", EditCondition = "bAddReroutes"))
	float RerouteOffsetX = 32.f;

	/** Clearance between a reroute lane and the nodes it passes, and between two lanes. */
	UPROPERTY(config, EditAnywhere, Category = "Reroutes", meta = (ClampMin = "8", ClampMax = "200", EditCondition = "bAddReroutes"))
	float RerouteLaneSpacing = 20.f;

	/**
	 * A long wire that is not level (a pin far to the right, a little higher or lower) runs straight from its source pin
	 * and bends just before its target, instead of a long diagonal across the graph.
	 */
	UPROPERTY(config, EditAnywhere, Category = "Reroutes", meta = (EditCondition = "bAddReroutes"))
	bool bStraightenLongWires = true;

	/** How long (horizontally) a wire must be before Straighten Long Wires applies. */
	UPROPERTY(config, EditAnywhere, Category = "Reroutes", meta = (ClampMin = "100", ClampMax = "5000", EditCondition = "bAddReroutes && bStraightenLongWires"))
	float LongWireLength = 400.f;

	/**
	 * Blueprint graphs only: a pure variable getter (or Self node) used by several chains is split into one getter per
	 * chain, placed with that chain. This removes long wires from one chain to another. Inside one chain the getter
	 * stays shared. Logic is unchanged: pure getters have no side effects.
	 */
	UPROPERTY(config, EditAnywhere, Category = "Blueprint")
	bool bSplitSharedGetters = true;
};
