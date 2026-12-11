// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Widgets/ReplayWidget.h"
#include "Kismet/GameplayStatics.h"

#include "Blueprint/WidgetTree.h"
#include "Blueprint/WidgetLayoutLibrary.h"
#include "Components/Border.h"
#include "Components/Button.h"
#include "GameFramework/PlayerController.h"
#include "Camera/PlayerCameraManager.h"
#include "Components/HorizontalBox.h"
#include "Components/HorizontalBoxSlot.h"
#include "Components/Image.h"
#include "Components/Overlay.h"
#include "Components/OverlaySlot.h"
#include "Components/CanvasPanel.h"
#include "Components/CanvasPanelSlot.h"
#include "Components/SizeBox.h"
#include "Components/Slider.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
// UFont steht in den Einstellungen nur vorwaertsdeklariert - ohne diesen Header schlaegt die
// Umwandlung nach const UObject* im FSlateFontInfo-Konstruktor fehl.
#include "Engine/Font.h"
#include "Engine/Texture2D.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "ReplayModule.h"
#include "Settings/ReplayModuleSettings.h"
#include "System/ReplayFrameRenderer.h"
#include "System/ReplayStorageSubsystem.h"
#include "System/ReplayPlaybackSubsystem.h"
#include "System/ReplaySessionActor.h"

#define LOCTEXT_NAMESPACE "ReplayWidget"

namespace ReplayWidgetLayout
{
	static const FLinearColor ButtonTint(0.10f, 0.12f, 0.15f, 0.95f);
	static const FMargin PanelPadding(16.f, 14.f);
	static constexpr float RowSpacing = 8.f;
}

bool UReplayWidget::Initialize()
{
	const bool bFirstInit = Super::Initialize();

	// Has to happen here, not in NativeConstruct: once RebuildWidget has run, a widget tree added
	// afterwards never takes over the Slate hierarchy.
	BuildFallbackLayout();

	return bFirstInit;
}

void UReplayWidget::NativeConstruct()
{
	Super::NativeConstruct();

	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();

	if (SpeedSteps.Num() == 0)
	{
		SpeedSteps = Settings->PlaybackSpeedSteps;
	}

	if (SpeedSteps.Num() == 0)
	{
		SpeedSteps = { 1.f, 2.f, 4.f, 8.f, 16.f };
	}

	if (PlaybackSpeed <= 0.f)
	{
		PlaybackSpeed = FMath::Max(0.1f, Settings->DefaultPlaybackSpeed);
	}

	bLoop = Settings->bLoopPlayback;

	if (PlayPauseButton)
	{
		PlayPauseButton->OnClicked.AddUniqueDynamic(this, &UReplayWidget::HandlePlayPauseClicked);
	}

	if (SpeedButton)
	{
		SpeedButton->OnClicked.AddUniqueDynamic(this, &UReplayWidget::HandleSpeedClicked);
	}

	if (CloseButton)
	{
		CloseButton->OnClicked.AddUniqueDynamic(this, &UReplayWidget::HandleCloseClicked);
	}

	if (MenuButton)
	{
		MenuButton->OnClicked.AddUniqueDynamic(this, &UReplayWidget::HandleMenuClicked);
	}

	if (SaveButton)
	{
		SaveButton->OnClicked.AddUniqueDynamic(this, &UReplayWidget::HandleSaveClicked);
	}

	if (TimeSlider)
	{
		TimeSlider->OnValueChanged.AddUniqueDynamic(this, &UReplayWidget::HandleSliderValueChanged);
		TimeSlider->OnMouseCaptureBegin.AddUniqueDynamic(this, &UReplayWidget::HandleSliderCaptureBegin);
		TimeSlider->OnMouseCaptureEnd.AddUniqueDynamic(this, &UReplayWidget::HandleSliderCaptureEnd);
	}

	// The plugin's WBP_ReplayWindow authors its own layout, so BuildFallbackLayout - until now the only place
	// that styled the buttons - never runs for it, and Play / speed / Save / Close stayed grey Slate buttons.
	// Style whatever is bound here instead. The owning player is known by now, so the faction look
	// (HudStyles) is resolved for the right player as well.
	for (UButton* Knopf : { PlayPauseButton.Get(), SpeedButton.Get(), SaveButton.Get(), MenuButton.Get(), CloseButton.Get() })
	{
		if (!Knopf)
		{
			continue;
		}
		WendeKnopfstilAn(Knopf);
		if (UTextBlock* Beschriftung = Cast<UTextBlock>(Knopf->GetContent()))
		{
			WendeTextstilAn(Beschriftung);
		}
	}

	ApplyMaterials();
	LoadReplayFromStorage();
	PruefeSchonGespeichert();

	// Try the viewport playback. It declines by itself when the recording predates unit states or the
	// setting is off, and the widget then simply stays the minimap replay it has always been.
	if (UReplayPlaybackSubsystem* Playback = UReplayPlaybackSubsystem::Get(this))
	{
		bViewportPlaybackActive = Playback->BeginPlayback();

		if (bViewportPlaybackActive)
		{
			// The viewport is the main picture now, so the map shrinks into a corner overlay.
			ApplyMinimapOverlayLayout();

			// One clock for both pictures: the subsystem owns the time and this widget follows it.
			// Two independent clocks drift apart within seconds at 6x and then show different moments.
			PlaybackSpeed = FMath::Min(PlaybackSpeed, Settings->MaxPlaybackSpeed);
			Playback->SetSpeed(PlaybackSpeed);
		}
	}

	if (bAutoPlayOnOpen)
	{
		PlayReplay();
	}
	else
	{
		RefreshLabels();
	}
}

void UReplayWidget::NativeDestruct()
{
	bPlaying = false;

	// Closing the window by any route (including being torn down with the HUD) has to end the
	// playback - otherwise the proxies stay behind and the live units stay hidden.
	if (bViewportPlaybackActive)
	{
		// Same rule as CloseReplay: a shared viewing is ended by the server, not by one guest's window
		// going away.
		bool bMayEnd = true;
		if (const AReplaySessionActor* Session = AReplaySessionActor::Find(this))
		{
			bMayEnd = !Session->IsSharedPlaybackActive();
		}

		if (bMayEnd)
		{
			if (UReplayPlaybackSubsystem* Playback = UReplayPlaybackSubsystem::Get(this))
			{
				Playback->EndPlayback();
			}
		}

		bViewportPlaybackActive = false;
	}

	Recording.Reset();

	Super::NativeDestruct();
}

