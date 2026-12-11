// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "ReplaySaveButtonWidget.generated.h"

class UButton;
class UMaterialInterface;
class UTextBlock;

/**
 * Der "Save Replay"-Knopf fuer den Endbildschirm.
 *
 * Eigenes Widget aus demselben Grund wie UReplayLauncherWidget: der Win/Lose-Bildschirm gehoert
 * dem Projekt, nicht diesem Plugin. Alles, was mit Replays zu tun hat, bleibt damit im
 * ReplayModule - das Projekt setzt dieses Widget nur daneben und braucht keine Zeile Replay-Code.
 *
 * Ohne diese Trennung muesste RTSUnitTemplate wissen, dass es Replays gibt. Es haengt aber bereits
 * in der Gegenrichtung zusammen (ReplayModule kennt RTSUnitTemplate optional), und die zweite
 * Richtung waere ein Ringschluss.
 */
UCLASS(Blueprintable, BlueprintType)
class REPLAYMODULE_API UReplaySaveButtonWidget : public UUserWidget
{
	GENERATED_BODY()

public:
	/** Beschriftung im Ruhezustand. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Replay|Style")
	FText ButtonLabel;

	/** Beschriftung nach erfolgreichem Speichern. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Replay|Style")
	FText SavedLabel;

	/** Beschriftung, wenn das Speichern fehlgeschlagen ist. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Replay|Style")
	FText FailedLabel;

	/** Material fuer die Flaeche der Ersatzdarstellung. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Replay|Style")
	TObjectPtr<UMaterialInterface> BackdropMaterial = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Replay|Style")
	FLinearColor BackdropColor = FLinearColor(0.f, 0.f, 0.f, 0.6f);

	/** Lage der Ersatzdarstellung auf dem Bildschirm, normiert. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Replay|Style")
	FVector2D ScreenAnchor = FVector2D(0.5f, 0.8f);

	/** Speichert die laufende Aufnahme unter einem selbst gebildeten Namen. */
	UFUNCTION(BlueprintCallable, Category = "Replay")
	bool SaveReplay();

	/** Gibt es ueberhaupt etwas zu speichern? Steuert, ob der Knopf bedienbar ist. */
	UFUNCTION(BlueprintPure, Category = "Replay")
	bool CanSave() const;

protected:
	virtual bool Initialize() override;
	virtual void NativeConstruct() override;

	/**
	 * Haelt den Knopf nach, bis gespeichert werden kann.
	 *
	 * Einmalig im NativeConstruct zu entscheiden geht schief: der Aufzeichner erkennt das Spielende
	 * ueber einen POLL (UReplayRecorderSubsystem::PollGameEnd sucht das Win/Lose-Fenster) und
	 * veroeffentlicht die Aufnahme erst danach. Das Fenster ist zu diesem Zeitpunkt schon sichtbar -
	 * der Knopf war also nach jedem Surrender ausgegraut, obwohl Sekundenbruchteile spaeter eine
	 * Aufnahme bereitlag.
	 */
	virtual void NativeTick(const FGeometry& MyGeometry, float InDeltaTime) override;

	/** Einmal gespeichert bleibt gesperrt - der Takt darf den Knopf nicht wieder freigeben. */
	bool bBereitsGespeichert = false;

	void BuildFallbackLayout();

	UFUNCTION()
	void HandleSaveClicked();

	UPROPERTY(BlueprintReadOnly, meta = (BindWidgetOptional), Category = "Replay|Widgets")
	TObjectPtr<UButton> SaveReplayButton = nullptr;

	UPROPERTY(BlueprintReadOnly, meta = (BindWidgetOptional), Category = "Replay|Widgets")
	TObjectPtr<UTextBlock> SaveReplayText = nullptr;
};
