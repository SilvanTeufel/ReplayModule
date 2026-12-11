// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Actors/ReplayProxyActor.h"

#include "Animation/AnimInstance.h"
#include "Components/CapsuleComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "GameFramework/Character.h"
#include "Data/ReplayFrameData.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Settings/ReplayModuleSettings.h"
#include "Integration/ReplayRTSIntegration.h"
#include "ReplayModule.h"

AReplayProxyActor::AReplayProxyActor()
{
	PrimaryActorTick.bCanEverTick = false;   // the playback subsystem drives us

	ClickCapsule = CreateDefaultSubobject<UCapsuleComponent>(TEXT("ClickCapsule"));
	SetRootComponent(ClickCapsule);
	ClickCapsule->InitCapsuleSize(42.f, 96.f);

	// Visibility only: clickable, but nothing can walk into it, shoot it, or path around it.
	ClickCapsule->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
	ClickCapsule->SetCollisionObjectType(ECC_WorldDynamic);
	ClickCapsule->SetCollisionResponseToAllChannels(ECR_Ignore);
	ClickCapsule->SetCollisionResponseToChannel(ECC_Visibility, ECR_Block);
	ClickCapsule->SetGenerateOverlapEvents(false);
	ClickCapsule->SetCanEverAffectNavigation(false);

	SkeletalMesh = CreateDefaultSubobject<USkeletalMeshComponent>(TEXT("SkeletalMesh"));
	SkeletalMesh->SetupAttachment(ClickCapsule);
	SkeletalMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	SkeletalMesh->SetCanEverAffectNavigation(false);
	SkeletalMesh->bReceivesDecals = false;

	StaticMesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("StaticMesh"));
	StaticMesh->SetupAttachment(ClickCapsule);
	StaticMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	StaticMesh->SetCanEverAffectNavigation(false);
	StaticMesh->bReceivesDecals = false;
	StaticMesh->SetVisibility(false);
}

namespace
{
	/**
	 * Liefert alle Komponenten-Vorlagen einer Klasse.
	 *
	 * Der CDO allein reicht NICHT: auf einem Blueprint-CDO liegen nur die nativ per
	 * CreateDefaultSubobject angelegten Komponenten. Alles, was im Blueprint-Editor
	 * hinzugefuegt wurde, existiert dort erst nach dem Spawnen und steht vorher nur als
	 * Vorlage im SimpleConstructionScript. Wer nur den CDO befragt, sieht bei so einem
	 * Aktor gar kein Mesh und baut einen unsichtbaren Stellvertreter - genau das ist der
	 * Lavaflaeche passiert.
	 */
	void SammleKomponentenVorlagen(UClass* Klasse, TArray<const UActorComponent*>& Aus)
	{
		if (!Klasse)
		{
			return;
		}

		// Von der Basis abwaerts, damit die am weitesten abgeleitete Vorlage zuletzt kommt
		// und bei gleichwertigen Treffern gewinnt.
		TArray<UBlueprintGeneratedClass*> Kette;
		for (UClass* Lauf = Klasse; Lauf; Lauf = Lauf->GetSuperClass())
		{
			if (UBlueprintGeneratedClass* BPKlasse = Cast<UBlueprintGeneratedClass>(Lauf))
			{
				Kette.Add(BPKlasse);
			}
		}

		for (int32 i = Kette.Num() - 1; i >= 0; --i)
		{
			if (USimpleConstructionScript* SCS = Kette[i]->SimpleConstructionScript)
			{
				for (const USCS_Node* Knoten : SCS->GetAllNodes())
				{
					if (Knoten && Knoten->ComponentTemplate)
					{
						Aus.Add(Knoten->ComponentTemplate);
					}
				}
			}
		}

		if (const AActor* CDO = Klasse->GetDefaultObject<AActor>())
		{
			for (UActorComponent* Komponente : CDO->GetComponents())
			{
				if (Komponente)
				{
					Aus.Add(Komponente);
				}
			}
		}
	}

	/**
	 * Rechnet die Transformation einer Vorlage bis zur Wurzel hoch.
	 *
	 * Eine Komponente im Konstruktionsskript ist relativ zu ihrem ELTERNKNOTEN gesetzt, nicht zur
	 * Wurzel. Der Turm des ResonanceCannon haengt am Rumpf, die Kanone am Turm. Wer die relative
	 * Transformation einfach uebernimmt und alles an die Wurzel haengt, stapelt die Teile
	 * uebereinander statt sie zu montieren. Deshalb wird die Kette einmal durchgerechnet.
	 *
	 * Fuer native Komponenten vom CDO (die nicht im Konstruktionsskript stehen) liefert die Suche
	 * nichts und die eigene relative Transformation bleibt stehen - die haengen ohnehin fast immer
	 * direkt an der Wurzel.
	 */
	/**
	 * Ist das die Vorlage zu diesem Instanznamen?
	 *
	 * Namen aus dem Konstruktionsskript stimmen NICHT ueberein: die Vorlage heisst
	 * "water_GEN_VARIABLE", die gespawnte Komponente nur "water". Der Rekorder sieht die Instanz,
	 * hier liegen die Vorlagen - ohne diesen Ausgleich findet die Suche kein einziges Teil aus dem
	 * Konstruktionsskript wieder und der halbe Bauplatz fehlt.
	 */
	bool VorlageHeisst(const UActorComponent* Vorlage, const FName& Instanzname)
	{
		if (!Vorlage)
		{
			return false;
		}

		if (Vorlage->GetFName() == Instanzname)
		{
			return true;
		}

		FString Kurz = Vorlage->GetName();
		return Kurz.RemoveFromEnd(TEXT("_GEN_VARIABLE")) && Kurz == Instanzname.ToString();
	}

