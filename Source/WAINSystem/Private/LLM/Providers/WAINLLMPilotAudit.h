/**
 * @file WAINLLMPilotAudit.h
 * @brief 개발용 실험 요청 예산과 키 없는 송수신 기록을 관리한다.
 */
#pragma once

#include "CoreMinimal.h"
#include "LLM/WAINLLMConfig.h"
#include "LLM/WAINLLMTypes.h"

class FWAINLLMPilotAudit final
{
  public:
    static bool IsEnabled();
    static bool Reserve(const FGuid &TurnId, const FWAINLLMConfig &Config, const FString &Payload, FString &OutError);
    static void Record(const FGuid                  &TurnId,
                       const FWAINLLMConfig         &Config,
                       const FWAINLLMRequestMetrics &Metrics,
                       bool                          bAccepted,
                       const FString                &Model,
                       const FString                &Output,
                       const FString                &Error,
                       double                        ElapsedMs,
                       const FString                &ProviderEvidence = {});
};
