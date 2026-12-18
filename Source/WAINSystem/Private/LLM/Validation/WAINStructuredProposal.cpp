/**
 * @file WAINStructuredProposal.cpp
 * @brief 필드 누락·알 수 없는 필드·비정상 숫자·미지원 Mutation을 거부한다.
 */

#include "WAINStructuredProposal.h"
#include "Algo/Find.h"
#include "Character/WAINCharacterChangePolicy.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

// ============================================================
// 00. File-Local Utilities
// ============================================================
#pragma region 00_File_Local_Utilities
    namespace
    {
        namespace WAINStructuredProposal
        {
            constexpr int32 MaxResponseChars = 32768;
            constexpr int32 MaxDialogueChars = 800;
            constexpr int32 MaxSteps = 5;
            constexpr int32 MaxMutations = 8;

            bool RequireExactFields(const TSharedPtr<FJsonObject> &Object, const TArray<FString> &Keys, FString &OutError)
            {
                if (!Object.IsValid() || Object->Values.Num() != Keys.Num())
                {
                    OutError = TEXT("Structured Proposal에 필수 필드가 없거나 알 수 없는 필드가 있습니다.");
                    return false;
                }
                for (const FString &Key : Keys)
                {
                    if (!Object->HasField(Key))
                    {
                        OutError = FString::Printf(TEXT("필수 필드가 없습니다: %s"), *Key);
                        return false;
                    }
                }
                return true;
            }

            bool ReadBoundedString(const TSharedPtr<FJsonObject> &Object,
                                   const TCHAR                   *Key,
                                   const int32                    Limit,
                                   FString                       &OutValue,
                                   FString                       &OutError)
            {
                if (!Object->HasTypedField<EJson::String>(Key) || !Object->TryGetStringField(Key, OutValue) ||
                    OutValue.Len() > Limit)
                {
                    OutError = FString::Printf(TEXT("문자열 필드가 잘못되었습니다: %s"), Key);
                    return false;
                }
                return true;
            }

            bool ReadInteger(const TSharedPtr<FJsonObject> &Object, const TCHAR *Key, int32 &OutValue, FString &OutError)
            {
                double Number = 0.0;
                if (!Object->HasTypedField<EJson::Number>(Key) || !Object->TryGetNumberField(Key, Number) ||
                    !FMath::IsFinite(Number) || Number < static_cast<double>(MIN_int32) ||
                    Number > static_cast<double>(MAX_int32))
                {
                    OutError = FString::Printf(TEXT("정수 필드가 잘못되었습니다: %s"), Key);
                    return false;
                }
                OutValue = static_cast<int32>(Number);
                if (static_cast<double>(OutValue) != Number)
                {
                    OutError = FString::Printf(TEXT("소수는 허용되지 않습니다: %s"), Key);
                    return false;
                }
                return true;
            }

            bool ParseMutation(const TSharedPtr<FJsonObject> &Object, FWAINStateMutation &OutMutation, FString &OutError)
            {
                FString Owner, Target;
                if (!ReadBoundedString(Object, TEXT("owner"), 16, Owner, OutError) ||
                    !ReadBoundedString(Object, TEXT("targetId"), 128, Target, OutError))
                    return false;

                if (Target.IsEmpty() || Target.TrimStartAndEnd() != Target)
                {
                    OutError = TEXT("Mutation TargetId cannot be blank or padded with spaces.");
                    return false;
                }
                OutMutation.TargetId = FName(*Target);

                if (Owner.Equals(TEXT("character"), ESearchCase::CaseSensitive))
                {
                    FString LevelId;
                    if (!RequireExactFields(Object, {TEXT("owner"), TEXT("targetId"), TEXT("level")}, OutError) ||
                        !ReadBoundedString(Object, TEXT("level"), 32, LevelId, OutError))
                        return false;

                    const auto *KnownTarget = Algo::FindByPredicate(
                        WAINCharacterChangePolicy::Targets,
                        [&Target](const auto &Entry) { return Target.Equals(Entry.Id, ESearchCase::CaseSensitive); });
                    const auto *Level = Algo::FindByPredicate(
                        WAINCharacterChangePolicy::Levels,
                        [&LevelId](const auto &Entry) { return LevelId.Equals(Entry.Id, ESearchCase::CaseSensitive); });
                    if (!KnownTarget || !Level)
                    {
                        OutError = TEXT("Invalid character target or change level.");
                        return false;
                    }
                    OutMutation.Owner = EWAINMutationOwner::Character;
                    OutMutation.Operation = EWAINMutationOperation::ApplyLevel;
                    OutMutation.Level = Level->Value;
                    return true;
                }

                if (!Owner.Equals(TEXT("game"), ESearchCase::CaseSensitive))
                {
                    OutError = TEXT("Unsupported mutation owner.");
                    return false;
                }

                FString Operation;
                if (!RequireExactFields(Object,
                                        {TEXT("owner"), TEXT("targetId"), TEXT("operation"), TEXT("integerValue")},
                                        OutError) ||
                    !ReadBoundedString(Object, TEXT("operation"), 32, Operation, OutError) ||
                    !ReadInteger(Object, TEXT("integerValue"), OutMutation.IntegerValue, OutError))
                    return false;

                OutMutation.Owner = EWAINMutationOwner::Game;
                if (Operation.Equals(TEXT("addInteger"), ESearchCase::CaseSensitive))
                    OutMutation.Operation = EWAINMutationOperation::AddInteger;
                else if (Operation.Equals(TEXT("setInteger"), ESearchCase::CaseSensitive))
                    OutMutation.Operation = EWAINMutationOperation::SetInteger;
                else
                {
                    OutError = TEXT("Unsupported game mutation operation.");
                    return false;
                }
                return true;
            }

            template <typename EntryType, SIZE_T Count>
            FString MakeIdList(const EntryType (&Entries)[Count])
            {
                TArray<FString> Quoted;
                for (const auto &Entry : Entries)
                    Quoted.Add(FString::Printf(TEXT("\"%s\""), Entry.Id));
                return FString::Join(Quoted, TEXT(","));
            }
        } // namespace WAINStructuredProposal
    } // namespace
