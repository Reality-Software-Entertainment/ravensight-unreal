// Copyright 2026 Reality Software Entertainment. MIT licensed.
//
// Records what the subsystem's dynamic delegates fire, for
// RavensightSubsystem.spec.cpp. Dynamic delegates only bind to UFUNCTIONs,
// so this has to be a UObject. It is tiny, transient and does nothing on its
// own.

#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "RavensightSpecListener.generated.h"

UCLASS(Transient, NotBlueprintable, NotBlueprintType)
class URavensightSpecListener : public UObject
{
	GENERATED_BODY()

public:
	UFUNCTION()
	void HandleFeedbackResult(bool bSuccess, const FString& Reason)
	{
		++FeedbackCalls;
		bLastFeedbackSuccess = bSuccess;
		LastFeedbackReason = Reason;
	}

	UFUNCTION()
	void HandleSuggestions(bool bSuccess, const TArray<FString>& Suggestions)
	{
		++SuggestionCalls;
		bLastSuggestionsSuccess = bSuccess;
		LastSuggestionCount = Suggestions.Num();
	}

	UFUNCTION()
	void HandleFlushFailed(const FString& Reason)
	{
		FlushFailedReasons.Add(Reason);
	}

	UFUNCTION()
	void HandleTrackingDisabled(const FString& Source)
	{
		TrackingDisabledSources.Add(Source);
	}

	UFUNCTION()
	void HandleReportResult(const FString& Handle, const FString& Status, const FString& ReportId, const FString& Error)
	{
		++ReportCalls;
		LastReportStatus = Status;
		LastReportError = Error;
	}

	/** A Blueprint style position getter for SamplePositionsWithDelegate. */
	UFUNCTION()
	bool HandlePosition(double& X, double& Y, FString& Level)
	{
		X = 3.0;
		Y = 4.0;
		Level = TEXT("bp_level");
		return true;
	}

	TArray<FString> FlushFailedReasons;
	TArray<FString> TrackingDisabledSources;

	int32 FeedbackCalls = 0;
	bool bLastFeedbackSuccess = false;
	FString LastFeedbackReason;

	int32 ReportCalls = 0;
	FString LastReportStatus;
	FString LastReportError;

	int32 SuggestionCalls = 0;
	bool bLastSuggestionsSuccess = false;
	int32 LastSuggestionCount = -1;
};
