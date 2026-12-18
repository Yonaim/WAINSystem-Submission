/**
 * @file WAINSemanticMemorySearch.h
 * @brief 로컬 임베딩을 이용해 WAIN의 확정 기억을 비동기로 검색한다.
 */
#pragma once

#include "WAINInterfaces.h"

namespace WAINSemanticMemorySearch
{
    using FOnReady = TFunction<void(TArray<FWAINMemoryRecord>)>;

    bool Start(const FWAINInteractionRequest &Request,
               const FWAINStateSnapshot      &State,
               const IWAINNarrativeEvaluator &Narrative,
               FOnReady                       OnReady);
} // namespace WAINSemanticMemorySearch
