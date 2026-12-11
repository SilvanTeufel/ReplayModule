// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "ReplayProxyActor.generated.h"

class UCapsuleComponent;
class USkeletalMeshComponent;
class UInstancedStaticMeshComponent;
class UStaticMeshComponent;

/**
 * Stands in for one recorded unit during viewport playback.
 *
 * Deliberately NOT the recorded class itself. Spawning a real AUnitBase would drag its whole
 * machinery along - BeginPlay, Mass registration, AI, movement, abilities - and a replay would then
 * be a second match running on top of the recording rather than a reproduction of it. The proxy
 * borrows only the appearance from the recorded class's default object (mesh, materials, scale,
 * animation blueprint) and takes its position straight from the frames.
 *
 * It carries collision on the visibility channel only, so it can be clicked but cannot be
 * commanded, walked into, or hit by anything.
 */
UCLASS()
class REPLAYMODULE_API AReplayProxyActor : public AActor
{
	GENERATED_BODY()

public:
	AReplayProxyActor();

	/**
	 * Baut das Aussehen der aufgezeichneten Klasse nach: Meshes, Materialien, Transformationen und
	 * bei Skelettmeshes die Animationsblaupause. Einmal je Stellvertreter.
	 *
	 * Aussehen ist der Eintrag der Klasse aus FReplayRecording::ClassVisuals - die Liste der
	 * Komponenten, die auf einer LEBENDEN Instanz gezeichnet wurden. Ist sie da, wird genau das
	 * nachgebaut. Ohne sie (Aufnahmen von vor dieser Erweiterung) bleibt nur die Suche nach der
	 * wahrscheinlichsten Komponente, und die liegt manchmal daneben.
	 */
	void BuildFromClass(UClass* RecordedClass, const struct FReplayClassVisual* Aussehen = nullptr);

	/** Ein Teil, das noch an einen Socket des Skelettmeshes gehoert. Siehe FinalisiereAufbau. */
	struct FAusstehenderSocket
	{
		TWeakObjectPtr<class UStaticMeshComponent> Komponente;
		FName Socket = NAME_None;
		FTransform Relativ = FTransform::Identity;
	};

	/** Baut eine Instanzen-Kulisse (z.B. eine Lavaflaeche) aus ihrer Vorlage nach. */
	void BuildInstancedMesh(const UInstancedStaticMeshComponent* Source);

	/**
	 * Places the proxy. Called every playback tick with the interpolated transform.
	 *
	 * InterpSpeed > 0 dreht wie das Spiel (QInterpTo), statt die Drehung linear ueber die ganze
	 * Sekunde zwischen zwei Bildern zu verteilen - sonst wirken alle Drehungen zaeh.
	 */
	void ApplyState(const FVector& NewLocation, float YawDegrees, float DeltaTime = 0.f, float InterpSpeed = 0.f);

	/**
	 * Setzt den aufgezeichneten Versatz einer gezeichneten Instanz.
	 *
	 * Damit kommen Tweens, Drohnenflug und Pulsieren ins Replay, ohne dass dieses Modul die
	 * Rechnung des UMassUnitVisualTweenProcessor nachbaut - aufgezeichnet wird sein Ergebnis.
	 */
	void SetzeInstanzversatz(int32 InstanzIndex, const FTransform& Versatz);

	/** Setzt alle Instanzen auf ihre Ruhelage zurueck, wenn in diesem Bild kein Versatz steht. */
	void SetzeInstanzenAufRuhelage();

	/** Haelt die Ruhelage einer Instanz fest, damit ein Versatz spaeter zurueckgenommen werden kann. */
	void MerkeRuhelage(int32 InstanzIndex, const FTransform& Ruhelage);

	/** Places a projectile proxy, which unlike a unit also needs its pitch. */
	void ApplyProjectileState(const FVector& NewLocation, float YawDegrees, float PitchDegrees, float ShotScale = 1.f);

	/** Actor scale of the source class, captured by BuildFromClass; a shot's recorded scale multiplies it. */
	FVector ClassActorScale = FVector::OneVector;

	/**
	 * Turns this proxy into a projectile: no click collision (a shot in flight is not something the
	 * viewer selects) and no capsule fitting, so the mesh keeps the size it was fired at.
	 */
	void MakeProjectile();

	/** Highlight when the viewer has this unit selected. */
	void SetSelected(bool bInSelected);

