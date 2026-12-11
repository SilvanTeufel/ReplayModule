// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Widgets/ReplaySaveButtonWidget.h"

#include "Blueprint/ReplayFunctionLibrary.h"
#include "System/ReplayStorageSubsystem.h"
#include "Blueprint/WidgetTree.h"
#include "Components/Border.h"
#include "Components/Button.h"
#include "Components/CanvasPanel.h"
#include "Components/CanvasPanelSlot.h"
#include "Components/TextBlock.h"
#include "ReplayModule.h"

#define LOCTEXT_NAMESPACE "ReplaySaveButtonWidget"

bool UReplaySaveButtonWidget::Initialize()
{
	const bool bFirstInit = Super::Initialize();

	// Wie in UReplayLauncherWidget: nach RebuildWidget wird ein spaeter Widgetbaum ignoriert.
	BuildFallbackLayout();

	return bFirstInit;
}

void UReplaySaveButtonWidget::NativeConstruct()
{
	Super::NativeConstruct();

	if (ButtonLabel.IsEmpty())
	{
		ButtonLabel = LOCTEXT("SaveReplay", "Save Replay");
	}
	if (SavedLabel.IsEmpty())
	{
		SavedLabel = LOCTEXT("Saved", "Saved");
	}
	if (FailedLabel.IsEmpty())
	{
		FailedLabel = LOCTEXT("SaveFailed", "Save failed");
	}

	if (SaveReplayText)
	{
		SaveReplayText->SetText(ButtonLabel);
	}

	if (SaveReplayButton)
	{
		SaveReplayButton->OnClicked.AddUniqueDynamic(this, &UReplaySaveButtonWidget::HandleSaveClicked);

		// Ein Knopf, der nichts speichern kann, gehoert ausgegraut statt ins Leere zu klicken.
		SaveReplayButton->SetIsEnabled(CanSave());
	}
}

void UReplaySaveButtonWidget::NativeTick(const FGeometry& MyGeometry, float InDeltaTime)
{
	Super::NativeTick(MyGeometry, InDeltaTime);

	if (bBereitsGespeichert || !SaveReplayButton)
	{
		return;
	}

	// Nur nachziehen, solange der Knopf gesperrt ist - ein freigegebener Knopf bleibt frei.
	const bool bMoeglich = CanSave();
	if (bMoeglich && !SaveReplayButton->GetIsEnabled())
	{
		SaveReplayButton->SetIsEnabled(true);
	}
}

bool UReplaySaveButtonWidget::CanSave() const
{
	if (!UReplayFunctionLibrary::HasReplay(this))
	{
		return false;
	}

	// Schon gespeichert heisst: nichts mehr zu tun. Der Stand steht im Speicher-Subsystem und nicht
	// nur in diesem Widget, damit auch der Knopf im Replayfenster davon weiss.
	const UReplayStorageSubsystem* Storage = UReplayStorageSubsystem::Get(this);
	return !Storage || !Storage->IsCurrentReplaySaved();
}

bool UReplaySaveButtonWidget::SaveReplay()
{
	FString SlotName;
	const bool bGespeichert = UReplayFunctionLibrary::SaveReplayWithAutoName(this, SlotName);

	// In BEIDEN Faellen sperren: ein zweiter Druck legte dieselbe Partie ein zweites Mal unter
	// neuem Zeitstempel ab, und nach einem Fehlschlag hilft Nachdruecken auch nicht.
	bBereitsGespeichert = true;
	if (SaveReplayButton)
	{
		SaveReplayButton->SetIsEnabled(false);
	}
	if (SaveReplayText)
	{
		SaveReplayText->SetText(bGespeichert ? SavedLabel : FailedLabel);
	}

	UE_LOG(LogReplayModule, Log, TEXT("Save Replay: %s%s"),
		bGespeichert ? TEXT("gespeichert als ") : TEXT("fehlgeschlagen"),
		bGespeichert ? *SlotName : TEXT(""));

	return bGespeichert;
}

void UReplaySaveButtonWidget::HandleSaveClicked()
{
	SaveReplay();
}

void UReplaySaveButtonWidget::BuildFallbackLayout()
{
	if (!WidgetTree || WidgetTree->RootWidget)
	{
		return;
	}

	UCanvasPanel* Canvas = WidgetTree->ConstructWidget<UCanvasPanel>(UCanvasPanel::StaticClass(), TEXT("SaveCanvas"));
	if (!Canvas)
	{
		UE_LOG(LogReplayModule, Warning, TEXT("%s: Ersatzdarstellung konnte nicht gebaut werden."), *GetName());
		return;
	}

	WidgetTree->RootWidget = Canvas;

	UBorder* Backdrop = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), TEXT("SaveBorder"));
	UButton* Button = WidgetTree->ConstructWidget<UButton>(UButton::StaticClass(), TEXT("SaveReplayButton"));
	UTextBlock* Label = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("SaveReplayText"));

	if (!Backdrop || !Button || !Label)
	{
		return;
	}

	if (BackdropMaterial)
	{
		Backdrop->SetBrushFromMaterial(BackdropMaterial);
	}
	else
	{
		Backdrop->SetBrushColor(BackdropColor);
	}

	Backdrop->SetPadding(FMargin(10.f, 6.f));

	Label->SetText(ButtonLabel.IsEmpty() ? LOCTEXT("SaveReplay", "Save Replay") : ButtonLabel);
	Label->SetJustification(ETextJustify::Center);

	Button->SetContent(Label);
	Backdrop->SetContent(Button);

	if (UCanvasPanelSlot* CanvasSlot = Canvas->AddChildToCanvas(Backdrop))
	{
		CanvasSlot->SetAnchors(FAnchors(ScreenAnchor.X, ScreenAnchor.Y));
		CanvasSlot->SetAlignment(FVector2D(0.5f, 0.5f));
		CanvasSlot->SetAutoSize(true);
	}

	SaveReplayButton = Button;
	SaveReplayText = Label;
}

#undef LOCTEXT_NAMESPACE
