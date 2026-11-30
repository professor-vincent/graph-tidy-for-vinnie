#include "GraphTidyForVinnieFormatter.h"

#include "GraphTidyForVinnieSettings.h"

#include "Containers/Ticker.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraph/EdGraphSchema.h"
#include "EdGraphNode_Comment.h"
#include "EdGraphSchema_K2.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Notifications/NotificationManager.h"
#include "K2Node_Self.h"
#include "K2Node_VariableGet.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "SGraphNode.h"
#include "SGraphPanel.h"
#include "SGraphPin.h"
#include "ScopedTransaction.h"
#include "Widgets/Notifications/SNotificationList.h"

#define LOCTEXT_NAMESPACE "GraphTidyForVinnie"

DEFINE_LOG_CATEGORY_STATIC(LogGraphTidyForVinnie, Log, All);

namespace GraphTidyForVinnie
{
namespace
{
	const FName ExecCategory(TEXT("exec"));
	const FName GraphPanelType(TEXT("SGraphPanel"));

	bool IsComment(const UEdGraphNode* Node) { return Node->IsA<UEdGraphNode_Comment>(); }
	bool IsShownPin(const UEdGraphPin* Pin) { return Pin && !Pin->bHidden; }
	bool IsExecPin(const UEdGraphPin* Pin) { return Pin->PinType.PinCategory == ExecCategory; }

	/** A node with at least one visible exec pin. Everything else is a data (pure) node. */
	bool IsExecNode(const UEdGraphNode* Node)
	{
		for (const UEdGraphPin* Pin : Node->Pins)
		{
			if (IsShownPin(Pin) && IsExecPin(Pin))
			{
				return true;
			}
		}
		return false;
	}

	/** Nodes laid out together, with their bounding box. Positions live in FFormatter::Pos. */
	struct FBlock
	{
		TArray<UEdGraphNode*> Nodes;
		FBox2D Box = FBox2D(ForceInit);
	};

	class FFormatter
	{
	public:
		FFormatter(UEdGraph* InGraph, const TSharedPtr<SGraphPanel>& InPanel)
			: Graph(InGraph)
			, Panel(InPanel)
			, Settings(GetDefault<UGraphTidyForVinnieSettings>())
		{
			for (UEdGraphNode* Node : Graph->Nodes)
			{
				if (Node && !IsComment(Node))
				{
					Domain.Add(Node);
					Original.Add(Node, FVector2D(Node->NodePosX, Node->NodePosY));
				}
			}
		}

		FReport Run(const TArray<UEdGraphNode*>* Seeds);
		int32 CountOverlaps();

	private:
		UEdGraph* Graph;
		TSharedPtr<SGraphPanel> Panel;
		const UGraphTidyForVinnieSettings* Settings;

		TSet<UEdGraphNode*> Domain;                       // nodes the formatter may move
		TMap<UEdGraphNode*, FVector2D> Original;          // positions before formatting
		TMap<UEdGraphNode*, FVector2D> Pos;               // new positions (relative while a block is built)
		TSet<UEdGraphNode*> Placed;
		TSet<UEdGraphNode*> Moved;                        // placed nodes whose position really changed
		TMap<UEdGraphNode*, int32> ChainOf;
		TMap<UEdGraphNode*, UEdGraphNode*> SizeProxy;     // split getters have no widget yet: measure the original
		TMap<UEdGraphNode*, FVector2D> SizeCache;
		int32 Estimated = 0;

		struct FCommentInfo
		{
			UEdGraphNode_Comment* Comment = nullptr;
			TArray<UEdGraphNode*> Inside;
		};
		TArray<FCommentInfo> Comments;

		// ---- measuring ----

		TSharedPtr<SGraphNode> WidgetFor(UEdGraphNode* Node) const
		{
			if (UEdGraphNode* const* Proxy = SizeProxy.Find(Node))
			{
				Node = *Proxy;
			}
			return Panel.IsValid() ? Panel->GetNodeWidgetFromGuid(Node->NodeGuid) : nullptr;
		}

		static FVector2D EstimateSize(const UEdGraphNode* Node)
		{
			int32 Inputs = 0;
			int32 Outputs = 0;
			for (const UEdGraphPin* Pin : Node->Pins)
			{
				if (IsShownPin(Pin))
				{
					(Pin->Direction == EGPD_Input ? Inputs : Outputs)++;
				}
			}
			FString Title = Node->GetNodeTitle(ENodeTitleType::FullTitle).ToString();
			int32 LineEnd = INDEX_NONE;
			if (Title.FindChar(TEXT('\n'), LineEnd))
			{
				Title.LeftInline(LineEnd);
			}
			const float Width = FMath::Clamp(Title.Len() * 7.5f + 70.f, 110.f, 420.f);
			const float Height = 40.f + FMath::Max(Inputs, Outputs) * 24.f;
			return FVector2D(Width, Height);
		}