void UReplayWidget::AktualisiereVollbildgroesse()
{
	if (!OverlayCanvas)
	{
		return;
	}

	const float Skalierung = UWidgetLayoutLibrary::GetViewportScale(this);
	if (Skalierung <= KINDA_SMALL_NUMBER)
	{
		return;
	}

	const FVector2D Groesse = UWidgetLayoutLibrary::GetViewportSize(this) / Skalierung;
	if (Groesse.X < 1.f || Groesse.Y < 1.f || Groesse.Equals(LetzteVollbildgroesse, 1.f))
	{
		return;
	}

	LetzteVollbildgroesse = Groesse;
	SetDesiredSizeInViewport(Groesse);
}

void UReplayWidget::NativeTick(const FGeometry& MyGeometry, float InDeltaTime)
{
	Super::NativeTick(MyGeometry, InDeltaTime);

	// Minimap turns with the camera like the in-game one (UMinimapWidget: -90 - camera yaw): what the camera looks
	// at stays "up". The click mapping needs nothing extra - AbsoluteToLocal already undoes the render transform.
	if (GetDefault<UReplayModuleSettings>()->bRotateMinimapWithCamera)
	{
		const APlayerController* PC = GetOwningPlayer();
		if (PC && PC->PlayerCameraManager)
		{
			const float Winkel = MapRotationAngle - PC->PlayerCameraManager->GetCameraRotation().Yaw;
			if (MapImage)
			{
				MapImage->SetRenderTransformAngle(Winkel);
			}
			if (BackgroundImage)
			{
				BackgroundImage->SetRenderTransformAngle(Winkel);
			}
		}
	}

	// Bildschirmgroesse nachfuehren: ein Fenster kann waehrend der Wiedergabe skaliert werden, und
	// eine einmal gesetzte feste Groesse waere danach falsch.
	if (OverlayCanvas)
	{
		AktualisiereVollbildgroesse();
	}

	// Einmal melden, wo die beiden Rahmen wirklich gelandet sind. Erst nach dem ersten Zeichnen -
	// vorher ist die zwischengespeicherte Geometrie leer, und eine Null wuerde wie ein Fehler aussehen.
	if (bLageMelden && MapFrame && ControlFrame)
	{
		const FGeometry& Fenster = GetCachedGeometry();
		const FGeometry& Karte = MapFrame->GetCachedGeometry();
		const FGeometry& Leiste = ControlFrame->GetCachedGeometry();

		if (Fenster.GetLocalSize().X > 1.f && Karte.GetLocalSize().X > 1.f)
		{
			bLageMelden = false;

			// RELATIV zum Fenster rechnen. GetAbsolutePosition liefert Desktop-Koordinaten; das
			// Spielfenster liegt selten bei 0/0, und ohne den Abzug sieht eine Ecke wie die andere aus.
			const FVector2D FensterP  = Fenster.GetAbsolutePosition();
			const FVector2D FensterGr = Fenster.GetAbsoluteSize();
			const FVector2D KarteP    = Karte.GetAbsolutePosition() - FensterP;
			const FVector2D KarteGr   = Karte.GetAbsoluteSize();
			const FVector2D LeisteP   = Leiste.GetAbsolutePosition() - FensterP;
			const FVector2D LeisteGr  = Leiste.GetAbsoluteSize();

			// Abstaende zu den Raendern, in denen die Vorgabe direkt ablesbar ist: die Karte gehoert
			// unten links (links und unten klein), die Bedienleiste unten mittig (links und rechts gleich).
			UE_LOG(LogReplayModule, Display,
				TEXT("Replay-UI Lage: Fenster %.0fx%.0f | Karte %.0fx%.0f, Rand links %.0f unten %.0f | Bedienleiste %.0fx%.0f, Rand links %.0f rechts %.0f unten %.0f"),
				FensterGr.X, FensterGr.Y,
				KarteGr.X, KarteGr.Y, KarteP.X, FensterGr.Y - (KarteP.Y + KarteGr.Y),
				LeisteGr.X, LeisteGr.Y, LeisteP.X, FensterGr.X - (LeisteP.X + LeisteGr.X),
				FensterGr.Y - (LeisteP.Y + LeisteGr.Y));
		}
	}

	if (!bPlaying || !Recording.IsValid())
	{
		return;
	}

	const float Duration = ReplayInfo.DurationSeconds;
	if (Duration <= 0.f)
	{
		return;
	}

	if (UReplayPlaybackSubsystem* Playback = bViewportPlaybackActive ? UReplayPlaybackSubsystem::Get(this) : nullptr)
	{
		// The subsystem advances the time because it also has to move the proxies; the widget just
		// reads it, so the minimap always shows the same moment as the viewport.
		PlaybackTime = Playback->GetPlaybackTime();
		bPlaying = !Playback->IsPaused();
	}
	else
	{
		PlaybackTime += InDeltaTime * PlaybackSpeed;

		if (PlaybackTime >= Duration)
		{
			if (bLoop)
			{
				PlaybackTime = FMath::Fmod(PlaybackTime, Duration);
			}
			else
			{
				PlaybackTime = Duration;
				bPlaying = false;
			}
		}
	}

	RefreshFrame();
	RefreshLabels();
}

