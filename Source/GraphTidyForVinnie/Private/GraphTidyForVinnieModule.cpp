#include "GraphTidyForVinnieFormatter.h"

#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "Engine/Blueprint.h"
#include "Framework/Application/IInputProcessor.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Commands/Commands.h"
#include "Framework/Commands/UICommandList.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "MaterialGraph/MaterialGraph.h"
#include "Materials/Material.h"
#include "Materials/MaterialFunctionInterface.h"
#include "Modules/ModuleManager.h"
#include "SGraphPanel.h"
#include "Styling/AppStyle.h"
#include "ToolMenus.h"
#include "Toolkits/AssetEditorToolkitMenuContext.h"

#define LOCTEXT_NAMESPACE "GraphTidyForVinnie"

/** Rebindable in Editor Preferences > Keyboard Shortcuts > GraphTidyForVinnie. */
class FGraphTidyForVinnieCommands : public TCommands<FGraphTidyForVinnieCommands>
{
public:
	FGraphTidyForVinnieCommands()
		: TCommands<FGraphTidyForVinnieCommands>(TEXT("GraphTidyForVinnie"), LOCTEXT("Context", "GraphTidyForVinnie"), NAME_None, FAppStyle::GetAppStyleSetName())
	{
	}

	virtual void RegisterCommands() override
	{
		UI_COMMAND(FormatChain, "Format Selected Chain", "Lays out the chains that hold the selected nodes. The first node of each chain stays where it is.",
			EUserInterfaceActionType::Button, FInputChord(EModifierKey::Alt, EKeys::F));
		UI_COMMAND(FormatGraph, "Format Whole Graph", "Lays out every chain in the graph, packed in columns.",
			EUserInterfaceActionType::Button, FInputChord(EModifierKey::Alt | EModifierKey::Shift, EKeys::F));
		UI_COMMAND(Straighten, "Straighten Only", "Moves nodes up or down only, so wires run level. Nothing moves sideways. Works on the selected chains, or the whole graph when nothing is selected.",
			EUserInterfaceActionType::Button, FInputChord(EModifierKey::Alt, EKeys::Q));
	}

	TSharedPtr<FUICommandInfo> FormatChain;
	TSharedPtr<FUICommandInfo> FormatGraph;
	TSharedPtr<FUICommandInfo> Straighten;
};

namespace
{
	/** The graph panel the user last clicked in. The toolbar uses it to know which graph of an editor is meant. */
	TWeakPtr<SGraphPanel> LastPanel;

	TSharedPtr<SGraphPanel> AsPanel(const TSharedRef<SWidget>& Widget)
	{
		return Widget->GetType() == TEXT("SGraphPanel") ? StaticCastSharedRef<SGraphPanel>(Widget) : TSharedPtr<SGraphPanel>();
	}

	TSharedPtr<SGraphPanel> PanelUnderMouse(FSlateApplication& SlateApp)
	{
		const FWidgetPath UnderMouse = SlateApp.LocateWindowUnderMouse(SlateApp.GetCursorPos(), SlateApp.GetInteractiveTopLevelWindows());
		for (int32 Index = UnderMouse.Widgets.Num() - 1; Index >= 0; --Index)
		{
			if (TSharedPtr<SGraphPanel> Panel = AsPanel(UnderMouse.Widgets[Index].Widget))
			{
				return Panel;
			}
		}
		return nullptr;
	}

	/**
	 * A visible panel showing a graph of one of these assets: the one last clicked in, else the first found. The material
	 * editor works on a copy of the material, so its graph is matched by the original's name.
	 */
	TSharedPtr<SGraphPanel> PanelForAssets(const TArray<TWeakObjectPtr<UObject>>& Assets)
	{
		const TArray<TSharedRef<SGraphPanel>> Panels = GraphTidyForVinnie::FindVisiblePanels([&Assets](const UEdGraph* Graph)
		{
			const UPackage* Package = Graph->GetOutermost();
			const UMaterialGraph* MaterialGraph = Cast<UMaterialGraph>(Graph);
			return Assets.ContainsByPredicate([Package, MaterialGraph](const TWeakObjectPtr<UObject>& Asset)
			{
				return Asset.IsValid() && (Asset->GetOutermost() == Package || (MaterialGraph && MaterialGraph->OriginalMaterialFullName == Asset->GetPathName()));
			});
		});
		const TSharedPtr<SGraphPanel> Last = LastPanel.Pin();
		for (const TSharedRef<SGraphPanel>& Panel : Panels)
		{
			if (Panel == Last)
			{
				return Panel;
			}
		}
		if (Panels.Num())
		{
			return Panels[0];
		}
		// No match by asset: the graph last clicked in, if it is still on screen.
		const TArray<TSharedRef<SGraphPanel>> Visible = GraphTidyForVinnie::FindVisiblePanels([](const UEdGraph*) { return true; });
		return Last && Visible.Contains(Last.ToSharedRef()) ? Last : TSharedPtr<SGraphPanel>();
	}