	/**
	 * Haengt diese Vorlage an einem SOCKET eines Skelettmeshes? Dann den Socketnamen liefern.
	 *
	 * Die Waffe des HeroVector ist so gebaut: eine Statikmesh-Komponente "Rifle" am Socket
	 * "hand_r" des Skelettmeshes. WurzelRelativeTransformation rechnet nur die relativen
	 * Transformationen die Kette hoch - der SOCKET faellt dabei weg. Die Waffe landete deshalb am
	 * Ursprung der Figur statt in der Hand und folgte der Animation ueberhaupt nicht.
	 *
	 * Zwei Quellen, weil eine Komponente auf zwei Wegen entstehen kann: in C++ ueber
	 * SetupAttachment(Mesh, "hand_r") - dann steht der Socket an der Vorlage selbst - oder im
	 * Blueprint, dann steht er im Knoten des Konstruktionsskripts.
	 */
	bool FindeSkelettSocket(UClass* Klasse, const USceneComponent* Vorlage, FName& OutSocket)
	{
		OutSocket = NAME_None;
		if (!Vorlage)
		{
			return false;
		}

		// Weg 1: native Komponente.
		if (Vorlage->GetAttachSocketName() != NAME_None
			&& Cast<USkeletalMeshComponent>(Vorlage->GetAttachParent()) != nullptr)
		{
			OutSocket = Vorlage->GetAttachSocketName();
			return true;
		}

		// Weg 2: Knoten des Konstruktionsskripts.
		for (UClass* Lauf = Klasse; Lauf; Lauf = Lauf->GetSuperClass())
		{
			UBlueprintGeneratedClass* BPKlasse = Cast<UBlueprintGeneratedClass>(Lauf);
			USimpleConstructionScript* SCS = BPKlasse ? BPKlasse->SimpleConstructionScript : nullptr;
			if (!SCS)
			{
				continue;
			}

			for (const USCS_Node* Knoten : SCS->GetAllNodes())
			{
				if (!Knoten || Knoten->ComponentTemplate != Vorlage || Knoten->AttachToName == NAME_None)
				{
					continue;
				}

				OutSocket = Knoten->AttachToName;
				return true;
			}
		}

		return false;
	}

	FTransform WurzelRelativeTransformation(UClass* Klasse, const USceneComponent* Vorlage)
	{
		if (!Vorlage)
		{
			return FTransform::Identity;
		}

		FTransform Ergebnis = Vorlage->GetRelativeTransform();

		for (UClass* Lauf = Klasse; Lauf; Lauf = Lauf->GetSuperClass())
		{
			UBlueprintGeneratedClass* BPKlasse = Cast<UBlueprintGeneratedClass>(Lauf);
			USimpleConstructionScript* SCS = BPKlasse ? BPKlasse->SimpleConstructionScript : nullptr;
			if (!SCS)
			{
				continue;
			}

			const USCS_Node* Knoten = nullptr;
			for (const USCS_Node* Kandidat : SCS->GetAllNodes())
			{
				if (Kandidat && Kandidat->ComponentTemplate == Vorlage)
				{
					Knoten = Kandidat;
					break;
				}
			}

			if (!Knoten)
			{
				continue;
			}

			// Nach oben laufen, solange es einen Elternknoten gibt. Die Schleife ist auf die Anzahl
			// der Knoten begrenzt, damit ein (theoretisch unmoeglicher) Ring sie nicht haengen laesst.
			const TArray<USCS_Node*>& AlleKnoten = SCS->GetAllNodes();
			int32 Sicherung = AlleKnoten.Num() + 1;
			while (Knoten && Sicherung-- > 0)
			{
				const USCS_Node* Eltern = nullptr;
				for (USCS_Node* Kandidat : AlleKnoten)
				{
					if (Kandidat && Kandidat->GetChildNodes().Contains(Knoten))
					{
						Eltern = Kandidat;
						break;
					}
				}

				if (!Eltern)
				{
					// Kein SCS-Elternknoten mehr - der Knoten kann trotzdem an einer NATIVEN
					// Komponente haengen (ISMComponent, CollisionCylinder, CharacterMesh0). Fuer die
					// gibt es keinen SCS-Knoten, die Suche oben findet also nichts, und frueher brach
					// die Kette hier ab: die Skalierung der nativen Eltern fehlte im Ergebnis.
					//
					// Sichtbar wurde das an BP_UnitBase_Singularian_ResonanceCannon_AH - Beine und
					// Waffe haengen unter ISMComponent mit Skalierung 0.35, erschienen im Replay also
					// rund dreifach zu gross. Deshalb hier auf die native Anhaengekette wechseln und
					// deren relative Transformationen bis zur Wurzel weiter aufmultiplizieren.
					if (Knoten->bIsParentComponentNative && Knoten->ParentComponentOrVariableName != NAME_None)
					{
						if (const AActor* KlassenCDO = Klasse ? Klasse->GetDefaultObject<AActor>() : nullptr)
						{
							TInlineComponentArray<USceneComponent*> NativeKomponenten;
							KlassenCDO->GetComponents(NativeKomponenten);

							const USceneComponent* NativesEltern = nullptr;
							for (USceneComponent* Kandidat : NativeKomponenten)
							{
								if (Kandidat && Kandidat->GetFName() == Knoten->ParentComponentOrVariableName)
								{
									NativesEltern = Kandidat;
									break;
								}
							}

							int32 NativeSicherung = NativeKomponenten.Num() + 1;
							while (NativesEltern && NativeSicherung-- > 0)
							{
								Ergebnis = Ergebnis * NativesEltern->GetRelativeTransform();
								NativesEltern = NativesEltern->GetAttachParent();
							}
						}
					}
					break;
				}

				if (const USceneComponent* ElternVorlage = Cast<USceneComponent>(Eltern->ComponentTemplate))
				{
					Ergebnis = Ergebnis * ElternVorlage->GetRelativeTransform();
				}

				Knoten = Eltern;
			}

			return Ergebnis;
		}

		return Ergebnis;
	}
}

void AReplayProxyActor::BuildInstancedMesh(const UInstancedStaticMeshComponent* Source)
{
	if (!Source)
	{
		return;
	}

	if (!InstancedMesh)
	{
		InstancedMesh = NewObject<UInstancedStaticMeshComponent>(this, TEXT("ReplayInstancedMesh"));
		InstancedMesh->SetupAttachment(GetRootComponent());
		InstancedMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		InstancedMesh->SetCanEverAffectNavigation(false);
		InstancedMesh->RegisterComponent();
	}

	InstancedMesh->ClearInstances();
	InstancedMesh->SetStaticMesh(Source->GetStaticMesh());
	InstancedMesh->SetRelativeTransform(Source->GetRelativeTransform());

	// Die Instanzdaten VOR der ersten Instanz einstellen: SetNumCustomDataFloats legt den Speicher
	// neu an und nullt ihn, das haette hinterher jeden geschriebenen Animationswert wieder geloescht.
	// 14 ist die Groesse, auf die RTSUnitTemplate seine gepoolten ISM legt (0..12 Animation,
	// 13 Aufloesen der Leiche); weniger wuerde SetCustomDataValue stillschweigend verwerfen.
	InstancedMesh->SetNumCustomDataFloats(FMath::Max(Source->NumCustomDataFloats, 14));

	for (int32 i = 0; i < Source->GetNumMaterials(); ++i)
	{
		InstancedMesh->SetMaterial(i, Source->GetMaterial(i));
	}

	int32 Anzahl = Source->GetInstanceCount();
	for (int32 i = 0; i < Anzahl; ++i)
	{
		FTransform Instanz;
		if (Source->GetInstanceTransform(i, Instanz, /*bWorldSpace=*/false))
		{
			InstancedMesh->AddInstance(Instanz, /*bWorldSpace=*/false);
		}
	}

	// Eine Einheit oder ein Gebaeude hat auf der Vorlage KEINE Instanz - im Spiel wird sie erst zur
	// Laufzeit in einer gepoolten ISM angelegt, und was auf dem Klassenstandard steht, ist immer 0.
	// Genau das hat die Vertexanimation im Replay verhindert: der Zweig hier wurde uebersprungen und
	// der Stellvertreter fiel auf ein gewoehnliches Statikmesh zurueck, das gar keine Instanzdaten
	// hat und deshalb ein Standbild zeigt.
	if (Anzahl == 0)
	{
		InstancedMesh->AddInstance(FTransform::Identity, /*bWorldSpace=*/false);
		Anzahl = 1;
	}

	InstancedMesh->SetVisibility(true);
	StaticMesh->SetVisibility(false);

	UE_LOG(LogReplayModule, Verbose, TEXT("Kulisse mit %d Instanzen nachgebaut."), Anzahl);
}