bool UReplayWidget::LoadReplayFromStorage()
{
	UReplayStorageSubsystem* Storage = UReplayStorageSubsystem::Get(this);
	if (!Storage || !Storage->HasReplay())
	{
		UE_LOG(LogReplayModule, Log, TEXT("The replay window opened without a recording to show."));
		return false;
	}

	Recording = Storage->GetRecording();
	ReplayInfo = Storage->GetReplayInfo();

	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();
	const int32 Size = RenderTextureSize > 0 ? RenderTextureSize : Settings->PlaybackTextureSize;

	if (!Renderer)
	{
		Renderer = NewObject<UReplayFrameRenderer>(this);
	}

	Renderer->Configure(Size);
	Renderer->SetRecording(Recording);

	// A recording carries its own terrain pixels only when the project stored them; otherwise the
	// live texture on the storage subsystem is the terrain layer.
	UTexture2D* Background = Renderer->GetBackgroundTexture();
	if (!Background && !Storage->bAusDateiGeladen)
	{
		// Nur bei einer EBEN GESPIELTEN Partie einspringen. Eine aus der Datei geladene Aufnahme wird
		// aus dem Menue geoeffnet - die lebende Textur zeigt dann die Menuekarte statt der Karte, auf
		// der gespielt wurde. Lieber gar kein Gelaende als das falsche.
		Background = Storage->GetBackgroundTexture();
	}

	if (!Background && Storage->bAusDateiGeladen)
	{
		UE_LOG(LogReplayModule, Warning,
			TEXT("Geladene Aufnahme ohne eigene Gelaendepixel - die Karte bleibt leer. Neu aufnehmen, dann ist das Gelaende dabei."));
	}

	if (MapMaterialInstance)
	{
		MapMaterialInstance->SetTextureParameterValue(MarkerTextureParameterName, Renderer->GetReplayTexture());

		if (Background)
		{
			MapMaterialInstance->SetTextureParameterValue(BackgroundTextureParameterName, Background);
		}
	}
	else if (MapImage)
	{
		MapImage->SetBrushFromTexture(Renderer->GetReplayTexture(), false);
	}

	if (BackgroundImage)
	{
		// A map material draws the terrain itself (TopographyTexture). The separate square terrain image would then
		// show around a round map's circle - not used for the round map.
		if (Background && !(MapMaterialInstance && GetDefault<UReplayModuleSettings>()->bRoundMinimap))
		{
			BackgroundImage->SetBrushFromTexture(Background, false);
			BackgroundImage->SetVisibility(ESlateVisibility::HitTestInvisible);
		}
		else
		{
			BackgroundImage->SetVisibility(ESlateVisibility::Collapsed);
		}
	}

	if (TitleText)
	{
		TitleText->SetText(FText::Format(
			LOCTEXT("ReplayTitleFormat", "Replay - {0}"),
			FText::FromString(ReplayInfo.MapName)));
	}

	PlaybackTime = 0.f;
	CurrentFrame = INDEX_NONE;
	RefreshFrame(/*bForce=*/true);
	RefreshLabels();

	return true;
}

void UReplayWidget::PlayReplay()
{
	if (!Recording.IsValid())
	{
		return;
	}

	// Restarting from the end feels less broken than a play button that does nothing.
	if (!bLoop && PlaybackTime >= ReplayInfo.DurationSeconds)
	{
		PlaybackTime = 0.f;
	}

	bPlaying = true;

	// In a shared session the request goes through the server, so pressing play here starts it for
	// everyone rather than desyncing this viewer from the rest.
	if (AReplaySessionActor* Session = AReplaySessionActor::Find(this))
	{
		if (Session->IsSharedPlaybackActive())
		{
			Session->RequestPaused(false);
			RefreshLabels();
			return;
		}
	}

	if (UReplayPlaybackSubsystem* Playback = UReplayPlaybackSubsystem::Get(this))
	{
		Playback->SetPaused(false);
	}

	RefreshLabels();
}

void UReplayWidget::PauseReplay()
{
	bPlaying = false;

	if (AReplaySessionActor* Session = AReplaySessionActor::Find(this))
	{
		if (Session->IsSharedPlaybackActive())
		{
			Session->RequestPaused(true);
			RefreshLabels();
			return;
		}
	}

	if (UReplayPlaybackSubsystem* Playback = UReplayPlaybackSubsystem::Get(this))
	{
		Playback->SetPaused(true);
	}

	RefreshLabels();
}

void UReplayWidget::ToggleReplayPlayback()
{
	if (bPlaying)
	{
		PauseReplay();
	}
	else
	{
		PlayReplay();
	}
}

void UReplayWidget::SetReplaySpeed(float NewSpeed)
{
	// Capped at the setting (6x) while the viewport plays: past that the proxies jump from recorded
	// frame to recorded frame instead of gliding, because the recording interval becomes the limit.
	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();
	const float Ceiling = bViewportPlaybackActive ? Settings->MaxPlaybackSpeed : 100.f;
	PlaybackSpeed = FMath::Clamp(NewSpeed, 0.1f, Ceiling);

	if (AReplaySessionActor* Session = AReplaySessionActor::Find(this))
	{
		if (Session->IsSharedPlaybackActive())
		{
			Session->RequestSpeed(PlaybackSpeed);
			RefreshLabels();
			return;
		}
	}

	if (UReplayPlaybackSubsystem* Playback = UReplayPlaybackSubsystem::Get(this))
	{
		Playback->SetSpeed(PlaybackSpeed);
	}

	RefreshLabels();
}

void UReplayWidget::CycleReplaySpeed()
{
	if (SpeedSteps.Num() == 0)
	{
		return;
	}

	int32 NextIndex = 0;
	for (int32 Index = 0; Index < SpeedSteps.Num(); ++Index)
	{
		if (FMath::IsNearlyEqual(SpeedSteps[Index], PlaybackSpeed, 0.01f))
		{
			NextIndex = (Index + 1) % SpeedSteps.Num();
			break;
		}
	}

	SetReplaySpeed(SpeedSteps[NextIndex]);
}

void UReplayWidget::SeekToNormalized(float Alpha)
{
	SeekToTime(FMath::Clamp(Alpha, 0.f, 1.f) * ReplayInfo.DurationSeconds);
}

void UReplayWidget::SeekToTime(float TimeSeconds)
{
	PlaybackTime = FMath::Clamp(TimeSeconds, 0.f, FMath::Max(0.f, ReplayInfo.DurationSeconds));

	// Seeking has to re-seat every proxy, forwards and backwards alike - and in a shared session it
	// must move everyone, which is why it goes through the server there.
	bool bHandled = false;
	if (AReplaySessionActor* Session = AReplaySessionActor::Find(this))
	{
		if (Session->IsSharedPlaybackActive())
		{
			Session->RequestSeek(PlaybackTime);
			bHandled = true;
		}
	}

	if (!bHandled)
	{
		if (UReplayPlaybackSubsystem* Playback = UReplayPlaybackSubsystem::Get(this))
		{
			Playback->SeekToTime(PlaybackTime);
		}
	}

	RefreshFrame();
	RefreshLabels();
}

