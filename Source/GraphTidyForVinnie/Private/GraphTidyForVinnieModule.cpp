#include "GraphTidyForVinnieFormatter.h"

#include "Framework/Application/IInputProcessor.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Commands/Commands.h"
#include "Modules/ModuleManager.h"
#include "SGraphPanel.h"
#include "Styling/AppStyle.h"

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
		UI_COMMAND(FormatGraph, "Format Whole Graph", "Lays out every chain in the graph, stacked in one column.",
			EUserInterfaceActionType::Button, FInputChord(EModifierKey::Alt | EModifierKey::Shift, EKeys::F));
	}

	TSharedPtr<FUICommandInfo> FormatChain;
	TSharedPtr<FUICommandInfo> FormatGraph;
};

/**
 * Graph editors do not expose their command lists to plugins, so the hotkeys are read here, before any widget sees them.
 * A key is only taken when it matches a GraphTidyForVinnie shortcut, the mouse (or keyboard focus) is in a graph panel,
 * and no text field has focus.
 */
class FGraphTidyForVinnieInputProcessor : public IInputProcessor
{
public:
	virtual void Tick(const float DeltaTime, FSlateApplication& SlateApp, TSharedRef<ICursor> Cursor) override {}

	virtual bool HandleKeyDownEvent(FSlateApplication& SlateApp, const FKeyEvent& KeyEvent) override
	{
		if (KeyEvent.IsRepeat() || !FGraphTidyForVinnieCommands::IsRegistered())
		{
			return false;
		}
		const FInputChord Chord(KeyEvent.GetKey(), EModifierKey::FromBools(KeyEvent.IsControlDown(), KeyEvent.IsAltDown(), KeyEvent.IsShiftDown(), KeyEvent.IsCommandDown()));
		const FGraphTidyForVinnieCommands& Commands = FGraphTidyForVinnieCommands::Get();
		const bool bChain = Commands.FormatChain->HasActiveChord(Chord);
		const bool bGraph = !bChain && Commands.FormatGraph->HasActiveChord(Chord);
		if (!bChain && !bGraph)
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

		TSharedPtr<SGraphPanel> Panel;
		const FWidgetPath UnderMouse = SlateApp.LocateWindowUnderMouse(SlateApp.GetCursorPos(), SlateApp.GetInteractiveTopLevelWindows());
		for (int32 Index = UnderMouse.Widgets.Num() - 1; Index >= 0 && !Panel; --Index)
		{
			Panel = AsPanel(UnderMouse.Widgets[Index].Widget);
		}
		for (TSharedPtr<SWidget> Widget = Focus; Widget.IsValid() && !Panel; Widget = Widget->GetParentWidget())
		{
			Panel = AsPanel(Widget.ToSharedRef());
		}
		if (!Panel)
		{
			return false;
		}

		GraphTidyForVinnie::RunFromPanel(Panel.ToSharedRef(), bGraph);
		return true;
	}

	virtual const TCHAR* GetDebugName() const override { return TEXT("GraphTidyForVinnie"); }

private:
	static TSharedPtr<SGraphPanel> AsPanel(const TSharedRef<SWidget>& Widget)
	{
		return Widget->GetType() == TEXT("SGraphPanel") ? StaticCastSharedRef<SGraphPanel>(Widget) : TSharedPtr<SGraphPanel>();
	}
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
	}

	virtual void ShutdownModule() override
	{
		if (InputProcessor.IsValid() && FSlateApplication::IsInitialized())
		{
			FSlateApplication::Get().UnregisterInputPreProcessor(InputProcessor);
		}
		InputProcessor.Reset();
		FGraphTidyForVinnieCommands::Unregister();
	}

private:
	TSharedPtr<FGraphTidyForVinnieInputProcessor> InputProcessor;
};

IMPLEMENT_MODULE(FGraphTidyForVinnieModule, GraphTidyForVinnie)

#undef LOCTEXT_NAMESPACE