void AReplayProxyActor::BuildFromClass(UClass* RecordedClass, const FReplayClassVisual* Aussehen)
{
	if (!RecordedClass)
	{
		return;
	}

	DisplayName = RecordedClass->GetName();
	DisplayName.RemoveFromEnd(TEXT("_C"));

	const AActor* CDO = RecordedClass->GetDefaultObject<AActor>();
	if (!CDO)
	{
		return;
	}

	// Walk the CDO's components rather than assuming ACharacter: a building may well be a plain
	// AActor with a static mesh, and a unit that was reparented would silently lose its mesh if we
	// only ever looked at ACharacter::GetMesh().
	bool bGotVisual = false;

	AufgezeichneteKlasse = RecordedClass;

	TArray<const UActorComponent*> Vorlagen;
	SammleKomponentenVorlagen(RecordedClass, Vorlagen);

	// Wenn die Aufnahme weiss, was zu sehen war, dann GENAU das nachbauen.
	//
	// Raten auf dem Klassenstandard geht schief, und zwar in beide Richtungen. Ein Bauplatz besteht
	// aus ZWEI sichtbaren Meshes (Kristall und Wasser) - jede Auswahl eines einzelnen ist falsch.
	// Umgekehrt sieht die Bauindikator-Kugel des Reactors auf dem Standard genauso sichtbar aus wie
	// das Gebaeudemesh, weil das Ausblenden der Hilfsteile erst zur Laufzeit im Blueprint passiert.
	// Der Rekorder hatte die lebende Instanz vor sich und hat aufgeschrieben, was gezeichnet wurde;
	// hier wird es Komponente fuer Komponente wiederhergestellt.
	if (Aussehen && Aussehen->bCaptured && Aussehen->VisibleComponents.Num() > 0)
	{
		for (const FName& Name : Aussehen->VisibleComponents)
		{
			const UActorComponent* Vorlage = nullptr;
			for (const UActorComponent* Kandidat : Vorlagen)
			{
				if (Kandidat && VorlageHeisst(Kandidat, Name))
				{
					Vorlage = Kandidat;
					break;
				}
			}

			if (!Vorlage)
			{
				continue;
			}

			if (BaueSichtbareKomponente(RecordedClass, Vorlage))
			{
				bGotVisual = true;
				AufbauBericht += (AufbauBericht.IsEmpty() ? TEXT("aufgezeichnet: ") : TEXT(", "));
				AufbauBericht += Vorlage->GetName();
			}
		}

		if (bGotVisual)
		{
			// Der Ausweichweg unten darf jetzt nichts mehr anfassen: er wuerde ein zweites Mesh
			// darueberlegen, das die lebende Einheit gar nicht gezeigt hat.
			FinalisiereAufbau(CDO, RecordedClass);
			return;
		}

		UE_LOG(LogReplayModule, Warning,
			TEXT("%s: keine der %d aufgezeichneten Komponenten aufloesbar - falle auf die Suche zurueck."),
			*DisplayName, Aussehen->VisibleComponents.Num());
	}

	// Ausweichweg fuer Aufnahmen von vor dieser Erweiterung: die Komponente suchen, die am ehesten
	// das Aussehen traegt. NATIVE Komponenten zuerst, denn die gehoeren der Klasse selbst - die
	// Vorlagen aus dem Konstruktionsskript sind Beiwerk (Hilfskugeln, Sockelwuerfel, Anbauteile) und
	// standen in der Liste bisher davor, weshalb der Reactor eine EditorSphere zeigte und der
	// Bauplatz nur Wasser.
	Vorlagen.Sort([](const UActorComponent& A, const UActorComponent& B)
	{
		const bool bANativ = A.GetOuter() && A.GetOuter()->IsA<AActor>();
		const bool bBNativ = B.GetOuter() && B.GetOuter()->IsA<AActor>();
		return bANativ && !bBNativ;
	});

	// ALLE ISMs mit einem Mesh, nicht nur die erste.
	//
	// Klassen wie Reactor, Nuclear und die Baudrohne setzen ihr Aussehen aus ZWEI ISMs zusammen
	// (Gebaeude plus Kugel, Depot plus Rakete, Drohne plus Rotorblatt) und melden die zweite zur
	// Laufzeit ueber InitializeAdditionalISM an. Auf dem Klassenstandard steht davon nichts, aber
	// die zweite ISM ist dort trotzdem als Vorlage vorhanden - sie einfach mitzunehmen liefert
	// dasselbe Bild wie der aufgezeichnete Weg. Ohne das fehlte auf jeder Karte, auf der die
	// Aufzeichnung des Aussehens nicht greift, wieder die Haelfte.
	for (const UActorComponent* Component : Vorlagen)
	{
		const UInstancedStaticMeshComponent* SourceIsm = Cast<UInstancedStaticMeshComponent>(Component);
		if (!SourceIsm || !SourceIsm->GetStaticMesh())
		{
			continue;
		}

		if (BaueSichtbareKomponente(RecordedClass, SourceIsm))
		{
			SkeletalMesh->SetVisibility(false);
			bGotVisual = true;
			AufbauBericht += (AufbauBericht.IsEmpty() ? TEXT("Ausweichweg ISM: ") : TEXT(", "));
			AufbauBericht += SourceIsm->GetName();
		}
	}

	for (const UActorComponent* Component : Vorlagen)
	{
		if (bGotVisual)
		{
			break;
		}

		if (const USkeletalMeshComponent* SourceSkeletal = Cast<USkeletalMeshComponent>(Component))
		{
			USkeletalMesh* Mesh = SourceSkeletal->GetSkeletalMeshAsset();
			if (!Mesh)
			{
				continue;
			}

			SkeletalMesh->SetSkeletalMeshAsset(Mesh);
			SkeletalMesh->SetRelativeTransform(SourceSkeletal->GetRelativeTransform());

			for (int32 i = 0; i < SourceSkeletal->GetNumMaterials(); ++i)
			{
				SkeletalMesh->SetMaterial(i, SourceSkeletal->GetMaterial(i));
			}

			// The animation blueprint is what makes a replay read as a match rather than a diorama of
			// sliding T-poses. It runs without any gameplay behind it; anything it cannot resolve just
			// leaves the unit in its idle pose.
			if (SourceSkeletal->AnimClass)
			{
				SkeletalMesh->SetAnimInstanceClass(SourceSkeletal->AnimClass);
			}

			SkeletalMesh->SetVisibility(true);
			bGotVisual = true;
			AufbauBericht = FString::Printf(TEXT("Ausweichweg Skelett: %s"), *SourceSkeletal->GetName());
			break;
		}
	}

	if (!bGotVisual)
	{
		for (const UActorComponent* Component : Vorlagen)
		{
			if (const UStaticMeshComponent* SourceStatic = Cast<UStaticMeshComponent>(Component))
			{
				UStaticMesh* Mesh = SourceStatic->GetStaticMesh();
				if (!Mesh)
				{
					continue;
				}

				// ISM-Komponenten sind oben schon abgehandelt. Kaeme eine hier noch einmal an,
				// wuerde sie als einzelnes Mesh im Ursprung stehen statt als Anordnung von Instanzen.
				if (SourceStatic->IsA<UInstancedStaticMeshComponent>())
				{
					continue;
				}

				StaticMesh->SetStaticMesh(Mesh);
				StaticMesh->SetRelativeTransform(SourceStatic->GetRelativeTransform());

				for (int32 i = 0; i < SourceStatic->GetNumMaterials(); ++i)
				{
					StaticMesh->SetMaterial(i, SourceStatic->GetMaterial(i));
				}

				StaticMesh->SetVisibility(true);
				SkeletalMesh->SetVisibility(false);
				bGotVisual = true;
				AufbauBericht = FString::Printf(TEXT("Ausweichweg Statik: %s"), *SourceStatic->GetName());
				break;
			}
		}
	}

	if (!bGotVisual)
	{
		AufbauBericht = TEXT("KEIN MESH");
		UE_LOG(LogReplayModule, Verbose, TEXT("No mesh found on %s - the proxy stays invisible but is still clickable."),
			*RecordedClass->GetName());
	}

	FinalisiereAufbau(CDO, RecordedClass);
}

