// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// Editor tool (22.12.2026): removes "Print String" / "Print Text" nodes from Blueprints and reconnects the execution
// path around them, so a Blueprint behaves exactly as before minus the print.
//
//   RTS.Tools.RemoveBlueprintPrints <PackagePath> [<PackagePath> ...] [-dry]
//
// Only Blueprint assets (incl. widget/anim Blueprints) under the given paths; levels are never touched. A Blueprint is
// saved only if it still compiles without errors; otherwise it stays unsaved and is listed as skipped.

#include "CoreMinimal.h"

#if WITH_EDITOR
#include "HAL/IConsoleManager.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Engine/Blueprint.h"
#include "EdGraph/EdGraph.h"
#include "K2Node_CallFunction.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "FileHelpers.h"
#include "UObject/Package.h"

namespace RTSBlueprintPrintRemover
{
	static bool IsPrintNode(const UK2Node_CallFunction* Node)
	{
		const UFunction* Function = Node ? Node->GetTargetFunction() : nullptr;
		if (!Function || Function->GetOwnerClass() != UKismetSystemLibrary::StaticClass())
		{
			return false;
		}
		const FName Name = Function->GetFName();
		return Name == GET_FUNCTION_NAME_CHECKED(UKismetSystemLibrary, PrintString)
			|| Name == GET_FUNCTION_NAME_CHECKED(UKismetSystemLibrary, PrintText);
	}

	/** Reconnects every exec source of the node to the node's "then" target and removes the node. */
	static bool RemoveNodeKeepingExec(UK2Node_CallFunction* Node)
	{
		UEdGraphPin* ExecIn = Node->GetExecPin();
		UEdGraphPin* ThenOut = Node->GetThenPin();
		if (!ExecIn || !ThenOut)
		{
			return false;
		}
		const TArray<UEdGraphPin*> Sources = ExecIn->LinkedTo;
		const TArray<UEdGraphPin*> Targets = ThenOut->LinkedTo;
		Node->BreakAllNodeLinks();
		for (UEdGraphPin* Source : Sources)
		{
			for (UEdGraphPin* Target : Targets)
			{
				if (Source && Target)
				{
					Source->MakeLinkTo(Target);
				}
			}
		}
		Node->GetGraph()->RemoveNode(Node);
		return true;
	}

	static void Run(const TArray<FString>& Args, UWorld* /*World*/, FOutputDevice& Ar)
	{
		const bool bDry = Args.Contains(TEXT("-dry"));
		TArray<FName> Paths;
		for (const FString& Arg : Args)
		{
			if (!Arg.StartsWith(TEXT("-")))
			{
				Paths.Add(FName(*Arg));
			}
		}
		if (Paths.Num() == 0)
		{
			Ar.Log(TEXT("[BPPrints] usage: RTS.Tools.RemoveBlueprintPrints /Game/RTSUnits [/RTSUnitTemplate] [-dry]"));
			return;
		}
		IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		FARFilter Filter;
		Filter.PackagePaths = Paths;
		Filter.bRecursivePaths = true;
		Filter.ClassPaths.Add(UBlueprint::StaticClass()->GetClassPathName());
		Filter.bRecursiveClasses = true;
		TArray<FAssetData> Assets;
		Registry.GetAssets(Filter, Assets);

		int32 TotalNodes = 0;
		int32 SavedBlueprints = 0;
		int32 Skipped = 0;
		TArray<UPackage*> ToSave;
		for (const FAssetData& Asset : Assets)
		{
			UBlueprint* Blueprint = Cast<UBlueprint>(Asset.GetAsset());
			if (!Blueprint)
			{
				continue;
			}
			TArray<UEdGraph*> Graphs;
			Blueprint->GetAllGraphs(Graphs);
			TArray<UK2Node_CallFunction*> PrintNodes;
			for (UEdGraph* Graph : Graphs)
			{
				for (UEdGraphNode* GraphNode : Graph->Nodes)
				{
					UK2Node_CallFunction* Call = Cast<UK2Node_CallFunction>(GraphNode);
					if (IsPrintNode(Call))
					{
						PrintNodes.Add(Call);
					}
				}
			}
			if (PrintNodes.Num() == 0)
			{
				continue;
			}
			Ar.Logf(TEXT("[BPPrints] %s: %d print node(s)"), *Asset.PackageName.ToString(), PrintNodes.Num());
			TotalNodes += PrintNodes.Num();
			if (bDry)
			{
				continue;
			}
			Blueprint->Modify();
			for (UK2Node_CallFunction* Node : PrintNodes)
			{
				Node->Modify();
				RemoveNodeKeepingExec(Node);
			}
			FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(Blueprint);
			FKismetEditorUtilities::CompileBlueprint(Blueprint);
			if (Blueprint->Status == BS_Error)
			{
				Ar.Logf(TEXT("[BPPrints] %s: compile ERROR after removal - NOT saved"), *Asset.PackageName.ToString());
				++Skipped;
				continue;
			}
			ToSave.Add(Blueprint->GetOutermost());
			++SavedBlueprints;
		}
		if (!bDry && ToSave.Num() > 0)
		{
			UEditorLoadingAndSavingUtils::SavePackages(ToSave, /*bOnlyDirty=*/false);
		}
		Ar.Logf(TEXT("[BPPrints] %s: %d print nodes in %d scanned assets; saved %d Blueprints, skipped %d."),
			bDry ? TEXT("DRY RUN") : TEXT("done"), TotalNodes, Assets.Num(), SavedBlueprints, Skipped);
	}

	static FAutoConsoleCommandWithWorldArgsAndOutputDevice RemovePrintsCmd(
		TEXT("RTS.Tools.RemoveBlueprintPrints"),
		TEXT("Removes Print String/Print Text nodes from Blueprints under the given package paths and reconnects the exec path. -dry = only list."),
		FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(&Run));
}
#endif // WITH_EDITOR