void UReplayWidget::CloseReplay()
{
	bPlaying = false;

	// Puts the proxies away and unhides the live units, so closing the window leaves the level
	// exactly as it was before the replay started.
	//
	// In a shared session only the server may end it - a guest closing their window should leave the
	// viewing running for everyone else, and the server's StopSharedPlayback is the way out.
	bool bMayEnd = true;
	if (const AReplaySessionActor* Session = AReplaySessionActor::Find(this))
	{
		bMayEnd = !Session->IsSharedPlaybackActive();
	}

	if (bMayEnd)
	{
		if (UReplayPlaybackSubsystem* Playback = UReplayPlaybackSubsystem::Get(this))
		{
			Playback->EndPlayback();
		}
	}

	bViewportPlaybackActive = false;
	RemoveFromParent();

	// Siehe UReplayModuleSettings::MapAfterClose: nur der, der die Wiedergabe beenden durfte,
	// reist auch - ein Gast in einer geteilten Sitzung bleibt, wo er ist.
	if (!bMayEnd)
	{
		return;
	}

	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();
	if (!Settings || Settings->MapAfterClose.IsNull())
	{
		return;
	}

	if (UWorld* World = GetWorld())
	{
		const FString Ziel = Settings->MapAfterClose.ToSoftObjectPath().GetLongPackageName();
		UE_LOG(LogTemp, Warning, TEXT("[Replay] Schliessen fuehrt zurueck nach '%s'."), *Ziel);
		UGameplayStatics::OpenLevel(World, FName(*Ziel));
	}
}

void UReplayWidget::HandlePlayPauseClicked()
{
	ToggleReplayPlayback();
}

void UReplayWidget::HandleSpeedClicked()
{
	CycleReplaySpeed();
}

void UReplayWidget::HandleCloseClicked()
{
	CloseReplay();
}

void UReplayWidget::ToggleGameMenu()
{
	// Das Wiedergabe-Subsystem haelt die Liste der eingeklappten Menues - der Knopf soll nur
	// umschalten, nicht selbst nach Widgets suchen.
	if (UWorld* World = GetWorld())
	{
		if (UReplayPlaybackSubsystem* Playback = World->GetSubsystem<UReplayPlaybackSubsystem>())
		{
			Playback->ToggleGameMenu();
		}
	}
}

void UReplayWidget::HandleMenuClicked()
{
	ToggleGameMenu();
}

void UReplayWidget::HandleSliderValueChanged(float Value)
{
	// RefreshLabels writes the slider itself while playing; without this guard that write would
	// come straight back here and fight the playhead.
	if (bUpdatingSlider)
	{
		return;
	}

	SeekToNormalized(Value);
}

void UReplayWidget::HandleSliderCaptureBegin()
{
	bWasPlayingBeforeScrub = bPlaying;
	bPlaying = false;
}

void UReplayWidget::HandleSliderCaptureEnd()
{
	if (bWasPlayingBeforeScrub)
	{
		PlayReplay();
	}
}

void UReplayWidget::RefreshFrame(bool bForce)
{
	if (!Renderer || !Recording.IsValid())
	{
		return;
	}

	const int32 FrameIndex = Recording->FindFrameIndexForTime(PlaybackTime);
	if (FrameIndex == INDEX_NONE)
	{
		return;
	}

	// Rendering is a full CPU pass over the texture, so it only runs when the frame actually moved.
	if (!bForce && FrameIndex == CurrentFrame)
	{
		return;
	}

	CurrentFrame = FrameIndex;
	Renderer->RenderFrame(FrameIndex);

	// The brush caches the texture pointer, so it has to be rebound whenever the texture is new.
	if (!MapMaterialInstance && MapImage)
	{
		MapImage->SetBrushFromTexture(Renderer->GetReplayTexture(), false);
	}

	OnReplayFrameChanged(FrameIndex, Recording->Frames[FrameIndex].TimeSeconds);
}

void UReplayWidget::RefreshLabels()
{
	if (TimeSlider)
	{
		const float Duration = ReplayInfo.DurationSeconds;
		const float Alpha = Duration > 0.f ? FMath::Clamp(PlaybackTime / Duration, 0.f, 1.f) : 0.f;

		bUpdatingSlider = true;
		TimeSlider->SetValue(Alpha);
		bUpdatingSlider = false;
	}

	if (TimeText)
	{
		const int32 CurrentSeconds = FMath::FloorToInt(PlaybackTime);
		const int32 TotalSeconds = FMath::FloorToInt(ReplayInfo.DurationSeconds);

		TimeText->SetText(FText::FromString(FString::Printf(
			TEXT("%02d:%02d / %02d:%02d"),
			CurrentSeconds / 60, CurrentSeconds % 60,
			TotalSeconds / 60, TotalSeconds % 60)));
	}

	if (SpeedText)
	{
		SpeedText->SetText(FText::FromString(FString::Printf(TEXT("%gx"), PlaybackSpeed)));
	}

	if (PlayPauseText)
	{
		PlayPauseText->SetText(bPlaying
			? LOCTEXT("ReplayPause", "Pause")
			: LOCTEXT("ReplayPlay", "Play"));
	}
}

void UReplayWidget::ApplyStyleFromSettings()
{
	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();
	if (!Settings)
	{
		return;
	}

	// Only fill what the widget left empty. A Blueprint that set a material deliberately keeps it -
	// the project setting is the default for everyone else, not an override.
	auto Uebernehmen = [](TObjectPtr<UMaterialInterface>& Ziel, const TSoftObjectPtr<UMaterialInterface>& Quelle)
	{
		if (Ziel || Quelle.IsNull())
		{
			return;
		}

		if (UMaterialInterface* Geladen = Quelle.LoadSynchronous())
		{
			Ziel = Geladen;
		}
	};

	// Round minimap: the project's map material and ring replace the widget's own square ones.
	if (Settings->bRoundMinimap)
	{
		if (UMaterialInterface* Ring = Settings->ResolveUIMaterial(GetOwningPlayer(), UReplayModuleSettings::EReplayUIMaterial::Frame))
		{
			FrameMaterial = Ring;
		}
	}
	if (!Settings->MinimapMaterial.IsNull())
	{
		if (UMaterialInterface* Karte = Settings->MinimapMaterial.LoadSynchronous())
		{
			MapMaterial = Karte;
		}
	}

	// Faction look of the player (HudStyles) first, then the plain defaults.
	if (!BorderMaterial) { BorderMaterial = Settings->ResolveUIMaterial(GetOwningPlayer(), UReplayModuleSettings::EReplayUIMaterial::Border); }
	if (!FrameMaterial) { FrameMaterial = Settings->ResolveUIMaterial(GetOwningPlayer(), UReplayModuleSettings::EReplayUIMaterial::Frame); }
	Uebernehmen(BorderMaterial, Settings->BorderMaterial);
	Uebernehmen(FrameMaterial, Settings->FrameMaterial);
	Uebernehmen(BackdropMaterial, Settings->BackdropMaterial);
}

