#include "GraphTidyForVinnieFormatter.h"

#include "GraphTidyForVinnieSettings.h"

#include "Algo/StableSort.h"
#include "Containers/Ticker.h"
#include "Editor.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraph/EdGraphSchema.h"
#include "EdGraphNode_Comment.h"
#include "EdGraphSchema_K2.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Notifications/NotificationManager.h"
#include "K2Node_Knot.h"
#include "K2Node_Self.h"
#include "K2Node_VariableGet.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Layout/ArrangedWidget.h"
#include "Layout/Geometry.h"
#include "SGraphNode.h"
#include "SGraphPanel.h"
#include "SGraphPin.h"
#include "SLevelOfDetailBranchNode.h"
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
	const FName LevelOfDetailType(TEXT("SLevelOfDetailBranchNode"));

	bool IsComment(const UEdGraphNode* Node) { return Node->IsA<UEdGraphNode_Comment>(); }
	bool IsKnot(const UEdGraphNode* Node) { return Node->IsA<UK2Node_Knot>(); }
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

		/**
		 * A graph panel only lays out the nodes that are on screen (UE 5.8 SNodePanel: GetVisibleChildren), so an off-screen
		 * node keeps the size it had when it was last drawn, often a zoomed-out size with pin names and titles collapsed.
		 * Switch its level-of-detail parts to what the panel's current zoom wants (1:1 during a hotkey run), then lay it
		 * out again at scale 1, so GetDesiredSize and the pin rows are fresh.
		 */
		static void RefreshLayout(const TSharedRef<SWidget>& Widget)
		{
			RefreshLevelOfDetail(Widget, 0);
			Widget->SlatePrepass(1.0f);
		}

		static void RefreshLevelOfDetail(const TSharedRef<SWidget>& Widget, int32 Depth)
		{
			if (Widget->GetType() == LevelOfDetailType)
			{
				StaticCastSharedRef<SLevelOfDetailBranchNode>(Widget)->RefreshLODSlotContent();
			}
			if (Depth > 64)
			{
				return;
			}
			FChildren* Children = Widget->GetChildren();
			for (int32 Index = 0; Children && Index < Children->Num(); ++Index)
			{
				RefreshLevelOfDetail(Children->GetChildAt(Index), Depth + 1);
			}
		}

		FVector2D Size(UEdGraphNode* Node)
		{
			if (IsKnot(Node))
			{
				return FVector2D(KnotWidth, KnotHeight); // drawn at a fixed size, centred on its pin
			}
			if (const FVector2D* Cached = SizeCache.Find(Node))
			{
				return *Cached;
			}
			FVector2D Result = FVector2D::ZeroVector;
			if (TSharedPtr<SGraphNode> Widget = WidgetFor(Node))
			{
				RefreshLayout(Widget.ToSharedRef());
				Result = Widget->GetDesiredSize();
			}
			if (Result.X < 1.0 || Result.Y < 1.0)
			{
				Result = EstimateSize(Node);
				++Estimated;
			}
			Result += FVector2D(Settings->NodeMargin, Settings->NodeMargin * 0.5);
			SizeCache.Add(Node, Result);
			return Result;
		}

		TMap<UEdGraphNode*, TMap<FString, float>> PinLayout; // node -> "direction:pin name" -> pin centre Y

		static FString PinKey(const UEdGraphPin* Pin)
		{
			return FString::Printf(TEXT("%d:%s"), static_cast<int32>(Pin->Direction), *Pin->PinName.ToString());
		}

		/**
		 * Lays the node widget out on its own (root geometry at its desired size) and reads where each pin row lands.
		 * This works for nodes that are off screen too. The pin offsets the panel caches are only updated for nodes
		 * that were drawn, so on a big graph most of them would be missing or stale.
		 */
		const TMap<FString, float>& MeasurePins(UEdGraphNode* Node)
		{
			if (const TMap<FString, float>* Found = PinLayout.Find(Node))
			{
				return *Found;
			}
			TMap<FString, float>& Out = PinLayout.Add(Node);
			UEdGraphNode* const* Proxy = SizeProxy.Find(Node);
			UEdGraphNode* WidgetNode = Proxy ? *Proxy : Node;
			TSharedPtr<SGraphNode> Widget = WidgetFor(Node);
			if (!Widget.IsValid())
			{
				return Out;
			}
			const FVector2D DesiredSize = Widget->GetDesiredSize();
			if (DesiredSize.X < 1.0 || DesiredSize.Y < 1.0)
			{
				return Out;
			}

			TSet<TSharedRef<SWidget>> PinWidgets;
			TMap<TSharedRef<SWidget>, FString> KeyOf;
			for (UEdGraphPin* Pin : WidgetNode->Pins)
			{
				if (!IsShownPin(Pin))
				{
					continue;
				}
				if (TSharedPtr<SGraphPin> PinWidget = Widget->FindWidgetForPin(Pin))
				{
					PinWidgets.Add(PinWidget.ToSharedRef());
					KeyOf.Add(PinWidget.ToSharedRef(), PinKey(Pin));
				}
			}
			if (PinWidgets.IsEmpty())
			{
				return Out;
			}

			FindPinRows(Widget.ToSharedRef(), FGeometry::MakeRoot(DesiredSize, FSlateLayoutTransform()), KeyOf, DesiredSize.Y, Out, 0);
			return Out;
		}

		/** Walks the widget tree with ArrangeChildren and records the vertical centre of each pin widget it meets. */
		static void FindPinRows(const TSharedRef<SWidget>& Widget, const FGeometry& Geometry, const TMap<TSharedRef<SWidget>, FString>& KeyOf,
			double NodeHeight, TMap<FString, float>& Out, int32 Depth)
		{
			if (Depth > 64 || Out.Num() == KeyOf.Num())
			{
				return;
			}
			FArrangedChildren Children(EVisibility::Visible);
			Widget->ArrangeChildren(Geometry, Children);
			for (int32 Index = 0; Index < Children.Num(); ++Index)
			{
				const FArrangedWidget& Child = Children[Index];
				if (const FString* Key = KeyOf.Find(Child.Widget))
				{
					const double Y = FVector2D(Child.Geometry.GetAbsolutePosition()).Y + FVector2D(Child.Geometry.GetLocalSize()).Y * 0.5;
					if (Y > 0.0 && Y < NodeHeight)
					{
						Out.Add(*Key, static_cast<float>(Y));
					}
					continue; // nothing to find inside a pin
				}
				FindPinRows(Child.Widget, Child.Geometry, KeyOf, NodeHeight, Out, Depth + 1);
			}
		}

		/** Pin centre, measured from the node's top edge. */
		float PinY(UEdGraphNode* Node, UEdGraphPin* Pin)
		{
			if (const float* Laid = MeasurePins(Node).Find(PinKey(Pin)))
			{
				return *Laid;
			}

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

		/** Y of the exec wire through Node (its first exec input pin, else its first exec output), or -1 if it has none. */
		float ExecWireY(UEdGraphNode* Node)
		{
			for (const EEdGraphPinDirection Direction : {EGPD_Input, EGPD_Output})
			{
				for (UEdGraphPin* Pin : Node->Pins)
				{
					if (IsShownPin(Pin) && IsExecPin(Pin) && Pin->Direction == Direction)
					{
						return PinY(Node, Pin);
					}
				}
			}
			return -1.f;
		}

		/**
		 * An exec node at (0,0): its data inputs to its left, then each exec output's target to its right.
		 * The first target lines up with the exec wire; later targets (branches) stack below the previous one.
		 * With bDataBelowExecLine the data block drops to its own level under the exec wire, kept whole, so the exec
		 * line stays clear and a variable feeding several pins shows its fan-out.
		 */
		FBlock LayoutExec(UEdGraphNode* Node)
		{
			FBlock Block = PlaceSingle(Node);
			FBlock Data = LayoutDataInputs(Node, -Settings->DataSpacingX);
			if (Settings->bDataBelowExecLine && Data.Box.bIsValid)
			{
				const float WireY = ExecWireY(Node);
				const double LaneTop = WireY + Settings->DataLevelOffsetY;
				if (WireY >= 0.f && Data.Box.Min.Y < LaneTop)
				{
					Translate(Data, FVector2D(0.0, LaneTop - Data.Box.Min.Y));
				}
			}
			Merge(Block, Data);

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
			SubtreeOf.Add(Node, TSet<UEdGraphNode*>(Block.Nodes));
			return Block;
		}

		TMap<UEdGraphNode*, TSet<UEdGraphNode*>> SubtreeOf; // exec node -> every node placed as part of its block

		/**
		 * A node with exec wires from several nodes of the chain (Branch paths joining again, a Sequence output looping
		 * into a shared tail) was placed after the first wire only, so the other wires ran backward. Move it, with its
		 * whole block, right of every node that feeds it. The block keeps its rows, so nothing it passes can collide:
		 * in this layout each block owns its own band of rows to the right of where it starts.
		 * Wires from inside the node's own block are loops back to it and are ignored.
		 */
		void FixMerges(FBlock& Block)
		{
			const TSet<UEdGraphNode*> InBlock(Block.Nodes);
			for (int32 Iteration = 0; Iteration < 16; ++Iteration)
			{
				bool bChanged = false;
				for (UEdGraphNode* Node : Block.Nodes)
				{
					const TSet<UEdGraphNode*>* Subtree = SubtreeOf.Find(Node);
					if (!Subtree)
					{
						continue;
					}
					int32 Feeders = 0;
					double NeedX = -TNumericLimits<double>::Max();
					for (UEdGraphPin* Pin : Node->Pins)
					{
						if (!IsShownPin(Pin) || Pin->Direction != EGPD_Input || !IsExecPin(Pin))
						{
							continue;
						}
						for (UEdGraphPin* Link : Pin->LinkedTo)
						{
							UEdGraphNode* Feeder = Link ? Link->GetOwningNode() : nullptr;
							if (!Feeder || !InBlock.Contains(Feeder) || Subtree->Contains(Feeder))
							{
								continue;
							}
							++Feeders;
							NeedX = FMath::Max(NeedX, Pos[Feeder].X + Size(Feeder).X + Settings->ExecSpacingX);
						}
					}
					if (Feeders < 2)
					{
						continue; // a single feeder already placed it
					}
					double BlockLeft = TNumericLimits<double>::Max();
					for (UEdGraphNode* Member : *Subtree)
					{
						BlockLeft = FMath::Min(BlockLeft, Pos[Member].X);
					}
					const double Delta = NeedX - BlockLeft;
					if (Delta > 0.5)
					{
						for (UEdGraphNode* Member : *Subtree)
						{
							Pos[Member].X += Delta;
						}
						bChanged = true;
					}
				}
				if (!bChanged)
				{
					break;
				}
			}
			Block.Box = FBox2D(ForceInit);
			for (UEdGraphNode* Node : Block.Nodes)
			{
				Block.Box += FBox2D(Pos[Node], Pos[Node] + Size(Node));
			}
		}

		FBlock LayoutChain(UEdGraphNode* Start)
		{
			if (!IsExecNode(Start))
			{
				return LayoutDataRoot(Start);
			}
			FBlock Block = LayoutExec(Start);
			if (Settings->bMergeAwarePlacement)
			{
				FixMerges(Block);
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
		 * A pure variable getter or Self node wired into several chains gets one copy per chain, so no wire crosses from
		 * one chain to another. Users inside one chain keep sharing one getter, so the fan-out stays visible.
		 * The original stays with the chain of the user nearest to it. Users that are in no chain count as a chain each.
		 * Getters with a wired input (another object's variable) are left alone.
		 */
		int32 SplitSharedGetters(const TSet<UEdGraphNode*>& Candidates, const TMap<UEdGraphNode*, int32>& ChainKeyOf)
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

				// Users grouped by chain, nearest user's chain first.
				TArray<TArray<UEdGraphNode*>> Groups;
				TMap<int32, int32> GroupOfChain;
				for (int32 UserIndex = 0; UserIndex < Users.Num(); ++UserIndex)
				{
					const int32* Chain = ChainKeyOf.Find(Users[UserIndex]);
					const int32 Key = Chain ? *Chain : -1 - UserIndex;
					if (const int32* Group = GroupOfChain.Find(Key))
					{
						Groups[*Group].Add(Users[UserIndex]);
					}
					else
					{
						GroupOfChain.Add(Key, Groups.Num());
						Groups.Add({Users[UserIndex]});
					}
				}
				if (Groups.Num() <= 1)
				{
					continue;
				}

				Node->Modify();
				for (int32 Index = 1; Index < Groups.Num(); ++Index)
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
						if (Link && Groups[Index].Contains(Link->GetOwningNode()))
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

		TArray<TArray<UEdGraphNode*>> ChainMembers;        // chain index -> its nodes; [0] is the chain's first node

		void RefitComments(FReport& Report)
		{
			TMap<int32, int32> CommentsPerChain;
			for (const FCommentInfo& Info : Comments)
			{
				TSet<int32> Touched;
				for (UEdGraphNode* Node : Info.Inside)
				{
					if (const int32* Chain = ChainOf.Find(Node))
					{
						Touched.Add(*Chain);
					}
				}
				for (int32 Chain : Touched)
				{
					CommentsPerChain.FindOrAdd(Chain)++;
				}
			}

			for (const FCommentInfo& Info : Comments)
			{
				bool bTouched = false;
				TSet<int32> Chains;
				for (UEdGraphNode* Node : Info.Inside)
				{
					const int32* Chain = ChainOf.Find(Node);
					Chains.Add(Chain ? *Chain : (Pushed.Contains(Node) ? PushedKey : INDEX_NONE));
					bTouched |= Moved.Contains(Node); // nothing inside moved: leave the box as the user set it
				}
				if (!bTouched || (Chains.Num() == 1 && Chains.Contains(PushedKey)))
				{
					continue; // a box around pushed nodes only was moved with them in PushAside
				}
				if (Chains.Num() > 1)
				{
					++Report.CommentsSkipped; // it held nodes of several chains, which now sit apart: a refit would cover the gap
					continue;
				}
				// A comment that held the chain's first node, and is the only comment on that chain, labels the whole
				// chain: wrap all of it, not only the nodes it happened to cover before.
				const TArray<UEdGraphNode*>* Wrap = &Info.Inside;
				const int32 Chain = *Chains.CreateConstIterator();
				if (Settings->bCommentFollowsChain && ChainMembers.IsValidIndex(Chain) && Info.Inside.Contains(ChainMembers[Chain][0])
					&& CommentsPerChain.FindRef(Chain) == 1)
				{
					Wrap = &ChainMembers[Chain];
				}

				FBox2D Union(ForceInit);
				for (UEdGraphNode* Node : *Wrap)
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

		// ---- reroutes ----

		static constexpr double KnotWidth = 42.0;  // SGraphNodeKnot: a 42x24 node centred on its pin
		static constexpr double KnotHeight = 24.0;

		bool CanReroute() const
		{
			return Settings->bAddReroutes && Graph->GetSchema() && Graph->GetSchema()->IsA<UEdGraphSchema_K2>();
		}

		static bool IsThroughKnot(const UK2Node_Knot* Knot)
		{
			const UEdGraphPin* In = Knot->GetInputPin();
			const UEdGraphPin* Out = Knot->GetOutputPin();
			return In && Out && In->LinkedTo.Num() && Out->LinkedTo.Num();
		}

		static FString EndName(const UEdGraphPin* Pin)
		{
			const UEdGraphNode* Node = Pin->GetOwningNode();
			if (IsKnot(Node))
			{
				return FString::Printf(TEXT("knot@%d,%d"), Node->NodePosX, Node->NodePosY);
			}
			return Node->GetName() + TEXT(".") + Pin->PinName.ToString();
		}

		/** One line per reroute node: where it is and what it connects. Equal text means the same reroutes. */
		static FString KnotSignature(const TArray<UK2Node_Knot*>& Knots)
		{
			TArray<FString> Lines;
			for (const UK2Node_Knot* Knot : Knots)
			{
				TArray<FString> Ends;
				for (const UEdGraphPin* Pin : Knot->Pins)
				{
					for (const UEdGraphPin* Link : Pin->LinkedTo)
					{
						if (Link)
						{
							Ends.Add((Pin->Direction == EGPD_Input ? TEXT("<") : TEXT(">")) + EndName(Link));
						}
					}
				}
				Ends.Sort();
				Lines.Add(FString::Printf(TEXT("%d,%d %s"), Knot->NodePosX, Knot->NodePosY, *FString::Join(Ends, TEXT(" "))));
			}
			Lines.Sort();
			return FString::Join(Lines, TEXT("\n"));
		}

		/**
		 * Takes reroute nodes out of the wires they sit on: each source is wired straight to each target, then the reroute
		 * node is removed. The wires carry the same values as before. Reroutes with a free end are left alone.
		 */
		int32 RemoveReroutes(const TArray<UK2Node_Knot*>& Knots)
		{
			int32 Removed = 0;
			for (UK2Node_Knot* Knot : Knots)
			{
				if (!IsThroughKnot(Knot))
				{
					continue; // an earlier removal may have changed it
				}
				Knot->Modify();
				const TArray<UEdGraphPin*> Sources = Knot->GetInputPin()->LinkedTo;
				const TArray<UEdGraphPin*> Targets = Knot->GetOutputPin()->LinkedTo;
				for (UEdGraphPin* Source : Sources)
				{
					for (UEdGraphPin* Target : Targets)
					{
						if (Source && Target && !Source->LinkedTo.Contains(Target))
						{
							Source->GetOwningNode()->Modify();
							Target->GetOwningNode()->Modify();
							Source->MakeLinkTo(Target);
						}
					}
				}
				for (UEdGraphPin* Pin : Knot->Pins)
				{
					for (UEdGraphPin* Link : Pin->LinkedTo)
					{
						if (Link)
						{
							Link->GetOwningNode()->Modify();
						}
					}
					Pin->BreakAllPinLinks(); // no notify: the other ends keep the same connection through the new wire
				}
				Graph->RemoveNode(Knot);
				Domain.Remove(Knot);
				Original.Remove(Knot);
				++Removed;
			}
			return Removed;
		}

		/** The node as it is drawn, without the margin Size() adds. */
		FBox2D BodyBox(UEdGraphNode* Node)
		{
			const FVector2D At(Node->NodePosX, Node->NodePosY);
			const FVector2D Margin = IsKnot(Node) ? FVector2D::ZeroVector : FVector2D(Settings->NodeMargin, Settings->NodeMargin * 0.5);
			return FBox2D(At, At + Size(Node) - Margin);
		}

		FVector2D PinPoint(UEdGraphPin* Pin)
		{
			UEdGraphNode* Node = Pin->GetOwningNode();
			const FBox2D Body = BodyBox(Node);
			return FVector2D(Pin->Direction == EGPD_Output ? Body.Max.X : Body.Min.X, Body.Min.Y + PinY(Node, Pin));
		}

		/** True if the segment crosses the inside of the box (touching an edge does not count). */
		static bool SegmentHitsBox(const FVector2D& A, const FVector2D& B, const FBox2D& Box)
		{
			double T0 = 0.0;
			double T1 = 1.0;
			const FVector2D D = B - A;
			for (int32 Axis = 0; Axis < 2; ++Axis)
			{
				if (FMath::Abs(D[Axis]) < UE_SMALL_NUMBER)
				{
					if (A[Axis] <= Box.Min[Axis] || A[Axis] >= Box.Max[Axis])
					{
						return false;
					}
					continue;
				}
				double TA = (Box.Min[Axis] - A[Axis]) / D[Axis];
				double TB = (Box.Max[Axis] - A[Axis]) / D[Axis];
				if (TA > TB)
				{
					Swap(TA, TB);
				}
				T0 = FMath::Max(T0, TA);
				T1 = FMath::Min(T1, TB);
				if (T0 >= T1)
				{
					return false;
				}
			}
			return true;
		}

		UK2Node_Knot* MakeKnot(const FVector2D& Centre)
		{
			FGraphNodeCreator<UK2Node_Knot> Creator(*Graph);
			UK2Node_Knot* Knot = Creator.CreateNode(false);
			Knot->NodePosX = FMath::RoundToInt(Centre.X - KnotWidth * 0.5);
			Knot->NodePosY = FMath::RoundToInt(Centre.Y - KnotHeight * 0.5);
			Creator.Finalize();
			return Knot;
		}

		/**
		 * A wire that runs backward, or whose straight line crosses another node, is routed along a horizontal lane:
		 * source pin, reroute node RerouteOffsetX right of it, along the lane, reroute node RerouteOffsetX left of the
		 * target pin, target pin. The lane is the free height nearest to both pins: level with one of them, or just
		 * above or below a node in the way. Lanes keep RerouteLaneSpacing from nodes and from each other, except lanes
		 * of the same output pin, which share their first reroute node and show as one wire splitting.
		 * Short wires are routed first, so they get the nearest lanes.
		 */
		void AddReroutes(TArray<UK2Node_Knot*>& Added)
		{
			struct FObstacle
			{
				FBox2D Box;
				const UEdGraphPin* From = nullptr; // reroute nodes: the output pin they belong to
			};
			struct FLane
			{
				double Y;
				double X0;
				double X1;
				const UEdGraphPin* From;
			};

			TArray<FObstacle> Obstacles;
			for (UEdGraphNode* Node : Domain)
			{
				Obstacles.Add({BodyBox(Node).ExpandBy(-2.0), nullptr});
			}

			TArray<TPair<UEdGraphPin*, UEdGraphPin*>> Wires;
			TArray<double> Lengths;
			for (UEdGraphNode* Node : Graph->Nodes)
			{
				if (!Node || !Domain.Contains(Node) || IsKnot(Node))
				{
					continue;
				}
				for (UEdGraphPin* Pin : Node->Pins)
				{
					if (!IsShownPin(Pin) || Pin->Direction != EGPD_Output)
					{
						continue;
					}
					for (UEdGraphPin* Link : Pin->LinkedTo)
					{
						UEdGraphNode* Target = Link ? Link->GetOwningNode() : nullptr;
						if (!Target || Target == Node || !Domain.Contains(Target) || IsKnot(Target) || !IsShownPin(Link))
						{
							continue;
						}
						if (!Pos.Contains(Node) && !Pos.Contains(Target))
						{
							continue; // neither end was formatted: not ours to route
						}
						Wires.Emplace(Pin, Link);
					}
				}
			}
			TArray<int32> Order;
			for (int32 Index = 0; Index < Wires.Num(); ++Index)
			{
				Order.Add(Index);
				const FVector2D D = PinPoint(Wires[Index].Value) - PinPoint(Wires[Index].Key);
				Lengths.Add(FMath::Abs(D.X) + FMath::Abs(D.Y));
			}
			Algo::StableSort(Order, [&Lengths](int32 A, int32 B) { return Lengths[A] < Lengths[B]; });

			const double Gap = Settings->RerouteOffsetX;
			const double Clear = Settings->RerouteLaneSpacing;
			const FVector2D HalfKnot(KnotWidth * 0.5, KnotHeight * 0.5);
			TArray<FLane> Lanes;
			TMap<TPair<const UEdGraphPin*, int32>, UK2Node_Knot*> FirstKnots;

			auto PathFree = [&Obstacles](const TArray<FVector2D>& Points, const UEdGraphPin* From)
			{
				for (int32 Index = 1; Index < Points.Num(); ++Index)
				{
					for (const FObstacle& Obstacle : Obstacles)
					{
						if ((!Obstacle.From || Obstacle.From != From) && SegmentHitsBox(Points[Index - 1], Points[Index], Obstacle.Box))
						{
							return false;
						}
					}
				}
				return true;
			};
			auto KnotFree = [&Obstacles, &HalfKnot](const FVector2D& Centre, const UEdGraphPin* From)
			{
				const FBox2D Box(Centre - HalfKnot - FVector2D(4.0), Centre + HalfKnot + FVector2D(4.0));
				for (const FObstacle& Obstacle : Obstacles)
				{
					if ((!Obstacle.From || Obstacle.From != From) && Box.Intersect(Obstacle.Box))
					{
						return false;
					}
				}
				return true;
			};

			for (const int32 WireIndex : Order)
			{
				UEdGraphPin* From = Wires[WireIndex].Key;
				UEdGraphPin* To = Wires[WireIndex].Value;
				const FVector2D Src = PinPoint(From);
				const FVector2D Dst = PinPoint(To);
				const bool bBackward = Dst.X - Src.X < 16.0;
				if (!bBackward && PathFree({Src, Dst}, nullptr))
				{
					continue;
				}

				const double XMin = FMath::Min(Src.X, Dst.X) - Gap - KnotWidth;
				const double XMax = FMath::Max(Src.X, Dst.X) + Gap + KnotWidth;
				TArray<double> Candidates{Src.Y, Dst.Y};
				for (const FObstacle& Obstacle : Obstacles)
				{
					if (Obstacle.Box.Max.X > XMin && Obstacle.Box.Min.X < XMax)
					{
						Candidates.Add(Obstacle.Box.Min.Y - Clear - HalfKnot.Y);
						Candidates.Add(Obstacle.Box.Max.Y + Clear + HalfKnot.Y);
					}
				}
				for (const FLane& Lane : Lanes)
				{
					if (Lane.X1 > XMin && Lane.X0 < XMax)
					{
						Candidates.Add(Lane.From == From ? Lane.Y : Lane.Y - Clear);
						Candidates.Add(Lane.Y + Clear);
					}
				}
				Algo::StableSort(Candidates, [&Src, &Dst](double A, double B)
				{
					const double CostA = FMath::Abs(A - Src.Y) + FMath::Abs(A - Dst.Y);
					const double CostB = FMath::Abs(B - Src.Y) + FMath::Abs(B - Dst.Y);
					return CostA != CostB ? CostA < CostB : A > B; // ties: below, where the data level is
				});

				for (const double Y : Candidates)
				{
					bool bK1 = bBackward || FMath::Abs(Y - Src.Y) > 0.5;
					bool bK2 = bBackward || FMath::Abs(Y - Dst.Y) > 0.5;
					if (!bK1 && !bK2)
					{
						continue; // the straight wire, already known to be blocked
					}
					FVector2D K1(Src.X + Gap, Y);
					const FVector2D K2(Dst.X - Gap, Y);
					if (!bBackward && bK1 && bK2 && K2.X - K1.X < KnotWidth + 8.0)
					{
						K1 = FVector2D((Src.X + Dst.X) * 0.5, Y); // no room for two: one reroute halfway
						bK2 = false;
					}

					TArray<FVector2D> Points{Src};
					if (bK1)
					{
						Points.Add(K1);
					}
					if (bK2)
					{
						Points.Add(K2);
					}
					Points.Add(Dst);

					const double LaneX0 = FMath::Min(bK1 ? K1.X : Src.X, bK2 ? K2.X : Dst.X);
					const double LaneX1 = FMath::Max(bK1 ? K1.X : Src.X, bK2 ? K2.X : Dst.X);
					bool bOk = true;
					for (const FLane& Lane : Lanes)
					{
						if (Lane.From != From && FMath::Abs(Lane.Y - Y) < Clear - 0.5 && Lane.X1 > LaneX0 && Lane.X0 < LaneX1)
						{
							bOk = false;
							break;
						}
					}
					const TPair<const UEdGraphPin*, int32> FirstKey(From, FMath::RoundToInt(Y));
					UK2Node_Knot* const* Shared = bK1 ? FirstKnots.Find(FirstKey) : nullptr;
					bOk = bOk && (!bK1 || Shared || KnotFree(K1, From)) && (!bK2 || KnotFree(K2, From)) && PathFree(Points, From);
					if (!bOk)
					{
						continue;
					}

					From->GetOwningNode()->Modify();
					To->GetOwningNode()->Modify();
					From->BreakLinkTo(To);
					UEdGraphPin* Previous = From;
					auto AddKnot = [&](const FVector2D& Centre)
					{
						UK2Node_Knot* Knot = MakeKnot(Centre);
						Added.Add(Knot);
						Obstacles.Add({FBox2D(Centre - HalfKnot, Centre + HalfKnot), From});
						const int32* Chain = ChainOf.Find(From->GetOwningNode());
						Chain = Chain ? Chain : ChainOf.Find(To->GetOwningNode());
						if (Chain && ChainMembers.IsValidIndex(*Chain))
						{
							ChainOf.Add(Knot, *Chain);
							ChainMembers[*Chain].Add(Knot);
						}
						return Knot;
					};
					if (bK1)
					{
						UK2Node_Knot* First = Shared ? *Shared : nullptr;
						if (!First)
						{
							First = AddKnot(K1);
							FirstKnots.Add(FirstKey, First);
							Previous->MakeLinkTo(First->GetInputPin());
						}
						Previous = First->GetOutputPin();
					}
					if (bK2)
					{
						UK2Node_Knot* Last = AddKnot(K2);
						Previous->MakeLinkTo(Last->GetInputPin());
						Previous = Last->GetOutputPin();
					}
					Previous->MakeLinkTo(To);
					Lanes.Add({Y, LaneX0, LaneX1, From});
					break;
				}
			}

			for (UK2Node_Knot* Knot : Added)
			{
				Knot->PostReconstructNode(); // takes the type of the wire it sits on
			}
		}

		// ---- making room ----

		static constexpr int32 PushedKey = -2;
		TSet<UEdGraphNode*> Pushed;                       // unselected nodes moved down by PushAside

		/**
		 * Format Selected Chain only: the formatted chains can grow over nodes that were not selected.
		 * The "line" is the top of the highest unselected node the chains now touch. Every unselected node at or below
		 * that line, in the columns the chains cover, moves down by the same amount, so it ends up below the chains.
		 * The columns widen to take in any node that overlaps a moved node sideways, so moved and unmoved nodes never
		 * collide. One shared offset keeps the moved nodes' own layout as it was. Comment boxes that held only moved
		 * nodes move with them.
		 */
		void PushAside(FReport& Report)
		{
			FBox2D Area(ForceInit);
			for (UEdGraphNode* Node : Placed)
			{
				Area += NodeBox(Node);
			}
			if (!Area.bIsValid)
			{
				return;
			}
			const FBox2D Touch = Area.ExpandBy(FVector2D(Settings->DataSpacingX, Settings->BranchSpacingY));

			TArray<UEdGraphNode*> Others;
			for (UEdGraphNode* Node : Domain)
			{
				if (!Placed.Contains(Node))
				{
					Others.Add(Node);
				}
			}

			double Line = TNumericLimits<double>::Max();
			for (UEdGraphNode* Node : Others)
			{
				const FBox2D Box = NodeBox(Node);
				if (Box.Intersect(Touch))
				{
					Line = FMath::Min(Line, Box.Min.Y);
				}
			}
			if (Line == TNumericLimits<double>::Max())
			{
				return; // nothing in the way
			}

			double SpanMin = Touch.Min.X;
			double SpanMax = Touch.Max.X;
			for (bool bGrew = true; bGrew;)
			{
				bGrew = false;
				for (UEdGraphNode* Node : Others)
				{
					if (Pushed.Contains(Node))
					{
						continue;
					}
					const FBox2D Box = NodeBox(Node);
					if (Box.Min.Y >= Line && Box.Max.X > SpanMin && Box.Min.X < SpanMax)
					{
						Pushed.Add(Node);
						SpanMin = FMath::Min(SpanMin, Box.Min.X);
						SpanMax = FMath::Max(SpanMax, Box.Max.X);
						bGrew = true;
					}
				}
			}

			const double Delta = FMath::RoundToDouble(Area.Max.Y + Settings->ChainSpacingY - Line);
			for (UEdGraphNode* Node : Pushed)
			{
				Pos.Add(Node, FVector2D(Node->NodePosX, Node->NodePosY + Delta));
			}
			Report.NodesPushed = Pushed.Num();

			for (const FCommentInfo& Info : Comments)
			{
				bool bAllPushed = Info.Inside.Num() > 0;
				for (UEdGraphNode* Node : Info.Inside)
				{
					bAllPushed &= Pushed.Contains(Node);
				}
				if (bAllPushed)
				{
					Info.Comment->Modify();
					Info.Comment->NodePosY += FMath::RoundToInt(Delta);
				}
			}
		}
	};

	FReport FFormatter::Run(const TArray<UEdGraphNode*>* Seeds)
	{
		FReport Report;

		auto SortByOriginal = [this](TArray<UEdGraphNode*>& Nodes)
		{
			Nodes.Sort([this](const UEdGraphNode& A, const UEdGraphNode& B)
			{
				const FVector2D& PA = Original[&A];
				const FVector2D& PB = Original[&B];
				return PA.Y != PB.Y ? PA.Y < PB.Y : PA.X < PB.X;
			});
		};
		auto FindStarts = [this, Seeds, &SortByOriginal]()
		{
			TArray<UEdGraphNode*> Found;
			if (Seeds)
			{
				for (UEdGraphNode* Seed : *Seeds)
				{
					if (Seed && Domain.Contains(Seed))
					{
						Found.AddUnique(FindChainStart(Seed));
					}
				}
				return Found;
			}
			TArray<UEdGraphNode*> All = Domain.Array();
			SortByOriginal(All);
			for (UEdGraphNode* Node : All)
			{
				if (IsExecNode(Node) && !HasExecInputFromDomain(Node))
				{
					Found.Add(Node);
				}
			}
			return Found;
		};

		TArray<UEdGraphNode*> Starts = FindStarts();
		if (Seeds && Starts.IsEmpty())
		{
			return Report;
		}

		const bool bOuterTransaction = GEditor && GEditor->IsTransactionActive();
		FScopedTransaction Transaction(Seeds ? LOCTEXT("FormatChain", "GraphTidyForVinnie: Format Chain") : LOCTEXT("FormatGraph", "GraphTidyForVinnie: Format Graph"));
		Graph->Modify();

		// Reroute nodes are put back after the layout, where the new positions need them. Take the old ones out first,
		// so the layout sees plain wires.
		FString OldReroutes;
		if (CanReroute())
		{
			TSet<UEdGraphNode*> Scope;
			if (Seeds)
			{
				for (UEdGraphNode* Start : Starts)
				{
					CollectChain(Start, Scope);
				}
			}
			else
			{
				Scope = Domain;
			}
			TArray<UK2Node_Knot*> Knots;
			for (UEdGraphNode* Node : Scope)
			{
				UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Node);
				if (Knot && IsThroughKnot(Knot))
				{
					Knots.Add(Knot);
				}
			}
			OldReroutes = KnotSignature(Knots);
			Report.ReroutesRemoved = RemoveReroutes(Knots);
			if (Report.ReroutesRemoved)
			{
				TArray<UEdGraphNode*> OldStarts = MoveTemp(Starts);
				Starts = FindStarts();
				for (UEdGraphNode* Start : OldStarts)
				{
					if (Seeds && Domain.Contains(Start))
					{
						Starts.AddUnique(FindChainStart(Start));
					}
				}
			}
		}

		TArray<UEdGraphNode*> ByPosition = Domain.Array();
		SortByOriginal(ByPosition);

		const bool bPushAside = Seeds && Settings->bPushAsideUnselected;
		if (Settings->bRefitComments || bPushAside)
		{
			CaptureComments();
		}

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
			TMap<UEdGraphNode*, int32> ChainKeyOf; // which chain each node belongs to, before anything moves
			for (int32 Index = 0; Index < Starts.Num(); ++Index)
			{
				TSet<UEdGraphNode*> Members;
				CollectChain(Starts[Index], Members);
				for (UEdGraphNode* Member : Members)
				{
					if (!ChainKeyOf.Contains(Member))
					{
						ChainKeyOf.Add(Member, Index);
					}
				}
			}
			Report.GettersSplit = SplitSharedGetters(Candidates, ChainKeyOf);
		}

		auto Assign = [this, &Report](const FBlock& Block)
		{
			for (UEdGraphNode* Node : Block.Nodes)
			{
				ChainOf.Add(Node, Report.Chains);
			}
			ChainMembers.Add(Block.Nodes);
			++Report.Chains;
		};

		if (Seeds)
		{
			// The top chain's first node stays put. Every other selected chain is stacked below it, same left edge,
			// with ChainSpacingY between chains, in their old top-to-bottom order.
			SortByOriginal(Starts);
			bool bFirst = true;
			double Left = 0.0;
			double Cursor = 0.0;
			for (UEdGraphNode* Start : Starts)
			{
				if (Placed.Contains(Start))
				{
					continue;
				}
				FBlock Block = LayoutChain(Start);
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
			if (bPushAside)
			{
				PushAside(Report);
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
					Stack(LayoutChain(Start), Settings->ChainSpacingY);
				}
			}
			for (UEdGraphNode* Node : ByPosition) // exec loops with no start node
			{
				if (!Placed.Contains(Node) && IsExecNode(Node))
				{
					Stack(LayoutChain(Node), Settings->ChainSpacingY);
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
				Report.NodesMoved += Pushed.Contains(Node) ? 0 : 1; // pushed nodes are counted in NodesPushed
			}
		}

		if (CanReroute())
		{
			TArray<UK2Node_Knot*> Added;
			AddReroutes(Added);
			Report.ReroutesAdded = Added.Num();
			Report.bReroutesChanged = KnotSignature(Added) != OldReroutes;
		}

		if (Settings->bRefitComments)
		{
			RefitComments(Report);
		}

		if (Report.NodesMoved == 0 && Report.NodesPushed == 0 && Report.GettersSplit == 0 && Report.CommentsRefit == 0 && !Report.bReroutesChanged)
		{
			if (!bOuterTransaction)
			{
				Transaction.Cancel(); // inside the hotkey's own transaction a cancel would drop the earlier passes too
			}
		}
		else
		{
			if (Report.GettersSplit > 0 || Report.CommentsRefit > 0 || Report.ReroutesAdded > 0 || Report.ReroutesRemoved > 0)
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
	return FString::Printf(TEXT("moved=%d pushed=%d chains=%d getters_split=%d comments_refit=%d comments_skipped=%d reroutes_added=%d reroutes_removed=%d overlaps=%d estimated_sizes=%d"),
		NodesMoved, NodesPushed, Chains, GettersSplit, CommentsRefit, CommentsSkipped, ReroutesAdded, ReroutesRemoved, Overlaps, EstimatedSizes);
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

	/**
	 * One hotkey press, spread over several frames:
	 *  1. Zoom to 1:1 (unless already there). Slate measures text at the current zoom, so node sizes read while zoomed
	 *     out are smaller than what is drawn at 1:1. Wait a few frames for the node layout to update.
	 *  2. Format.
	 *  3. Settle: wait a few frames so the moved nodes (and new split getters) are laid out again, then format again
	 *     with the fresh sizes. Stop when a pass moves nothing, after MaxPasses at most.
	 *  4. Restore the view.
	 * All passes share one editor transaction, so one Ctrl+Z undoes the whole press.
	 */
	struct FRunState
	{
		TWeakPtr<SGraphPanel> Panel;
		TWeakObjectPtr<UEdGraph> Graph;
		TArray<TWeakObjectPtr<UEdGraphNode>> Seeds;
		bool bWholeGraph = false;
		bool bRestoreView = false;
		FVector2D OldOffset = FVector2D::ZeroVector;
		float OldZoom = 1.f;
		int32 Transaction = INDEX_NONE;
		int32 FramesToWait = 0;
		int32 Passes = 0;
		bool bChanged = false;
		FReport First;
		int32 Reroutes = 0; // reroute nodes the last pass left in the graph
	};
	static constexpr int32 MaxPasses = 3;
	static constexpr int32 SettleFrames = 3;

	TSharedRef<FRunState> State = MakeShared<FRunState>();
	State->Panel = Panel;
	State->Graph = Graph;
	State->Seeds = Seeds;
	State->bWholeGraph = bWholeGraph;

	if (!FMath::IsNearlyEqual(Panel->GetZoomAmount(), 1.f, 0.01f))
	{
		State->bRestoreView = true;
		State->OldOffset = Panel->GetViewOffset();
		State->OldZoom = Panel->GetZoomAmount();
		const FVector2D ViewSize = Panel->GetTickSpaceGeometry().GetLocalSize();
		const FVector2D Centre = State->OldOffset + ViewSize * 0.5 / State->OldZoom;
		Panel->RestoreViewSettings(Centre - ViewSize * 0.5, 1.0f);
		State->FramesToWait = SettleFrames;
	}
	if (GEditor)
	{
		State->Transaction = GEditor->BeginTransaction(bWholeGraph ? LOCTEXT("FormatGraph", "GraphTidyForVinnie: Format Graph") : LOCTEXT("FormatChain", "GraphTidyForVinnie: Format Chain"));
	}

	auto Finish = [](const TSharedRef<FRunState>& Run)
	{
		if (GEditor && Run->Transaction != INDEX_NONE)
		{
			if (Run->bChanged)
			{
				GEditor->EndTransaction();
			}
			else
			{
				GEditor->CancelTransaction(Run->Transaction); // nothing moved: leave no empty undo step
			}
		}
		if (TSharedPtr<SGraphPanel> PinnedPanel = Run->Panel.Pin(); PinnedPanel && Run->bRestoreView)
		{
			PinnedPanel->RestoreViewSettings(Run->OldOffset, Run->OldZoom);
		}
		if (Run->Passes == 0)
		{
			return;
		}
		const FReport& Report = Run->First;
		FText Text = FText::Format(LOCTEXT("Done", "GraphTidyForVinnie: moved {0} nodes in {1} chains"), Report.NodesMoved, Report.Chains);
		if (Report.GettersSplit)
		{
			Text = FText::Format(LOCTEXT("DoneGetters", "{0}, split {1} shared getters"), Text, Report.GettersSplit);
		}
		if (Run->Reroutes)
		{
			Text = FText::Format(LOCTEXT("DoneReroutes", "{0}, {1} reroute nodes"), Text, Run->Reroutes);
		}
		if (Report.NodesPushed)
		{
			Text = FText::Format(LOCTEXT("DonePushed", "{0}, pushed {1} other nodes down to make room"), Text, Report.NodesPushed);
		}
		if (Report.CommentsSkipped)
		{
			Text = FText::Format(LOCTEXT("DoneComments", "{0}. {1} comment boxes held several chains and were left as they were"), Text, Report.CommentsSkipped);
		}
		Notify(Text, true);
	};

	FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([State, Finish](float)
	{
		if (State->FramesToWait-- > 0)
		{
			return true;
		}
		TSharedPtr<SGraphPanel> PinnedPanel = State->Panel.Pin();
		UEdGraph* PinnedGraph = State->Graph.Get();
		if (!PinnedPanel || !PinnedGraph)
		{
			Finish(State);
			return false;
		}

		TArray<UEdGraphNode*> Nodes;
		for (const TWeakObjectPtr<UEdGraphNode>& Seed : State->Seeds)
		{
			if (UEdGraphNode* Node = Seed.Get())
			{
				Nodes.Add(Node);
			}
		}
		const FReport Report = FormatGraph(PinnedGraph, PinnedPanel, State->bWholeGraph ? nullptr : &Nodes);
		if (++State->Passes == 1)
		{
			State->First = Report;
		}
		// Reroutes are rebuilt by every pass, so they do not count as movement that needs another pass.
		const bool bMoved = Report.NodesMoved + Report.NodesPushed + Report.GettersSplit + Report.CommentsRefit > 0;
		State->bChanged |= bMoved || Report.bReroutesChanged;
		State->Reroutes = Report.ReroutesAdded;

		if (bMoved && State->Passes < MaxPasses)
		{
			State->FramesToWait = SettleFrames;
			return true;
		}
		Finish(State);
		return false;
	}));
}
} // namespace GraphTidyForVinnie

#undef LOCTEXT_NAMESPACE