		FVector2D Size(UEdGraphNode* Node)
		{
			if (const FVector2D* Cached = SizeCache.Find(Node))
			{
				return *Cached;
			}
			FVector2D Result = FVector2D::ZeroVector;
			if (TSharedPtr<SGraphNode> Widget = WidgetFor(Node))
			{
				Result = Widget->GetDesiredSize();
			}
			if (Result.X < 1.0 || Result.Y < 1.0)
			{
				Result = EstimateSize(Node);
				++Estimated;
			}
			SizeCache.Add(Node, Result);
			return Result;
		}

		/** Pin centre, measured from the node's top edge. */
		float PinY(UEdGraphNode* Node, UEdGraphPin* Pin)
		{
			const FVector2D NodeSize = Size(Node);
			UEdGraphNode* WidgetNode = Node;
			UEdGraphPin* WidgetPin = Pin;
			if (UEdGraphNode* const* Proxy = SizeProxy.Find(Node))
			{
				WidgetNode = *Proxy;
				WidgetPin = WidgetNode->FindPin(Pin->PinName, Pin->Direction);
			}
			if (WidgetPin && Panel.IsValid())
			{
				if (TSharedPtr<SGraphNode> Widget = Panel->GetNodeWidgetFromGuid(WidgetNode->NodeGuid))
				{
					if (TSharedPtr<SGraphPin> PinWidget = Widget->FindWidgetForPin(WidgetPin))
					{
						// Cached by the pin widget each time it is drawn; zero if it has never been on screen.
						const FVector2D Offset = PinWidget->GetNodeOffset();
						if (Offset.Y > 1.0 && Offset.Y < NodeSize.Y)
						{
							return static_cast<float>(Offset.Y);
						}
					}
				}
			}

			int32 Index = 0;
			int32 Count = 0;
			bool bFound = false;
			for (UEdGraphPin* Other : Node->Pins)
			{
				if (Other == Pin)
				{
					bFound = true;
				}
				if (IsShownPin(Other) && Other->Direction == Pin->Direction)
				{
					Index += bFound ? 0 : 1;
					++Count;
				}
			}
			if (Count <= 1 && NodeSize.Y < 48.0)
			{
				return static_cast<float>(NodeSize.Y * 0.5);
			}
			return FMath::Min(static_cast<float>(NodeSize.Y) - 12.f, 46.f + Index * 24.f);
		}

		// ---- blocks ----

		bool CanPlace(UEdGraphNode* Node) const { return Node && Domain.Contains(Node) && !Placed.Contains(Node); }

		void Translate(FBlock& Block, const FVector2D& Delta)
		{
			for (UEdGraphNode* Node : Block.Nodes)
			{
				Pos[Node] += Delta;
			}
			Block.Box = Block.Box.ShiftBy(Delta);
		}

		static void Merge(FBlock& Into, const FBlock& From)
		{
			Into.Nodes.Append(From.Nodes);
			if (From.Box.bIsValid)
			{
				Into.Box += From.Box;
			}
		}

		FBlock PlaceSingle(UEdGraphNode* Node)
		{
			Placed.Add(Node);
			Pos.Add(Node, FVector2D::ZeroVector);
			FBlock Block;
			Block.Nodes.Add(Node);
			Block.Box = FBox2D(FVector2D::ZeroVector, Size(Node));
			return Block;
		}