void UReplayWidget::ApplyMaterials()
{
	ApplyStyleFromSettings();

	if (MapMaterial && MapImage)
	{
		MapImage->SetBrushFromMaterial(MapMaterial);
		MapMaterialInstance = MapImage->GetDynamicMaterial();
	}

	if (FrameMaterial && FrameImage)
	{
		FrameImage->SetBrushFromMaterial(FrameMaterial);
		FrameImage->SetVisibility(ESlateVisibility::HitTestInvisible);
	}
	else if (FrameImage)
	{
		FrameImage->SetVisibility(ESlateVisibility::Collapsed);
	}

	if (RootBorder)
	{
		// A dedicated border material wins over the backdrop: it is the one meant to draw the frame.
		if (BorderMaterial)
		{
			RootBorder->SetBrushFromMaterial(BorderMaterial);
		}
		else if (BackdropMaterial)
		{
			RootBorder->SetBrushFromMaterial(BackdropMaterial);
		}
		else
		{
			RootBorder->SetBrushColor(BackdropColor);
		}
	}

	if (MapImage)
	{
		MapImage->SetRenderTransformAngle(MapRotationAngle);
	}

	if (BackgroundImage)
	{
		BackgroundImage->SetRenderTransformAngle(MapRotationAngle);
	}
}

void UReplayWidget::BuildFallbackLayout()
{
	// A Blueprint subclass that authored its own hierarchy owns the layout - never fight it.
	if (!WidgetTree || WidgetTree->RootWidget)
	{
		return;
	}

	UBorder* Backdrop = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), TEXT("RootBorder"));
	if (!Backdrop)
	{
		UE_LOG(LogReplayModule, Warning, TEXT("%s: could not build the fallback replay layout."), *GetName());
		return;
	}

	Backdrop->SetBrushColor(BackdropColor);
	Backdrop->SetPadding(ReplayWidgetLayout::PanelPadding);
	Backdrop->SetHorizontalAlignment(HAlign_Center);
	Backdrop->SetVerticalAlignment(VAlign_Center);
	WidgetTree->RootWidget = Backdrop;
	RootBorder = Backdrop;

	// Controls to the left of the map rather than under it. Stacked vertically the window claimed a
	// lot of screen height, and height is what a top-down RTS view can least afford to lose.
	UHorizontalBox* MainRow = WidgetTree->ConstructWidget<UHorizontalBox>(UHorizontalBox::StaticClass(), TEXT("MainRow"));
	if (!MainRow)
	{
		return;
	}
	Backdrop->SetContent(MainRow);

	UVerticalBox* Column = WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass(), TEXT("ReplayColumn"));
	if (!Column)
	{
		return;
	}

	if (UHorizontalBoxSlot* ColumnSlot = MainRow->AddChildToHorizontalBox(Column))
	{
		ColumnSlot->SetVerticalAlignment(VAlign_Bottom);
		ColumnSlot->SetPadding(FMargin(0.f, 0.f, ReplayWidgetLayout::RowSpacing * 2.f, 0.f));
		ColumnSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
	}

	// --- Title ---
	{
		UTextBlock* Title = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("TitleText"));
		if (Title)
		{
			Title->SetText(LOCTEXT("ReplayTitle", "Replay"));
			Title->SetJustification(ETextJustify::Center);
			Title->SetVisibility(ESlateVisibility::HitTestInvisible);

			if (UVerticalBoxSlot* TitleSlot = Column->AddChildToVerticalBox(Title))
			{
				TitleSlot->SetPadding(FMargin(0.f, 0.f, 0.f, ReplayWidgetLayout::RowSpacing));
				TitleSlot->SetHorizontalAlignment(HAlign_Center);
				TitleSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
			}

			TitleText = Title;
		}
	}

	// --- Picture: terrain, markers and an optional frame stacked on top of each other ---
	{
		USizeBox* MapBox = WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass(), TEXT("MapBox"));
		UOverlay* MapOverlay = WidgetTree->ConstructWidget<UOverlay>(UOverlay::StaticClass(), TEXT("MapOverlay"));

		if (MapBox && MapOverlay)
		{
			MapBox->SetWidthOverride(MapDisplaySize);
			MapBox->SetHeightOverride(MapDisplaySize);
			MapBox->SetContent(MapOverlay);
			MapSizeBox = MapBox;

			UImage* Background = WidgetTree->ConstructWidget<UImage>(UImage::StaticClass(), TEXT("BackgroundImage"));
			if (Background)
			{
				Background->SetVisibility(ESlateVisibility::HitTestInvisible);
				if (UOverlaySlot* BackgroundSlot = MapOverlay->AddChildToOverlay(Background))
				{
					BackgroundSlot->SetHorizontalAlignment(HAlign_Fill);
					BackgroundSlot->SetVerticalAlignment(VAlign_Fill);
				}
				BackgroundImage = Background;
			}

			UImage* Map = WidgetTree->ConstructWidget<UImage>(UImage::StaticClass(), TEXT("MapImage"));
			if (Map)
			{
				Map->SetVisibility(ESlateVisibility::HitTestInvisible);
				if (UOverlaySlot* MapSlot = MapOverlay->AddChildToOverlay(Map))
				{
					MapSlot->SetHorizontalAlignment(HAlign_Fill);
					MapSlot->SetVerticalAlignment(VAlign_Fill);
				}
				MapImage = Map;
			}

			UImage* Frame = WidgetTree->ConstructWidget<UImage>(UImage::StaticClass(), TEXT("FrameImage"));
			if (Frame)
			{
				Frame->SetVisibility(ESlateVisibility::Collapsed);
				if (UOverlaySlot* FrameSlot = MapOverlay->AddChildToOverlay(Frame))
				{
					FrameSlot->SetHorizontalAlignment(HAlign_Fill);
					FrameSlot->SetVerticalAlignment(VAlign_Fill);
				}
				FrameImage = Frame;
			}

			if (UHorizontalBoxSlot* MapBoxSlot = MainRow->AddChildToHorizontalBox(MapBox))
			{
				MapBoxSlot->SetVerticalAlignment(VAlign_Bottom);
				MapBoxSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
			}
		}
	}

	// --- Scrub slider ---
	{
		USlider* Slider = WidgetTree->ConstructWidget<USlider>(USlider::StaticClass(), TEXT("TimeSlider"));
		if (Slider)
		{
			Slider->SetMinValue(0.f);
			Slider->SetMaxValue(1.f);
			Slider->SetValue(0.f);

			if (UVerticalBoxSlot* SliderSlot = Column->AddChildToVerticalBox(Slider))
			{
				SliderSlot->SetHorizontalAlignment(HAlign_Fill);
				SliderSlot->SetPadding(FMargin(0.f, 0.f, 0.f, ReplayWidgetLayout::RowSpacing));
				SliderSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
			}

			TimeSlider = Slider;
		}
	}

	// --- Controls ---
	{
		UHorizontalBox* Controls = WidgetTree->ConstructWidget<UHorizontalBox>(UHorizontalBox::StaticClass(), TEXT("ControlsRow"));
		if (!Controls)
		{
			return;
		}

		if (UVerticalBoxSlot* ControlsSlot = Column->AddChildToVerticalBox(Controls))
		{
			ControlsSlot->SetHorizontalAlignment(HAlign_Fill);
			ControlsSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
		}

		// Small helper so the three buttons below stay identical without repeating eight lines.
		auto MakeButton = [&](const FName& ButtonName, const FName& LabelName, const FText& Label,
			TObjectPtr<UButton>& OutButton, TObjectPtr<UTextBlock>& OutLabel)
		{
			UButton* Button = WidgetTree->ConstructWidget<UButton>(UButton::StaticClass(), ButtonName);
			UTextBlock* Text = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), LabelName);
			if (!Button || !Text)
			{
				return;
			}

			Text->SetText(Label);
			Text->SetJustification(ETextJustify::Center);
			WendeTextstilAn(Text);
			Button->SetContent(Text);
			Button->SetBackgroundColor(ReplayWidgetLayout::ButtonTint);
			WendeKnopfstilAn(Button);

			if (UHorizontalBoxSlot* ButtonSlot = Controls->AddChildToHorizontalBox(Button))
			{
				ButtonSlot->SetPadding(FMargin(0.f, 0.f, ReplayWidgetLayout::RowSpacing, 0.f));
				ButtonSlot->SetVerticalAlignment(VAlign_Center);
			}

			OutButton = Button;
			OutLabel = Text;
		};

		MakeButton(TEXT("PlayPauseButton"), TEXT("PlayPauseText"), LOCTEXT("ReplayPlay", "Play"), PlayPauseButton, PlayPauseText);
		MakeButton(TEXT("SpeedButton"), TEXT("SpeedText"), LOCTEXT("ReplaySpeed", "4x"), SpeedButton, SpeedText);

		UTextBlock* Time = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("TimeText"));
		if (Time)
		{
			Time->SetText(LOCTEXT("ReplayTimeZero", "00:00 / 00:00"));
			Time->SetVisibility(ESlateVisibility::HitTestInvisible);
			WendeTextstilAn(Time);

			if (UHorizontalBoxSlot* TimeSlot = Controls->AddChildToHorizontalBox(Time))
			{
				TimeSlot->SetPadding(FMargin(ReplayWidgetLayout::RowSpacing, 0.f));
				TimeSlot->SetVerticalAlignment(VAlign_Center);
				TimeSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
			}

			TimeText = Time;
		}

		TObjectPtr<UTextBlock> CloseLabel = nullptr;
		MakeButton(TEXT("SaveButton"), TEXT("SaveText"), LOCTEXT("ReplaySave", "Save"), SaveButton, SaveText);
		MakeButton(TEXT("MenuButton"), TEXT("MenuText"), LOCTEXT("ReplayMenu", "Menu"), MenuButton, MenuText);
		MakeButton(TEXT("CloseButton"), TEXT("CloseText"), LOCTEXT("ReplayClose", "Close"), CloseButton, CloseLabel);
	}
}