#pragma endregion

// ============================================================
// 01. Local Strict Parsing
// ============================================================
#pragma region 01_Local_Strict_Parsing

    bool FWAINStructuredProposal::Parse(const FString &Json, FWAINResponseProposal &OutProposal, FString &OutError)
    {
        OutError.Empty();
        if (Json.IsEmpty() || Json.Len() > WAINStructuredProposal::MaxResponseChars)
        {
            OutError = TEXT("Structured Proposal의 크기가 허용 범위를 벗어났습니다.");
            return false;
        }
        TSharedPtr<FJsonObject>         Root;
        const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Json);
        if (!FJsonSerializer::Deserialize(Reader, Root) || !Root.IsValid())
        {
            OutError = TEXT("LLM 응답이 유효한 JSON 객체가 아닙니다.");
            return false;
        }
        const TArray<FString> Keys = {TEXT("presentationSteps"), TEXT("actionId"), TEXT("mutations")};
        if (!WAINStructuredProposal::RequireExactFields(Root, Keys, OutError))
            return false;

        FWAINResponseProposal Parsed;
        FString               Action;
        if (!WAINStructuredProposal::ReadBoundedString(Root, TEXT("actionId"), 128, Action, OutError))
            return false;
        Parsed.ActionId = FName(*Action);

        const TArray<TSharedPtr<FJsonValue>> *Steps = nullptr;
        if (!Root->TryGetArrayField(TEXT("presentationSteps"), Steps) || !Steps || Steps->Num() < 1 ||
            Steps->Num() > WAINStructuredProposal::MaxSteps)
        {
            OutError = TEXT("PresentationStep 배열은 1~5개여야 합니다.");
            return false;
        }
        const TArray<FString> StepKeys = {TEXT("dialogue"), TEXT("expressionId"), TEXT("expressionVariantId")};
        for (const TSharedPtr<FJsonValue> &Value : *Steps)
        {
            if (!Value.IsValid() || Value->Type != EJson::Object ||
                !WAINStructuredProposal::RequireExactFields(Value->AsObject(), StepKeys, OutError))
                return false;
            const TSharedPtr<FJsonObject> StepObject = Value->AsObject();
            FWAINPresentationStep         Step;
            FString                       Expression, Variant;
            if (!WAINStructuredProposal::ReadBoundedString(StepObject,
                                                           TEXT("dialogue"),
                                                           WAINStructuredProposal::MaxDialogueChars,
                                                           Step.Dialogue,
                                                           OutError) ||
                Step.Dialogue.TrimStartAndEnd().IsEmpty() ||
                !WAINStructuredProposal::ReadBoundedString(StepObject, TEXT("expressionId"), 128, Expression, OutError) ||
                !WAINStructuredProposal::ReadBoundedString(StepObject, TEXT("expressionVariantId"), 128, Variant, OutError))
            {
                if (OutError.IsEmpty())
                    OutError = TEXT("PresentationStep에 대사가 없습니다.");
                return false;
            }
            if (Expression.IsEmpty() != Variant.IsEmpty())
            {
                OutError = TEXT("Expression과 Variant는 함께 지정해야 합니다.");
                return false;
            }
            Step.ExpressionId = FName(*Expression);
            Step.ExpressionVariantId = FName(*Variant);
            Parsed.PresentationSteps.Add(MoveTemp(Step));
        }

        const TArray<TSharedPtr<FJsonValue>> *Mutations = nullptr;
        if (!Root->TryGetArrayField(TEXT("mutations"), Mutations) || !Mutations ||
            Mutations->Num() > WAINStructuredProposal::MaxMutations)
        {
            OutError = TEXT("Mutation 배열이 잘못되었거나 너무 많습니다.");
            return false;
        }
        TSet<FName> CharacterTargets;
        for (const TSharedPtr<FJsonValue> &Value : *Mutations)
        {
            if (!Value.IsValid() || Value->Type != EJson::Object)
            {
                OutError = TEXT("Mutation 항목은 객체여야 합니다.");
                return false;
            }
            FWAINStateMutation Mutation;
            if (!WAINStructuredProposal::ParseMutation(Value->AsObject(), Mutation, OutError))
                return false;
            if (Mutation.Owner == EWAINMutationOwner::Character)
            {
                if (CharacterTargets.Contains(Mutation.TargetId))
                {
                    OutError = TEXT("Only one change level is allowed per character target.");
                    return false;
                }
                CharacterTargets.Add(Mutation.TargetId);
            }
            Parsed.StateChanges.Add(MoveTemp(Mutation));
        }
        OutProposal = MoveTemp(Parsed);
        return true;
    }

