// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Widgets/ReplayBrowserWidget.h"

#include "Blueprint/ReplayFunctionLibrary.h"
#include "Blueprint/WidgetTree.h"
#include "Components/Border.h"
#include "Components/Button.h"
#include "Components/HorizontalBox.h"
#include "Components/HorizontalBoxSlot.h"
#include "Components/ScrollBox.h"
#include "Components/SizeBox.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
// UFont steht in den Einstellungen nur vorwaertsdeklariert - ohne diesen Header ist der Typ
// unvollstaendig und die Umwandlung nach const UObject* im FSlateFontInfo-Konstruktor scheitert.
#include "Engine/Font.h"

#if WITH_RTSUNITTEMPLATE
#include "Controller/PlayerController/CameraControllerBase.h"
#endif
#include "Materials/MaterialInterface.h"
#include "Kismet/GameplayStatics.h"
#include "ReplayModule.h"
#include "Settings/ReplayModuleSettings.h"
#include "System/ReplayStorageSubsystem.h"

#define LOCTEXT_NAMESPACE "ReplayBrowserWidget"

namespace ReplayBrowserLayout
{
	static const FMargin PanelPadding(16.f);
	static const FMargin RowPadding(8.f, 6.f);
	static constexpr float RowSpacing = 4.f;
	static constexpr float ListHeight = 420.f;
}

bool UReplayBrowserWidget::Initialize()
{
	if (!Super::Initialize())
	{
		return false;
	}

	BuildFallbackLayout();
	return true;
}

void UReplayBrowserWidget::NativeConstruct()
{
	Super::NativeConstruct();

	if (CloseButton)
	{
		CloseButton->OnClicked.AddUniqueDynamic(this, &UReplayBrowserWidget::HandleCloseClicked);
	}

	RefreshList();
}

void UReplayBrowserWidget::RefreshList()
{
	Entries.Reset();

	if (const UReplayStorageSubsystem* Storage = UReplayStorageSubsystem::Get(this))
	{
		Entries = Storage->GetStoredReplays(UserIndex);
	}

	if (TitleText)
	{
		TitleText->SetText(FText::Format(
			LOCTEXT("ReplayBrowserTitle", "Replays ({0})"), FText::AsNumber(Entries.Num())));
	}

	BuildRows();

	UE_LOG(LogReplayModule, Log, TEXT("Replay browser: %d stored replays."), Entries.Num());
}