FReply UReplayWidget::NativeOnMouseButtonDown(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent)
{
	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();
	if (!Settings->bMinimapClickJumpsCamera || !MapImage)
	{
		return Super::NativeOnMouseButtonDown(InGeometry, InMouseEvent);
	}

	// Die Geometrie der KARTE, nicht die des Fensters: das Fenster enthaelt auch Knoepfe und
	// Beschriftungen, und ein Klick darauf wuerde die Kamera sonst irgendwohin schicken.
	const FGeometry& Karte = MapImage->GetCachedGeometry();
	const FVector2D Lokal = Karte.AbsoluteToLocal(InMouseEvent.GetScreenSpacePosition());
	const FVector2D Groesse = Karte.GetLocalSize();

	if (Groesse.X <= 0.0 || Groesse.Y <= 0.0
		|| Lokal.X < 0.0 || Lokal.Y < 0.0 || Lokal.X > Groesse.X || Lokal.Y > Groesse.Y)
	{
		return Super::NativeOnMouseButtonDown(InGeometry, InMouseEvent);
	}

	// KEINE Ruecktransformation der Anzeigedrehung.
	//
	// Die Karte wird zur Anzeige um MapRotationAngle gedreht (Vorgabe -90 Grad), und der erste
	// Versuch rechnete diese Drehung von Hand wieder heraus. Das war einmal zu viel: FGeometry
	// rechnet AbsoluteToLocal ueber AccumulatedRenderTransform, und darin STECKT die Renderdrehung
	// bereits. Lokal.X/Y liegen also schon im ungedrehten Raum des Bildes. Die zweite Drehung hat
	// den Sprung um 90 Grad versetzt landen lassen - und am Vorzeichen zu drehen haette daraus nur
	// 180 Grad gemacht.
	//
	// Die Achsen passen damit direkt: FReplayRecording::WorldToNormalized legt Welt-X auf U und
	// Welt-Y auf V, und der Renderer zeichnet U als Pixel-X und V als Pixel-Y.
	const double U = Lokal.X / Groesse.X;
	const double V = Lokal.Y / Groesse.Y;

	// Round map: the corners outside the circle show nothing, a click there must not move the camera.
	const bool bAusserhalbKreis = Settings->bRoundMinimap && FMath::Square(U - 0.5) + FMath::Square(V - 0.5) > 0.25;

	if (U < 0.0 || U > 1.0 || V < 0.0 || V > 1.0 || bAusserhalbKreis)
	{
		return Super::NativeOnMouseButtonDown(InGeometry, InMouseEvent);
	}

	if (UReplayPlaybackSubsystem* Playback = UReplayPlaybackSubsystem::Get(this))
	{
		if (Playback->JumpCameraToNormalized(static_cast<float>(U), static_cast<float>(V)))
		{
			return FReply::Handled();
		}
	}

	return Super::NativeOnMouseButtonDown(InGeometry, InMouseEvent);
}