bool AReplayProxyActor::BaueSichtbareKomponente(UClass* RecordedClass, const UActorComponent* Vorlage)
{
	const FTransform Relativ = WurzelRelativeTransformation(RecordedClass, Cast<USceneComponent>(Vorlage));

	// ISM zuerst pruefen: sie ist eine Unterklasse von UStaticMeshComponent, und wer nur auf
	// StaticMesh testet, behandelt sie als einzelnes Mesh - dann fehlen die Instanzdaten, an denen
	// die ganze Vertexanimation haengt.
	if (const UInstancedStaticMeshComponent* QuelleIsm = Cast<UInstancedStaticMeshComponent>(Vorlage))
	{
		if (!QuelleIsm->GetStaticMesh())
		{
			return false;
		}

		// Die erste ISM wird die primaere (an ihr haengt die Vertexanimation), jede weitere bekommt
		// eine eigene Komponente. Vorher ueberschrieb die zweite die erste, und vom Reactor blieb
		// nur die Kugel uebrig.
		if (!InstancedMesh || !InstancedMesh->GetStaticMesh())
		{
			BuildInstancedMesh(QuelleIsm);

			// Die Ruhelage gehoert in die INSTANZ, nicht in die Komponente.
			//
			// Genauso macht es das Spiel (FinalTransform = CurrentRelativeTransform * BaseTransform),
			// und nur so laesst sich der aufgezeichnete Versatz des Tween-Prozessors spaeter einfach
			// hineinschreiben. Haenge der Versatz an der Komponente, muesste jeder Wert erst um die
			// Ruhelage bereinigt werden.
			if (InstancedMesh->GetInstanceCount() == 1)
			{
				InstancedMesh->SetRelativeTransform(FTransform::Identity);
				InstancedMesh->UpdateInstanceTransform(0, Relativ, false, true, true);
				MerkeRuhelage(0, Relativ);
			}
			else
			{
				// Kulisse mit vielen Instanzen: die tragen ihre Anordnung selbst, da bleibt es bei
				// der Komponente.
				InstancedMesh->SetRelativeTransform(Relativ);
			}

			return true;
		}

		UInstancedStaticMeshComponent* Weitere = NewObject<UInstancedStaticMeshComponent>(this);
		Weitere->SetupAttachment(GetRootComponent());
		Weitere->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Weitere->SetCanEverAffectNavigation(false);
		Weitere->RegisterComponent();

		Weitere->SetStaticMesh(QuelleIsm->GetStaticMesh());
		Weitere->SetNumCustomDataFloats(FMath::Max(QuelleIsm->NumCustomDataFloats, 14));
		for (int32 i = 0; i < QuelleIsm->GetNumMaterials(); ++i)
		{
			Weitere->SetMaterial(i, QuelleIsm->GetMaterial(i));
		}
		Weitere->AddInstance(Relativ, /*bWorldSpace=*/false);
		Weitere->SetVisibility(true);
		ZusatzISMs.Add(Weitere);
		MerkeRuhelage(ZusatzISMs.Num(), Relativ);
		return true;
	}

	if (const USkeletalMeshComponent* QuelleSkelett = Cast<USkeletalMeshComponent>(Vorlage))
	{
		USkeletalMesh* Mesh = QuelleSkelett->GetSkeletalMeshAsset();
		if (!Mesh)
		{
			return false;
		}

		SkeletalMesh->SetSkeletalMeshAsset(Mesh);
		SkeletalMesh->SetRelativeTransform(Relativ);

		for (int32 i = 0; i < QuelleSkelett->GetNumMaterials(); ++i)
		{
			SkeletalMesh->SetMaterial(i, QuelleSkelett->GetMaterial(i));
		}

		if (QuelleSkelett->AnimClass)
		{
			SkeletalMesh->SetAnimInstanceClass(QuelleSkelett->AnimClass);
		}

		SkeletalMesh->SetVisibility(true);
		return true;
	}

	if (const UStaticMeshComponent* QuelleStatik = Cast<UStaticMeshComponent>(Vorlage))
	{
		UStaticMesh* Mesh = QuelleStatik->GetStaticMesh();
		if (!Mesh)
		{
			return false;
		}

		// Das erste Statikmesh bekommt die vorhandene Komponente, jedes weitere eine eigene. Eine
		// Einheit oder ein Bauplatz kann aus mehreren Teilen bestehen (Kristall und Wasser, Rumpf
		// und Turm); frueher gewann davon genau eines und der Rest fehlte.
		UStaticMeshComponent* Ziel = StaticMesh;
		if (StaticMesh->GetStaticMesh() != nullptr)
		{
			Ziel = NewObject<UStaticMeshComponent>(this);
			Ziel->SetupAttachment(GetRootComponent());
			Ziel->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Ziel->SetCanEverAffectNavigation(false);
			Ziel->bReceivesDecals = false;
			Ziel->RegisterComponent();
			ZusatzMeshes.Add(Ziel);
		}

		Ziel->SetStaticMesh(Mesh);

		// Sitzt das Teil an einem Socket des Skeletts, dann gehoert es dort auch im Replay hin -
		// nur so folgt es der Animation. Die Zuordnung passiert erst in FinalisiereAufbau, weil das
		// Skelettmesh zu diesem Zeitpunkt noch kein Asset haben muss und ein Socket ohne Skelett
		// ins Leere greift.
		FName Socket = NAME_None;
		if (FindeSkelettSocket(RecordedClass, Cast<USceneComponent>(Vorlage), Socket))
		{
			FAusstehenderSocket Eintrag;
			Eintrag.Komponente = Ziel;
			Eintrag.Socket = Socket;
			Eintrag.Relativ = QuelleStatik->GetRelativeTransform();
			AusstehendeSockets.Add(Eintrag);
		}
		else
		{
			Ziel->SetRelativeTransform(Relativ);
		}

		for (int32 i = 0; i < QuelleStatik->GetNumMaterials(); ++i)
		{
			Ziel->SetMaterial(i, QuelleStatik->GetMaterial(i));
		}

		Ziel->SetVisibility(true);
		return true;
	}

	return false;
}