		/**
		 * Data nodes that feed Owner's input pins, right-aligned to RightEdge (left of Owner), each one level to the left
		 * of what it feeds. Each source is lined up with the pin it feeds, then pushed down if it would overlap the previous one.
		 */
		FBlock LayoutDataInputs(UEdGraphNode* Owner, double RightEdge)
		{
			FBlock Out;
			bool bAny = false;
			double Bottom = 0.0;
			const FVector2D OwnerPos = Pos[Owner];
			for (UEdGraphPin* Pin : Owner->Pins)
			{
				if (!IsShownPin(Pin) || Pin->Direction != EGPD_Input || IsExecPin(Pin))
				{
					continue;
				}
				for (UEdGraphPin* Link : Pin->LinkedTo)
				{
					UEdGraphNode* Source = Link ? Link->GetOwningNode() : nullptr;
					if (!CanPlace(Source) || IsExecNode(Source))
					{
						continue;
					}
					FBlock Sub = PlaceSingle(Source);
					Merge(Sub, LayoutDataInputs(Source, -Settings->DataSpacingX));

					const double X = RightEdge - Size(Source).X;
					double Y = OwnerPos.Y + PinY(Owner, Pin) - PinY(Source, Link);
					if (bAny)
					{
						Y = FMath::Max(Y, Bottom + Settings->DataSpacingY - Sub.Box.Min.Y);
					}
					Translate(Sub, FVector2D(X, Y));
					Bottom = Sub.Box.Max.Y;
					bAny = true;
					Merge(Out, Sub);
				}
			}
			return Out;
		}

		/** Data node with no exec consumer (or an anim graph / material graph root): it and its inputs. */
		FBlock LayoutDataRoot(UEdGraphNode* Node)
		{
			FBlock Block = PlaceSingle(Node);
			Merge(Block, LayoutDataInputs(Node, -Settings->DataSpacingX));
			return Block;
		}

		/**
		 * An exec node at (0,0): its data inputs to its left, then each exec output's target to its right.
		 * The first target lines up with the exec wire; later targets (branches) stack below the previous one.
		 */
		FBlock LayoutExec(UEdGraphNode* Node)
		{
			FBlock Block = PlaceSingle(Node);
			Merge(Block, LayoutDataInputs(Node, -Settings->DataSpacingX));

			const FVector2D NodeSize = Size(Node);
			bool bAny = false;
			double Bottom = 0.0;
			for (UEdGraphPin* Pin : Node->Pins)
			{
				if (!IsShownPin(Pin) || Pin->Direction != EGPD_Output || !IsExecPin(Pin))
				{
					continue;
				}
				for (UEdGraphPin* Link : Pin->LinkedTo)
				{
					UEdGraphNode* Target = Link ? Link->GetOwningNode() : nullptr;
					if (!CanPlace(Target))
					{
						continue; // already placed by another wire: the wire stays, the node does not move twice
					}
					FBlock Sub = LayoutExec(Target);
					const double X = NodeSize.X + Settings->ExecSpacingX - Sub.Box.Min.X;
					double Y = PinY(Node, Pin) - PinY(Target, Link);
					if (bAny)
					{
						Y = FMath::Max(Y, Bottom + Settings->BranchSpacingY - Sub.Box.Min.Y);
					}
					Translate(Sub, FVector2D(X, Y));
					Bottom = Sub.Box.Max.Y;
					bAny = true;
					Merge(Block, Sub);
				}
			}
			return Block;
		}

		// ---- chains ----

		bool HasExecInputFromDomain(UEdGraphNode* Node) const
		{
			for (UEdGraphPin* Pin : Node->Pins)
			{
				if (IsShownPin(Pin) && Pin->Direction == EGPD_Input && IsExecPin(Pin))
				{
					for (UEdGraphPin* Link : Pin->LinkedTo)
					{
						UEdGraphNode* Source = Link ? Link->GetOwningNode() : nullptr;
						if (Source && Source != Node && Domain.Contains(Source))
						{
							return true;
						}
					}
				}
			}
			return false;
		}

		bool FeedsUnplaced(UEdGraphNode* Node) const
		{
			for (UEdGraphPin* Pin : Node->Pins)
			{
				if (IsShownPin(Pin) && Pin->Direction == EGPD_Output)
				{
					for (UEdGraphPin* Link : Pin->LinkedTo)
					{
						UEdGraphNode* Target = Link ? Link->GetOwningNode() : nullptr;
						if (Target && Target != Node && Domain.Contains(Target) && !Placed.Contains(Target))
						{
							return true;
						}
					}
				}
			}
			return false;
		}

