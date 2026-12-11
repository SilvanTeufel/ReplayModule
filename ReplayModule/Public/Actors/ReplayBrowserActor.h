// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "ReplayBrowserActor.generated.h"

class UCapsuleComponent;
class UReplayBrowserWidget;

/**
 * Ein Standplatz in der Welt, der beim Betreten die Replay-Liste oeffnet.
 *
 * Bewusst nach dem Vorbild von ASaveGameActor gebaut - dieselbe Bedienung an derselben Stelle im
 * Hauptmenue, nur mit der Replay-Liste statt dem Speichermenue. Kein Levelwechsel: das Fenster
 * geht ueber der laufenden Karte auf und wieder zu, sobald man weggeht.
 *
 * Der Aktor bewegt sich nicht und braucht kein Mesh - das Aussehen kommt aus dem Blueprint, das
 * ihn erbt, genau wie bei den uebrigen Portalen der Menuekarte.
 */
UCLASS()
class REPLAYMODULE_API AReplayBrowserActor : public AActor
{
	GENERATED_BODY()

public:
	AReplayBrowserActor();

	/** Schliesst die Liste wieder. Auch als Rueckruf fuer den Verzoegerungstimer. */
	UFUNCTION(BlueprintCallable, Category = "Replay")
	void CloseBrowser();

protected:
	virtual void BeginPlay() override;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Components")
	UCapsuleComponent* OverlapCapsule;

	/**
	 * Sekunden, die das Fenster nach dem Weggehen noch offen bleibt.
	 *
	 * Ohne Nachlauf wuerde ein Streifschuss am Rand der Kapsel die Liste sofort wieder zuklappen.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Replay", meta = (ClampMin = "0.0"))
	float CloseDelaySeconds = 5.f;

	/**
	 * Nur Einheiten des eigenen Teams oeffnen die Liste.
	 *
	 * Auf der Menuekarte ist das ohne Wirkung, in einer echten Partie verhindert es, dass eine
	 * vorbeilaufende Gegnereinheit dem Spieler das Fenster aufklappt.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Replay")
	bool bOnlyOwnTeam = true;

	UFUNCTION()
	void OnOverlapBegin(UPrimitiveComponent* OverlappedComp, AActor* OtherActor,
		UPrimitiveComponent* OtherComp, int32 OtherBodyIndex, bool bFromSweep, const FHitResult& SweepResult);

	UFUNCTION()
	void OnOverlapEnd(UPrimitiveComponent* OverlappedComp, AActor* OtherActor,
		UPrimitiveComponent* OtherComp, int32 OtherBodyIndex);

	/**
	 * Die Liste hat sich selbst geschlossen - ueber ihren Close-Knopf oder weil eine Aufnahme
	 * geladen wurde.
	 *
	 * Ohne diesen Rueckweg blieb ActiveWidget gesetzt (RemoveFromParent zerstoert das Objekt
	 * nicht), und OnOverlapBegin stieg beim naechsten Betreten mit IsValid(ActiveWidget) sofort
	 * wieder aus - die Liste liess sich danach kein zweites Mal oeffnen.
	 */
	UFUNCTION()
	void HandleWidgetClosed();

private:
	/** Gehoert der Ueberlappende zum lokalen Spieler? Ohne RTSUnitTemplate immer true. */
	bool IstEigeneEinheit(AActor* OtherActor) const;

	/**
	 * Haelt die Kamera an, solange die Liste offen ist.
	 *
	 * Setzt ACameraControllerBase::bIsCameraMovementHaltedByUI - derselbe Schalter, den
	 * AMapSwitchActor und ASaveGameActor benutzen. Er sperrt sowohl
	 * Server_UpdateCameraUnitMovement als auch den Tick-Pfad, deckt das MouseFollow der
	 * CameraUnit also vollstaendig ab. Ohne RTSUnitTemplate tut die Funktion nichts.
	 */
	void SetzeKamerastopp(bool bAnhalten);

	UPROPERTY()
	TObjectPtr<UReplayBrowserWidget> ActiveWidget;

	FTimerHandle CloseTimerHandle;
};