void AReplayProxyActor::SetzeBaufortschritt(UClass* RecordedClass, float Wert)
{
	const UReplayModuleSettings* Settings = GetDefault<UReplayModuleSettings>();
	if (Settings->WorkAreaProgressParameter.IsNone())
	{
		return;
	}

	if (!bBaufortschrittVersucht)
	{
		bBaufortschrittVersucht = true;

		// Ein leeres BuildMaterial ist der NORMALFALL, kein Abbruchgrund.
		//
		// Gemessen: keine WorkArea-Klasse des Projekts setzt es. AWorkArea::SetupMID nimmt dann das
		// Material des Meshes als Vorlage (`BuildMaterial ? BuildMaterial : Mesh->GetMaterial(0)`),
		// und genau das macht CreateDynamicMaterialInstance mit einem nullptr als Quelle ebenfalls.
		// Die erste Fassung stieg hier aus - der Baufortschritt fehlte im Replay komplett.
		UMaterialInterface* Baumaterial = ReplayRTS::GetWorkAreaBuildMaterial(RecordedClass);

		// Auf ALLEN Meshkomponenten: ein Bauplatz kann aus mehreren Teilen bestehen, und im Spiel
		// haengt die dynamische Instanz an derselben Komponente, aus der der Stellvertreter sein
		// Mesh geholt hat.
		auto Belege = [this, Baumaterial](UMeshComponent* Komponente)
		{
			if (!Komponente || !Komponente->IsVisible())
			{
				return;
			}

			if (UMaterialInstanceDynamic* MID = Komponente->CreateDynamicMaterialInstance(0, Baumaterial))
			{
				BaufortschrittMIDs.Add(MID);
			}
		};

		Belege(StaticMesh->GetStaticMesh() ? StaticMesh : nullptr);
		for (UStaticMeshComponent* Teil : ZusatzMeshes)
		{
			Belege(Teil);
		}
		if (InstancedMesh)
		{
			Belege(InstancedMesh);
		}
		for (UInstancedStaticMeshComponent* Teil : ZusatzISMs)
		{
			Belege(Teil);
		}
	}

	for (UMaterialInstanceDynamic* MID : BaufortschrittMIDs)
	{
		if (MID)
		{
			MID->SetScalarParameterValue(Settings->WorkAreaProgressParameter, Wert);
		}
	}
}

void AReplayProxyActor::FinalisiereAufbau(const AActor* CDO, UClass* RecordedClass)
{
	if (!CDO)
	{
		return;
	}

	// Zuerst die Teile an ihre Sockets haengen - jetzt steht das Skelettmesh mit seinem Asset, und
	// erst damit gibt es ueberhaupt einen Socket, an den sich etwas binden laesst.
	for (const FAusstehenderSocket& Eintrag : AusstehendeSockets)
	{
		UStaticMeshComponent* Teil = Eintrag.Komponente.Get();
		if (!IsValid(Teil) || !SkeletalMesh || !SkeletalMesh->GetSkeletalMeshAsset())
		{
			continue;
		}

		if (!SkeletalMesh->DoesSocketExist(Eintrag.Socket))
		{
			UE_LOG(LogReplayModule, Warning,
				TEXT("%s: Socket '%s' gibt es am Skelettmesh nicht - '%s' bleibt am Wurzelpunkt."),
				*DisplayName, *Eintrag.Socket.ToString(), *Teil->GetName());
			continue;
		}

		Teil->AttachToComponent(SkeletalMesh,
			FAttachmentTransformRules::KeepRelativeTransform, Eintrag.Socket);
		Teil->SetRelativeTransform(Eintrag.Relativ);
	}
	AusstehendeSockets.Reset();

	// Match the source capsule so clicks land where the unit looks like it is.
	if (const ACharacter* CharacterCDO = Cast<ACharacter>(CDO))
	{
		if (const UCapsuleComponent* SourceCapsule = CharacterCDO->GetCapsuleComponent())
		{
			ClickCapsule->SetCapsuleSize(
				SourceCapsule->GetUnscaledCapsuleRadius(),
				SourceCapsule->GetUnscaledCapsuleHalfHeight());
		}
	}
	else if (!bIsProjectile)
	{
		FitCapsuleToMesh();
	}

	ClassActorScale = CDO->GetActorScale3D();
	SetActorScale3D(ClassActorScale);

	// Flaechen-Decals nachbauen.
	//
	// Der Creep der Xeno ist kein Mesh, sondern ein Schreibvorgang in eine Runtime Virtual Texture.
	// Der Stellvertreter hatte bisher keine Komponente, die das kann - deshalb war waehrend der
	// Wiedergabe gar kein Creep zu sehen, sobald der lebende Aktor abgeschaltet war. Den Radius
	// setzt die Wiedergabe spaeter je Bild, hier entsteht nur die Komponente selbst.
	TArray<const UActorComponent*> DecalVorlagen;
	SammleKomponentenVorlagen(RecordedClass, DecalVorlagen);
	const int32 Decals = ReplayRTS::RebuildAreaDecals(this, DecalVorlagen);
	if (Decals > 0)
	{
		AufbauBericht += (AufbauBericht.IsEmpty() ? TEXT("") : TEXT(", "));
		AufbauBericht += FString::Printf(TEXT("%d Flaechen-Decal(s)"), Decals);
	}
}

