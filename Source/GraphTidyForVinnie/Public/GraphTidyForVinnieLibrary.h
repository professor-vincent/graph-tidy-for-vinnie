#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "GraphTidyForVinnieLibrary.generated.h"

class UEdGraph;

/** Script access to GraphTidyForVinnie (editor Python / Editor Utility Blueprints). The hotkeys use the same code. */
UCLASS()
class GRAPHTIDYFORVINNIE_API UGraphTidyForVinnieLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/**
	 * Formats a whole graph. Uses the real node sizes when the graph is open and visible in an editor tab,
	 * otherwise estimated sizes. Returns a one-line report. Undo with Ctrl+Z.
	 */
	UFUNCTION(BlueprintCallable, Category = "GraphTidyForVinnie", meta = (DevelopmentOnly))
	static FString FormatGraph(UEdGraph* Graph);

	/** Formats only the chains that contain the given nodes (by node name, as in UEdGraphNode::GetName). */
	UFUNCTION(BlueprintCallable, Category = "GraphTidyForVinnie", meta = (DevelopmentOnly))
	static FString FormatChains(UEdGraph* Graph, const TArray<FString>& NodeNames);

	/** Straighten Only on a whole graph: nodes move up or down so wires run level, never sideways. */
	UFUNCTION(BlueprintCallable, Category = "GraphTidyForVinnie", meta = (DevelopmentOnly))
	static FString StraightenGraph(UEdGraph* Graph);

	/**
	 * Test helper: adds Chains custom events to a Blueprint graph, each followed by NodesPerChain nodes (Print String
	 * with a To String data node, and a Branch every fifth node), scattered at random. About 2 * Chains * NodesPerChain
	 * nodes in all. Use a throwaway Blueprint. Returns the number of nodes added. Undo with Ctrl+Z.
	 */
	UFUNCTION(BlueprintCallable, Category = "GraphTidyForVinnie", meta = (DevelopmentOnly))
	static int32 MakeStressTestGraph(UEdGraph* Graph, int32 Chains = 20, int32 NodesPerChain = 25, int32 Seed = 1);

	/** Counts pairs of overlapping nodes (comments excluded), using the same size source as the formatter. */
	UFUNCTION(BlueprintCallable, Category = "GraphTidyForVinnie", meta = (DevelopmentOnly))
	static int32 CountOverlaps(UEdGraph* Graph);

	/** True when the graph has a visible editor panel, so real node sizes are available. */
	UFUNCTION(BlueprintCallable, Category = "GraphTidyForVinnie", meta = (DevelopmentOnly))
	static bool IsGraphVisible(UEdGraph* Graph);
};