void UReplayBrowserWidget::BuildRows()
{
	if (!ListBox || !WidgetTree)
	{
		return;
	}

	ListBox->ClearChildren();
	RowSlots.Reset();

	if (Entries.Num() == 0)
	{
		if (UTextBlock* Empty = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("EmptyText")))
		{
			Empty->SetText(LOCTEXT("ReplayBrowserEmpty", "No saved replays yet - use Save in the replay window."));
			Empty->SetVisibility(ESlateVisibility::HitTestInvisible);
			ListBox->AddChild(Empty);
		}

		return;
	}

	for (const FReplaySlotInfo& Entry : Entries)
	{
		UButton* Row = WidgetTree->ConstructWidget<UButton>(UButton::StaticClass(),
			FName(*FString::Printf(TEXT("Row_%s"), *Entry.SlotName)));

		if (!Row)
		{
			continue;
		}

		UTextBlock* Label = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(),
			FName(*FString::Printf(TEXT("RowText_%s"), *Entry.SlotName)));

		if (Label)
		{
			// Local time on purpose: the recording stores UTC, but a list the player reads should
			// show the clock they played by.
			const FDateTime Local = Entry.RecordedAtUtc + (FDateTime::Now() - FDateTime::UtcNow());
			const int32 Minutes = FMath::FloorToInt(Entry.DurationSeconds / 60.f);
			const int32 Seconds = FMath::FloorToInt(Entry.DurationSeconds) % 60;

			FString Text = FString::Printf(TEXT("%s   %s   %02d:%02d"),
				*Entry.MapName, *Local.ToString(TEXT("%d.%m.%Y %H:%M")), Minutes, Seconds);

			// A recording without unit states plays on the minimap only - saying so here saves the
			// player from picking it and wondering why the viewport stays empty.
			if (!Entry.bHasViewportData)
			{
				Text += TEXT("   (minimap only)");
			}

			Label->SetText(FText::FromString(Text));
			Label->SetVisibility(ESlateVisibility::HitTestInvisible);
			WendeTextstilAn(Label, /*bIstTitel=*/false);

			// Beschriftung links, "Load" rechts.
			//
			// Die ganze Zeile bleibt klickbar - wer den Namen trifft, laedt genauso. Der eigene Knopf
			// ist nur die sichtbare Aufforderung: eine Liste, bei der man raten muss, ob und wo man
			// klicken darf, ist keine Auswahl.
			UHorizontalBox* Reihe = WidgetTree->ConstructWidget<UHorizontalBox>(UHorizontalBox::StaticClass(),
				FName(*FString::Printf(TEXT("RowBox_%s"), *Entry.SlotName)));

			if (Reihe)
			{
				if (UHorizontalBoxSlot* LabelSlot = Reihe->AddChildToHorizontalBox(Label))
				{
					// Der Name nimmt den freien Platz, damit "Load" immer rechts steht.
					LabelSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
					LabelSlot->SetVerticalAlignment(VAlign_Center);
					LabelSlot->SetPadding(FMargin(0.f, 0.f, 12.f, 0.f));
				}

				UTextBlock* LadeText = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(),
					FName(*FString::Printf(TEXT("LoadText_%s"), *Entry.SlotName)));

				if (LadeText)
				{
					LadeText->SetText(LOCTEXT("ReplayBrowserLoad", "Load"));
					LadeText->SetVisibility(ESlateVisibility::HitTestInvisible);
					WendeTextstilAn(LadeText, /*bIstTitel=*/false);
				}

				if (UHorizontalBoxSlot* KnopfSlot = Reihe->AddChildToHorizontalBox(LadeText))
				{
					KnopfSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
					KnopfSlot->SetVerticalAlignment(VAlign_Center);
				}

				Row->SetContent(Reihe);
			}
			else
			{
				Row->SetContent(Label);
			}
		}

		Row->OnPressed.AddUniqueDynamic(this, &UReplayBrowserWidget::HandleRowPressed);
		Row->OnClicked.AddUniqueDynamic(this, &UReplayBrowserWidget::HandleRowClicked);
		RowSlots.Add(Row, Entry.SlotName);

		WendeKnopfstilAn(Row);

		ListBox->AddChild(Row);
	}
}

void UReplayBrowserWidget::WendeKnopfstilAn(UButton* Knopf) const
{
	if (!Knopf)
	{
		return;
	}

	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();

	UMaterialInterface* Normal = Settings->ResolveUIMaterial(GetOwningPlayer(), UReplayModuleSettings::EReplayUIMaterial::ButtonNormal);
	UMaterialInterface* Hover = Settings->ResolveUIMaterial(GetOwningPlayer(), UReplayModuleSettings::EReplayUIMaterial::ButtonHovered);
	UMaterialInterface* Pressed = Settings->ResolveUIMaterial(GetOwningPlayer(), UReplayModuleSettings::EReplayUIMaterial::ButtonPressed);

	if (!Normal && !Hover && !Pressed)
	{
		return;
	}

	FButtonStyle Stil = Knopf->GetStyle();

	auto SetzeBrush = [](FSlateBrush& Brush, UMaterialInterface* Material)
	{
		if (Material)
		{
			Brush.SetResourceObject(Material);
			Brush.DrawAs = ESlateBrushDrawType::Image;
			Brush.TintColor = FSlateColor(FLinearColor::White);
		}
	};

	SetzeBrush(Stil.Normal, Normal);
	SetzeBrush(Stil.Hovered, Hover ? Hover : Normal);
	SetzeBrush(Stil.Pressed, Pressed ? Pressed : Normal);
	// Ein deaktivierter Knopf OHNE eigenen Brush wird in diesem Projekt unsichtbar statt grau -
	// deshalb bekommt er ausdruecklich den Normalzustand mit gedaempfter Tönung.
	SetzeBrush(Stil.Disabled, Normal);
	Stil.Disabled.TintColor = FSlateColor(FLinearColor(0.35f, 0.35f, 0.38f, 1.f));

	Stil.NormalPadding = FMargin(14.f, 6.f);
	Stil.PressedPadding = FMargin(14.f, 6.f);

	Knopf->SetStyle(Stil);
}