	/** The three commands, each run on the panel Resolve returns when it is clicked. */
	TSharedRef<FUICommandList> MakeCommandList(TFunction<TSharedPtr<SGraphPanel>()> Resolve)
	{
		const FGraphTidyForVinnieCommands& Commands = FGraphTidyForVinnieCommands::Get();
		TSharedRef<FUICommandList> List = MakeShared<FUICommandList>();
		auto Bind = [&List, Resolve](const TSharedPtr<FUICommandInfo>& Command, GraphTidyForVinnie::ERunMode Mode)
		{
			List->MapAction(Command, FExecuteAction::CreateLambda([Resolve, Mode]()
			{
				if (TSharedPtr<SGraphPanel> Panel = Resolve())
				{
					GraphTidyForVinnie::RunFromPanel(Panel.ToSharedRef(), Mode);
				}
			}));
		};
		Bind(Commands.FormatChain, GraphTidyForVinnie::ERunMode::Chain);
		Bind(Commands.FormatGraph, GraphTidyForVinnie::ERunMode::Graph);
		Bind(Commands.Straighten, GraphTidyForVinnie::ERunMode::Straighten);
		return List;
	}
}

/**
 * Graph editors do not expose their command lists to plugins, so the hotkeys are read here, before any widget sees them.
 * A key is only taken when it matches a GraphTidyForVinnie shortcut, the mouse (or keyboard focus) is in a graph panel,
 * and no text field has focus.
 */
class FGraphTidyForVinnieInputProcessor : public IInputProcessor
{
public:
	virtual void Tick(const float DeltaTime, FSlateApplication& SlateApp, TSharedRef<ICursor> Cursor) override {}

	virtual bool HandleMouseButtonDownEvent(FSlateApplication& SlateApp, const FPointerEvent& MouseEvent) override
	{
		if (TSharedPtr<SGraphPanel> Panel = PanelUnderMouse(SlateApp))
		{
			LastPanel = Panel;
		}
		return false; // only watching
	}

	virtual bool HandleKeyDownEvent(FSlateApplication& SlateApp, const FKeyEvent& KeyEvent) override
	{
		if (KeyEvent.IsRepeat() || !FGraphTidyForVinnieCommands::IsRegistered())
		{
			return false;
		}
		const FInputChord Chord(KeyEvent.GetKey(), EModifierKey::FromBools(KeyEvent.IsControlDown(), KeyEvent.IsAltDown(), KeyEvent.IsShiftDown(), KeyEvent.IsCommandDown()));
		const FGraphTidyForVinnieCommands& Commands = FGraphTidyForVinnieCommands::Get();
		GraphTidyForVinnie::ERunMode Mode;
		if (Commands.FormatChain->HasActiveChord(Chord))
		{
			Mode = GraphTidyForVinnie::ERunMode::Chain;
		}
		else if (Commands.FormatGraph->HasActiveChord(Chord))
		{
			Mode = GraphTidyForVinnie::ERunMode::Graph;
		}
		else if (Commands.Straighten->HasActiveChord(Chord))
		{
			Mode = GraphTidyForVinnie::ERunMode::Straighten;
		}
		else
		{
			return false;
		}

		const TSharedPtr<SWidget> Focus = SlateApp.GetUserFocusedWidget(KeyEvent.GetUserIndex());
		if (Focus.IsValid())
		{
			const FName Type = Focus->GetType();
			if (Type == TEXT("SEditableText") || Type == TEXT("SMultiLineEditableText"))
			{
				return false;
			}
		}

		TSharedPtr<SGraphPanel> Panel = PanelUnderMouse(SlateApp);
		for (TSharedPtr<SWidget> Widget = Focus; Widget.IsValid() && !Panel; Widget = Widget->GetParentWidget())
		{
			Panel = AsPanel(Widget.ToSharedRef());
		}
		if (!Panel)
		{
			return false;
		}

		LastPanel = Panel;
		GraphTidyForVinnie::RunFromPanel(Panel.ToSharedRef(), Mode);
		return true;
	}

	virtual const TCHAR* GetDebugName() const override { return TEXT("GraphTidyForVinnie"); }
};

class FGraphTidyForVinnieModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		FGraphTidyForVinnieCommands::Register();
		if (FSlateApplication::IsInitialized())
		{
			InputProcessor = MakeShared<FGraphTidyForVinnieInputProcessor>();
			FSlateApplication::Get().RegisterInputPreProcessor(InputProcessor);
		}
		UToolMenus::RegisterStartupCallback(FSimpleMulticastDelegate::FDelegate::CreateRaw(this, &FGraphTidyForVinnieModule::RegisterMenus));
	}

	virtual void ShutdownModule() override
	{
		UToolMenus::UnRegisterStartupCallback(this);
		UToolMenus::UnregisterOwner(this);
		if (InputProcessor.IsValid() && FSlateApplication::IsInitialized())
		{
			FSlateApplication::Get().UnregisterInputPreProcessor(InputProcessor);
		}
		InputProcessor.Reset();
		FGraphTidyForVinnieCommands::Unregister();
	}

private:
	TSharedPtr<FGraphTidyForVinnieInputProcessor> InputProcessor;

	void RegisterMenus()
	{
		FToolMenuOwnerScoped OwnerScoped(this);
		UToolMenus* Menus = UToolMenus::Get();

		// Toolbar of every Blueprint, material and material function editor: a Tidy button with the three commands.
		UToolMenu* Toolbar = Menus->ExtendMenu("AssetEditor.DefaultToolBar");
		Toolbar->AddDynamicSection("GraphTidyForVinnie", FNewToolMenuDelegate::CreateLambda([](UToolMenu* Menu)
		{
			const UAssetEditorToolkitMenuContext* Context = Menu->FindContext<UAssetEditorToolkitMenuContext>();
			if (!Context)
			{
				return;
			}
			TArray<TWeakObjectPtr<UObject>> Assets;
			for (UObject* Object : Context->GetEditingObjects())
			{
				if (Object && (Object->IsA<UBlueprint>() || Object->IsA<UMaterial>() || Object->IsA<UMaterialFunctionInterface>()))
				{
					Assets.Add(Object);
				}
			}
			if (Assets.IsEmpty())
			{
				return;
			}
			FToolMenuSection& Section = Menu->AddSection("GraphTidyForVinnie");
			Section.AddEntry(FToolMenuEntry::InitComboButton("GraphTidyForVinnie",
				FUIAction(),
				FOnGetContent::CreateLambda([Assets]()
				{
					FMenuBuilder Builder(true, MakeCommandList([Assets]() { return PanelForAssets(Assets); }));
					const FGraphTidyForVinnieCommands& Commands = FGraphTidyForVinnieCommands::Get();
					Builder.AddMenuEntry(Commands.FormatChain);
					Builder.AddMenuEntry(Commands.FormatGraph);
					Builder.AddMenuEntry(Commands.Straighten);
					return Builder.MakeWidget();
				}),
				LOCTEXT("ToolbarLabel", "Tidy"),
				LOCTEXT("ToolbarTooltip", "GraphTidyForVinnie: format the graph you last clicked in."),
				FSlateIcon(FAppStyle::GetAppStyleSetName(), "GraphEditor.StraightenConnections")));
		}));

		// Right-click on a node in a Blueprint or material graph.
		UToolMenu* NodeMenu = Menus->ExtendMenu("GraphEditor.GraphContextMenu.EdGraphSchema");
		NodeMenu->AddDynamicSection("GraphTidyForVinnie", FNewToolMenuDelegate::CreateLambda([](UToolMenu* Menu)
		{
			const UGraphNodeContextMenuContext* Context = Menu->FindContext<UGraphNodeContextMenuContext>();
			if (!Context || !Context->Graph || !Context->Node || Context->Pin || !GraphTidyForVinnie::IsSupportedGraph(Context->Graph))
			{
				return;
			}
			const TWeakObjectPtr<const UEdGraph> Graph = Context->Graph.Get();
			const TSharedRef<FUICommandList> List = MakeCommandList([Graph]()
			{
				const TSharedPtr<SGraphPanel> Last = LastPanel.Pin();
				return Last && Last->GetGraphObj() == Graph.Get() ? Last : GraphTidyForVinnie::FindVisiblePanel(Graph.Get());
			});
			const FGraphTidyForVinnieCommands& Commands = FGraphTidyForVinnieCommands::Get();
			FToolMenuSection& Section = Menu->AddSection("GraphTidyForVinnie", LOCTEXT("MenuSection", "GraphTidyForVinnie"));
			Section.AddMenuEntryWithCommandList(Commands.FormatChain, List);
			Section.AddMenuEntryWithCommandList(Commands.FormatGraph, List);
			Section.AddMenuEntryWithCommandList(Commands.Straighten, List);
		}));
	}
};

IMPLEMENT_MODULE(FGraphTidyForVinnieModule, GraphTidyForVinnie)

#undef LOCTEXT_NAMESPACE
