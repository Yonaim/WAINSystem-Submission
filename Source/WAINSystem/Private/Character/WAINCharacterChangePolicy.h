/**
 * @file WAINCharacterChangePolicy.h
 * @brief 모델이 제안할 수 있는 캐릭터 상태 항목과 변화 레벨을 수치로 변환하는 규칙을 정의한다.
 */
#pragma once

#include "WAINRuntimeTypes.h"

namespace WAINCharacterChangePolicy
{
    struct FTarget
    {
        const TCHAR *Id;
        float        Weak;
        float        Strong;
    };

    inline constexpr FTarget Targets[] = {{TEXT("relationship.trust"), 2.0F, 6.0F},
                                          {TEXT("relationship.affection"), 2.0F, 5.0F},
                                          {TEXT("relationship.familiarity"), 3.0F, 7.0F},
                                          {TEXT("relationship.comfort"), 2.0F, 5.0F},
                                          {TEXT("relationship.romantic_attraction"), 1.0F, 3.0F},
                                          {TEXT("emotion.joy"), 0.06F, 0.18F},
                                          {TEXT("emotion.sadness"), 0.05F, 0.16F},
                                          {TEXT("emotion.anger"), 0.08F, 0.24F},
                                          {TEXT("emotion.disgust"), 0.04F, 0.14F},
                                          {TEXT("emotion.anxiety"), 0.06F, 0.20F},
                                          {TEXT("emotion.surprise"), 0.10F, 0.30F}};

    struct FLevel
    {
        const TCHAR              *Id;
        EWAINCharacterChangeLevel Value;
    };

    inline constexpr FLevel Levels[] = {{TEXT("strong_decrease"), EWAINCharacterChangeLevel::StrongDecrease},
                                        {TEXT("weak_decrease"), EWAINCharacterChangeLevel::WeakDecrease},
                                        {TEXT("none"), EWAINCharacterChangeLevel::None},
                                        {TEXT("weak_increase"), EWAINCharacterChangeLevel::WeakIncrease},
                                        {TEXT("strong_increase"), EWAINCharacterChangeLevel::StrongIncrease}};

    inline bool TryGetDelta(const FName TargetId, const EWAINCharacterChangeLevel Level, float &OutDelta)
    {
        for (const FTarget &Target : Targets)
        {
            if (TargetId != FName(Target.Id))
                continue;

            switch (Level)
            {
            case EWAINCharacterChangeLevel::StrongDecrease:
                OutDelta = -Target.Strong;
                return true;
            case EWAINCharacterChangeLevel::WeakDecrease:
                OutDelta = -Target.Weak;
                return true;
            case EWAINCharacterChangeLevel::None:
                OutDelta = 0.0F;
                return true;
            case EWAINCharacterChangeLevel::WeakIncrease:
                OutDelta = Target.Weak;
                return true;
            case EWAINCharacterChangeLevel::StrongIncrease:
                OutDelta = Target.Strong;
                return true;
            }
            return false;
        }
        return false;
    }
} // namespace WAINCharacterChangePolicy