		/** First node of the chain that holds Node: follow data outputs to an exec node, then exec inputs back to the start. */
		UEdGraphNode* FindChainStart(UEdGraphNode* Node) const
		{
			TSet<UEdGraphNode*> Seen;
			while (!IsExecNode(Node))
			{
				Seen.Add(Node);
				UEdGraphNode* Next = nullptr;
				for (UEdGraphPin* Pin : Node->Pins)
				{
					if (IsShownPin(Pin) && Pin->Direction == EGPD_Output)
					{
						for (UEdGraphPin* Link : Pin->LinkedTo)
						{
							UEdGraphNode* Target = Link ? Link->GetOwningNode() : nullptr;
							if (Target && Domain.Contains(Target) && !Seen.Contains(Target))
							{
								Next = Target;
								break;
							}
						}
					}
					if (Next)
					{
						break;
					}
				}
				if (!Next)
				{
					return Node; // a data tree with no exec consumer: its last node is the start
				}
				Node = Next;
			}

			Seen.Reset();
			while (true)
			{
				Seen.Add(Node);
				UEdGraphNode* Previous = nullptr;
				for (UEdGraphPin* Pin : Node->Pins)
				{
					if (IsShownPin(Pin) && Pin->Direction == EGPD_Input && IsExecPin(Pin))
					{
						for (UEdGraphPin* Link : Pin->LinkedTo)
						{
							UEdGraphNode* Source = Link ? Link->GetOwningNode() : nullptr;
							if (Source && Domain.Contains(Source) && !Seen.Contains(Source))
							{
								Previous = Source;
								break;
							}
						}
					}
					if (Previous)
					{
						break;
					}
				}
				if (!Previous)
				{
					return Node;
				}
				Node = Previous;
			}
		}

		/** Same walk as the layout, without placing: every node the chain from Start would take. */
		void CollectChain(UEdGraphNode* Start, TSet<UEdGraphNode*>& Out) const
		{
			TArray<UEdGraphNode*> Stack{Start};
			while (Stack.Num())
			{
				UEdGraphNode* Node = Stack.Pop(EAllowShrinking::No);
				if (Out.Contains(Node))
				{
					continue;
				}
				Out.Add(Node);
				for (UEdGraphPin* Pin : Node->Pins)
				{
					if (!IsShownPin(Pin))
					{
						continue;
					}
					const bool bFollow = (Pin->Direction == EGPD_Output && IsExecPin(Pin)) || (Pin->Direction == EGPD_Input && !IsExecPin(Pin));
					if (!bFollow)
					{
						continue;
					}
					for (UEdGraphPin* Link : Pin->LinkedTo)
					{
						UEdGraphNode* Other = Link ? Link->GetOwningNode() : nullptr;
						if (Other && Domain.Contains(Other) && (Pin->Direction == EGPD_Output || !IsExecNode(Other)))
						{
							Stack.Add(Other);
						}
					}
				}
			}
		}

		// ---- shared getters ----

		/**
		 * A pure variable getter or Self node wired to several nodes gets one copy per extra node, so each copy can sit
		 * next to its user. The original keeps the user nearest to it. Getters with a wired input (another object's variable) are left alone.
		 */
		int32 SplitSharedGetters(const TSet<UEdGraphNode*>& Candidates)
		{
			if (!Graph->GetSchema() || !Graph->GetSchema()->IsA<UEdGraphSchema_K2>())
			{
				return 0;
			}
			int32 Added = 0;
			for (UEdGraphNode* Node : Candidates.Array())
			{
				UK2Node_VariableGet* Getter = Cast<UK2Node_VariableGet>(Node);
				const bool bSelf = Node->IsA<UK2Node_Self>();
				if (!(Getter && Getter->IsNodePure()) && !bSelf)
				{
					continue;
				}

				UEdGraphPin* Output = nullptr;
				int32 Outputs = 0;
				bool bWiredInput = false;
				for (UEdGraphPin* Pin : Node->Pins)
				{
					if (Pin->Direction == EGPD_Input && Pin->LinkedTo.Num())
					{
						bWiredInput = true;
					}
					if (IsShownPin(Pin) && Pin->Direction == EGPD_Output)
					{
						Output = Pin;
						++Outputs;
					}
				}
				if (bWiredInput || Outputs != 1)
				{
					continue; // split struct pins or an external target: not a plain getter
				}

				TArray<UEdGraphNode*> Users;
				for (UEdGraphPin* Link : Output->LinkedTo)
				{
					if (Link && Link->GetOwningNode())
					{
						Users.AddUnique(Link->GetOwningNode());
					}
				}
				if (Users.Num() <= 1)
				{
					continue;
				}

				const FVector2D From(Node->NodePosX, Node->NodePosY);
				Users.Sort([&From](const UEdGraphNode& A, const UEdGraphNode& B)
				{
					return FVector2D::DistSquared(From, FVector2D(A.NodePosX, A.NodePosY)) < FVector2D::DistSquared(From, FVector2D(B.NodePosX, B.NodePosY));
				});

				Node->Modify();
				for (int32 Index = 1; Index < Users.Num(); ++Index)
				{
					UEdGraphNode* Copy = nullptr;
					if (Getter)
					{
						FGraphNodeCreator<UK2Node_VariableGet> Creator(*Graph);
						UK2Node_VariableGet* NewGetter = Creator.CreateNode(false);
						NewGetter->VariableReference = Getter->VariableReference;
						NewGetter->NodePosX = Node->NodePosX;
						NewGetter->NodePosY = Node->NodePosY;
						Creator.Finalize();
						Copy = NewGetter;
					}
					else
					{
						FGraphNodeCreator<UK2Node_Self> Creator(*Graph);
						UK2Node_Self* NewSelf = Creator.CreateNode(false);
						NewSelf->NodePosX = Node->NodePosX;
						NewSelf->NodePosY = Node->NodePosY;
						Creator.Finalize();
						Copy = NewSelf;
					}

					UEdGraphPin* CopyOutput = Copy->FindPin(Output->PinName, EGPD_Output);
					if (!CopyOutput || CopyOutput->PinType != Output->PinType)
					{
						Graph->RemoveNode(Copy);
						UE_LOG(LogGraphTidyForVinnie, Warning, TEXT("Could not split getter %s"), *Node->GetName());
						break;
					}

					for (UEdGraphPin* Link : TArray<UEdGraphPin*>(Output->LinkedTo))
					{
						if (Link && Link->GetOwningNode() == Users[Index])
						{
							Link->GetOwningNode()->Modify();
							Output->BreakLinkTo(Link);
							CopyOutput->MakeLinkTo(Link);
						}
					}
					SizeProxy.Add(Copy, Node);
					Domain.Add(Copy);
					Original.Add(Copy, From);
					++Added;
				}
			}
			return Added;
		}

