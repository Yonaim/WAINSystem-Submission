/**
 * @file WAINLLMPilotAudit.cpp
 * @brief 졸업 평가 요청을 전송 전에 예약하고 인증 헤더 없이 실험 증거를 저장한다.
 */

#include "WAINLLMPilotAudit.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonSerializer.h"

#if !UE_BUILD_SHIPPING
// ============================================================
// 00. Audit Ledger and Evidence Utilities
// ============================================================
#pragma region 00_Audit_Ledger_And_Evidence_Utilities

    namespace
    {
        constexpr int32 MaxPilotAttempts = 24;
        constexpr int64 MaxPayloadBytes = 64 * 1024;
        constexpr int32 ReservedCentsPerPost = 10;
        constexpr int32 MaxMainAttempts = 108;
        constexpr int32 MaxTotalAttempts = 132;
        constexpr int32 MainPayloadBytes = 24000;
        constexpr int64 MainReserveMicros = 40000;
        constexpr int64 MaxCostMicros = 5000000;

        int64 TokenCostMicros(const int64 Input, const int64 Output)
        {
            // USD 0.75 / 4.50 per million tokens. 미세 달러 단위로 올림한다.
            return (Input * 75 + Output * 450 + 99) / 100;
        }

        struct FBudget
        {
            TMap<FString, int64> RemainingReservations;
            int32                Attempts = 0;
            int32                MainAttempts = 0;
            int32                Outstanding = 0;
            int64                KnownMicros = 0;

            bool Add(const FJsonObject &Row)
            {
                FString Kind, Turn;
                if (!Row.TryGetStringField(TEXT("event"), Kind) || !Row.TryGetStringField(TEXT("turn"), Turn))
                    return false;
                if (Kind == TEXT("post"))
                {
                    if (RemainingReservations.Contains(Turn))
                        return false;
                    bool bMain = false;
                    Row.TryGetBoolField(TEXT("main"), bMain);
                    RemainingReservations.Add(Turn, bMain ? MainReserveMicros : ReservedCentsPerPost * 10000);
                    ++Attempts;
                    ++Outstanding;
                    MainAttempts += bMain;
                    return true;
                }
                int64 *Reservation = RemainingReservations.Find(Turn);
                if (Kind != TEXT("response") || !Reservation || *Reservation < 0)
                    return false;

                double     Input = 0, Output = 0;
                const bool bKnown = Row.TryGetNumberField(TEXT("input_tokens"), Input) &&
                                    Row.TryGetNumberField(TEXT("output_tokens"), Output) && Input > 0 && Input <= 400000 &&
                                    Output >= 0 && Output <= 4096;
                if (bKnown)
                    KnownMicros += TokenCostMicros(static_cast<int64>(Input), static_cast<int64>(Output));
                // 음수는 완료 표식이며 사용량 미확인 응답은 전액 예약을 유지한다.
                else
                    KnownMicros += *Reservation;
                *Reservation = -1;
                --Outstanding;
                return true;
            }

            int64 ExposureMicros() const
            {
                int64 Total = KnownMicros;
                for (const auto &Entry : RemainingReservations)
                    Total += FMath::Max(int64(0), Entry.Value);
                return Total;
            }
        };

        bool ReadBudget(IPlatformFile &Files, const FString &Path, FBudget &OutBudget, FString &OutError)
        {
            TArray<FString> Lines;
            if (Files.FileExists(*Path) && !FFileHelper::LoadFileToStringArray(Lines, *Path))
            {
                OutError = TEXT("Pilot 예산 기록을 읽을 수 없습니다.");
                return false;
            }

            for (const FString &Line : Lines)
            {
                if (Line.IsEmpty())
                    continue;
                TSharedPtr<FJsonObject> Row;
                const auto              Reader = TJsonReaderFactory<>::Create(Line);
                if (!FJsonSerializer::Deserialize(Reader, Row) || !Row.IsValid() || !OutBudget.Add(*Row))
                {
                    OutError = TEXT("평가 예산 기록이 손상되었습니다.");
                    return false;
                }
            }
            return true;
        }

        FString EvidencePath()
        {
            FString Path;
            FParse::Value(FCommandLine::Get(), TEXT("WAINPilotEvidence="), Path);
            return Path;
        }

        FString Redact(FString Text, const FWAINLLMConfig &Config)
        {
            if (!Config.ApiKey.IsEmpty())
                Text.ReplaceInline(*Config.ApiKey, TEXT("[redacted]"), ESearchCase::CaseSensitive);
            if (!Config.AdminApiKey.IsEmpty())
                Text.ReplaceInline(*Config.AdminApiKey, TEXT("[redacted]"), ESearchCase::CaseSensitive);
            return Text;
        }

        TSharedRef<FJsonObject> Event(const FGuid &TurnId, const TCHAR *Kind)
        {
            auto Row = MakeShared<FJsonObject>();
            Row->SetStringField(TEXT("event"), Kind);
            Row->SetStringField(TEXT("turn"), TurnId.ToString(EGuidFormats::Digits));
            return Row;
        }

        bool Append(const FString &Path, const TSharedRef<FJsonObject> &Row)
        {
            FString Json;
            using FWriter = TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>;
            const TSharedRef<FWriter> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Json);
            return FJsonSerializer::Serialize(Row, Writer) &&
                   FFileHelper::SaveStringToFile(Json + TEXT("\n"),
                                                 *Path,
                                                 FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM,
                                                 &IFileManager::Get(),
                                                 FILEWRITE_Append);
        }
    } // namespace

