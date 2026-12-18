/**
 * @file WAINSemanticMemorySearch.cpp
 * @brief 확정된 대화와 장면 목표를 같은 벡터 공간에서 비교한다.
 */
#include "Memory/WAINSemanticMemorySearch.h"
#include "Dom/JsonObject.h"
#include "HttpModule.h"
#include "Interfaces/IHttpRequest.h"
#include "Interfaces/IHttpResponse.h"
#include "Internationalization/Regex.h"
#include "Serialization/JsonSerializer.h"

// ============================================================
// 00. Search Inputs And Ranking
// ============================================================
#pragma region 00_Search_Inputs_And_Ranking

    namespace
    {
        constexpr int32 MemoryLimit = 7;
        using FEmbeddingVector = TArray<float>;

        TArray<FString> BuildQueries(const FWAINInteractionRequest   &Request,
                                     const TArray<FWAINMemoryRecord> &Memories,
                                     bool                            &bSeparateParts)
        {
            const FString Text = Request.Text.Left(700).TrimStartAndEnd();
            // 문장 경계를 먼저 사용하고 같은 문장에서는 접속 조사와 접속사로 질문을 나눈다.
            static const FRegexPattern Sentence(TEXT("(?:[?？！!。]|\\.(?=\\s))\\s*(?:(?:그리고|또한|and)\\s+)?"));
            static const FRegexPattern Conjunction(TEXT("(?:이랑|랑|하고)(?=\\s)|\\s+(?:그리고|또한|and)\\s+"));
            for (const FRegexPattern *Pattern : {&Sentence, &Conjunction})
            {
                FRegexMatcher Match(*Pattern, Text);
                while (Match.FindNext())
                {
                    const FString First = Text.Left(Match.GetMatchBeginning()).TrimStartAndEnd();
                    const FString Second = Text.Mid(Match.GetMatchEnding()).TrimStartAndEnd();
                    if (First.Len() < 4 || Second.Len() < 4)
                        continue;
                    bSeparateParts = true;
                    return {TEXT("query: ") + First, TEXT("query: ") + Second};
                }
            }

            TArray<FString> Queries{TEXT("query: ") + Text};
            if (Text.Len() > 32)
                return Queries;
            for (int32 Index = Memories.Num() - 1; Index >= 0; --Index)
            {
                const auto &Memory = Memories[Index];
                if (Memory.Speaker != EWAINMemorySpeaker::Player || Memory.Type != EWAINMemoryType::Observation)
                    continue;
                Queries.Add(Queries[0] + TEXT("\n") + Memory.Content.Left(200));
                break;
            }
            return Queries;
        }

        FName FindMemoryBeat(const FWAINStateSnapshot &State, const FWAINMemoryRecord &Memory)
        {
            if (!Memory.BeatId.IsNone())
                return Memory.BeatId;
            if (State.BeatHistory.IsEmpty())
                return NAME_None;

            // 이전 저장의 관찰에는 Beat ID가 없으므로 저장된 전이 이력을 사용한다.
            FName Beat = State.BeatHistory[0].FromBeatId;
            for (const auto &Link : State.BeatHistory)
            {
                if (Link.Turn >= Memory.CreatedTurn)
                    break;
                Beat = Link.ToBeatId;
            }
            return Beat;
        }

        FString DescribeMemory(const FWAINStateSnapshot      &State,
                               const IWAINNarrativeEvaluator &Narrative,
                               const FWAINMemoryRecord       &Memory)
        {
            const FName Beat = FindMemoryBeat(State, Memory);
            return TEXT("passage: ") + Narrative.DescribeBeatGoal(Beat).Left(220) + TEXT(" ") + Memory.Content.Left(700);
        }

        bool ReadVectors(const FHttpResponsePtr &Response, int32 Count, TArray<FEmbeddingVector> &Out)
        {
            TSharedPtr<FJsonObject>               Reply;
            const TArray<TSharedPtr<FJsonValue>> *Vectors = nullptr;
            if (!Response || Response->GetResponseCode() != 200 ||
                !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Response->GetContentAsString()), Reply) ||
                !Reply.IsValid() || !Reply->TryGetArrayField(TEXT("vectors"), Vectors) || Vectors->Num() != Count)
                return false;

            for (const auto &Item : *Vectors)
            {
                const TArray<TSharedPtr<FJsonValue>> *Components = nullptr;
                if (!Item->TryGetArray(Components) || Components->IsEmpty() || Components->Num() > 2048 ||
                    (!Out.IsEmpty() && Components->Num() != Out[0].Num()))
                    return false;
                auto &Vector = Out.AddDefaulted_GetRef();
                Vector.Reserve(Components->Num());
                for (const auto &Component : *Components)
                {
                    double Value = 0.0;
                    if (!Component->TryGetNumber(Value) || !FMath::IsFinite(Value) || FMath::Abs(Value) > 1.001)
                        return false;
                    Vector.Add(static_cast<float>(Value));
                }
            }
            return true;
        }

        float Similarity(const FEmbeddingVector &A, const FEmbeddingVector &B)
        {
            // 로컬 서비스는 단위 벡터를 반환하므로 내적은 코사인 유사도와 같다.
            float Dot = 0.0f;
            for (int32 Index = 0; Index < A.Num(); ++Index)
                Dot += A[Index] * B[Index];
            return Dot;
        }

        struct FMemoryScore
        {
            int32 CandidateIndex;
            float First;
            float Second;

            float Overall() const
            {
                return FMath::Max(First, Second);
            }
        };

        TArray<FMemoryScore> ScoreMemories(const TArray<FEmbeddingVector>  &Vectors,
                                           int32                            QueryCount,
                                           const TArray<FWAINMemoryRecord> &Candidates,
                                           int32                            CurrentTurn,
                                           bool                             bSeparateParts)
        {
            TArray<FMemoryScore> Scores;
            Scores.Reserve(Candidates.Num());
            for (int32 Index = 0; Index < Candidates.Num(); ++Index)
            {
                const auto &Memory = Candidates[Index];
                const auto &Passage = Vectors[Index + QueryCount];
                const float Recency = 1.0f / (1.0f + (CurrentTurn - Memory.CreatedTurn) / 8.0f);
                const float DirectEvidence = Memory.Speaker == EWAINMemorySpeaker::Player ? 0.018f : 0.0f;
                const float Base = 0.01f * Recency + 0.03f * Memory.Importance + DirectEvidence;
                const float First = Base + 0.94f * Similarity(Vectors[0], Passage);
                float       Second = First;
                if (QueryCount > 1)
                {
                    // 직전 발화는 현재 질문의 맥락을 보완할 때만 약하게 반영한다.
                    const float ContextPenalty = bSeparateParts ? 0.0f : 0.06f;
                    Second = Base + 0.94f * (Similarity(Vectors[1], Passage) - ContextPenalty);
                }
                Scores.Add({Index, First, Second});
            }
            return Scores;
        }

        void AppendTopMatches(TArray<FMemoryScore>                     &Scores,
                              const TArray<FWAINMemoryRecord>          &Candidates,
                              TFunctionRef<float(const FMemoryScore &)> ScoreForQuery,
                              int32                                     Limit,
                              TSet<int32>                              &Selected,
                              TArray<FWAINMemoryRecord>                &Result)
        {
            Scores.Sort(
                [ScoreForQuery](const FMemoryScore &A, const FMemoryScore &B)
                {
                    const float Left = ScoreForQuery(A);
                    const float Right = ScoreForQuery(B);
                    return Left == Right ? A.CandidateIndex > B.CandidateIndex : Left > Right;
                });
            for (int32 Index = 0; Index < FMath::Min(Limit, Scores.Num()) && Result.Num() < MemoryLimit; ++Index)
            {
                const int32 CandidateIndex = Scores[Index].CandidateIndex;
                if (Selected.Contains(CandidateIndex))
                    continue;
                Selected.Add(CandidateIndex);
                Result.Add(Candidates[CandidateIndex]);
            }
        }

        TArray<FWAINMemoryRecord> SelectMemories(const TArray<FEmbeddingVector>  &Vectors,
                                                 int32                            QueryCount,
                                                 const TArray<FWAINMemoryRecord> &Candidates,
                                                 int32                            CurrentTurn,
                                                 bool                             bSeparateParts,
                                                 const FWAINMemoryRecord         *Plan)
        {
            auto                      Scores = ScoreMemories(Vectors, QueryCount, Candidates, CurrentTurn, bSeparateParts);
            TSet<int32>               Selected;
            TArray<FWAINMemoryRecord> Result;
            if (bSeparateParts)
            {
                constexpr int32 MatchesPerPart = 2;
                AppendTopMatches(
                    Scores,
                    Candidates,
                    [](const auto &Score) { return Score.First; },
                    MatchesPerPart,
                    Selected,
                    Result);
                AppendTopMatches(
                    Scores,
                    Candidates,
                    [](const auto &Score) { return Score.Second; },
                    MatchesPerPart,
                    Selected,
                    Result);
            }
            AppendTopMatches(
                Scores,
                Candidates,
                [](const auto &Score) { return Score.Overall(); },
                Scores.Num(),
                Selected,
                Result);
            if (Plan)
                Result.Add(*Plan);
            return Result;
        }
    } // namespace