		// ---- comments ----

		FBox2D NodeBox(UEdGraphNode* Node)
		{
			const FVector2D* NewPos = Pos.Find(Node);
			const FVector2D At = NewPos ? *NewPos : FVector2D(Node->NodePosX, Node->NodePosY);
			return FBox2D(At, At + Size(Node));
		}

		void CaptureComments()
		{
			for (UEdGraphNode* Node : Graph->Nodes)
			{
				UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(Node);
				if (!Comment)
				{
					continue;
				}
				const FVector2D Min(Comment->NodePosX, Comment->NodePosY);
				const FBox2D Bounds(Min, Min + FVector2D(Comment->NodeWidth, Comment->NodeHeight));
				FCommentInfo Info;
				Info.Comment = Comment;
				for (UEdGraphNode* Other : Domain)
				{
					if (Bounds.IsInside(NodeBox(Other)))
					{
						Info.Inside.Add(Other);
					}
				}
				if (Info.Inside.Num())
				{
					Comments.Add(MoveTemp(Info));
				}
			}
		}

		void RefitComments(FReport& Report)
		{
			for (const FCommentInfo& Info : Comments)
			{
				bool bTouched = false;
				TSet<int32> Chains;
				for (UEdGraphNode* Node : Info.Inside)
				{
					const int32* Chain = ChainOf.Find(Node);
					Chains.Add(Chain ? *Chain : INDEX_NONE);
					bTouched |= Moved.Contains(Node); // nothing inside moved: leave the box as the user set it
				}
				if (!bTouched)
				{
					continue;
				}
				if (Chains.Num() > 1)
				{
					++Report.CommentsSkipped; // it held nodes of several chains, which now sit apart: a refit would cover the gap
					continue;
				}
				FBox2D Union(ForceInit);
				for (UEdGraphNode* Node : Info.Inside)
				{
					Union += FBox2D(FVector2D(Node->NodePosX, Node->NodePosY), FVector2D(Node->NodePosX, Node->NodePosY) + Size(Node));
				}
				const double Pad = Settings->CommentPadding;
				const double Title = Info.Comment->FontSize + 26.0;
				UEdGraphNode_Comment* Comment = Info.Comment;
				Comment->Modify();
				Comment->NodePosX = FMath::RoundToInt(Union.Min.X - Pad);
				Comment->NodePosY = FMath::RoundToInt(Union.Min.Y - Pad - Title);
				Comment->NodeWidth = FMath::RoundToInt(Union.GetSize().X + 2.0 * Pad);
				Comment->NodeHeight = FMath::RoundToInt(Union.GetSize().Y + 2.0 * Pad + Title);
				++Report.CommentsRefit;
			}
		}
	};