#pragma endregion
#endif

bool FWAINLLMPilotAudit::IsEnabled()
{
#if !UE_BUILD_SHIPPING
    return !EvidencePath().IsEmpty();
#else
    return false;
#endif
}

bool FWAINLLMPilotAudit::Reserve(const FGuid          &TurnId,
                                 const FWAINLLMConfig &Config,
                                 const FString        &Payload,
                                 FString              &OutError)
{
#if !UE_BUILD_SHIPPING
    const FString Path = EvidencePath();
    if (Path.IsEmpty())
        return true;

    // 요청 본문과 모델을 제한하고 전송이 실패해도 예약을 반환하지 않는다.
    const bool  bMain = FParse::Param(FCommandLine::Get(), TEXT("WAINMainLive"));
    const int64 PayloadLimit = bMain ? MainPayloadBytes : MaxPayloadBytes;
    if (Config.Model != TEXT("gpt-5.4-mini-2026-03-17") || FTCHARToUTF8(*Payload).Length() > PayloadLimit ||
        (bMain && (Config.ReasoningEffort != TEXT("high") || Config.TimeoutSeconds != 60.0F)))
    {
        OutError = TEXT("평가 설정 또는 요청 크기가 동결된 예산 조건과 다릅니다.");
        return false;
    }

    IPlatformFile          &Files = FPlatformFileManager::Get().GetPlatformFile();
    TUniquePtr<IFileHandle> Lock(Files.OpenWrite(*(Path + TEXT(".lock")), false, false));
    if (!Lock)
    {
        OutError = TEXT("Pilot 예산 기록을 열 수 없습니다.");
        return false;
    }

    FBudget Budget;
    if (!ReadBudget(Files, Path, Budget, OutError))
        return false;

    if (bMain && Budget.Outstanding != 0)
    {
        OutError = TEXT("직전 요청의 필수 응답 기록이 없습니다.");
        return false;
    }
    const int64 Reservation = bMain ? MainReserveMicros : ReservedCentsPerPost * 10000;
    const bool  bCountExceeded = bMain ? Budget.MainAttempts >= MaxMainAttempts || Budget.Attempts >= MaxTotalAttempts
                                       : Budget.Attempts >= MaxPilotAttempts;
    if (bCountExceeded || Budget.ExposureMicros() + Reservation > MaxCostMicros)
    {
        OutError = TEXT("승인된 호출 또는 비용 한도에 도달했습니다.");
        return false;
    }

    auto Row = Event(TurnId, TEXT("post"));
    Row->SetNumberField(TEXT("attempt"), Budget.Attempts + 1);
    Row->SetBoolField(TEXT("main"), bMain);
    Row->SetNumberField(TEXT("reserved_micros"), Reservation);
    Row->SetStringField(TEXT("payload"), Redact(Payload, Config));
    if (!Append(Path, Row))
    {
        OutError = TEXT("Pilot 요청 예산을 예약하지 못했습니다.");
        return false;
    }
#endif
    return true;
}

void FWAINLLMPilotAudit::Record(const FGuid                  &TurnId,
                                const FWAINLLMConfig         &Config,
                                const FWAINLLMRequestMetrics &Metrics,
                                bool                          bAccepted,
                                const FString                &Model,
                                const FString                &Output,
                                const FString                &Error,
                                double                        ElapsedMs,
                                const FString                &ProviderEvidence)
{
#if !UE_BUILD_SHIPPING
    const FString Path = EvidencePath();
    if (Path.IsEmpty())
        return;

    IPlatformFile          &Files = FPlatformFileManager::Get().GetPlatformFile();
    TUniquePtr<IFileHandle> Lock(Files.OpenWrite(*(Path + TEXT(".lock")), false, false));
    auto                    Row = Event(TurnId, TEXT("response"));
    Row->SetNumberField(TEXT("http_status"), Metrics.HttpStatus);
    Row->SetNumberField(TEXT("input_tokens"), Metrics.InputTokens);
    Row->SetNumberField(TEXT("output_tokens"), Metrics.OutputTokens);
    Row->SetNumberField(TEXT("elapsed_ms"), ElapsedMs);
    Row->SetBoolField(TEXT("accepted_by_llm_client"), bAccepted);
    Row->SetStringField(TEXT("model"), Redact(Model, Config));
    Row->SetStringField(TEXT("output_text"), Redact(Output, Config).Left(65536));
    if (!ProviderEvidence.IsEmpty())
        Row->SetStringField(TEXT("provider_evidence"), Redact(ProviderEvidence, Config));
    Row->SetStringField(TEXT("error_code"), Redact(Metrics.ErrorCode, Config));
    Row->SetStringField(TEXT("error"), Redact(Error, Config));
    if (!Lock || !Append(Path, Row))
        UE_LOG(LogTemp, Error, TEXT("Failed to persist a WAIN Pilot response."));
#endif
}