void UReplayBrowserWidget::WendeTextstilAn(UTextBlock* Text, bool bIstTitel) const
{
	if (!Text)
	{
		return;
	}

	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();

	Text->SetColorAndOpacity(FSlateColor(bIstTitel ? Settings->TitleColor : Settings->RowTextColor));

	if (UFont* Schrift = Settings->UIFont.LoadSynchronous())
	{
		// FontObject ist TObjectPtr<const UObject> - die direkte Zuweisung eines UFont* geht nicht.
		// Der Konstruktor nimmt genau diesen Typ und setzt Schrift, Schnitt und Groesse in einem.
		const int32 Groesse = bIstTitel ? Settings->TitleFontSize : Settings->RowFontSize;
		FSlateFontInfo Info(Schrift, static_cast<float>(Groesse), FName(TEXT("Default")));
		Info.OutlineSettings.OutlineSize = bIstTitel ? 2 : 1;
		Text->SetFont(Info);
	}
}

void UReplayBrowserWidget::HandleRowPressed()
{
	// Hier IST der Knopf gedrueckt - das ist der einzige Moment, in dem IsPressed() traegt.
	for (const TPair<TObjectPtr<UButton>, FString>& Pair : RowSlots)
	{
		if (Pair.Key && Pair.Key->IsPressed())
		{
			GedrueckterSlot = Pair.Value;
			return;
		}
	}
}

void UReplayBrowserWidget::HandleRowClicked()
{
	// OnClicked feuert beim LOSLASSEN. Frueher wurde hier noch einmal ueber IsPressed() gesucht -
	// zu diesem Zeitpunkt ist aber kein Knopf mehr gedrueckt, die Schleife fand nie etwas und der
	// Browser lud nichts. Die Zeile steht deshalb schon aus HandleRowPressed bereit.
	if (GedrueckterSlot.IsEmpty())
	{
		UE_LOG(LogReplayModule, Warning, TEXT("Replay-Browser: Klick ohne gemerkte Zeile - ignoriert."));
		return;
	}

	// Ein Klick WAEHLT nur aus. Geladen wird erst ueber den Load-Knopf - vorher landete man bei
	// einem Fehlklick sofort in einer anderen Karte.
	AusgewaehlterSlot = GedrueckterSlot;
	GedrueckterSlot.Reset();

	UE_LOG(LogReplayModule, Log, TEXT("Replay-Browser: '%s' ausgewaehlt."), *AusgewaehlterSlot);
	AktualisiereAuswahlanzeige();
}

