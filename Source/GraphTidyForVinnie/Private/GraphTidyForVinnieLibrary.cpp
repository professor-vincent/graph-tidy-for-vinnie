#include "GraphTidyForVinnieLibrary.h"

#include "GraphTidyForVinnieFormatter.h"

#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "SGraphPanel.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "K2Node_CallFunction.h"
#include "K2Node_CustomEvent.h"
#include "K2Node_IfThenElse.h"
#include "Kismet/KismetStringLibrary.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "ScopedTransaction.h"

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

int32 UGraphTidyForVinnieLibrary::MakeStressTestGraph(UEdGraph* Graph, int32 Chains, int32 NodesPerChain, int32 Seed)
{
	const UEdGraphSchema_K2* Schema = Graph ? Cast<UEdGraphSchema_K2>(Graph->GetSchema()) : nullptr;
	UBlueprint* Blueprint = Graph ? FBlueprintEditorUtils::FindBlueprintForGraph(Graph) : nullptr;
	UFunction* Print = UKismetSystemLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UKismetSystemLibrary, PrintString));
	UFunction* ToString = UKismetStringLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UKismetStringLibrary, Conv_IntToString));
	if (!Schema || !Blueprint || !Print || !ToString || Chains <= 0 || NodesPerChain <= 0)
	{
		return 0;
	}

	const FScopedTransaction Transaction(NSLOCTEXT("GraphTidyForVinnie", "StressTest", "GraphTidyForVinnie: Stress Test Graph"));
	Graph->Modify();
	FRandomStream Random(Seed);
	int32 Count = 0;
	auto Scatter = [&Random, &Count](UEdGraphNode* Node)
	{
		Node->NodePosX = Random.RandRange(-6000, 6000);
		Node->NodePosY = Random.RandRange(-6000, 6000);
		++Count;
	};
	auto MakeCall = [Graph, &Scatter](UFunction* Function)
	{
		FGraphNodeCreator<UK2Node_CallFunction> Creator(*Graph);
		UK2Node_CallFunction* Node = Creator.CreateNode();
		Node->SetFromFunction(Function);
		Creator.Finalize();
		Scatter(Node);
		return Node;
	};
	auto Link = [Schema](UEdGraphPin* A, UEdGraphPin* B)
	{
		if (A && B)
		{
			Schema->TryCreateConnection(A, B);
		}
	};
	auto PrintWithInput = [&MakeCall, &Link, Print, ToString]()
	{
		UK2Node_CallFunction* Node = MakeCall(Print);
		UK2Node_CallFunction* Data = MakeCall(ToString);
		Link(Data->GetReturnValuePin(), Node->FindPin(TEXT("InString"), EGPD_Input));
		return Node;
	};

	for (int32 Chain = 0; Chain < Chains; ++Chain)
	{
		FGraphNodeCreator<UK2Node_CustomEvent> EventCreator(*Graph);
		UK2Node_CustomEvent* Event = EventCreator.CreateNode();
		Event->CustomFunctionName = FBlueprintEditorUtils::FindUniqueCustomEventName(Blueprint);
		EventCreator.Finalize();
		Scatter(Event);

		UEdGraphPin* Then = Event->FindPin(UEdGraphSchema_K2::PN_Then, EGPD_Output);
		for (int32 Index = 0; Index < NodesPerChain; ++Index)
		{
			if (Index % 5 == 4)
			{
				FGraphNodeCreator<UK2Node_IfThenElse> BranchCreator(*Graph);
				UK2Node_IfThenElse* Branch = BranchCreator.CreateNode();
				BranchCreator.Finalize();
				Scatter(Branch);
				Link(Then, Branch->GetExecPin());
				UK2Node_CallFunction* Leaf = PrintWithInput();
				Link(Branch->GetElsePin(), Leaf->GetExecPin());
				Then = Branch->GetThenPin();
				continue;
			}
			UK2Node_CallFunction* Node = PrintWithInput();
			Link(Then, Node->GetExecPin());
			Then = Node->GetThenPin();
		}
	}
	FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(Blueprint);
	return Count;
}