	/**
	 * Blendet den Stellvertreter komplett aus oder wieder ein.
	 *
	 * Gegenstueck zum aufgezeichneten Bit 2 in FReplayActorState::Flags. Im Spiel blendet das
	 * Einladen in einen Transporter die GANZE Einheit samt Niagara aus; das Replay zeigte sie
	 * bisher weiter. SetActorHiddenInGame nimmt alle Primitivkomponenten mit - Meshes, die
	 * eigene ISM des Stellvertreters und angehaengte Effekte.
	 */
	void SetHiddenForReplay(bool bShouldHide);

	/**
	 * Zeigt die getragene Ressource (Index aus FReplayActorState::CarryIndex, 0 = keine). Gesetzt wie
	 * im UMassResourcePlacementProcessor: am "ResourceSocket" des Skelettmeshes, ohne Skelett an der
	 * Einheit selbst; Versatz und Drehung relativ dazu, Groesse absolut.
	 */
	void SetzeTraglast(uint8 CarryIndex, const struct FReplayCarryVisual* Visual);

	/** Letzter gesetzter Zustand, damit nicht je Bild dieselbe Umschaltung laeuft. */
	bool bIsHiddenForReplay = false;

	/**
	 * Runs the animation at the playback rate: at 4x the unit has to walk four times as fast, or its
	 * legs crawl while it slides across the ground. 0 freezes the pose, which is what pause needs.
	 */
	void SetAnimationRate(float Rate);

	bool IsSelected() const { return bSelected; }

	/** True when this proxy actually got a mesh out of its recorded class. */
	bool HasVisibleMesh() const;

	/** The recording's ActorId this proxy stands for. */
	UPROPERTY()
	uint32 RecordedActorId = 0;

	/** Class index this proxy was built for, so a mismatch can be caught instead of drawn wrong. */
	UPROPERTY()
	int32 BuiltForClassIndex = INDEX_NONE;

	UPROPERTY()
	int32 TeamId = -1;

	/** 0..1, straight from the recorded state. */
	UPROPERTY()
	float HealthFraction = 1.f;

	/** Display name of the recorded class, for the selection readout. */
	UPROPERTY()
	FString DisplayName;

	/**
	 * Woraus das Aussehen dieses Stellvertreters gebaut wurde - fuer die Diagnose.
	 *
	 * Ohne diese Zeile ist "Gebaeude fehlt im Replay" nicht aufzuloesen: es kann am aufgezeichneten
	 * Aussehen liegen, am Ausweichweg oder daran, dass gar keine Komponente ein Mesh trug.
	 */
	UPROPERTY()
	FString AufbauBericht;

	UPROPERTY(VisibleAnywhere, Category = "Replay")
	TObjectPtr<UCapsuleComponent> ClickCapsule;

	UPROPERTY(VisibleAnywhere, Category = "Replay")
	TObjectPtr<USkeletalMeshComponent> SkeletalMesh;

	UPROPERTY(VisibleAnywhere, Category = "Replay")
	TObjectPtr<UStaticMeshComponent> StaticMesh;

	/**
	 * Erst bei Bedarf angelegt: Kulissen mit vielen Instanzen UND Einheiten, die im Spiel als
	 * einzelne Instanz einer gepoolten ISM mit Vertexanimation gezeichnet werden.
	 */
	UPROPERTY()
	TObjectPtr<UInstancedStaticMeshComponent> InstancedMesh;

	/**
	 * Schreibt den aufgezeichneten Animationszustand in die Instanzdaten der ISM.
	 *
	 * Das Gegenstueck zu ReplayRTS::ApplyAnimState fuer Einheiten mit Vertexanimation. Die haben
	 * kein Skelettmesh mehr - ihre Animation entsteht im Material aus zwoelf Instanzwerten
	 * (Clip, Start-/Endbild, Startzeit, Ueberblendung und das Ganze noch einmal fuer den
	 * vorherigen Clip). Ohne diesen Aufruf stehen dort Nullen, das Material liest Bild 0 bis 0,
	 * und die Einheit gleitet als Standbild ueber die Karte.
	 *
	 * Tut nichts, wenn der Stellvertreter keine ISM hat oder die Klasse keine Animationstabelle.
	 */
	void ApplyVATAnimState(uint8 AnimStateIndex);

	/**
	 * Setzt den Baufortschritt eines Bauplatzes ueber sein dynamisches Material.
	 *
	 * Ein Bauplatz zeigt sein werdendes Gebaeude nicht ueber Meshes, sondern ueber einen
	 * Materialparameter. Ohne diesen Aufruf steht im Replay jeder Bauplatz auf dem Ausgangsstand.
	 * Die Materialinstanz wird beim ersten Aufruf angelegt und danach nur noch beschrieben.
	 */
	void SetzeBaufortschritt(UClass* RecordedClass, float Wert);

