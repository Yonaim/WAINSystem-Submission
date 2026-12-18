/**
 * @file WAINInteractionProcessor.h
 * @brief Mock 턴의 검증·제안 생성·Transaction 실행 및 TurnId 재처리를 조율한다.
 */

#pragma once

#include "Character/WAINCharacterContextBuilder.h"
#include "Core/WAINStateStore.h"
#include "Core/WAINTransactionCoordinator.h"
#include "CoreMinimal.h"
#include "WAINInteractionDebug.h"
#include "WAINInterfaces.h"
#include "WAINWorldStateManager.h"

class FWAINInteractionProcessor final
{
  public:
// ============================================================
// 00. Public Interaction API
// ============================================================
#pragma region 00_Public_Interaction_API

    FWAINInteractionProcessor(TSharedRef<IWAINGameSnapshotAdapter>       InGameAdapter,
                              TSharedRef<IWAINProposalProvider>          InProposalProvider,
                              TSharedRef<IWAINNarrativeEvaluator>        InNarrativeEvaluator,
                              TSharedPtr<const IWAINPersonaSource>       InPersonaSource = nullptr,
                              TSharedPtr<const IWAINPresentationCatalog> InPresentationCatalog = nullptr,
                              TSharedPtr<const IWAINMemoryReasoner>      InMemoryReasoner = nullptr,
                              TSharedPtr<const FWAINWorldStateManager>   InWorldManager = nullptr);

    bool StartSession(const FWAINStateSnapshot &InitialWAIN, FString &OutError);

    FWAINInteractionResult ProcessTurn(const FWAINInteractionRequest &Request);

    /** @brief Script-only Beat의 출구 전이를 검증해 게시한다. LLM/Memory/TurnCount는 변경하지 않는다. */
    bool AdvanceScriptedBeat(FName ExpectedBeatId, FString &OutError);

    /** @brief 작가 Script가 확정한 단일 World Fact를 별도 Revision으로 게시한다. */
    bool SetAuthoredGameFact(FName TargetId, int32 Value, FString &OutError);
    bool ApplyScriptedWorldChanges(const TArray<FWAINStateMutation> &Mutations, FString &OutError);

    /** @brief Save에서 복원한 Root를 모든 기존 계약으로 검증한 뒤 단일 게시한다. */
    bool RestoreSnapshot(const FWAINStateSnapshot                &Snapshot,
                         TSharedPtr<const IWAINGameStateSnapshot> Game,
                         FString                                 &OutError);

    TSharedPtr<const FWAINSessionRoot> GetSnapshot() const;

    /** @brief 네트워크 대기 전에 현재 Revision의 LLM 입력 Context를 읽기 전용으로 조회한다. */
    bool PrepareTurnContext(const FWAINInteractionRequest &Request,
                            FWAINCharacterContext         &OutContext,
                            FString                       &OutError) const;

    const IWAINNarrativeEvaluator &GetNarrativeEvaluator() const
    {
        return *NarrativeEvaluator;
    }
    void RememberPreparedRecall(const FWAINInteractionRequest &Request, const FWAINCharacterContext &Context);

    /** @brief 최신 48개 턴 기록에서 해당 TurnId를 조회한다. Replay는 기존 기록을 변경하지 않는다. */
    bool GetDebugRecord(const FGuid &TurnId, FWAINInteractionDebugRecord &OutRecord) const;

    private:
#pragma endregion

// ============================================================
// 01. Turn Execution And Validation
// ============================================================
#pragma region 01_Turn_Execution_And_Validation

    struct FRecordedTurn
    {
        FWAINInteractionRequest Request;
        FWAINInteractionResult  Result;
    };

    bool ValidateRequest(const FWAINInteractionRequest &Request, FString &OutError) const;

    FWAINInteractionResult ExecuteTurn(const FWAINInteractionRequest &Request, FWAINInteractionDebugRecord &OutDebug);

    void SaveDebugRecord(FWAINInteractionDebugRecord &Record, const FWAINInteractionResult &Result);

    bool BuildContext(const FWAINInteractionRequest &Request,
                      const FWAINSessionRoot        &Current,
                      FWAINCharacterContext         &OutContext,
                      FString                       &OutError,
                      FWAINInteractionDebugRecord   *Debug = nullptr) const;

    static bool IsSameRequest(const FWAINInteractionRequest &Left, const FWAINInteractionRequest &Right);

    static FWAINInteractionResult
    Fail(const FWAINInteractionRequest &Request, EWAINInteractionError Error, const FString &Message);

#pragma endregion

// ============================================================
// 02. Dependencies And Session State
// ============================================================
#pragma region 02_Dependencies_And_Session_State

    TSharedRef<IWAINGameSnapshotAdapter>       GameAdapter;
    TSharedRef<IWAINProposalProvider>          ProposalProvider;
    TSharedRef<IWAINNarrativeEvaluator>        NarrativeEvaluator;
    TSharedPtr<const IWAINPersonaSource>       PersonaSource;
    TSharedPtr<const IWAINPresentationCatalog> PresentationCatalog;
    TSharedPtr<const IWAINMemoryReasoner>      MemoryReasoner;
    TSharedPtr<const FWAINWorldStateManager>   WorldManager;
    FWAINCharacterContextBuilder               ContextBuilder;

    FWAINStateStore                          StateStore;
    FWAINTransactionCoordinator              Coordinator;
    TMap<FGuid, FRecordedTurn>               CompletedTurns;
    TMap<FGuid, FWAINInteractionDebugRecord> DebugRecords;
    TArray<FGuid>                            DebugOrder;
    TOptional<FWAINInteractionRequest>       RecallRequest;
    TArray<FWAINMemoryRecord>                PreparedRecall;
    uint64                                   RecallRevision = 0;
    bool                                     bProcessing = false;
#pragma endregion
};