bool UReplayBrowserWidget::LoadAndPlay(const FString& SlotName)
{
	UReplayStorageSubsystem* Storage = UReplayStorageSubsystem::Get(this);
	if (!Storage)
	{
		return false;
	}

	if (!Storage->LoadReplayFromSlot(SlotName, UserIndex))
	{
		UE_LOG(LogReplayModule, Warning, TEXT("Replay '%s' could not be loaded."), *SlotName);

		if (TitleText)
		{
			TitleText->SetText(LOCTEXT("ReplayBrowserLoadFailed", "Could not load that replay"));
		}

		return false;
	}

	OnReplayChosen.Broadcast(SlotName);

	// Auf die Originalkarte wechseln, wenn wir nicht schon darauf stehen.
	//
	// Ein aus dem Menue geladenes Replay laeuft sonst auf der Menuekarte: die Stellvertreter stehen
	// an ihren aufgezeichneten Weltkoordinaten, also irgendwo im Nichts, und zu sehen bleibt nur das
	// 2D-Fenster. Das Speicher-Subsystem haengt am GameInstance und ueberlebt den Wechsel, also ist
	// die Aufnahme drueben noch da; die Wiedergabe startet dort von selbst.
	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();
	TSharedPtr<const FReplayRecording, ESPMode::ThreadSafe> Aufnahme = Storage->GetRecording();

	if (Settings->bTravelToRecordedMapOnLoad && Aufnahme.IsValid() && !Aufnahme->MapPackagePath.IsEmpty())
	{
		// Alte Aufnahmen tragen noch das PIE-Praefix im Pfad. Hier abstreifen, damit sie sich ohne
		// Neuaufnahme oeffnen lassen - der Aufzeichner schreibt es seit dem 09.09.2026 nicht mehr mit.
		const FString Zielkarte = UWorld::RemovePIEPrefix(Aufnahme->MapPackagePath);

		const UWorld* Welt = GetWorld();
		const FString Jetzige = (Welt && Welt->GetOutermost()) ? Welt->GetOutermost()->GetName() : FString();

		if (UWorld::RemovePIEPrefix(Jetzige) != Zielkarte)
		{
			UE_LOG(LogReplayModule, Log, TEXT("Replay '%s' geladen, wechsle auf %s."),
				*SlotName, *Zielkarte);

			Storage->bAutoPlayAfterTravel = true;

			// Ladebildschirm SOFORT zeigen, nicht erst nach dem Kartenwechsel. OpenLevel setzt nur
			// NextURL; die Engine beendet den Bildlauf und laedt erst spaeter - ohne diesen Aufruf
			// starrt der Spieler die ganze Ladezeit auf die alte Karte.
			ZeigeLadebildschirm();

			RemoveFromParent();
			UGameplayStatics::OpenLevel(this, FName(*Zielkarte));
			return true;
		}
	}

	UE_LOG(LogReplayModule, Log, TEXT("Replay '%s' loaded, opening the replay window."), *SlotName);

	// Close before opening, so the replay window is not covered by the browser it came from.
	RemoveFromParent();
	UReplayFunctionLibrary::OpenReplayWindow(this);

	return true;
}

void UReplayBrowserWidget::CloseBrowser()
{
	RemoveFromParent();
}

void UReplayBrowserWidget::NativeDestruct()
{
	// EIN Ausgang fuer alle Wege nach draussen.
	//
	// Die Liste verschwand bisher an drei Stellen per RemoveFromParent: ueber den Close-Knopf,
	// beim Laden mit Kartenwechsel und beim Laden ohne. Nur das Weggehen vom Standplatz lief
	// ueber AReplayBrowserActor::CloseBrowser, und NUR dort wurde der Kamerastopp wieder
	// zurueckgenommen. Wer die Liste also mit dem Knopf schloss, stand danach fest: die
	// CameraUnit folgte der Maus nicht mehr, und weil sie sich nicht mehr bewegen konnte,
	// verliess sie auch die Kapsel des Standplatzes nie - OnOverlapEnd feuerte nie, der Stopp
	// blieb fuer den Rest der Partie stehen. Gemeldet am 10.09.2026.
	//
	// NativeDestruct laeuft auf JEDEM dieser Wege, deshalb sitzt die Freigabe hier.
	OnBrowserClosed.Broadcast();
	GibKameraFrei();

	Super::NativeDestruct();
}

void UReplayBrowserWidget::GibKameraFrei()
{
#if WITH_RTSUNITTEMPLATE
	// Der lokale Regler, nicht der Besitzer: der Stopp ist reine Anzeigesache.
	if (ACameraControllerBase* Kamera =
		Cast<ACameraControllerBase>(UGameplayStatics::GetPlayerController(GetWorld(), 0)))
	{
		if (Kamera->bIsCameraMovementHaltedByUI)
		{
			Kamera->bIsCameraMovementHaltedByUI = false;
			UE_LOG(LogReplayModule, Log,
				TEXT("ReplayBrowser geschlossen: Kamerastopp aufgehoben, MouseFollow laeuft wieder."));
		}
	}
#endif
}

