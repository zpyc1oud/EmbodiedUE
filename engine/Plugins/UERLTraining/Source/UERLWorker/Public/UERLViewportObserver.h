#pragma once

#include "CoreMinimal.h"
#include "UObject/WeakObjectPtr.h"

class UWorld;
class AActor;
class APlayerController;
class APawn;
class ASpectatorPawn;
class ADirectionalLight;
class ASkyLight;
class ASkyAtmosphere;
class AExponentialHeightFog;
class USkeletalMeshComponent;
class FUERLViewportRecorder;

class FUERLViewportObserver
{
public:
	FUERLViewportObserver();
	~FUERLViewportObserver();
	void Install(UWorld& World);
	void Uninstall();
	void UpdateCamera(bool bAdvanceSimulationTime, double PhysicsDt);

private:
	bool InstallLighting(UWorld& World);
	bool InstallCamera(UWorld& World);

	TWeakObjectPtr<APlayerController> Controller;
	TWeakObjectPtr<ASpectatorPawn> Camera;
	TWeakObjectPtr<USkeletalMeshComponent> FollowTarget;
	TWeakObjectPtr<APawn> PreviousPawn;
	TWeakObjectPtr<AActor> PreviousViewTarget;
	FRotator PreviousControlRotation = FRotator::ZeroRotator;
	bool bPreviousPawnHidden = false;
	bool bPreviousShowMouseCursor = false;
	bool bSavedControllerState = false;
	bool bFollowRobot = false;
	bool bFollowTargetLogged = false;
	TWeakObjectPtr<ADirectionalLight> SunLight;
	TWeakObjectPtr<ASkyLight> Sky;
	TWeakObjectPtr<ASkyAtmosphere> Atmosphere;
	TWeakObjectPtr<AExponentialHeightFog> Fog;
	bool bOwnSunLight = false;
	bool bOwnSky = false;
	bool bOwnAtmosphere = false;
	bool bOwnFog = false;
	TUniquePtr<FUERLViewportRecorder> ViewportRecorder;
};