	FReport FFormatter::Run(const TArray<UEdGraphNode*>* Seeds)
	{
		FReport Report;

		TArray<UEdGraphNode*> ByPosition = Domain.Array();
		ByPosition.Sort([this](const UEdGraphNode& A, const UEdGraphNode& B)
		{
			const FVector2D& PA = Original[&A];
			const FVector2D& PB = Original[&B];
			return PA.Y != PB.Y ? PA.Y < PB.Y : PA.X < PB.X;
		});

		TArray<UEdGraphNode*> Starts;
		if (Seeds)
		{
			for (UEdGraphNode* Seed : *Seeds)
			{
				if (Seed && Domain.Contains(Seed))
				{
					Starts.AddUnique(FindChainStart(Seed));
				}
			}
			if (Starts.IsEmpty())
			{
				return Report;
			}
		}
		else
		{
			for (UEdGraphNode* Node : ByPosition)
			{
				if (IsExecNode(Node) && !HasExecInputFromDomain(Node))
				{
					Starts.Add(Node);
				}
			}
		}

		if (Settings->bRefitComments)
		{
			CaptureComments();
		}

		FScopedTransaction Transaction(Seeds ? LOCTEXT("FormatChain", "GraphTidyForVinnie: Format Chain") : LOCTEXT("FormatGraph", "GraphTidyForVinnie: Format Graph"));
		Graph->Modify();

		if (Settings->bSplitSharedGetters)
		{
			TSet<UEdGraphNode*> Candidates;
			if (Seeds)
			{
				for (UEdGraphNode* Start : Starts)
				{
					CollectChain(Start, Candidates);
				}
			}
			else
			{
				Candidates = Domain;
			}
			Report.GettersSplit = SplitSharedGetters(Candidates);
		}

		auto Assign = [this, &Report](const FBlock& Block)
		{
			for (UEdGraphNode* Node : Block.Nodes)
			{
				ChainOf.Add(Node, Report.Chains);
			}
			++Report.Chains;
		};

		if (Seeds)
		{
			// The top chain's first node stays put. Every other selected chain is stacked below it, same left edge,
			// with ChainSpacingY between chains, in their old top-to-bottom order.
			Starts.Sort([this](const UEdGraphNode& A, const UEdGraphNode& B)
			{
				const FVector2D& PA = Original[&A];
				const FVector2D& PB = Original[&B];
				return PA.Y != PB.Y ? PA.Y < PB.Y : PA.X < PB.X;
			});
			bool bFirst = true;
			double Left = 0.0;
			double Cursor = 0.0;
			for (UEdGraphNode* Start : Starts)
			{
				if (Placed.Contains(Start))
				{
					continue;
				}
				FBlock Block = IsExecNode(Start) ? LayoutExec(Start) : LayoutDataRoot(Start);
				if (bFirst)
				{
					Translate(Block, Original[Start] - Pos[Start]);
					Left = Block.Box.Min.X;
					bFirst = false;
				}
				else
				{
					Translate(Block, FVector2D(Left - Block.Box.Min.X, Cursor - Block.Box.Min.Y));
				}
				Cursor = Block.Box.Max.Y + Settings->ChainSpacingY;
				Assign(Block);
			}
		}
		else
		{
			FVector2D Min(TNumericLimits<double>::Max(), TNumericLimits<double>::Max());
			for (const TPair<UEdGraphNode*, FVector2D>& Pair : Original)
			{
				Min = FVector2D::Min(Min, Pair.Value);
			}
			double Cursor = Min.Y;
			auto Stack = [&](FBlock Block, double Gap)
			{
				Translate(Block, FVector2D(Min.X - Block.Box.Min.X, Cursor - Block.Box.Min.Y));
				Cursor = Block.Box.Max.Y + Gap;
				Assign(Block);
			};

			for (UEdGraphNode* Start : Starts)
			{
				if (!Placed.Contains(Start))
				{
					Stack(LayoutExec(Start), Settings->ChainSpacingY);
				}
			}
			for (UEdGraphNode* Node : ByPosition) // exec loops with no start node
			{
				if (!Placed.Contains(Node) && IsExecNode(Node))
				{
					Stack(LayoutExec(Node), Settings->ChainSpacingY);
				}
			}
			for (UEdGraphNode* Node : ByPosition) // data trees with no exec consumer, last node first
			{
				if (!Placed.Contains(Node) && !FeedsUnplaced(Node))
				{
					Stack(LayoutDataRoot(Node), Settings->BranchSpacingY);
				}
			}
			for (UEdGraphNode* Node : ByPosition)
			{
				if (!Placed.Contains(Node))
				{
					Stack(LayoutDataRoot(Node), Settings->BranchSpacingY);
				}
			}
		}

		for (const TPair<UEdGraphNode*, FVector2D>& Pair : Pos)
		{
			UEdGraphNode* Node = Pair.Key;
			const int32 X = FMath::RoundToInt(Pair.Value.X);
			const int32 Y = FMath::RoundToInt(Pair.Value.Y);
			if (Node->NodePosX != X || Node->NodePosY != Y)
			{
				Node->Modify();
				Node->NodePosX = X;
				Node->NodePosY = Y;
				Moved.Add(Node);
				++Report.NodesMoved;
			}
		}

		if (Settings->bRefitComments)
		{
			RefitComments(Report);
		}

		if (Report.NodesMoved == 0 && Report.GettersSplit == 0 && Report.CommentsRefit == 0)
		{
			Transaction.Cancel();
		}
		else
		{
			if (Report.GettersSplit > 0 || Report.CommentsRefit > 0)
			{
				Graph->NotifyGraphChanged(); // new nodes need widgets; comment widgets cache their size
			}
			if (UBlueprint* Blueprint = FBlueprintEditorUtils::FindBlueprintForGraph(Graph))
			{
				FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
			}
			else
			{
				Graph->MarkPackageDirty();
			}
		}

		Report.Overlaps = CountOverlaps();
		Report.EstimatedSizes = Estimated;
		return Report;
	}