void UReplayWidget::ApplyMinimapOverlayLayout()
{
	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();

	MapDisplaySize = Settings->MinimapOverlaySize;

	if (MapSizeBox)
	{
		MapSizeBox->SetWidthOverride(MapDisplaySize);
		MapSizeBox->SetHeightOverride(MapDisplaySize);
	}


	// Die Karte muss Mausklicks annehmen koennen, sonst laeuft der Klicksprung ins Leere: im
	// Aufbau steht sie auf HitTestInvisible, damit sie Klicks an die Knoepfe darunter durchreicht.
	if (MapImage && Settings->bMinimapClickJumpsCamera)
	{
		MapImage->SetVisibility(ESlateVisibility::Visible);
	}

	const FVector2D Anchor = Settings->MinimapAnchor;

	// Zwei getrennte Rahmen, wenn die Blaupause eine Leinwand mitbringt.
	//
	// Ein Widget im Viewport hat genau EINEN Anker - Karte unten rechts und Bedienleiste unten
	// mittig gehen damit nicht in einem Kasten. Also fuellt das Widget den Bildschirm und die
	// Leinwand verteilt die beiden Rahmen. Ohne Leinwand bleibt es beim alten gemeinsamen Kasten,
	// damit ein aelteres Widget nicht kaputtgeht.
	if (OverlayCanvas && MapFrame && ControlFrame)
	{
		// Das Fenster MUSS den Bildschirm fuellen, sonst hat die Leinwand keine Flaeche und die
		// Anker der beiden Rahmen zeigen ins Leere.
		//
		// Gemessene Falle: Anker auf (0,0,1,1) zu setzen genuegt nicht. Der Viewport-Slot bleibt
		// dabei auf Selbstgroesse, und das Fenster schrumpfte auf den Umriss seines Inhalts - im
		// Messlauf 837x695 statt 1280x720, weshalb Karte und Bedienleiste weiter beieinander
		// sassen, obwohl im Log die richtigen Anker standen. Eine ausdrueckliche Groesse raeumt das
		// aus; die Skalierung muss dabei heraus, weil SetDesiredSizeInViewport in Slate-Einheiten
		// rechnet und GetViewportSize in Bildpunkten.
		SetAnchorsInViewport(FAnchors(0.f, 0.f));
		SetAlignmentInViewport(FVector2D::ZeroVector);
		SetPositionInViewport(FVector2D::ZeroVector, false);
		AktualisiereVollbildgroesse();

		// Der Wurzelrahmen fuellt jetzt den ganzen Bildschirm - er MUSS durchsichtig sein, sonst
		// liegt eine dunkle Scheibe ueber dem Replay, das man sehen will.
		//
		// Und er muss seinen Inhalt FUELLEN statt ihn zu zentrieren. Im Aufbau steht er auf
		// HAlign_Center/VAlign_Center und schrumpft damit auf die Inhaltsgroesse - die Leinwand
		// bekam nie die Bildschirmflaeche, und ohne Flaeche verankert sich nichts. Beide Rahmen
		// landeten deshalb weiter irgendwo beieinander, obwohl die Anker richtig gesetzt waren.
		if (RootBorder)
		{
			RootBorder->SetBrushColor(FLinearColor(0.f, 0.f, 0.f, 0.f));
			RootBorder->SetPadding(FMargin(0.f));
			RootBorder->SetHorizontalAlignment(HAlign_Fill);
			RootBorder->SetVerticalAlignment(VAlign_Fill);

			// Der Rahmen liegt jetzt ueber dem GANZEN Bild. Bliebe er anklickbar, schluckte er jeden
			// Klick in die Welt - Einheiten liessen sich im Replay nicht mehr auswaehlen.
			// SelfHitTestInvisible laesst ihn selbst durch, seine Kinder (die Karte) aber nicht.
			RootBorder->SetVisibility(ESlateVisibility::SelfHitTestInvisible);

			// Die Leinwand direkt in den Wurzelrahmen haengen. Dazwischen liegt im Aufbau eine
			// VerticalBox, deren Slot auf Automatic steht und damit ebenfalls schrumpft.
			if (OverlayCanvas->GetParent() != RootBorder)
			{
				RootBorder->SetContent(OverlayCanvas);
			}

			OverlayCanvas->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
		}

		// Jeder Rahmen bekommt den Hintergrund, den vorher der Wurzelrahmen hatte - oder das
		// eingestellte Rahmenmaterial, damit die beiden aussehen wie aus einem Guss.
		auto Einkleiden = [this](UBorder* Rahmen)
		{
			if (!Rahmen)
			{
				return;
			}

			if (BorderMaterial)
			{
				Rahmen->SetBrushFromMaterial(BorderMaterial);
			}
			else
			{
				Rahmen->SetBrushColor(FLinearColor(0.f, 0.f, 0.f, 0.55f));
			}

			Rahmen->SetPadding(ReplayWidgetLayout::PanelPadding);
		};

		Einkleiden(ControlFrame);
		if (Settings->bRoundMinimap)
		{
			// Round map: no square panel behind it - the ring (FrameImage) is the frame.
			MapFrame->SetBrushColor(FLinearColor(0.f, 0.f, 0.f, 0.f));
			MapFrame->SetPadding(FMargin(0.f));
		}
		else
		{
			Einkleiden(MapFrame);
		}

		// Der Massstab gehoert auf die RAHMEN, nicht auf das Fenster.
		//
		// Das Fenster fuellt jetzt den Bildschirm, und SetRenderScale skaliert um den Drehpunkt -
		// standardmaessig die Mitte. Auf einem bildschirmfuellenden Widget zieht das beide Ecken um
		// 10 Prozent der Bildschirmbreite nach innen; die Karte saesse dann nicht mehr in der Ecke.
		// Je Rahmen mit dem Drehpunkt auf dem eigenen Anker bleibt jeder dort, wo er verankert ist.
		auto Verkleinern = [Settings](UBorder* Rahmen, const FVector2D& Drehpunkt)
		{
			if (Rahmen)
			{
				Rahmen->SetRenderTransformPivot(Drehpunkt);
				Rahmen->SetRenderScale(FVector2D(Settings->ReplayUIScale, Settings->ReplayUIScale));
			}
		};

		Verkleinern(MapFrame, Anchor);
		Verkleinern(ControlFrame, Settings->ControlBarAnchor);

		// Karte: in die Ecke, die MinimapAnchor vorgibt (Vorgabe unten rechts).
		if (UCanvasPanelSlot* MapSlot = Cast<UCanvasPanelSlot>(MapFrame->Slot))
		{
			const float Rand = Settings->MinimapCornerMargin;
			MapSlot->SetAnchors(FAnchors(Anchor.X, Anchor.Y, Anchor.X, Anchor.Y));
			MapSlot->SetAlignment(Anchor);
			MapSlot->SetAutoSize(true);
			MapSlot->SetPosition(FVector2D(Anchor.X > 0.5f ? -Rand : Rand,
			                               Anchor.Y > 0.5f ? -Rand : Rand));
		}

		// Bedienleiste: unten mittig, mit Abstand zum Rand.
		if (UCanvasPanelSlot* ControlSlot = Cast<UCanvasPanelSlot>(ControlFrame->Slot))
		{
			const FVector2D BarAnchor = Settings->ControlBarAnchor;
			ControlSlot->SetAnchors(FAnchors(BarAnchor.X, BarAnchor.Y, BarAnchor.X, BarAnchor.Y));
			ControlSlot->SetAlignment(BarAnchor);
			ControlSlot->SetAutoSize(true);
			ControlSlot->SetPosition(FVector2D(0.f,
				BarAnchor.Y > 0.5f ? -Settings->ControlBarBottomMargin : Settings->ControlBarBottomMargin));
		}

		bLageMelden = true;

		UE_LOG(LogReplayModule, Log,
			TEXT("Replay-UI getrennt: Karte bei %.1f/%.1f (%.0f px), Bedienleiste bei %.1f/%.1f, Massstab %.2f."),
			Anchor.X, Anchor.Y, MapDisplaySize,
			Settings->ControlBarAnchor.X, Settings->ControlBarAnchor.Y, Settings->ReplayUIScale);
		return;
	}

	// Anchor and alignment both take the same 0..1 pair, so (1,1) pins the bottom-right corner of the
	// widget to the bottom-right corner of the screen. Setting only the anchor would hang the widget
	// off the edge, which is the usual way this ends up half off-screen.
	SetAnchorsInViewport(FAnchors(Anchor.X, Anchor.Y, Anchor.X, Anchor.Y));
	SetAlignmentInViewport(Anchor);

	// Backdrop out of the way: a full-screen dark panel behind a corner minimap would grey out the
	// replay we are here to watch. A project that supplies a border material keeps that instead - it
	// is meant to carry the frame and background, so overriding it with a flat colour would undo the
	// styling.
	if (RootBorder && !BorderMaterial)
	{
		RootBorder->SetBrushColor(FLinearColor(0.f, 0.f, 0.f, 0.55f));
	}

	UE_LOG(LogReplayModule, Log, TEXT("Minimap moved to the corner overlay (anchor %.1f/%.1f, %.0f px)."),
		Anchor.X, Anchor.Y, MapDisplaySize);
}