void AReplayProxyActor::FitCapsuleToMesh()
{
	FBoxSphereBounds Bounds(ForceInit);
	bool bHaveBounds = false;

	if (SkeletalMesh->GetSkeletalMeshAsset())
	{
		Bounds = SkeletalMesh->GetSkeletalMeshAsset()->GetBounds();
		bHaveBounds = true;
	}
	else if (StaticMesh->GetStaticMesh())
	{
		Bounds = StaticMesh->GetStaticMesh()->GetBounds();
		bHaveBounds = true;
	}

	if (!bHaveBounds)
	{
		return;
	}

	const float Radius = FMath::Clamp(FMath::Max(Bounds.BoxExtent.X, Bounds.BoxExtent.Y), 20.f, 2000.f);
	const float HalfHeight = FMath::Clamp(static_cast<float>(Bounds.BoxExtent.Z), 20.f, 2000.f);
	ClickCapsule->SetCapsuleSize(Radius, HalfHeight);
}

void AReplayProxyActor::ApplyState(const FVector& NewLocation, float YawDegrees, float DeltaTime, float InterpSpeed)
{
	float Yaw = YawDegrees;

	// Drehen wie im Spiel statt linear ueber das ganze Bildfenster.
	//
	// Der UnitRotateToTargetProcessor benutzt QInterpTo mit Geschwindigkeit 10 - eine Drehung ist
	// damit in rund zwei Zehnteln fertig. Die Wiedergabe verteilte sie ueber die volle Sekunde
	// zwischen zwei Bildern, und genau das wurde als "die Einheiten drehen sich langsamer"
	// gemeldet. Beim ersten Bild und nach einem Sprung wird gesetzt statt gedreht, sonst kreiselt
	// der Stellvertreter nach jedem Spulen erst einmal zurecht.
	if (InterpSpeed > 0.f && DeltaTime > 0.f && bYawGesetzt)
	{
		const float Abstand = FMath::Abs(FMath::UnwindDegrees(YawDegrees - AktuellerYaw));
		if (Abstand < 170.f)
		{
			Yaw = FMath::RInterpTo(FRotator(0.f, AktuellerYaw, 0.f), FRotator(0.f, YawDegrees, 0.f),
			                       DeltaTime, InterpSpeed).Yaw;
		}
	}

	AktuellerYaw = Yaw;
	bYawGesetzt = true;

	SetActorLocationAndRotation(NewLocation, FRotator(0.f, Yaw, 0.f), false, nullptr, ETeleportType::TeleportPhysics);
}

void AReplayProxyActor::MerkeRuhelage(int32 InstanzIndex, const FTransform& Ruhelage)
{
	if (Ruhelagen.Num() <= InstanzIndex)
	{
		Ruhelagen.SetNum(InstanzIndex + 1);
	}
	Ruhelagen[InstanzIndex] = Ruhelage;
}

void AReplayProxyActor::SetzeInstanzversatz(int32 InstanzIndex, const FTransform& Versatz)
{
	UInstancedStaticMeshComponent* Ziel = nullptr;
	if (InstanzIndex == 0)
	{
		Ziel = InstancedMesh;
	}
	else if (ZusatzISMs.IsValidIndex(InstanzIndex - 1))
	{
		Ziel = ZusatzISMs[InstanzIndex - 1];
	}

	if (!Ziel || Ziel->GetInstanceCount() == 0)
	{
		return;
	}

	Ziel->UpdateInstanceTransform(0, Versatz, /*bWorldSpace=*/false, /*bMarkRenderStateDirty=*/true,
	                              /*bTeleport=*/true);

	if (VersatzGesetzt.Num() <= InstanzIndex)
	{
		VersatzGesetzt.Add(false, InstanzIndex + 1 - VersatzGesetzt.Num());
	}
	VersatzGesetzt[InstanzIndex] = true;
}

void AReplayProxyActor::SetzeInstanzenAufRuhelage()
{
	// Nur zurueckstellen, was im letzten Bild verstellt WAR. Jede Instanz jedes Bild anzufassen
	// wuerde den Renderstate aller Stellvertreter dauernd als schmutzig markieren.
	for (int32 i = 0; i < VersatzGesetzt.Num(); ++i)
	{
		if (!VersatzGesetzt[i] || !Ruhelagen.IsValidIndex(i))
		{
			continue;
		}

		UInstancedStaticMeshComponent* Ziel = nullptr;
		if (i == 0)
		{
			Ziel = InstancedMesh;
		}
		else if (ZusatzISMs.IsValidIndex(i - 1))
		{
			Ziel = ZusatzISMs[i - 1];
		}

		if (Ziel && Ziel->GetInstanceCount() > 0)
		{
			Ziel->UpdateInstanceTransform(0, Ruhelagen[i], false, true, true);
		}

		VersatzGesetzt[i] = false;
	}
}

void AReplayProxyActor::SetSelected(bool bInSelected)
{
	if (bSelected == bInSelected)
	{
		return;
	}

	bSelected = bInSelected;

	// Custom depth is the cheapest highlight that needs no material work and no extra assets; a
	// project with a post-process outline picks it up automatically.
	SkeletalMesh->SetRenderCustomDepth(bSelected);
	StaticMesh->SetRenderCustomDepth(bSelected);
	SkeletalMesh->SetCustomDepthStencilValue(bSelected ? 1 : 0);
	StaticMesh->SetCustomDepthStencilValue(bSelected ? 1 : 0);

	// Seit der Umstellung auf ISM ist bei vielen Einheiten weder das Skelett- noch das
	// Statikmesh sichtbar - ohne diesen Zweig waere die Auswahl bei genau diesen unsichtbar.
	if (InstancedMesh)
	{
		InstancedMesh->SetRenderCustomDepth(bSelected);
		InstancedMesh->SetCustomDepthStencilValue(bSelected ? 1 : 0);
	}
	for (UStaticMeshComponent* Teil : ZusatzMeshes)
	{
		if (Teil)
		{
			Teil->SetRenderCustomDepth(bSelected);
			Teil->SetCustomDepthStencilValue(bSelected ? 1 : 0);
		}
	}
	for (UInstancedStaticMeshComponent* Teil : ZusatzISMs)
	{
		if (Teil)
		{
			Teil->SetRenderCustomDepth(bSelected);
			Teil->SetCustomDepthStencilValue(bSelected ? 1 : 0);
		}
	}
}