void UReplayBrowserWidget::HandleCloseClicked()
{
	CloseBrowser();
}

void UReplayBrowserWidget::BuildFallbackLayout()
{
	// A Blueprint subclass that authored its own hierarchy owns the layout - never fight it.
	if (!WidgetTree || WidgetTree->RootWidget)
	{
		return;
	}

	UBorder* Backdrop = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), TEXT("RootBorder"));
	if (!Backdrop)
	{
		UE_LOG(LogReplayModule, Warning, TEXT("%s: could not build the fallback browser layout."), *GetName());
		return;
	}

	// Rahmenmaterial des Projekts, falls eingetragen - sonst die schlichte Flaeche wie bisher.
	{
		const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();
		UMaterialInterface* Panel = Settings->ResolveUIMaterial(GetOwningPlayer(), UReplayModuleSettings::EReplayUIMaterial::Border);
		if (!Panel) { Panel = Settings->BackdropMaterial.LoadSynchronous(); }

		if (Panel)
		{
			Backdrop->SetBrushFromMaterial(Panel);
		}
		else
		{
			Backdrop->SetBrushColor(FLinearColor(0.02f, 0.02f, 0.03f, 0.92f));
		}
	}
	Backdrop->SetPadding(ReplayBrowserLayout::PanelPadding);
	Backdrop->SetHorizontalAlignment(HAlign_Center);
	Backdrop->SetVerticalAlignment(VAlign_Center);
	WidgetTree->RootWidget = Backdrop;

	UVerticalBox* Column = WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass(), TEXT("BrowserColumn"));
	if (!Column)
	{
		return;
	}

	Backdrop->SetContent(Column);

	if (UTextBlock* Title = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("TitleText")))
	{
		Title->SetText(LOCTEXT("ReplayBrowserTitleInitial", "Replays"));
		Title->SetJustification(ETextJustify::Center);
		Title->SetVisibility(ESlateVisibility::HitTestInvisible);
		WendeTextstilAn(Title, /*bIstTitel=*/true);

		if (UVerticalBoxSlot* BoxSlot = Column->AddChildToVerticalBox(Title))
		{
			BoxSlot->SetPadding(FMargin(0.f, 0.f, 0.f, ReplayBrowserLayout::RowSpacing * 2.f));
			BoxSlot->SetHorizontalAlignment(HAlign_Center);
			BoxSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
		}

		TitleText = Title;
	}

	if (UScrollBox* List = WidgetTree->ConstructWidget<UScrollBox>(UScrollBox::StaticClass(), TEXT("ListBox")))
	{
		// Die Liste in eine HOEHENBEGRENZUNG stecken, sonst scrollt sie nie.
		//
		// Eine UScrollBox scrollt erst, wenn ihr weniger Platz zusteht als ihr Inhalt braucht.
		// Bisher stand ihr Slot auf Automatic und der Rahmen darum wuchs einfach mit: bei vielen
		// Aufnahmen schob die Liste die Knoepfe darunter aus dem Bild, und Laden, Loeschen und
		// Schliessen waren nicht mehr erreichbar. Gemeldet am 10.09.2026.
		//
		// ListHeight stand schon als Konstante da, wurde aber nirgends benutzt - hier ist die
		// Stelle, fuer die sie gedacht war.
		USizeBox* Begrenzung = WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass(), TEXT("ListSizeBox"));
		if (Begrenzung)
		{
			Begrenzung->SetMaxDesiredHeight(ReplayBrowserLayout::ListHeight);
			Begrenzung->AddChild(List);

			if (UVerticalBoxSlot* BoxSlot = Column->AddChildToVerticalBox(Begrenzung))
			{
				BoxSlot->SetPadding(ReplayBrowserLayout::RowPadding);
				BoxSlot->SetHorizontalAlignment(HAlign_Fill);
				BoxSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
			}
		}
		else if (UVerticalBoxSlot* BoxSlot = Column->AddChildToVerticalBox(List))
		{
			BoxSlot->SetPadding(ReplayBrowserLayout::RowPadding);
			BoxSlot->SetHorizontalAlignment(HAlign_Fill);
			BoxSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
		}

		// Sichtbare Bildlaufleiste: ohne sie ist von aussen nicht zu erkennen, dass es weitergeht.
		List->SetAlwaysShowScrollbar(true);
		List->SetVisibility(ESlateVisibility::Visible);
		ListBox = List;
	}

	// Load-Knopf: erst auswaehlen, dann laden. Startet ausgegraut, weil noch nichts gewaehlt ist.
	if (UButton* Load = WidgetTree->ConstructWidget<UButton>(UButton::StaticClass(), TEXT("LoadButton")))
	{
		WendeKnopfstilAn(Load);

		if (UTextBlock* Label = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("LoadText")))
		{
			Label->SetText(LOCTEXT("ReplayBrowserLoadSelected", "Load"));
			Label->SetVisibility(ESlateVisibility::HitTestInvisible);
			WendeTextstilAn(Label, /*bIstTitel=*/false);
			Load->SetContent(Label);
			LoadText = Label;
		}

		if (UVerticalBoxSlot* BoxSlot = Column->AddChildToVerticalBox(Load))
		{
			BoxSlot->SetPadding(FMargin(0.f, ReplayBrowserLayout::RowSpacing * 2.f, 0.f, 0.f));
			BoxSlot->SetHorizontalAlignment(HAlign_Center);
			BoxSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
		}

		Load->SetIsEnabled(false);
		Load->OnClicked.AddUniqueDynamic(this, &UReplayBrowserWidget::HandleLoadClicked);
		LoadButton = Load;
	}

	// Loeschen-Knopf, direkt unter dem Laden. Zweistufig: der erste Druck fragt nach, der zweite
	// loescht. Eine Aufnahme ist unwiederbringlich weg - ein einzelner Fehlklick in einer Liste,
	// in der die Zeilen gleich aussehen, darf sie nicht kosten.
	if (UButton* Loeschen = WidgetTree->ConstructWidget<UButton>(UButton::StaticClass(), TEXT("DeleteButton")))
	{
		WendeKnopfstilAn(Loeschen);

		if (UTextBlock* Label = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("DeleteText")))
		{
			Label->SetText(LOCTEXT("ReplayBrowserDelete", "Delete"));
			Label->SetVisibility(ESlateVisibility::HitTestInvisible);
			WendeTextstilAn(Label, /*bIstTitel=*/false);
			Loeschen->SetContent(Label);
			DeleteText = Label;
		}

		if (UVerticalBoxSlot* BoxSlot = Column->AddChildToVerticalBox(Loeschen))
		{
			BoxSlot->SetPadding(FMargin(0.f, ReplayBrowserLayout::RowSpacing, 0.f, 0.f));
			BoxSlot->SetHorizontalAlignment(HAlign_Center);
			BoxSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
		}

		Loeschen->SetIsEnabled(false);
		Loeschen->OnClicked.AddUniqueDynamic(this, &UReplayBrowserWidget::HandleDeleteClicked);
		DeleteButton = Loeschen;
	}

	if (UButton* Close = WidgetTree->ConstructWidget<UButton>(UButton::StaticClass(), TEXT("CloseButton")))
	{
		WendeKnopfstilAn(Close);
		if (UTextBlock* Label = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("CloseText")))
		{
			Label->SetText(LOCTEXT("ReplayBrowserClose", "Close"));
			Label->SetVisibility(ESlateVisibility::HitTestInvisible);
			WendeTextstilAn(Label, /*bIstTitel=*/false);
			Close->SetContent(Label);
		}

		if (UVerticalBoxSlot* BoxSlot = Column->AddChildToVerticalBox(Close))
		{
			BoxSlot->SetPadding(FMargin(0.f, ReplayBrowserLayout::RowSpacing * 2.f, 0.f, 0.f));
			BoxSlot->SetHorizontalAlignment(HAlign_Center);
			BoxSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
		}

		CloseButton = Close;
	}
}

