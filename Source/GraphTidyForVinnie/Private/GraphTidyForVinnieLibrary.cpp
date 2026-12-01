#include "GraphTidyForVinnieLibrary.h"

#include "GraphTidyForVinnieFormatter.h"

#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "SGraphPanel.h"

FString UGraphTidyForVinnieLibrary::FormatGraph(UEdGraph* Graph)
{
	if (!Graph)
	{
		return TEXT("error: no graph");
	}
	return GraphTidyForVinnie::FormatGraph(Graph, GraphTidyForVinnie::FindVisiblePanel(Graph), nullptr).ToString();
}

FString UGraphTidyForVinnieLibrary::FormatChains(UEdGraph* Graph, const TArray<FString>& NodeNames)
{
	if (!Graph)
	{
		return TEXT("error: no graph");
	}
	TArray<UEdGraphNode*> Seeds;
	for (UEdGraphNode* Node : Graph->Nodes)
	{
		if (Node && NodeNames.Contains(Node->GetName()))
		{
			Seeds.Add(Node);
		}
	}
	if (Seeds.IsEmpty())
	{
		return TEXT("error: no node with those names");
	}
	return GraphTidyForVinnie::FormatGraph(Graph, GraphTidyForVinnie::FindVisiblePanel(Graph), &Seeds).ToString();
}

FString UGraphTidyForVinnieLibrary::StraightenGraph(UEdGraph* Graph)
{
	if (!Graph)
	{
		return TEXT("error: no graph");
	}
	return GraphTidyForVinnie::StraightenGraph(Graph, GraphTidyForVinnie::FindVisiblePanel(Graph), nullptr).ToString();
}

int32 UGraphTidyForVinnieLibrary::CountOverlaps(UEdGraph* Graph)
{
	return GraphTidyForVinnie::CountOverlaps(Graph, GraphTidyForVinnie::FindVisiblePanel(Graph));
}

bool UGraphTidyForVinnieLibrary::IsGraphVisible(UEdGraph* Graph)
{
	return GraphTidyForVinnie::FindVisiblePanel(Graph).IsValid();
}