void AReplayProxyActor::SetHiddenForReplay(bool bShouldHide)
{
	// Nur bei echter Aenderung schalten: ApplyState laeuft je Bild, und SetActorHiddenInGame
	// markiert jedes Mal alle Komponenten neu fuer den Renderthread.
	if (bIsHiddenForReplay == bShouldHide)
	{
		return;
	}
	bIsHiddenForReplay = bShouldHide;

	SetActorHiddenInGame(bShouldHide);

	// Die Klickkapsel mitnehmen: eine versteckte Einheit soll sich auch nicht anklicken lassen.
	if (ClickCapsule)
	{
		ClickCapsule->SetCollisionEnabled(bShouldHide ? ECollisionEnabled::NoCollision
		                                          : ECollisionEnabled::QueryOnly);
	}
}

void AReplayProxyActor::SetzeTraglast(uint8 CarryIndex, const FReplayCarryVisual* Visual)
{
	if (!Visual)
	{
		CarryIndex = 0;
	}
	if (CarryIndex == AktuelleTraglast)
	{
		return;
	}
	AktuelleTraglast = CarryIndex;

	UStaticMesh* Mesh = CarryIndex ? Cast<UStaticMesh>(Visual->Mesh.TryLoad()) : nullptr;
	if (!Mesh)
	{
		if (TraglastMesh)
		{
			TraglastMesh->SetVisibility(false);
		}
		return;
	}

	if (!TraglastMesh)
	{
		TraglastMesh = NewObject<UStaticMeshComponent>(this, TEXT("Traglast"));
		TraglastMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		TraglastMesh->SetCanEverAffectNavigation(false);
		TraglastMesh->SetGenerateOverlapEvents(false);
		TraglastMesh->bReceivesDecals = false;
		// Wie die Pool-ISM im Spiel: kein eigener Schatten (siehe UResourceVisualManager).
		TraglastMesh->SetCastShadow(false);
		TraglastMesh->SetUsingAbsoluteScale(true);
		TraglastMesh->RegisterComponent();
		AddInstanceComponent(TraglastMesh);
	}

	// Skelett mit Mesh: am Sockel (fehlt er, liefert die Komponente ihre eigene Lage - wie im Spiel).
	// Sonst (ISM/Vertexanimation) an der Einheit, wie GetMassActorTransform im Spiel.
	static const FName ResourceSocket(TEXT("ResourceSocket"));
	const bool bSkelett = SkeletalMesh && SkeletalMesh->GetSkeletalMeshAsset();
	TraglastMesh->AttachToComponent(bSkelett ? static_cast<USceneComponent*>(SkeletalMesh) : static_cast<USceneComponent*>(ClickCapsule),
		FAttachmentTransformRules::SnapToTargetNotIncludingScale, bSkelett ? ResourceSocket : NAME_None);
	TraglastMesh->SetRelativeLocationAndRotation(FVector(Visual->Offset), FRotator(Visual->Rotation));
	TraglastMesh->SetRelativeScale3D(FVector(Visual->Scale));

	TraglastMesh->SetStaticMesh(Mesh);
	// Die Pool-ISM setzt ihr Material nur auf Slot 0.
	UMaterialInterface* Material = Cast<UMaterialInterface>(Visual->Material.TryLoad());
	TraglastMesh->SetMaterial(0, Material ? Material : Mesh->GetMaterial(0));
	TraglastMesh->SetVisibility(true);
}

void AReplayProxyActor::MakeProjectile()
{
	bIsProjectile = true;

	// A projectile must not swallow clicks meant for the unit behind it, and it has no selection
	// state worth having, so its collision goes away entirely.
	ClickCapsule->SetCollisionEnabled(ECollisionEnabled::NoCollision);
}

void AReplayProxyActor::ApplyProjectileState(const FVector& NewLocation, float YawDegrees, float PitchDegrees, float ShotScale)
{
	SetActorLocationAndRotation(NewLocation, FRotator(PitchDegrees, YawDegrees, 0.f),
		false, nullptr, ETeleportType::TeleportPhysics);
	const FVector Wanted = ClassActorScale * FMath::Max(ShotScale, KINDA_SMALL_NUMBER);
	if (!GetActorScale3D().Equals(Wanted, 1.e-3f))
	{
		SetActorScale3D(Wanted);
	}
}

void AReplayProxyActor::SetAnimationRate(float Rate)
{
	// GlobalAnimRateScale scales every montage and state machine on the component at once, which is
	// exactly the granularity wanted here - the whole proxy runs on replay time.
	SkeletalMesh->GlobalAnimRateScale = FMath::Max(0.f, Rate);

	const float NeueRate = FMath::Max(0.f, Rate);
	if (FMath::IsNearlyEqual(NeueRate, VATRate) || !VAT.bJeGeschrieben)
	{
		VATRate = NeueRate;
		return;
	}

	// Die Vertexanimation laeuft nicht ueber eine Animationsblaupause, sondern im Material entlang
	// der Weltzeit. Ein Tempowechsel muss deshalb die Startzeit mitverschieben, sonst springt der
	// Clip: doppeltes Tempo bei unveraenderter Startzeit heisst doppelt so weit fortgeschritten.
	//
	// Die Umrechnung haelt das gezeigte Bild fest:
	//     (Jetzt - NeueStartzeit) * NeuesTempo == (Jetzt - AlteStartzeit) * AltesTempo
	const UWorld* Welt = GetWorld();
	const float Jetzt = Welt ? Welt->GetTimeSeconds() : 0.f;
	const float Verhaeltnis = (NeueRate > KINDA_SMALL_NUMBER) ? (VATRate / NeueRate) : 0.f;

	if (Verhaeltnis > KINDA_SMALL_NUMBER)
	{
		VAT.Startzeit     = Jetzt - (Jetzt - VAT.Startzeit) * Verhaeltnis;
		VAT.PrevStartzeit = Jetzt - (Jetzt - VAT.PrevStartzeit) * Verhaeltnis;
	}

	VATRate = NeueRate;
	SchreibeVATInstanzdaten();
}