void UReplayBrowserWidget::ZeigeLadebildschirm()
{
#if WITH_RTSUNITTEMPLATE
	if (ACameraControllerBase* CameraPC =
		Cast<ACameraControllerBase>(UGameplayStatics::GetPlayerController(GetWorld(), 0)))
	{
		CameraPC->Client_ShowTravelLoadingScreen();
		return;
	}
#endif
	UE_LOG(LogReplayModule, Log, TEXT("Replay-Browser: kein Ladebildschirm verfuegbar."));
}

void UReplayBrowserWidget::AktualisiereAuswahlanzeige()
{
	// Gewaehlte Zeile hervorheben, die uebrigen zuruecknehmen.
	for (const TPair<TObjectPtr<UButton>, FString>& Paar : RowSlots)
	{
		if (!Paar.Key)
		{
			continue;
		}

		const bool bGewaehlt = (Paar.Value == AusgewaehlterSlot);
		Paar.Key->SetBackgroundColor(bGewaehlt
			? FLinearColor(0.209f, 0.644f, 0.694f, 1.f)
			: FLinearColor::White);
	}

	// Ohne Auswahl gibt es nichts zu laden.
	if (LoadButton)
	{
		LoadButton->SetIsEnabled(!AusgewaehlterSlot.IsEmpty());
	}

	if (DeleteButton)
	{
		DeleteButton->SetIsEnabled(!AusgewaehlterSlot.IsEmpty());
	}

	// Eine andere Zeile gewaehlt heisst: die Rueckfrage von vorhin gilt nicht mehr.
	SetzeLoeschbestaetigung(false);
}