	/**
	 * Weitere Statikmeshes der Klasse, wenn sie aus mehr als einem Teil besteht.
	 *
	 * Ein Bauplatz ist Kristall UND Wasser, ein Panzer Rumpf UND Turm. Solange nur eine einzige
	 * Meshkomponente uebernommen wurde, fehlte davon immer die Haelfte.
	 */
	UPROPERTY()
	TArray<TObjectPtr<UStaticMeshComponent>> ZusatzMeshes;

	/** Waffen und Anbauteile, die in FinalisiereAufbau an ihren Socket wandern. */
	TArray<FAusstehenderSocket> AusstehendeSockets;

	/**
	 * Weitere ISM-Komponenten der Klasse.
	 *
	 * Reactor, Nuclear und die Baudrohne zeichnen ihr Aussehen aus ZWEI ISMs (Gebaeude plus Kugel,
	 * Depot plus Rakete, Drohne plus Rotorblatt). Ohne diese Liste ueberschrieb die zweite die
	 * erste und es blieb genau eine Haelfte uebrig. Die Vertexanimation haengt weiter an
	 * InstancedMesh, also an der ERSTEN - das ist die Haupt-ISM.
	 */
	UPROPERTY()
	TArray<TObjectPtr<UInstancedStaticMeshComponent>> ZusatzISMs;

	/** Die getragene Ressource, erst beim ersten Tragen angelegt. */
	UPROPERTY()
	TObjectPtr<UStaticMeshComponent> TraglastMesh;

	uint8 AktuelleTraglast = 0;

private:
	/** Widens the click capsule to whatever the mesh actually occupies. */
	void FitCapsuleToMesh();

	/** Uebernimmt EINE Komponentenvorlage in den passenden Zweig (ISM, Skelett, Statik). */
	bool BaueSichtbareKomponente(UClass* RecordedClass, const UActorComponent* Vorlage);

	/** Klickkapsel und Skalierung, gemeinsamer Abschluss beider Aufbauwege. */
	void FinalisiereAufbau(const AActor* CDO, UClass* RecordedClass);

	/** True, sobald einmal versucht wurde, die Instanzen anzulegen - Fehlschlag inbegriffen. */
	bool bBaufortschrittVersucht = false;

	/** Ruhelage je Instanz, aus der Klasse nachgebaut - Ausgangspunkt fuer jeden Versatz. */
	TArray<FTransform> Ruhelagen;

	/** Welche Instanzen in diesem Bild einen Versatz bekommen haben. */
	TBitArray<> VersatzGesetzt;

	/** Aktuelle Blickrichtung des Stellvertreters, wenn er selbst dreht. */
	float AktuellerYaw = 0.f;
	bool bYawGesetzt = false;

public:
	/**
	 * Dynamische Materialinstanzen des Bauplatzes, eine je Meshkomponente.
	 * Oeffentlich nur, damit die Diagnose melden kann, ob ueberhaupt eine angelegt wurde.
	 */
	UPROPERTY()
	TArray<TObjectPtr<class UMaterialInstanceDynamic>> BaufortschrittMIDs;

	/** Schreibt die zwoelf Animationswerte in Instanz 0 der ISM. */
	void SchreibeVATInstanzdaten();

	bool bSelected = false;
	bool bIsProjectile = false;

	/** Fuer die Zeilensuche in der ISM-Animationstabelle beim naechsten Zustandswechsel. */
	UPROPERTY()
	TObjectPtr<UClass> AufgezeichneteKlasse = nullptr;

	/**
	 * Laufender Vertexanimations-Zustand.
	 *
	 * Zwei Clips gleichzeitig: das Material blendet ueber BlendAlpha vom vorherigen auf den
	 * aktuellen. Genau wie FUnitAnimationFragment im Spiel, nur ohne Mass dahinter.
	 */
	struct FVATZustand
	{
		float Clip = 0.f;
		float Startzeit = 0.f;
		float Startbild = 0.f;
		float Endbild = 0.f;
		float Tempo = 1.f;

		float PrevClip = 0.f;
		float PrevStartzeit = 0.f;
		float PrevStartbild = 0.f;
		float PrevEndbild = 0.f;
		float PrevTempo = 1.f;

		float Uebergangsrate = 0.5f;
		float BlendAlpha = 1.f;

		bool bJeGeschrieben = false;
		uint8 LetzterZustand = 255;
	};

	FVATZustand VAT;

	/** Wiedergabegeschwindigkeit; 0 = Pause. Multipliziert das Tempo aus der Tabelle. */
	float VATRate = 1.f;
};