	int32 FFormatter::CountOverlaps()
	{
		TArray<FBox2D> Boxes;
		for (UEdGraphNode* Node : Domain)
		{
			const FBox2D Box = NodeBox(Node);
			Boxes.Add(Box.ExpandBy(-1.0)); // touching edges do not count
		}
		int32 Count = 0;
		for (int32 A = 0; A < Boxes.Num(); ++A)
		{
			for (int32 B = A + 1; B < Boxes.Num(); ++B)
			{
				Count += Boxes[A].Intersect(Boxes[B]) ? 1 : 0;
			}
		}
		return Count;
	}

	TSharedPtr<SGraphPanel> FindPanelIn(const TSharedRef<SWidget>& Widget, const UEdGraph* Graph, int32 Depth)
	{
		if (Widget->GetType() == GraphPanelType)
		{
			TSharedRef<SGraphPanel> Panel = StaticCastSharedRef<SGraphPanel>(Widget);
			return Panel->GetGraphObj() == Graph ? TSharedPtr<SGraphPanel>(Panel) : nullptr;
		}
		if (Depth > 256 || !Widget->GetVisibility().IsVisible())
		{
			return nullptr;
		}
		FChildren* Children = Widget->GetChildren();
		for (int32 Index = 0; Children && Index < Children->Num(); ++Index)
		{
			if (TSharedPtr<SGraphPanel> Found = FindPanelIn(Children->GetChildAt(Index), Graph, Depth + 1))
			{
				return Found;
			}
		}
		return nullptr;
	}