#pragma endregion

// ============================================================
// 01. Asynchronous Local Embedding Request
// ============================================================
#pragma region 01_Asynchronous_Local_Embedding_Request

    bool WAINSemanticMemorySearch::Start(const FWAINInteractionRequest &Request,
                                         const FWAINStateSnapshot      &State,
                                         const IWAINNarrativeEvaluator &Narrative,
                                         FOnReady                       OnReady)
    {
        if (Request.InputKind != EWAINInputKind::Text || Request.Text.TrimStartAndEnd().IsEmpty())
            return false;

        TArray<FWAINMemoryRecord>    Candidates;
        TOptional<FWAINMemoryRecord> Plan;
        const FGuid                 *PlanId = State.ActivePlanIds.Find(Request.CharacterId);
        for (const auto &Memory : State.MemoryStream)
        {
            if (Memory.CharacterId != Request.CharacterId)
                continue;
            if (Memory.Type != EWAINMemoryType::Plan)
                Candidates.Add(Memory);
            else if (PlanId && *PlanId == Memory.Id)
                Plan = Memory;
        }
        if (Candidates.IsEmpty())
            return false;

        bool                           bSeparateParts = false;
        TArray<FString>                Queries = BuildQueries(Request, Candidates, bSeparateParts);
        const int32                    QueryCount = Queries.Num();
        TArray<TSharedPtr<FJsonValue>> Texts;
        for (FString &Query : Queries)
            Texts.Add(MakeShared<FJsonValueString>(MoveTemp(Query)));
        for (const auto &Memory : Candidates)
            Texts.Add(MakeShared<FJsonValueString>(DescribeMemory(State, Narrative, Memory)));

        auto Body = MakeShared<FJsonObject>();
        Body->SetArrayField(TEXT("texts"), MoveTemp(Texts));
        FString Json;
        FJsonSerializer::Serialize(Body, TJsonWriterFactory<>::Create(&Json));

        const auto Http = FHttpModule::Get().CreateRequest();
        Http->SetURL(TEXT("http://127.0.0.1:19742/embeddings"));
        Http->SetVerb(TEXT("POST"));
        Http->SetHeader(TEXT("Content-Type"), TEXT("application/json"));
        Http->SetContentAsString(MoveTemp(Json));
        Http->SetTimeout(4.0f);
        Http->OnProcessRequestComplete().BindLambda(
            [Candidates = MoveTemp(Candidates),
             Plan = MoveTemp(Plan),
             QueryCount,
             bSeparateParts,
             Turn = State.TurnCount,
             Ready = MoveTemp(OnReady)](FHttpRequestPtr, FHttpResponsePtr Response, bool bSuccess)
            {
                TArray<FEmbeddingVector> Vectors;
                if (!bSuccess || !ReadVectors(Response, QueryCount + Candidates.Num(), Vectors))
                {
                    Ready({});
                    return;
                }
                Ready(SelectMemories(Vectors,
                                     QueryCount,
                                     Candidates,
                                     Turn,
                                     bSeparateParts,
                                     Plan.IsSet() ? &Plan.GetValue() : nullptr));
            });
        return Http->ProcessRequest();
    }

#pragma endregion