#pragma endregion

// ============================================================
// 02. API Structured Output Schema
// ============================================================
#pragma region 02_API_Structured_Output_Schema

    FString FWAINStructuredProposal::MakeJsonSchema()
    {
        return FString::Printf(
            TEXT("{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{"
                 "\"presentationSteps\":{\"type\":\"array\",\"items\":{\"type\":\"object\",\"additionalProperties\":false,"
                 "\"properties\":{\"dialogue\":{\"type\":\"string\"},\"expressionId\":{\"type\":\"string\"},"
                 "\"expressionVariantId\":{\"type\":\"string\"}},"
                 "\"required\":[\"dialogue\",\"expressionId\",\"expressionVariantId\"]}},"
                 "\"actionId\":{\"type\":\"string\"},\"mutations\":{\"type\":\"array\",\"items\":{\"anyOf\":["
                 "{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{"
                 "\"owner\":{\"type\":\"string\",\"enum\":[\"character\"]},"
                 "\"targetId\":{\"type\":\"string\",\"enum\":[%s]},\"level\":{\"type\":\"string\",\"enum\":[%s]}},"
                 "\"required\":[\"owner\",\"targetId\",\"level\"]},"
                 "{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{"
                 "\"owner\":{\"type\":\"string\",\"enum\":[\"game\"]},\"targetId\":{\"type\":\"string\"},"
                 "\"operation\":{\"type\":\"string\",\"enum\":[\"addInteger\",\"setInteger\"]},"
                 "\"integerValue\":{\"type\":\"integer\"}},\"required\":[\"owner\",\"targetId\",\"operation\","
                 "\"integerValue\"]}"
                 "]}}},\"required\":[\"presentationSteps\",\"actionId\",\"mutations\"]}"),
            *WAINStructuredProposal::MakeIdList(WAINCharacterChangePolicy::Targets),
            *WAINStructuredProposal::MakeIdList(WAINCharacterChangePolicy::Levels));
    }

#pragma endregion
