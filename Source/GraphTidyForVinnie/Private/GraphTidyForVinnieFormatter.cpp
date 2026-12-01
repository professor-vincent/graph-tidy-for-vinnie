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
#include "K2Node_Composite.h"
#include "K2Node_FunctionResult.h"
#include "K2Node_Knot.h"
#include "K2Node_Self.h"
#include "K2Node_VariableGet.h"
#include "MaterialGraph/MaterialGraph.h"
#include "MaterialGraph/MaterialGraphNode.h"
#include "MaterialGraph/MaterialGraphNode_Comment.h"
#include "MaterialGraph/MaterialGraphNode_Root.h"
#include "MaterialGraph/MaterialGraphSchema.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionComment.h"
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

	void SyncMaterial(UEdGraph* Graph);

	bool IsComment(const UEdGraphNode* Node) { return Node->IsA<UEdGraphNode_Comment>(); }
	bool IsKnot(const UEdGraphNode* Node) { return Node->IsA<UK2Node_Knot>(); }

	/** A function's Return node, or a macro's output tunnel. */
	bool IsReturnNode(const UEdGraphNode* Node)
	{
		if (Node->IsA<UK2Node_FunctionResult>())
		{
			return true;
		}
		const UK2Node_Tunnel* Tunnel = Cast<UK2Node_Tunnel>(Node);
		return Tunnel && !Node->IsA<UK2Node_Composite>() && Tunnel->bCanHaveInputs && !Tunnel->bCanHaveOutputs;
	}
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
		FReport Straighten(const TArray<UEdGraphNode*>* Seeds);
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
			TArray<UEdGraphNode_Comment*> Inner;          // comment boxes that sat inside this one
			double Area = 0.0;
		};
		TArray<FCommentInfo> Comments;

		TSet<UEdGraphNode*> Frozen;                       // nodes inside a NoTidy comment: never moved
		TArray<FBox2D> FrozenBoxes;                       // those comment boxes, kept clear when chains are placed
		TArray<UK2Node_Knot*> NewKnots;                   // reroute nodes this run added

		static FBox2D CommentBox(const UEdGraphNode_Comment* Comment)
		{
			const FVector2D Min(Comment->NodePosX, Comment->NodePosY);
			return FBox2D(Min, Min + FVector2D(Comment->NodeWidth, Comment->NodeHeight));
		}

		bool IsNoTidy(const UEdGraphNode_Comment* Comment) const
		{
			return !Settings->NoTidyTag.IsEmpty() && Comment->NodeComment.Contains(Settings->NoTidyTag, ESearchCase::IgnoreCase);
		}

		/** Takes the nodes inside NoTidy comment boxes out of the formatter's reach. */
		void FreezeNoTidy()
		{
			for (UEdGraphNode* Node : Graph->Nodes)
			{
				UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(Node);
				if (!Comment || !IsNoTidy(Comment))
				{
					continue;
				}
				const FBox2D Bounds = CommentBox(Comment);
				FrozenBoxes.Add(Bounds);
				for (UEdGraphNode* Other : Domain)
				{
					if (Bounds.IsInside(NodeBox(Other)))
					{
						Frozen.Add(Other);
					}
				}
			}
			for (UEdGraphNode* Node : Frozen)
			{
				Domain.Remove(Node);
				Original.Remove(Node);
			}
		}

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

		/**
		 * Data node with no exec consumer: a material's output node, an anim graph's Output Pose, or a loose data tree.
		 * The root and everything that feeds it is laid out in columns, right to left. A node's column is its longest
		 * path to the root, so every wire runs forward, even from a node used in several places. Nodes in a column are
		 * right-aligned, lined up with the pin they feed in the nearest column, and stacked so none overlap.
		 */
		FBlock LayoutDataRoot(UEdGraphNode* Root)
		{
			TMap<UEdGraphNode*, int32> Layer;
			Layer.Add(Root, 0);
			const int32 MaxLayer = Domain.Num();
			TArray<UEdGraphNode*> Stack{Root};
			while (Stack.Num())
			{
				UEdGraphNode* Node = Stack.Pop(EAllowShrinking::No);
				const int32 Next = Layer[Node] + 1;
				if (Next > MaxLayer)
				{
					continue; // a cycle: stop climbing
				}
				for (UEdGraphPin* Pin : Node->Pins)
				{
					if (!IsShownPin(Pin) || Pin->Direction != EGPD_Input || IsExecPin(Pin))
					{
						continue;
					}
					for (UEdGraphPin* Link : Pin->LinkedTo)
					{
						UEdGraphNode* Source = Link ? Link->GetOwningNode() : nullptr;
						if (!CanPlace(Source) || IsExecNode(Source) || Source == Root)
						{
							continue;
						}
						int32* Known = Layer.Find(Source);
						if (!Known || *Known < Next)
						{
							Layer.Add(Source, Next);
							Stack.Add(Source);
						}
					}
				}
			}

			TArray<TArray<UEdGraphNode*>> Columns;
			for (const TPair<UEdGraphNode*, int32>& Pair : Layer)
			{
				if (Columns.Num() <= Pair.Value)
				{
					Columns.SetNum(Pair.Value + 1);
				}
				Columns[Pair.Value].Add(Pair.Key);
			}

			FBlock Block;
			auto Put = [this, &Block](UEdGraphNode* Node, const FVector2D& At)
			{
				Placed.Add(Node);
				Pos.Add(Node, At);
				Block.Nodes.Add(Node);
				Block.Box += FBox2D(At, At + Size(Node));
			};
			Put(Root, FVector2D::ZeroVector);

			double LeftEdge = 0.0; // left edge of the column to the right
			for (int32 Column = 1; Column < Columns.Num(); ++Column)
			{
				double Width = 0.0;
				for (UEdGraphNode* Node : Columns[Column])
				{
					Width = FMath::Max(Width, Size(Node).X);
				}
				const double RightEdge = LeftEdge - Settings->DataSpacingX;

				// Where each node wants to be: its output pin on the row of the pin it feeds in the nearest column.
				struct FWant
				{
					UEdGraphNode* Node;
					double Y;
					double Order; // consumer row, then pin order, so equal wishes keep the pin order
				};
				TArray<FWant> Wants;
				for (UEdGraphNode* Node : Columns[Column])
				{
					FWant Want{Node, 0.0, TNumericLimits<double>::Max()};
					int32 Nearest = TNumericLimits<int32>::Max();
					for (UEdGraphPin* Pin : Node->Pins)
					{
						if (!IsShownPin(Pin) || Pin->Direction != EGPD_Output)
						{
							continue;
						}
						for (UEdGraphPin* Link : Pin->LinkedTo)
						{
							UEdGraphNode* Target = Link ? Link->GetOwningNode() : nullptr;
							const int32* TargetLayer = Target ? Layer.Find(Target) : nullptr;
							if (!TargetLayer || *TargetLayer >= Column || !Pos.Contains(Target))
							{
								continue;
							}
							const double Row = Pos[Target].Y + PinY(Target, Link);
							const int32 Gap = Column - *TargetLayer;
							if (Gap < Nearest || (Gap == Nearest && Row < Want.Order))
							{
								Nearest = Gap;
								Want.Y = Row - PinY(Node, Pin);
								Want.Order = Row;
							}
						}
					}
					Wants.Add(Want);
				}
				Algo::StableSort(Wants, [](const FWant& A, const FWant& B) { return A.Order != B.Order ? A.Order < B.Order : A.Y < B.Y; });

				bool bAny = false;
				double Bottom = 0.0;
				for (const FWant& Want : Wants)
				{
					const double Y = bAny ? FMath::Max(Want.Y, Bottom + Settings->DataSpacingY) : Want.Y;
					Put(Want.Node, FVector2D(RightEdge - Size(Want.Node).X, Y));
					Bottom = Y + Size(Want.Node).Y;
					bAny = true;
				}
				LeftEdge = RightEdge - Width;
			}
			return Block;
		}

		bool HasLinkedInput(const UEdGraphNode* Node) const
		{
			for (const UEdGraphPin* Pin : Node->Pins)
			{
				if (IsShownPin(Pin) && Pin->Direction == EGPD_Input && Pin->LinkedTo.Num())
				{
					return true;
				}
			}
			return false;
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
			if (Data.Box.bIsValid)
			{
				double LaneTop = -TNumericLimits<double>::Max();
				if (Settings->bDataBelowExecLine)
				{
					const float WireY = ExecWireY(Node);
					LaneTop = WireY >= 0.f ? WireY + Settings->DataLevelOffsetY : LaneTop;
				}
				if (const double* Reserved = ReservedTop.Find(Node))
				{
					LaneTop = FMath::Max(LaneTop, *Reserved); // keep clear the rows of wires that pass over this column
				}
				if (Data.Box.Min.Y < LaneTop)
				{
					Translate(Data, FVector2D(0.0, LaneTop - Data.Box.Min.Y));
				}
				DataOf.Add(Node, Data.Nodes);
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

		TMap<UEdGraphNode*, TArray<UEdGraphNode*>> DataOf; // exec node -> the data nodes placed in front of it
		TMap<UEdGraphNode*, double> ReservedTop;           // exec node -> lowest top for its data block, from its own top

		FBox2D RelativeBody(UEdGraphNode* Node)
		{
			return FBox2D(Pos[Node], Pos[Node] + Size(Node) - FVector2D(Settings->NodeMargin, Settings->NodeMargin * 0.5));
		}

		/**
		 * Wire rows. A data wire that runs from one node of the chain past a column of data nodes to a later node should
		 * stay on its source pin's row, so it can leave the pin straight. Counts the connected pins whose wires pass over
		 * each data block and asks for that block to sit below all of their rows (RerouteLaneSpacing clear). Rows that
		 * an exec node blocks anyway are not reserved: exec nodes stay on their exec line. Returns true if a block has
		 * to move, so the chain is laid out again.
		 */
		bool ReserveWireRows(const FBlock& Block)
		{
			if (!CanReroute())
			{
				return false;
			}
			struct FRow
			{
				double Y;
				double X0;
				double X1;
				UEdGraphNode* Source;
				UEdGraphNode* Target;
			};
			const TSet<UEdGraphNode*> InBlock(Block.Nodes);
			const double Clear = Settings->RerouteLaneSpacing;
			TArray<FRow> Rows;
			for (UEdGraphNode* Source : Block.Nodes)
			{
				for (UEdGraphPin* Pin : Source->Pins)
				{
					if (!IsShownPin(Pin) || Pin->Direction != EGPD_Output || IsExecPin(Pin))
					{
						continue;
					}
					for (UEdGraphPin* Link : Pin->LinkedTo)
					{
						UEdGraphNode* Target = Link ? Link->GetOwningNode() : nullptr;
						if (!Target || Target == Source || !InBlock.Contains(Target))
						{
							continue;
						}
						const double Y = Pos[Source].Y + PinY(Source, Pin);
						const double X0 = RelativeBody(Source).Max.X;
						const double X1 = Pos[Target].X - Settings->RerouteOffsetX;
						if (X1 - X0 < 16.0)
						{
							continue;
						}
						bool bBlocked = false;
						for (UEdGraphNode* Other : Block.Nodes)
						{
							if (Other != Source && Other != Target && IsExecNode(Other))
							{
								const FBox2D Box = RelativeBody(Other);
								bBlocked |= Box.Min.Y < Y && Box.Max.Y > Y && Box.Max.X > X0 && Box.Min.X < X1;
							}
						}
						if (!bBlocked)
						{
							Rows.Add({Y, X0, X1, Source, Target});
						}
					}
				}
			}
			Rows.Sort([](const FRow& A, const FRow& B) { return A.Y < B.Y; });

			bool bChanged = false;
			for (const TPair<UEdGraphNode*, TArray<UEdGraphNode*>>& Pair : DataOf)
			{
				UEdGraphNode* Owner = Pair.Key;
				if (!InBlock.Contains(Owner) || Pair.Value.IsEmpty())
				{
					continue;
				}
				const TSet<UEdGraphNode*> InData(Pair.Value);
				FBox2D Data(ForceInit);
				for (UEdGraphNode* Node : Pair.Value)
				{
					Data += RelativeBody(Node);
				}
				const double Height = Data.GetSize().Y;
				double Top = Data.Min.Y;
				for (bool bMoved = true; bMoved;)
				{
					bMoved = false;
					for (const FRow& Row : Rows)
					{
						if (Row.Target == Owner || InData.Contains(Row.Source) || InData.Contains(Row.Target))
						{
							continue; // wires into this block or its owner end here: they are not passing over
						}
						if (Row.X0 < Data.Min.X && Row.X1 > Data.Max.X && Row.Y > Top - Clear && Row.Y < Top + Height + Clear)
						{
							Top = Row.Y + Clear;
							bMoved = true;
						}
					}
				}
				if (Top > Data.Min.Y + 0.5)
				{
					double& Reserved = ReservedTop.FindOrAdd(Owner, -TNumericLimits<double>::Max());
					Reserved = FMath::Max(Reserved, Top - Pos[Owner].Y);
					bChanged = true;
				}
			}
			return bChanged;
		}

		/**
		 * Functions and macros: every Return node of the chain (with the data nodes in front of it) moves right to the
		 * column of the rightmost one, so all exits read as one column. A Return node is the end of its branch, so its
		 * rows to the right are its own and the move cannot hit another node.
		 */
		void AlignReturnNodes(FBlock& Block)
		{
			TArray<UEdGraphNode*> Returns;
			double Column = -TNumericLimits<double>::Max();
			for (UEdGraphNode* Node : Block.Nodes)
			{
				if (IsReturnNode(Node) && SubtreeOf.Contains(Node))
				{
					Returns.Add(Node);
					Column = FMath::Max(Column, Pos[Node].X);
				}
			}
			if (Returns.Num() < 2)
			{
				return;
			}
			for (UEdGraphNode* Node : Returns)
			{
				const double Delta = Column - Pos[Node].X;
				if (Delta > 0.5)
				{
					for (UEdGraphNode* Member : SubtreeOf[Node])
					{
						Pos[Member].X += Delta;
					}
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
			for (int32 Pass = 0;; ++Pass)
			{
				FBlock Block = LayoutExec(Start);
				if (Settings->bMergeAwarePlacement)
				{
					FixMerges(Block);
				}
				if (Settings->bAlignReturnNodes)
				{
					AlignReturnNodes(Block);
				}
				if (Pass == 3 || !ReserveWireRows(Block))
				{
					return Block;
				}
				for (UEdGraphNode* Node : Block.Nodes) // lay the chain out again with the reserved rows
				{
					Placed.Remove(Node);
					Pos.Remove(Node);
					SubtreeOf.Remove(Node);
					DataOf.Remove(Node);
				}
			}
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
				if (!Comment || IsNoTidy(Comment))
				{
					continue; // a NoTidy box is never changed
				}
				const FBox2D Bounds = CommentBox(Comment);
				FCommentInfo Info;
				Info.Comment = Comment;
				Info.Area = Bounds.GetArea();
				for (UEdGraphNode* Other : Domain)
				{
					if (Bounds.IsInside(NodeBox(Other)))
					{
						Info.Inside.Add(Other);
					}
				}
				for (UEdGraphNode* Other : Graph->Nodes)
				{
					UEdGraphNode_Comment* InnerComment = Cast<UEdGraphNode_Comment>(Other);
					if (InnerComment && InnerComment != Comment && Bounds.IsInside(CommentBox(InnerComment)))
					{
						Info.Inner.Add(InnerComment);
					}
				}
				if (Info.Inside.Num())
				{
					Comments.Add(MoveTemp(Info));
				}
			}
			// Inner boxes are fitted first, so an outer box can grow around their new size.
			Algo::StableSort(Comments, [](const FCommentInfo& A, const FCommentInfo& B) { return A.Area < B.Area; });
		}

		/** The outermost comment box that held Node before formatting, if any. */
		UEdGraphNode_Comment* OuterCommentOf(UEdGraphNode* Node) const
		{
			const FCommentInfo* Best = nullptr;
			for (const FCommentInfo& Info : Comments)
			{
				if (Info.Inside.Contains(Node) && (!Best || Info.Area > Best->Area))
				{
					Best = &Info;
				}
			}
			return Best ? Best->Comment : nullptr;
		}

		/** The node a reroute's wire comes from, past any other reroutes. */
		static UEdGraphNode* KnotSource(UK2Node_Knot* Knot)
		{
			for (int32 Depth = 0; Knot && Depth < 64; ++Depth)
			{
				const UEdGraphPin* In = Knot->GetInputPin();
				UEdGraphNode* Source = In && In->LinkedTo.Num() && In->LinkedTo[0] ? In->LinkedTo[0]->GetOwningNode() : nullptr;
				UK2Node_Knot* Next = Cast<UK2Node_Knot>(Source);
				if (!Next)
				{
					return Source;
				}
				Knot = Next;
			}
			return nullptr;
		}

		/** The nodes a reroute's wire goes to, past any other reroutes. */
		static void KnotTargets(UK2Node_Knot* Knot, TArray<UEdGraphNode*>& Out, int32 Depth = 0)
		{
			const UEdGraphPin* OutPin = Knot ? Knot->GetOutputPin() : nullptr;
			if (!OutPin || Depth > 64)
			{
				return;
			}
			for (const UEdGraphPin* Link : OutPin->LinkedTo)
			{
				UEdGraphNode* Target = Link ? Link->GetOwningNode() : nullptr;
				if (UK2Node_Knot* Next = Cast<UK2Node_Knot>(Target))
				{
					KnotTargets(Next, Out, Depth + 1);
				}
				else if (Target)
				{
					Out.Add(Target);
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

			TSet<UEdGraphNode_Comment*> Changed;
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
				for (UEdGraphNode_Comment* InnerComment : Info.Inner)
				{
					bTouched |= Changed.Contains(InnerComment);
				}
				if (!bTouched || (Chains.Num() == 1 && Chains.Contains(PushedKey)))
				{
					continue; // a box around pushed nodes only was moved with them in PushAside
				}

				// Wrap the nodes the box held. A box that held a chain's first node, and is the only box on that chain,
				// labels the whole chain: wrap all of it, not only the nodes it happened to cover before.
				TSet<UEdGraphNode*> Wrap;
				for (UEdGraphNode* Node : Info.Inside)
				{
					Wrap.Add(Node);
				}
				for (int32 Chain : Chains)
				{
					if (Settings->bCommentFollowsChain && ChainMembers.IsValidIndex(Chain) && Info.Inside.Contains(ChainMembers[Chain][0])
						&& CommentsPerChain.FindRef(Chain) == 1)
					{
						Wrap.Append(ChainMembers[Chain]);
					}
				}
				// Reroute nodes on wires between wrapped nodes belong inside too.
				for (UK2Node_Knot* Knot : NewKnots)
				{
					if (Wrap.Contains(Knot) || !Wrap.Contains(KnotSource(Knot)))
					{
						continue;
					}
					TArray<UEdGraphNode*> Targets;
					KnotTargets(Knot, Targets);
					if (Targets.ContainsByPredicate([&Wrap](UEdGraphNode* Target) { return Wrap.Contains(Target); }))
					{
						Wrap.Add(Knot);
					}
				}

				FBox2D Union(ForceInit);
				for (UEdGraphNode* Node : Wrap)
				{
					Union += FBox2D(FVector2D(Node->NodePosX, Node->NodePosY), FVector2D(Node->NodePosX, Node->NodePosY) + Size(Node));
				}
				const double Pad = Settings->CommentPadding;
				const double Title = Info.Comment->FontSize + 26.0;
				FBox2D NewBox(FVector2D(Union.Min.X - Pad, Union.Min.Y - Pad - Title), FVector2D(Union.Max.X + Pad, Union.Max.Y + Pad));
				for (UEdGraphNode_Comment* InnerComment : Info.Inner)
				{
					NewBox += CommentBox(InnerComment).ExpandBy(Pad * 0.5);
				}

				// A box that held several chains must not take in nodes it did not hold.
				if (Chains.Num() > 1)
				{
					const FBox2D Inner = NewBox.ExpandBy(-1.0);
					bool bForeign = false;
					for (UEdGraphNode* Node : Graph->Nodes)
					{
						if (Node && !IsComment(Node) && !Wrap.Contains(Node) && Inner.Intersect(FBox2D(FVector2D(Node->NodePosX, Node->NodePosY), FVector2D(Node->NodePosX, Node->NodePosY) + Size(Node))))
						{
							bForeign = true;
							break;
						}
					}
					if (bForeign)
					{
						++Report.CommentsSkipped;
						continue;
					}
				}

				UEdGraphNode_Comment* Comment = Info.Comment;
				const int32 X = FMath::RoundToInt(NewBox.Min.X);
				const int32 Y = FMath::RoundToInt(NewBox.Min.Y);
				const int32 W = FMath::RoundToInt(NewBox.GetSize().X);
				const int32 H = FMath::RoundToInt(NewBox.GetSize().Y);
				if (Comment->NodePosX == X && Comment->NodePosY == Y && Comment->NodeWidth == W && Comment->NodeHeight == H)
				{
					continue;
				}
				Comment->Modify();
				Comment->NodePosX = X;
				Comment->NodePosY = Y;
				Comment->NodeWidth = W;
				Comment->NodeHeight = H;
				Changed.Add(Comment);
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

		struct FObstacle
		{
			FBox2D Box;
			const UEdGraphPin* From = nullptr; // reroute nodes: the output pin they belong to
			bool bKnot = false;
		};
		struct FLane
		{
			double Y;
			double X0;
			double X1;
			const UEdGraphPin* From;
		};
		struct FRoute
		{
			UEdGraphPin* From;
			UEdGraphPin* To;
			FVector2D Src;
			FVector2D Dst;
			bool bBackward;
		};
		TArray<FObstacle> Obstacles;
		TArray<FLane> Lanes;
		TMap<TPair<const UEdGraphPin*, int32>, UK2Node_Knot*> FirstKnots; // shared first reroute per output pin and lane

		bool PathFree(const TArray<FVector2D>& Points, const UEdGraphPin* From) const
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
		}

		/** Room for a reroute node: its full 42x24 spacer clear of nodes, its dot clear of other reroute nodes. */
		bool KnotFree(const FVector2D& Centre, const UEdGraphPin* From) const
		{
			const FVector2D Half(KnotWidth * 0.5 + 4.0, KnotHeight * 0.5 + 4.0);
			const FBox2D Spacer(Centre - Half, Centre + Half);
			const FBox2D Dot(Centre - FVector2D(7.0), Centre + FVector2D(7.0));
			for (const FObstacle& Obstacle : Obstacles)
			{
				if ((!Obstacle.From || Obstacle.From != From) && (Obstacle.bKnot ? Dot : Spacer).Intersect(Obstacle.Box))
				{
					return false;
				}
			}
			return true;
		}

		UK2Node_Knot* AddKnot(const FVector2D& Centre, const FRoute& Route, TArray<UK2Node_Knot*>& Added)
		{
			UK2Node_Knot* Knot = MakeKnot(Centre);
			Added.Add(Knot);
			Obstacles.Add({FBox2D(Centre - FVector2D(6.0), Centre + FVector2D(6.0)), Route.From, true});
			const int32* Chain = ChainOf.Find(Route.From->GetOwningNode());
			Chain = Chain ? Chain : ChainOf.Find(Route.To->GetOwningNode());
			if (Chain && ChainMembers.IsValidIndex(*Chain))
			{
				ChainOf.Add(Knot, *Chain);
				ChainMembers[*Chain].Add(Knot);
			}
			return Knot;
		}

		/**
		 * Routes wires that leave one output pin along one shared horizontal lane, so they read as one wire that splits:
		 * source pin, a reroute node RerouteOffsetX right of it (unless the lane is the source pin's own row), along the
		 * lane, then for each target a reroute node RerouteOffsetX left of its pin. The lane is the free height nearest
		 * to the pins, the source pin's row first. A single wire may also run backward: it then always gets both reroute
		 * nodes and the lane passes above or below both ends. Returns false, and changes nothing, if no lane is free.
		 */
		bool TryRoute(TArray<FRoute>& Routes, TArray<UK2Node_Knot*>& Added)
		{
			Routes.Sort([](const FRoute& A, const FRoute& B) { return A.Dst.X < B.Dst.X; });
			UEdGraphPin* From = Routes[0].From;
			const FVector2D Src = Routes[0].Src;
			const bool bSingle = Routes.Num() == 1;
			const bool bBackward = bSingle && Routes[0].bBackward;
			const double Gap = Settings->RerouteOffsetX;
			const double Clear = Settings->RerouteLaneSpacing;

			double XMin = Src.X;
			double XMax = Src.X;
			TArray<double> Candidates{Src.Y};
			for (const FRoute& Route : Routes)
			{
				XMin = FMath::Min(XMin, Route.Dst.X);
				XMax = FMath::Max(XMax, Route.Dst.X);
				Candidates.Add(Route.Dst.Y);
			}
			XMin -= Gap + KnotWidth;
			XMax += Gap + KnotWidth;
			for (const FObstacle& Obstacle : Obstacles)
			{
				if (Obstacle.Box.Max.X > XMin && Obstacle.Box.Min.X < XMax)
				{
					const double Room = Obstacle.bKnot ? Clear : Clear + KnotHeight * 0.5;
					Candidates.Add(Obstacle.Box.Min.Y - Room);
					Candidates.Add(Obstacle.Box.Max.Y + Room);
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
			auto Cost = [&Routes, &Src](double Y)
			{
				double Total = 0.5 * FMath::Abs(Y - Src.Y); // a lane on the source row is cheapest: the wire leaves straight
				for (const FRoute& Route : Routes)
				{
					Total += FMath::Abs(Y - Route.Dst.Y);
				}
				return Total;
			};
			Algo::StableSort(Candidates, [&Cost](double A, double B)
			{
				const double CostA = Cost(A);
				const double CostB = Cost(B);
				return CostA != CostB ? CostA < CostB : A > B; // ties: below, where the data level is
			});

			for (const double Y : Candidates)
			{
				const bool bK1 = bBackward || FMath::Abs(Y - Src.Y) > 0.5;
				FVector2D K1(Src.X + Gap, Y);
				TArray<bool> HasK2;
				TArray<FVector2D> K2s;
				TArray<TArray<FVector2D>> Paths;
				bool bOk = true;
				for (const FRoute& Route : Routes)
				{
					bool bK2 = bBackward || FMath::Abs(Y - Route.Dst.Y) > 0.5;
					const FVector2D K2(Route.Dst.X - Gap, Y);
					if (!bK1 && !bK2)
					{
						bOk = false; // the straight wire, already known to need a route
						break;
					}
					if (!bBackward && bK1 && bK2 && K2.X - K1.X < KnotWidth + 8.0)
					{
						if (!bSingle)
						{
							bOk = false;
							break;
						}
						K1 = FVector2D((Src.X + Route.Dst.X) * 0.5, Y); // no room for two: one reroute halfway
						bK2 = false;
					}
					HasK2.Add(bK2);
					K2s.Add(K2);
				}
				if (!bOk)
				{
					continue;
				}

				double LaneX0 = bK1 ? K1.X : Src.X;
				double LaneX1 = LaneX0;
				for (int32 Index = 0; Index < Routes.Num(); ++Index)
				{
					TArray<FVector2D>& Path = Paths.AddDefaulted_GetRef();
					Path.Add(Src);
					if (bK1)
					{
						Path.Add(K1);
					}
					if (HasK2[Index])
					{
						Path.Add(K2s[Index]);
					}
					Path.Add(Routes[Index].Dst);
					const double End = HasK2[Index] ? K2s[Index].X : Routes[Index].Dst.X;
					LaneX0 = FMath::Min(LaneX0, End);
					LaneX1 = FMath::Max(LaneX1, End);
				}

				for (const FLane& Lane : Lanes)
				{
					if (Lane.From != From && FMath::Abs(Lane.Y - Y) < Clear - 0.5 && Lane.X1 > LaneX0 && Lane.X0 < LaneX1)
					{
						bOk = false;
						break;
					}
				}
				const TPair<const UEdGraphPin*, int32> FirstKey(From, FMath::RoundToInt(Y));
				UK2Node_Knot* Shared = bK1 ? FirstKnots.FindRef(FirstKey) : nullptr;
				bOk = bOk && (!bK1 || Shared || KnotFree(K1, From));
				for (int32 Index = 0; bOk && Index < Routes.Num(); ++Index)
				{
					bOk = (!HasK2[Index] || KnotFree(K2s[Index], From)) && PathFree(Paths[Index], From);
				}
				if (!bOk)
				{
					continue;
				}

				UEdGraphPin* Previous = From;
				if (bK1)
				{
					if (!Shared)
					{
						Shared = AddKnot(K1, Routes[0], Added);
						FirstKnots.Add(FirstKey, Shared);
						From->GetOwningNode()->Modify();
						From->MakeLinkTo(Shared->GetInputPin());
					}
					Previous = Shared->GetOutputPin();
				}
				TMap<int32, UK2Node_Knot*> KnotAtX; // two pins of one node share the reroute in front of them
				for (int32 Index = 0; Index < Routes.Num(); ++Index)
				{
					const FRoute& Route = Routes[Index];
					From->GetOwningNode()->Modify();
					Route.To->GetOwningNode()->Modify();
					From->BreakLinkTo(Route.To);
					UEdGraphPin* Feed = Previous;
					if (HasK2[Index])
					{
						const int32 Key = FMath::RoundToInt(K2s[Index].X);
						UK2Node_Knot* Knot = KnotAtX.FindRef(Key);
						if (!Knot)
						{
							Knot = AddKnot(K2s[Index], Route, Added);
							KnotAtX.Add(Key, Knot);
							Previous->MakeLinkTo(Knot->GetInputPin());
							Previous = Knot->GetOutputPin(); // the lane goes on from here to the next target
						}
						Feed = Knot->GetOutputPin();
					}
					Feed->MakeLinkTo(Route.To);
				}
				Lanes.Add({Y, LaneX0, LaneX1, From});
				return true;
			}
			return false;
		}

		/**
		 * Wires that need a route: backward, through a node, or (Straighten Long Wires) long and not level. Wires from one
		 * output pin are routed together on one lane when they all run forward, else one by one. Pins whose wires are
		 * shortest go first, so they get the nearest lanes.
		 */
		void AddReroutes(TArray<UK2Node_Knot*>& Added)
		{
			Obstacles.Reset();
			Lanes.Reset();
			FirstKnots.Reset();
			for (UEdGraphNode* Node : Domain)
			{
				Obstacles.Add({BodyBox(Node).ExpandBy(-2.0), nullptr, false});
			}
			for (UEdGraphNode* Node : Frozen)
			{
				Obstacles.Add({BodyBox(Node).ExpandBy(-2.0), nullptr, IsKnot(Node)});
			}

			TArray<FRoute> Routes;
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
						FRoute Route{Pin, Link, PinPoint(Pin), PinPoint(Link), false};
						Route.bBackward = Route.Dst.X - Route.Src.X < 16.0;
						const bool bLong = Settings->bStraightenLongWires && Route.Dst.X - Route.Src.X > Settings->LongWireLength
							&& FMath::Abs(Route.Dst.Y - Route.Src.Y) > 2.0;
						if (Route.bBackward || bLong || !PathFree({Route.Src, Route.Dst}, nullptr))
						{
							Routes.Add(Route);
						}
					}
				}
			}
			Algo::StableSort(Routes, [](const FRoute& A, const FRoute& B)
			{
				return FMath::Abs(A.Dst.X - A.Src.X) + FMath::Abs(A.Dst.Y - A.Src.Y) < FMath::Abs(B.Dst.X - B.Src.X) + FMath::Abs(B.Dst.Y - B.Src.Y);
			});

			TArray<TArray<FRoute>> Groups;
			TMap<UEdGraphPin*, int32> GroupOf;
			for (const FRoute& Route : Routes)
			{
				if (const int32* Index = GroupOf.Find(Route.From))
				{
					Groups[*Index].Add(Route);
				}
				else
				{
					GroupOf.Add(Route.From, Groups.Num());
					Groups.Add({Route});
				}
			}
			for (TArray<FRoute>& Group : Groups)
			{
				const bool bAllForward = !Group.ContainsByPredicate([](const FRoute& Route) { return Route.bBackward; });
				if (Group.Num() > 1 && bAllForward && TryRoute(Group, Added))
				{
					continue;
				}
				for (const FRoute& Route : Group)
				{
					TArray<FRoute> One{Route};
					TryRoute(One, Added);
				}
			}

			for (UK2Node_Knot* Knot : Added)
			{
				Knot->PostReconstructNode(); // takes the type of the wire it sits on
			}
		}

		/**
		 * Snap To Grid: each chain moves as one, so its first node's top-left corner lands on the grid (relative heights,
		 * and so straight wires, are kept). Then every node's left edge is rounded to the grid.
		 */
		void SnapToGrid()
		{
			const double Grid = FMath::Max(1u, SNodePanel::GetSnapGridSize());
			auto Snap = [Grid](double Value) { return FMath::RoundToDouble(Value / Grid) * Grid; };
			for (const TArray<UEdGraphNode*>& Members : ChainMembers)
			{
				const FVector2D* First = Members.Num() ? Pos.Find(Members[0]) : nullptr;
				if (!First)
				{
					continue;
				}
				const double DeltaY = Snap(First->Y) - First->Y;
				for (UEdGraphNode* Node : Members)
				{
					if (FVector2D* At = Pos.Find(Node))
					{
						At->Y += DeltaY;
					}
				}
			}
			for (TPair<UEdGraphNode*, FVector2D>& Pair : Pos)
			{
				if (!Pushed.Contains(Pair.Key))
				{
					Pair.Value.X = Snap(Pair.Value.X);
				}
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
		FreezeNoTidy();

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
					// Keep clear of NoTidy boxes: move below any the chain would land on.
					for (int32 Guard = 0; Guard < 1000; ++Guard)
					{
						const FBox2D Target = Block.Box.ExpandBy(FVector2D(Settings->DataSpacingX, Settings->ChainSpacingY) * 0.5);
						const FBox2D* Hit = FrozenBoxes.FindByPredicate([&Target](const FBox2D& Box) { return Box.Intersect(Target); });
						if (!Hit)
						{
							break;
						}
						Translate(Block, FVector2D(0.0, Hit->Max.Y + Settings->ChainSpacingY - Block.Box.Min.Y));
					}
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
			// Lay every chain out first, then place them: in one column, or (Pack Chains) in several columns of about
			// equal height, so the graph ends up roughly PackAspectRatio times as wide as it is tall. Chains keep their
			// old order: down the first column, then down the next.
			TArray<TPair<FBlock, double>> Blocks;
			auto Stack = [&Blocks](FBlock Block, double Gap)
			{
				Blocks.Emplace(MoveTemp(Block), Gap);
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
			for (const bool bTreesFirst : {true, false}) // data trees with no exec consumer (a material, an anim graph), then loose nodes
			{
				for (UEdGraphNode* Node : ByPosition)
				{
					if (!Placed.Contains(Node) && !FeedsUnplaced(Node) && (!bTreesFirst || HasLinkedInput(Node)))
					{
						Stack(LayoutDataRoot(Node), bTreesFirst ? Settings->ChainSpacingY : Settings->BranchSpacingY);
					}
				}
			}
			for (UEdGraphNode* Node : ByPosition)
			{
				if (!Placed.Contains(Node))
				{
					Stack(LayoutDataRoot(Node), Settings->BranchSpacingY);
				}
			}

			// Chains that sat in one comment box stay together, stacked in their old order, so the box can wrap them all.
			// A group is placed as one piece and never split over two columns.
			struct FGroup
			{
				TArray<int32> Members;   // indices into Blocks
				FBox2D Box = FBox2D(ForceInit);
				double Gap = 0.0;
			};
			TArray<FGroup> Groups;
			TMap<UEdGraphNode_Comment*, int32> GroupOfComment;
			for (int32 Index = 0; Index < Blocks.Num(); ++Index)
			{
				const FBlock& Block = Blocks[Index].Key;
				UEdGraphNode_Comment* Comment = Block.Nodes.Num() ? OuterCommentOf(Block.Nodes[0]) : nullptr;
				int32* Existing = Comment ? GroupOfComment.Find(Comment) : nullptr;
				FGroup& Group = Existing ? Groups[*Existing] : Groups.AddDefaulted_GetRef();
				if (Comment && !Existing)
				{
					GroupOfComment.Add(Comment, Groups.Num() - 1);
				}
				Group.Members.Add(Index);
			}
			for (FGroup& Group : Groups)
			{
				double Cursor = 0.0;
				for (int32 Index : Group.Members)
				{
					FBlock& Block = Blocks[Index].Key;
					Translate(Block, FVector2D(-Block.Box.Min.X, Cursor - Block.Box.Min.Y));
					Cursor = Block.Box.Max.Y + Blocks[Index].Value;
					Group.Box += Block.Box;
					Group.Gap = Blocks[Index].Value;
				}
			}

			double Area = 0.0;
			double Tallest = 0.0;
			for (const FGroup& Group : Groups)
			{
				const FVector2D GroupSize = Group.Box.GetSize();
				Area += (GroupSize.X + Settings->ChainSpacingX) * (GroupSize.Y + Group.Gap);
				Tallest = FMath::Max(Tallest, GroupSize.Y);
			}
			const double ColumnHeight = Settings->bPackChains
				? FMath::Max(Tallest, FMath::Sqrt(Area / FMath::Max(0.1, static_cast<double>(Settings->PackAspectRatio))))
				: TNumericLimits<double>::Max();
			double Left = Min.X;
			double Cursor = Min.Y;
			double ColumnWidth = 0.0;
			for (FGroup& Group : Groups)
			{
				const FVector2D GroupSize = Group.Box.GetSize();
				// Find a spot in the column that keeps clear of NoTidy boxes; start a new column when it runs out.
				for (int32 Guard = 0; Guard < 1000; ++Guard)
				{
					if (Cursor > Min.Y && Cursor + GroupSize.Y > Min.Y + ColumnHeight)
					{
						Left += ColumnWidth + Settings->ChainSpacingX;
						Cursor = Min.Y;
						ColumnWidth = 0.0;
					}
					const FBox2D Target = FBox2D(FVector2D(Left, Cursor), FVector2D(Left, Cursor) + GroupSize).ExpandBy(FVector2D(Settings->ChainSpacingX, Settings->ChainSpacingY) * 0.5);
					const FBox2D* Hit = FrozenBoxes.FindByPredicate([&Target](const FBox2D& Box) { return Box.Intersect(Target); });
					if (!Hit)
					{
						break;
					}
					Cursor = Hit->Max.Y + Settings->ChainSpacingY;
					ColumnWidth = FMath::Max(ColumnWidth, Hit->Max.X - Left);
				}
				const FVector2D Delta(Left - Group.Box.Min.X, Cursor - Group.Box.Min.Y);
				for (int32 Index : Group.Members)
				{
					Translate(Blocks[Index].Key, Delta);
					Assign(Blocks[Index].Key);
				}
				Cursor += GroupSize.Y + Group.Gap;
				ColumnWidth = FMath::Max(ColumnWidth, GroupSize.X);
			}
		}

		if (Settings->bSnapToGrid)
		{
			SnapToGrid();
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
			NewKnots = Added;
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
				SyncMaterial(Graph);
			}
		}

		Report.Overlaps = CountOverlaps();
		Report.EstimatedSizes = Estimated;
		return Report;
	}

	FReport FFormatter::Straighten(const TArray<UEdGraphNode*>* Seeds)
	{
		FReport Report;
		FreezeNoTidy();

		TSet<UEdGraphNode*> Scope;
		if (Seeds)
		{
			for (UEdGraphNode* Seed : *Seeds)
			{
				if (Seed && Domain.Contains(Seed))
				{
					CollectChain(FindChainStart(Seed), Scope);
				}
			}
		}
		else
		{
			Scope = Domain;
		}
		TArray<UEdGraphNode*> ExecNodes;
		TArray<UEdGraphNode*> DataNodes;
		for (UEdGraphNode* Node : Scope)
		{
			if (!IsKnot(Node)) // reroute nodes sit on their lanes
			{
				(IsExecNode(Node) ? ExecNodes : DataNodes).Add(Node);
			}
		}
		if (ExecNodes.IsEmpty() && DataNodes.IsEmpty())
		{
			return Report;
		}

		const bool bOuterTransaction = GEditor && GEditor->IsTransactionActive();
		FScopedTransaction Transaction(LOCTEXT("Straighten", "GraphTidyForVinnie: Straighten"));
		Graph->Modify();
		if (Settings->bRefitComments)
		{
			CaptureComments();
		}

		auto BoxAt = [this](UEdGraphNode* Node, double Y)
		{
			const FVector2D At(Node->NodePosX, Y);
			return FBox2D(At, At + Size(Node) - FVector2D(Settings->NodeMargin, Settings->NodeMargin * 0.5));
		};
		// Moves Node so Pin lines up with Other (a pin on another node), unless it would land on a node.
		auto Level = [this, &Report, &BoxAt](UEdGraphNode* Node, UEdGraphPin* Pin, UEdGraphPin* Other)
		{
			UEdGraphNode* OtherNode = Other->GetOwningNode();
			const int32 Y = FMath::RoundToInt(OtherNode->NodePosY + PinY(OtherNode, Other) - PinY(Node, Pin));
			if (Y == Node->NodePosY)
			{
				return;
			}
			const FBox2D Box = BoxAt(Node, Y).ExpandBy(-1.0);
			for (UEdGraphNode* Any : Graph->Nodes)
			{
				if (Any && Any != Node && !IsComment(Any) && Box.Intersect(BoxAt(Any, Any->NodePosY)))
				{
					return;
				}
			}
			Node->Modify();
			Node->NodePosY = Y;
			Moved.Add(Node);
			++Report.NodesMoved;
		};

		// Exec nodes left to right, each after the node its exec wire comes from.
		ExecNodes.Sort([](const UEdGraphNode& A, const UEdGraphNode& B) { return A.NodePosX < B.NodePosX; });
		for (UEdGraphNode* Node : ExecNodes)
		{
			for (UEdGraphPin* Pin : Node->Pins)
			{
				if (!IsShownPin(Pin) || Pin->Direction != EGPD_Input || !IsExecPin(Pin) || Pin->LinkedTo.IsEmpty())
				{
					continue;
				}
				UEdGraphPin* const* From = Pin->LinkedTo.FindByPredicate([this, Node](UEdGraphPin* Link)
				{
					UEdGraphNode* Source = Link ? Link->GetOwningNode() : nullptr;
					return Source && Source != Node && Source->NodePosX + Size(Source).X - Settings->NodeMargin <= Node->NodePosX;
				});
				if (From)
				{
					Level(Node, Pin, *From);
				}
				break; // only the first wired exec input
			}
		}
		// Data nodes right to left, each after the node it feeds.
		DataNodes.Sort([](const UEdGraphNode& A, const UEdGraphNode& B) { return A.NodePosX > B.NodePosX; });
		for (UEdGraphNode* Node : DataNodes)
		{
			for (UEdGraphPin* Pin : Node->Pins)
			{
				if (!IsShownPin(Pin) || Pin->Direction != EGPD_Output || Pin->LinkedTo.IsEmpty())
				{
					continue;
				}
				UEdGraphPin* const* To = Pin->LinkedTo.FindByPredicate([this, Node](UEdGraphPin* Link)
				{
					UEdGraphNode* Target = Link ? Link->GetOwningNode() : nullptr;
					return Target && Target != Node && Node->NodePosX + Size(Node).X - Settings->NodeMargin <= Target->NodePosX;
				});
				if (To)
				{
					Level(Node, Pin, *To);
				}
				break; // only the first wired output
			}
		}

		if (Settings->bRefitComments)
		{
			RefitComments(Report);
		}
		if (Report.NodesMoved == 0 && Report.CommentsRefit == 0)
		{
			if (!bOuterTransaction)
			{
				Transaction.Cancel();
			}
		}
		else
		{
			if (Report.CommentsRefit > 0)
			{
				Graph->NotifyGraphChanged();
			}
			if (UBlueprint* Blueprint = FBlueprintEditorUtils::FindBlueprintForGraph(Graph))
			{
				FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
			}
			else
			{
				Graph->MarkPackageDirty();
				SyncMaterial(Graph);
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

	/**
	 * A material graph's nodes are views of the material's expressions, which keep their own editor position and are
	 * what gets saved. Copy the new node positions (and comment boxes) to them, and mark the material editor dirty.
	 */
	void SyncMaterial(UEdGraph* Graph)
	{
		UMaterialGraph* MaterialGraph = Cast<UMaterialGraph>(Graph);
		if (!MaterialGraph)
		{
			return;
		}
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			if (UMaterialGraphNode* ExpressionNode = Cast<UMaterialGraphNode>(Node))
			{
				UMaterialExpression* Expression = ExpressionNode->MaterialExpression;
				if (Expression && (Expression->MaterialExpressionEditorX != Node->NodePosX || Expression->MaterialExpressionEditorY != Node->NodePosY))
				{
					Expression->Modify(false);
					Expression->MaterialExpressionEditorX = Node->NodePosX;
					Expression->MaterialExpressionEditorY = Node->NodePosY;
				}
			}
			else if (UMaterialGraphNode_Comment* CommentNode = Cast<UMaterialGraphNode_Comment>(Node))
			{
				UMaterialExpressionComment* Comment = CommentNode->MaterialExpressionComment;
				if (Comment && (Comment->MaterialExpressionEditorX != Node->NodePosX || Comment->MaterialExpressionEditorY != Node->NodePosY
					|| Comment->SizeX != CommentNode->NodeWidth || Comment->SizeY != CommentNode->NodeHeight))
				{
					Comment->Modify(false);
					Comment->MaterialExpressionEditorX = Node->NodePosX;
					Comment->MaterialExpressionEditorY = Node->NodePosY;
					Comment->SizeX = CommentNode->NodeWidth;
					Comment->SizeY = CommentNode->NodeHeight;
				}
			}
			else if (Node && Node->IsA<UMaterialGraphNode_Root>() && MaterialGraph->Material)
			{
				UMaterial* Material = MaterialGraph->Material;
				if (Material->EditorX != Node->NodePosX || Material->EditorY != Node->NodePosY)
				{
					Material->Modify(false);
					Material->EditorX = Node->NodePosX;
					Material->EditorY = Node->NodePosY;
				}
			}
		}
		MaterialGraph->MaterialDirtyDelegate.ExecuteIfBound();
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
	return FString::Printf(TEXT("moved=%d pushed=%d chains=%d getters_split=%d comments_refit=%d comments_skipped=%d reroutes_added=%d reroutes_removed=%d overlaps=%d estimated_sizes=%d ms=%.1f"),
		NodesMoved, NodesPushed, Chains, GettersSplit, CommentsRefit, CommentsSkipped, ReroutesAdded, ReroutesRemoved, Overlaps, EstimatedSizes, Milliseconds);
}

FReport FormatGraph(UEdGraph* Graph, const TSharedPtr<SGraphPanel>& Panel, const TArray<UEdGraphNode*>* Seeds)
{
	if (!Graph)
	{
		return FReport();
	}
	const double Start = FPlatformTime::Seconds();
	FFormatter Formatter(Graph, Panel);
	FReport Report = Formatter.Run(Seeds);
	Report.Milliseconds = (FPlatformTime::Seconds() - Start) * 1000.0;
	UE_LOG(LogGraphTidyForVinnie, Log, TEXT("%s %s: %s"), *GetNameSafe(Graph->GetOuter()), *Graph->GetName(), *Report.ToString());
	return Report;
}

FReport StraightenGraph(UEdGraph* Graph, const TSharedPtr<SGraphPanel>& Panel, const TArray<UEdGraphNode*>* Seeds)
{
	if (!Graph)
	{
		return FReport();
	}
	const double Start = FPlatformTime::Seconds();
	FFormatter Formatter(Graph, Panel);
	FReport Report = Formatter.Straighten(Seeds);
	Report.Milliseconds = (FPlatformTime::Seconds() - Start) * 1000.0;
	UE_LOG(LogGraphTidyForVinnie, Log, TEXT("%s %s straighten: %s"), *GetNameSafe(Graph->GetOuter()), *Graph->GetName(), *Report.ToString());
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

namespace
{
	void CollectPanels(const TSharedRef<SWidget>& Widget, TFunctionRef<bool(const UEdGraph*)> Match, TArray<TSharedRef<SGraphPanel>>& Out, int32 Depth)
	{
		if (Widget->GetType() == GraphPanelType)
		{
			TSharedRef<SGraphPanel> Panel = StaticCastSharedRef<SGraphPanel>(Widget);
			if (Panel->GetGraphObj() && Match(Panel->GetGraphObj()))
			{
				Out.Add(Panel);
			}
			return;
		}
		if (Depth > 256 || !Widget->GetVisibility().IsVisible())
		{
			return;
		}
		FChildren* Children = Widget->GetChildren();
		for (int32 Index = 0; Children && Index < Children->Num(); ++Index)
		{
			CollectPanels(Children->GetChildAt(Index), Match, Out, Depth + 1);
		}
	}
}

TArray<TSharedRef<SGraphPanel>> FindVisiblePanels(TFunctionRef<bool(const UEdGraph*)> Match)
{
	TArray<TSharedRef<SGraphPanel>> Out;
	if (!FSlateApplication::IsInitialized())
	{
		return Out;
	}
	TArray<TSharedRef<SWindow>> Windows;
	FSlateApplication::Get().GetAllVisibleWindowsOrdered(Windows);
	for (const TSharedRef<SWindow>& Window : Windows)
	{
		CollectPanels(Window, Match, Out, 0);
	}
	return Out;
}

bool IsSupportedGraph(const UEdGraph* Graph)
{
	const UEdGraphSchema* Schema = Graph ? Graph->GetSchema() : nullptr;
	return Schema && (Schema->IsA<UEdGraphSchema_K2>() || Schema->IsA<UMaterialGraphSchema>());
}

void RunFromPanel(const TSharedRef<SGraphPanel>& Panel, ERunMode Mode)
{
	UEdGraph* Graph = Panel->GetGraphObj();
	if (!Graph)
	{
		return;
	}
	if (!IsSupportedGraph(Graph))
	{
		Notify(LOCTEXT("Unsupported", "GraphTidyForVinnie: this kind of graph is not supported. Blueprint, anim and material graphs are."), false);
		return;
	}
	const bool bWholeGraph = Mode == ERunMode::Graph;
	const bool bStraighten = Mode == ERunMode::Straighten;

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
		if (Seeds.IsEmpty() && !bStraighten) // Straighten with nothing selected: the whole graph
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
		bool bStraighten = false;
		bool bRestoreView = false;
		FVector2D OldOffset = FVector2D::ZeroVector;
		float OldZoom = 1.f;
		int32 Transaction = INDEX_NONE;
		int32 FramesToWait = 0;
		int32 Passes = 0;
		bool bChanged = false;
		FReport First;
		int32 Reroutes = 0; // reroute nodes the last pass left in the graph
		int32 Moved = 0;    // nodes moved over all passes (Straighten)
	};
	static constexpr int32 MaxPasses = 3;
	static constexpr int32 SettleFrames = 3;

	TSharedRef<FRunState> State = MakeShared<FRunState>();
	State->Panel = Panel;
	State->Graph = Graph;
	State->Seeds = Seeds;
	State->bWholeGraph = bWholeGraph;
	State->bStraighten = bStraighten;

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
		State->Transaction = GEditor->BeginTransaction(bStraighten ? LOCTEXT("Straighten", "GraphTidyForVinnie: Straighten")
			: bWholeGraph ? LOCTEXT("FormatGraph", "GraphTidyForVinnie: Format Graph") : LOCTEXT("FormatChain", "GraphTidyForVinnie: Format Chain"));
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
		if (Run->bStraighten)
		{
			Notify(FText::Format(LOCTEXT("DoneStraighten", "GraphTidyForVinnie: straightened {0} nodes"), Run->Moved), true);
			return;
		}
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
			Text = FText::Format(LOCTEXT("DoneComments", "{0}. {1} comment boxes were left as they were: refitting them would cover nodes they did not hold"), Text, Report.CommentsSkipped);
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
		const TArray<UEdGraphNode*>* SeedNodes = State->bWholeGraph || (State->bStraighten && Nodes.IsEmpty()) ? nullptr : &Nodes;
		const FReport Report = State->bStraighten ? StraightenGraph(PinnedGraph, PinnedPanel, SeedNodes) : FormatGraph(PinnedGraph, PinnedPanel, SeedNodes);
		State->Moved += Report.NodesMoved;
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