	void Notify(const FText& Text, bool bSuccess)
	{
		FNotificationInfo Info(Text);
		Info.ExpireDuration = bSuccess ? 3.0f : 5.0f;
		Info.bUseSuccessFailIcons = true;
		TSharedPtr<SNotificationItem> Item = FSlateNotificationManager::Get().AddNotification(Info);
		if (Item.IsValid())
		{
			Item->SetCompletionState(bSuccess ? SNotificationItem::CS_Success : SNotificationItem::CS_Fail);
		}
	}
} // namespace

FString FReport::ToString() const
{
	return FString::Printf(TEXT("moved=%d chains=%d getters_split=%d comments_refit=%d comments_skipped=%d overlaps=%d estimated_sizes=%d"),
		NodesMoved, Chains, GettersSplit, CommentsRefit, CommentsSkipped, Overlaps, EstimatedSizes);
}

FReport FormatGraph(UEdGraph* Graph, const TSharedPtr<SGraphPanel>& Panel, const TArray<UEdGraphNode*>* Seeds)
{
	if (!Graph)
	{
		return FReport();
	}
	FFormatter Formatter(Graph, Panel);
	const FReport Report = Formatter.Run(Seeds);
	UE_LOG(LogGraphTidyForVinnie, Log, TEXT("%s %s: %s"), *GetNameSafe(Graph->GetOuter()), *Graph->GetName(), *Report.ToString());
	return Report;
}

int32 CountOverlaps(UEdGraph* Graph, const TSharedPtr<SGraphPanel>& Panel)
{
	if (!Graph)
	{
		return 0;
	}
	FFormatter Formatter(Graph, Panel);
	return Formatter.CountOverlaps();
}

TSharedPtr<SGraphPanel> FindVisiblePanel(const UEdGraph* Graph)
{
	if (!Graph || !FSlateApplication::IsInitialized())
	{
		return nullptr;
	}
	TArray<TSharedRef<SWindow>> Windows;
	FSlateApplication::Get().GetAllVisibleWindowsOrdered(Windows);
	for (const TSharedRef<SWindow>& Window : Windows)
	{
		if (TSharedPtr<SGraphPanel> Found = FindPanelIn(Window, Graph, 0))
		{
			return Found;
		}
	}
	return nullptr;
}

void RunFromPanel(const TSharedRef<SGraphPanel>& Panel, bool bWholeGraph)
{
	UEdGraph* Graph = Panel->GetGraphObj();
	if (!Graph)
	{
		return;
	}

	TArray<TWeakObjectPtr<UEdGraphNode>> Seeds;
	if (!bWholeGraph)
	{
		for (UObject* Object : Panel->SelectionManager.GetSelectedNodes())
		{
			if (UEdGraphNode* Node = Cast<UEdGraphNode>(Object))
			{
				Seeds.Add(Node);
			}
		}
		if (Seeds.IsEmpty())
		{
			Notify(LOCTEXT("NoSelection", "GraphTidyForVinnie: select a node of the chain to format (Alt+Shift+F formats the whole graph)."), false);
			return;
		}
	}

	TWeakPtr<SGraphPanel> WeakPanel = Panel;
	TWeakObjectPtr<UEdGraph> WeakGraph = Graph;
	auto Execute = [WeakPanel, WeakGraph, Seeds, bWholeGraph]()
	{
		TSharedPtr<SGraphPanel> PinnedPanel = WeakPanel.Pin();
		UEdGraph* PinnedGraph = WeakGraph.Get();
		if (!PinnedPanel || !PinnedGraph)
		{
			return;
		}
		TArray<UEdGraphNode*> Nodes;
		for (const TWeakObjectPtr<UEdGraphNode>& Seed : Seeds)
		{
			if (UEdGraphNode* Node = Seed.Get())
			{
				Nodes.Add(Node);
			}
		}
		const FReport Report = FormatGraph(PinnedGraph, PinnedPanel, bWholeGraph ? nullptr : &Nodes);
		FText Text = FText::Format(LOCTEXT("Done", "GraphTidyForVinnie: moved {0} nodes in {1} chains"), Report.NodesMoved, Report.Chains);
		if (Report.GettersSplit)
		{
			Text = FText::Format(LOCTEXT("DoneGetters", "{0}, split {1} shared getters"), Text, Report.GettersSplit);
		}
		if (Report.CommentsSkipped)
		{
			Text = FText::Format(LOCTEXT("DoneComments", "{0}. {1} comment boxes held several chains and were left as they were"), Text, Report.CommentsSkipped);
		}
		Notify(Text, true);
	};

	if (Panel->GetCurrentLOD() > EGraphRenderingLOD::LowDetail)
	{
		Execute();
		return;
	}

	// Zoomed far out: node widgets are in their low-detail form and smaller than at normal zoom. Zoom to 1:1 around
	// the view centre, let Slate rebuild the node layout for a few frames, format, then restore the view.
	const FVector2D OldOffset = Panel->GetViewOffset();
	const float OldZoom = Panel->GetZoomAmount();
	const FVector2D ViewSize = Panel->GetTickSpaceGeometry().GetLocalSize();
	const FVector2D Centre = OldOffset + ViewSize * 0.5 / OldZoom;
	Panel->RestoreViewSettings(Centre - ViewSize * 0.5, 1.0f);

	TSharedRef<int32> FramesLeft = MakeShared<int32>(3);
	FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([FramesLeft, WeakPanel, OldOffset, OldZoom, Execute](float)
	{
		if (--(*FramesLeft) > 0)
		{
			return true;
		}
		Execute();
		if (TSharedPtr<SGraphPanel> PinnedPanel = WeakPanel.Pin())
		{
			PinnedPanel->RestoreViewSettings(OldOffset, OldZoom);
		}
		return false;
	}));
}
} // namespace GraphTidyForVinnie

#undef LOCTEXT_NAMESPACE