void UReplayWidget::WendeKnopfstilAn(UButton* Knopf) const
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
	SetzeBrush(Stil.Disabled, Normal);
	Stil.Disabled.TintColor = FSlateColor(FLinearColor(0.35f, 0.35f, 0.38f, 1.f));

	Stil.NormalPadding = FMargin(14.f, 6.f);
	Stil.PressedPadding = FMargin(14.f, 6.f);

	Knopf->SetStyle(Stil);

	// Der Tint der Flaeche muss weiss bleiben, sonst faerbt er das Material ein.
	Knopf->SetBackgroundColor(FLinearColor::White);
}

void UReplayWidget::WendeTextstilAn(UTextBlock* Text) const
{
	if (!Text)
	{
		return;
	}

	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();
	Text->SetColorAndOpacity(FSlateColor(Settings->RowTextColor));

	if (UFont* Schrift = Settings->UIFont.LoadSynchronous())
	{
		FSlateFontInfo Info(Schrift, static_cast<float>(Settings->RowFontSize), FName(TEXT("Default")));
		Info.OutlineSettings.OutlineSize = 1;
		Text->SetFont(Info);
	}
}

FString UReplayWidget::SaveReplay()
{
	UReplayStorageSubsystem* Storage = UReplayStorageSubsystem::Get(this);
	if (!Storage)
	{
		return FString();
	}

	const FString SlotName = Storage->SaveReplayToNewSlot();

	// The button doubles as the status readout - a save that silently did nothing is the one thing
	// a save button must never do.
	if (SaveText)
	{
		SaveText->SetText(SlotName.IsEmpty()
			? LOCTEXT("ReplaySaveFailed", "Save failed")
			: LOCTEXT("ReplaySaved", "Saved"));
	}

	if (!SlotName.IsEmpty())
	{
		SperreSaveKnopf();
	}

	if (!SlotName.IsEmpty())
	{
		UE_LOG(LogReplayModule, Log, TEXT("Replay saved as '%s'."), *SlotName);
	}

	return SlotName;
}

void UReplayWidget::SperreSaveKnopf()
{
	if (!SaveButton)
	{
		return;
	}

	// Der Disabled-Brush wird ausdruecklich gesetzt: ein deaktivierter Knopf OHNE eigenen Brush
	// wird in diesem Projekt UNSICHTBAR statt grau (dieselbe Falle wie bei den Faehigkeitenknoepfen).
	FButtonStyle Stil = SaveButton->GetStyle();
	Stil.Disabled = Stil.Normal;
	Stil.Disabled.TintColor = FSlateColor(FLinearColor(0.35f, 0.35f, 0.38f, 1.f));
	SaveButton->SetStyle(Stil);

	SaveButton->SetIsEnabled(false);
}

void UReplayWidget::PruefeSchonGespeichert()
{
	// Diese Aufnahme kann laengst in einem Slot liegen - gespeichert vom Knopf auf dem
	// Sieg-/Niederlagenschirm, oder weil sie ueberhaupt erst aus einem Slot geladen wurde.
	//
	// Gemeldet am 10.09.2026: "Aufgeben -> Replay speichern -> Replay ansehen" liess im
	// Replayfenster ein zweites Mal speichern. Der Stand steht jetzt im Speicher-Subsystem an der
	// GameInstance und ueberlebt damit auch den Kartenwechsel dazwischen.
	const UReplayStorageSubsystem* Storage = UReplayStorageSubsystem::Get(this);
	if (!Storage || !Storage->IsCurrentReplaySaved())
	{
		return;
	}

	if (SaveText)
	{
		SaveText->SetText(LOCTEXT("ReplaySaved", "Saved"));
	}

	SperreSaveKnopf();
}

void UReplayWidget::HandleSaveClicked()
{
	SaveReplay();
}

#undef LOCTEXT_NAMESPACE