void AReplayProxyActor::ApplyVATAnimState(uint8 AnimStateIndex)
{
	if (!InstancedMesh || InstancedMesh->GetInstanceCount() == 0 || !AufgezeichneteKlasse)
	{
		return;
	}

	// Die Ueberblendung jeden Takt weiterziehen, auch wenn sich der Zustand nicht geaendert hat.
	//
	// Ohne das bleibt BlendAlpha auf dem 0, das der Zustandswechsel gesetzt hat, und das Material
	// zeigt dauerhaft den VORHERIGEN Clip - die Einheit spielt also durchgehend die Animation, die
	// sie gerade verlassen hat. Im ersten Messlauf stand genau das im Log ("Blend=0.00"). Der
	// Animationsprozessor im Spiel macht dasselbe in einem eigenen Durchgang.
	//
	// Mit der Wiedergabegeschwindigkeit multipliziert: bei vierfachem Tempo ist der Uebergang
	// viermal so schnell vorbei, bei Pause steht er.
	if (VAT.bJeGeschrieben && VAT.BlendAlpha < 1.f)
	{
		const UWorld* W = GetWorld();
		const float Takt = W ? W->GetDeltaSeconds() : 0.f;
		VAT.BlendAlpha = FMath::Clamp(VAT.BlendAlpha + Takt * VAT.Uebergangsrate * VATRate, 0.f, 1.f);
		InstancedMesh->SetCustomDataValue(0, 10, VAT.BlendAlpha, /*bMarkRenderStateDirty=*/true);
	}

	// Nur bei einem echten Zustandswechsel neu anstossen. Jeden Tick zu schreiben wuerde die
	// Startzeit staendig neu setzen und den Clip damit auf seinem ersten Bild festhalten - genau der
	// Fehler, den der Animationsprozessor im Spiel mit seiner bGleicherClip-Pruefung vermeidet.
	if (VAT.bJeGeschrieben && VAT.LetzterZustand == AnimStateIndex)
	{
		return;
	}

	float Clip = 0.f, Uebergang = 0.5f, Startbild = 0.f, Endbild = 0.f, Tempo = 1.f;
	if (!ReplayRTS::FetchISMAnimRow(AufgezeichneteKlasse, AnimStateIndex,
			Clip, Uebergang, Startbild, Endbild, Tempo))
	{
		// Keine Tabelle oder keine passende Zeile: die Instanzdaten unberuehrt lassen. Nullen
		// hineinzuschreiben waere schlechter als der vorherige Clip - das gibt Bild 0 bis 0.
		VAT.LetzterZustand = AnimStateIndex;
		return;
	}

	const UWorld* Welt = GetWorld();
	const float Jetzt = Welt ? Welt->GetTimeSeconds() : 0.f;

	// Der bisherige Clip rutscht in den Prev-Slot, aus dem das Material herausblendet.
	VAT.PrevClip      = VAT.Clip;
	VAT.PrevStartzeit = VAT.Startzeit;
	VAT.PrevStartbild = VAT.Startbild;
	VAT.PrevEndbild   = VAT.Endbild;
	VAT.PrevTempo     = VAT.Tempo;

	VAT.Clip           = Clip;
	VAT.Uebergangsrate = Uebergang;
	VAT.Startbild      = Startbild;
	VAT.Endbild        = Endbild;
	VAT.Tempo          = Tempo;
	VAT.Startzeit      = Jetzt;
	VAT.BlendAlpha     = 0.f;

	// Beim allerersten Schreiben gibt es keine Vorgeschichte: der Prev-Slot stuende auf Nullen und
	// BlendAlpha auf 0, das Material zeigte also zu 100 % Bild 0 bis 0. Ohne vorherigen Clip gibt es
	// nichts zu blenden, also gleich voll aufblenden - dieselbe Sonderbehandlung wie im Spiel.
	if (!VAT.bJeGeschrieben)
	{
		VAT.PrevClip      = VAT.Clip;
		VAT.PrevStartzeit = VAT.Startzeit;
		VAT.PrevStartbild = VAT.Startbild;
		VAT.PrevEndbild   = VAT.Endbild;
		VAT.PrevTempo     = VAT.Tempo;
		VAT.BlendAlpha    = 1.f;
	}

	VAT.bJeGeschrieben = true;
	VAT.LetzterZustand = AnimStateIndex;

	SchreibeVATInstanzdaten();
}

void AReplayProxyActor::SchreibeVATInstanzdaten()
{
	if (!InstancedMesh || InstancedMesh->GetInstanceCount() == 0)
	{
		return;
	}

	// Indizes und Bedeutung stammen aus UUnitAnimationProcessor (StateCustomDataIndex und die
	// Geschwister). Wer sie dort verschiebt, muss sie hier nachziehen.
	auto Setze = [this](int32 Index, float Wert)
	{
		InstancedMesh->SetCustomDataValue(0, Index, Wert, /*bMarkRenderStateDirty=*/true);
	};

	Setze(1,  VAT.Clip);
	Setze(2,  VAT.Uebergangsrate);
	Setze(3,  VAT.Startzeit);
	Setze(4,  VAT.Startbild);
	Setze(5,  VAT.Endbild);

	Setze(6,  VAT.PrevClip);
	Setze(7,  VAT.PrevStartzeit);
	Setze(8,  VAT.PrevStartbild);
	Setze(9,  VAT.PrevEndbild);

	Setze(10, VAT.BlendAlpha);

	// Das Wiedergabetempo geht als Faktor mit ein: bei vierfacher Geschwindigkeit muss die Einheit
	// viermal so schnell laufen, sonst gleitet sie mit Schrittgeschwindigkeit ueber die Karte. 0 ist
	// die Pause.
	Setze(11, VAT.Tempo * VATRate);
	Setze(12, VAT.PrevTempo * VATRate);
}

bool AReplayProxyActor::HasVisibleMesh() const
{
	if (SkeletalMesh && SkeletalMesh->IsVisible() && SkeletalMesh->GetSkeletalMeshAsset())
	{
		return true;
	}

	// Die ISM gehoert genauso dazu: seit der Umstellung auf Vertexanimation ist sie bei vielen
	// Einheiten und Gebaeuden das EINZIGE Mesh. Ohne diesen Zweig meldete der Stellvertreter "kein
	// Mesh" und wurde von den Aufrufern wie ein Fehlschlag behandelt.
	if (InstancedMesh && InstancedMesh->IsVisible() && InstancedMesh->GetStaticMesh()
		&& InstancedMesh->GetInstanceCount() > 0)
	{
		return true;
	}

	for (const UInstancedStaticMeshComponent* Teil : ZusatzISMs)
	{
		if (Teil && Teil->IsVisible() && Teil->GetStaticMesh() && Teil->GetInstanceCount() > 0)
		{
			return true;
		}
	}

	for (const UStaticMeshComponent* Teil : ZusatzMeshes)
	{
		if (Teil && Teil->IsVisible() && Teil->GetStaticMesh())
		{
			return true;
		}
	}

	return StaticMesh && StaticMesh->IsVisible() && StaticMesh->GetStaticMesh() != nullptr;
}

