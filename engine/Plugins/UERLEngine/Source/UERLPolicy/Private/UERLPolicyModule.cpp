#include "Modules/ModuleManager.h"

#include "UERLPolicyLog.h"
#include "UERLPolicyOperators.h"

#if WITH_GAMEPLAY_DEBUGGER
#include "GameplayDebugger.h"
#include "UERLGameplayDebuggerCategory.h"
#endif

DEFINE_LOG_CATEGORY(LogUERLPolicy);

class FUERLPolicyModule final : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		RegisterBuiltinPlanOperators();

#if WITH_GAMEPLAY_DEBUGGER
		IGameplayDebugger& GameplayDebuggerModule = IGameplayDebugger::Get();
		GameplayDebuggerModule.RegisterCategory(
			FName(TEXT("UERL")),
			IGameplayDebugger::FOnGetCategory::CreateStatic(&FGameplayDebuggerCategory_UERL::MakeInstance),
			EGameplayDebuggerCategoryState::EnabledInGameAndSimulate);
		GameplayDebuggerModule.NotifyCategoriesChanged();
#endif
	}

	virtual void ShutdownModule() override
	{
#if WITH_GAMEPLAY_DEBUGGER
		if (IGameplayDebugger::IsAvailable())
		{
			IGameplayDebugger& GameplayDebuggerModule = IGameplayDebugger::Get();
			GameplayDebuggerModule.UnregisterCategory(FName(TEXT("UERL")));
			GameplayDebuggerModule.NotifyCategoriesChanged();
		}
#endif
	}
};

IMPLEMENT_MODULE(FUERLPolicyModule, UERLPolicy);