void UReplayBrowserWidget::SetzeLoeschbestaetigung(bool bAn)
{
	bLoeschenBestaetigt = bAn;

	if (DeleteText)
	{
		DeleteText->SetText(bAn
			? LOCTEXT("ReplayBrowserDeleteConfirm", "Really delete?")
			: LOCTEXT("ReplayBrowserDelete", "Delete"));
	}
}

void UReplayBrowserWidget::HandleDeleteClicked()
{
	if (AusgewaehlterSlot.IsEmpty())
	{
		return;
	}

	// Erster Druck: nur nachfragen.
	if (!bLoeschenBestaetigt)
	{
		SetzeLoeschbestaetigung(true);
		return;
	}

	UReplayStorageSubsystem* Speicher = UReplayStorageSubsystem::Get(this);
	if (!Speicher)
	{
		return;
	}

	const FString Weg = AusgewaehlterSlot;
	const bool bGeloescht = Speicher->DeleteStoredReplay(Weg);

	UE_LOG(LogReplayModule, Log, TEXT("Replay-Browser: '%s' geloescht: %s"),
		*Weg, bGeloescht ? TEXT("ok") : TEXT("fehlgeschlagen"));

	// Auswahl faellt weg und die Liste wird neu aufgebaut - sonst zeigt sie eine Zeile, hinter der
	// nichts mehr liegt.
	AusgewaehlterSlot.Reset();
	GedrueckterSlot.Reset();
	SetzeLoeschbestaetigung(false);
	RefreshList();
}

void UReplayBrowserWidget::HandleLoadClicked()
{
	if (AusgewaehlterSlot.IsEmpty())
	{
		if (TitleText)
		{
			TitleText->SetText(LOCTEXT("ReplayBrowserPickFirst", "Pick a replay first"));
		}
		return;
	}

	UE_LOG(LogReplayModule, Log, TEXT("Replay-Browser: lade '%s'."), *AusgewaehlterSlot);
	LoadAndPlay(AusgewaehlterSlot);
}

#undef LOCTEXT_NAMESPACE
