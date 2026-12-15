/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS system libraries
 * FILE:            dll/win32/kernel32/wine/timezone.c
 * PURPOSE:         Time conversion functions
 * PROGRAMMER:      Ariadne
 *                  DOSDATE and DOSTIME structures from Onno Hovers
 * UPDATE HISTORY:
 *                  Created 19/01/99
 */

/* INCLUDES ******************************************************************/

#include <k32.h>

#define NDEBUG
#include <debug.h>

/* TYPES *********************************************************************/

#define TICKSPERMIN 600000000

#define LL2FILETIME( ll, pft )\
    (pft)->dwLowDateTime = (UINT)(ll); \
    (pft)->dwHighDateTime = (UINT)((ll) >> 32);
#define FILETIME2LL( pft, ll) \
    ll = (((LONGLONG)((pft)->dwHighDateTime))<<32) + (pft)-> dwLowDateTime ;

static const int MonthLengths[2][12] =
{
    { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 },
    { 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 }
};

/* STATIC FUNCTIONS **********************************************************/

static inline int IsLeapYear(int Year)
{
    return Year % 4 == 0 && (Year % 100 != 0 || Year % 400 == 0) ? 1 : 0;
}

/***********************************************************************
 *  TIME_DayLightCompareDate
 *
 * Compares two dates without looking at the year.
 *
 * PARAMS
 *   date        [in] The local time to compare.
 *   compareDate [in] The daylight savings begin or end date.
 *
 * RETURNS
 *
 *  -1 if date < compareDate
 *   0 if date == compareDate
 *   1 if date > compareDate
 *  -2 if an error occurs
 */
static int
TIME_DayLightCompareDate(const SYSTEMTIME *date, const SYSTEMTIME *compareDate)
{
    int limit_day, dayinsecs;

    if (date->wMonth < compareDate->wMonth)
        return -1; /* We are in a month before the date limit. */

    if (date->wMonth > compareDate->wMonth)
        return 1; /* We are in a month after the date limit. */

    /* if year is 0 then date is in day-of-week format, otherwise
     * it's absolute date.
     */
    if (compareDate->wYear == 0)
    {
        WORD First;
        /* compareDate->wDay is interpreted as number of the week in the month
         * 5 means: the last week in the month */
        int weekofmonth = compareDate->wDay;
          /* calculate the day of the first DayOfWeek in the month */
        First = ( 6 + compareDate->wDayOfWeek - date->wDayOfWeek + date->wDay 
               ) % 7 + 1;
        limit_day = First + 7 * (weekofmonth - 1);
        /* check needed for the 5th weekday of the month */
        if(limit_day > MonthLengths[date->wMonth==2 && IsLeapYear(date->wYear)]
                [date->wMonth - 1])
            limit_day -= 7;
    }
    else
    {
       limit_day = compareDate->wDay;
    }

    /* convert to seconds */
    limit_day = ((limit_day * 24  + compareDate->wHour) * 60 +
            compareDate->wMinute ) * 60;
    dayinsecs = ((date->wDay * 24  + date->wHour) * 60 +
            date->wMinute ) * 60 + date->wSecond;
    /* and compare */
    return dayinsecs < limit_day ? -1 :
           dayinsecs > limit_day ? 1 :
           0;   /* date is equal to the date limit. */
}

/***********************************************************************
 *  TIME_CompTimeZoneID
 *
 *  Computes the local time bias for a given time and time zone.
 *
 *  PARAMS
 *      pTZinfo     [in] The time zone data.
 *      lpFileTime  [in] The system or local time.
 *      islocal     [in] it is local time.
 *
 *  RETURNS
 *      TIME_ZONE_ID_INVALID    An error occurred
 *      TIME_ZONE_ID_UNKNOWN    There are no transition time known
 *      TIME_ZONE_ID_STANDARD   Current time is standard time
 *      TIME_ZONE_ID_DAYLIGHT   Current time is daylight savings time
 */
static
DWORD
TIME_CompTimeZoneID( const TIME_ZONE_INFORMATION *pTZinfo, FILETIME *lpFileTime, BOOL islocal )
{
    int ret, year;
    BOOL beforeStandardDate, afterDaylightDate;
    DWORD retval = TIME_ZONE_ID_INVALID;
    LONGLONG llTime = 0; /* initialized to prevent gcc complaining */
    SYSTEMTIME SysTime;
    FILETIME ftTemp;

    if (pTZinfo->DaylightDate.wMonth != 0)
    {
        /* if year is 0 then date is in day-of-week format, otherwise
         * it's absolute date.
         */
        if (pTZinfo->StandardDate.wMonth == 0 ||
            (pTZinfo->StandardDate.wYear == 0 &&
            (pTZinfo->StandardDate.wDay<1 ||
            pTZinfo->StandardDate.wDay>5 ||
            pTZinfo->DaylightDate.wDay<1 ||
            pTZinfo->DaylightDate.wDay>5)))
        {
            SetLastError(ERROR_INVALID_PARAMETER);
            return TIME_ZONE_ID_INVALID;
        }

        if (!islocal) {
            FILETIME2LL( lpFileTime, llTime );
            llTime -= pTZinfo->Bias * (LONGLONG)TICKSPERMIN;
            LL2FILETIME( llTime, &ftTemp)
            lpFileTime = &ftTemp;
        }

        FileTimeToSystemTime(lpFileTime, &SysTime);
        year = SysTime.wYear;

        if (!islocal) {
            llTime -= pTZinfo->DaylightBias * (LONGLONG)TICKSPERMIN;
            LL2FILETIME( llTime, &ftTemp)
            FileTimeToSystemTime(lpFileTime, &SysTime);
        }
        
        /* check for daylight savings */
        if(year == SysTime.wYear) {
            ret = TIME_DayLightCompareDate( &SysTime, &pTZinfo->StandardDate);
            if (ret == -2)
                return TIME_ZONE_ID_INVALID;

            beforeStandardDate = ret < 0;
        } else
            beforeStandardDate = SysTime.wYear < year;

        if (!islocal) {
            llTime -= ( pTZinfo->StandardBias - pTZinfo->DaylightBias )
                * (LONGLONG)TICKSPERMIN;
            LL2FILETIME( llTime, &ftTemp)
            FileTimeToSystemTime(lpFileTime, &SysTime);
        }

        if(year == SysTime.wYear) {
            ret = TIME_DayLightCompareDate( &SysTime, &pTZinfo->DaylightDate);
            if (ret == -2)
                return TIME_ZONE_ID_INVALID;

            afterDaylightDate = ret >= 0;
        } else
            afterDaylightDate = SysTime.wYear > year;

        retval = TIME_ZONE_ID_STANDARD;
        if( pTZinfo->DaylightDate.wMonth <  pTZinfo->StandardDate.wMonth ) {
            /* Northern hemisphere */
            if( beforeStandardDate && afterDaylightDate )
                retval = TIME_ZONE_ID_DAYLIGHT;
        } else    /* Down south */
            if( beforeStandardDate || afterDaylightDate )
            retval = TIME_ZONE_ID_DAYLIGHT;
    } else 
        /* No transition date */
        retval = TIME_ZONE_ID_UNKNOWN;
        
    return retval;
}

/***********************************************************************
 *  TIME_TimeZoneID
 *
 *  Calculates whether daylight savings is on now.
 *
 *  PARAMS
 *      pTzi [in] Timezone info.
 *
 *  RETURNS
 *      TIME_ZONE_ID_INVALID    An error occurred
 *      TIME_ZONE_ID_UNKNOWN    There are no transition time known
 *      TIME_ZONE_ID_STANDARD   Current time is standard time
 *      TIME_ZONE_ID_DAYLIGHT   Current time is daylight savings time
 */
static DWORD TIME_ZoneID( const TIME_ZONE_INFORMATION *pTzi )
{
    FILETIME ftTime;
    GetSystemTimeAsFileTime( &ftTime);
    return TIME_CompTimeZoneID( pTzi, &ftTime, FALSE);
}

/***********************************************************************
 *  TIME_GetTimezoneBias
 *
 *  Calculates the local time bias for a given time zone.
 *
 * PARAMS
 *  pTZinfo    [in]  The time zone data.
 *  lpFileTime [in]  The system or local time.
 *  islocal    [in]  It is local time.
 *  pBias      [out] The calculated bias in minutes.
 *
 * RETURNS
 *  TRUE when the time zone bias was calculated.
 */
static BOOL
TIME_GetTimezoneBias(const TIME_ZONE_INFORMATION *pTZinfo, FILETIME *lpFileTime, BOOL islocal, LONG *pBias)
{
    LONG bias = pTZinfo->Bias;
    DWORD tzid = TIME_CompTimeZoneID(pTZinfo, lpFileTime, islocal);

    if( tzid == TIME_ZONE_ID_INVALID)
        return FALSE;
    if (tzid == TIME_ZONE_ID_DAYLIGHT)
        bias += pTZinfo->DaylightBias;
    else if (tzid == TIME_ZONE_ID_STANDARD)
        bias += pTZinfo->StandardBias;
    *pBias = bias;
    return TRUE;
}


/* FUNCTIONS ****************************************************************/

/*
 * @implemented
 */
DWORD
WINAPI
GetTimeZoneInformation(LPTIME_ZONE_INFORMATION lpTimeZoneInformation)
{
    RTL_TIME_ZONE_INFORMATION TimeZoneInformation;
    NTSTATUS Status;

    DPRINT("GetTimeZoneInformation()\n");

    Status = NtQuerySystemInformation(SystemCurrentTimeZoneInformation,
                                      &TimeZoneInformation,
                                      sizeof(RTL_TIME_ZONE_INFORMATION),
                                      NULL);
    if (!NT_SUCCESS(Status))
    {
        BaseSetLastNTError(Status);
        return TIME_ZONE_ID_INVALID;
    }

    lpTimeZoneInformation->Bias = TimeZoneInformation.Bias;

    wcsncpy(lpTimeZoneInformation->StandardName,
            TimeZoneInformation.StandardName,
            ARRAYSIZE(lpTimeZoneInformation->StandardName));
    lpTimeZoneInformation->StandardDate.wYear = TimeZoneInformation.StandardDate.Year;
    lpTimeZoneInformation->StandardDate.wMonth = TimeZoneInformation.StandardDate.Month;
    lpTimeZoneInformation->StandardDate.wDay = TimeZoneInformation.StandardDate.Day;
    lpTimeZoneInformation->StandardDate.wHour = TimeZoneInformation.StandardDate.Hour;
    lpTimeZoneInformation->StandardDate.wMinute = TimeZoneInformation.StandardDate.Minute;
    lpTimeZoneInformation->StandardDate.wSecond = TimeZoneInformation.StandardDate.Second;
    lpTimeZoneInformation->StandardDate.wMilliseconds = TimeZoneInformation.StandardDate.Milliseconds;
    lpTimeZoneInformation->StandardDate.wDayOfWeek = TimeZoneInformation.StandardDate.Weekday;
    lpTimeZoneInformation->StandardBias = TimeZoneInformation.StandardBias;

    wcsncpy(lpTimeZoneInformation->DaylightName,
            TimeZoneInformation.DaylightName,
            ARRAYSIZE(lpTimeZoneInformation->DaylightName));
    lpTimeZoneInformation->DaylightDate.wYear = TimeZoneInformation.DaylightDate.Year;
    lpTimeZoneInformation->DaylightDate.wMonth = TimeZoneInformation.DaylightDate.Month;
    lpTimeZoneInformation->DaylightDate.wDay = TimeZoneInformation.DaylightDate.Day;
    lpTimeZoneInformation->DaylightDate.wHour = TimeZoneInformation.DaylightDate.Hour;
    lpTimeZoneInformation->DaylightDate.wMinute = TimeZoneInformation.DaylightDate.Minute;
    lpTimeZoneInformation->DaylightDate.wSecond = TimeZoneInformation.DaylightDate.Second;
    lpTimeZoneInformation->DaylightDate.wMilliseconds = TimeZoneInformation.DaylightDate.Milliseconds;
    lpTimeZoneInformation->DaylightDate.wDayOfWeek = TimeZoneInformation.DaylightDate.Weekday;
    lpTimeZoneInformation->DaylightBias = TimeZoneInformation.DaylightBias;

    return TIME_ZoneID(lpTimeZoneInformation);
}


#if (_WIN32_WINNT >= _WIN32_WINNT_VISTA)
/*
 * @implemented
 */
DWORD
WINAPI
GetDynamicTimeZoneInformation(PDYNAMIC_TIME_ZONE_INFORMATION pTimeZoneInformation)
{
    static const WCHAR TzInfoKeyName[] =
        L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Control\\TimeZoneInformation";
    TIME_ZONE_INFORMATION TimeZoneInformation;
    OBJECT_ATTRIBUTES ObjectAttributes;
    UNICODE_STRING KeyName, ValueName;
    KEY_VALUE_PARTIAL_INFORMATION *ValueInfo;
    UCHAR Buffer[FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) +
                 sizeof(pTimeZoneInformation->TimeZoneKeyName)];
    HANDLE KeyHandle;
    ULONG ResultLength;
    DWORD TimeZoneId;
    NTSTATUS Status;

    TimeZoneId = GetTimeZoneInformation(&TimeZoneInformation);
    if (TimeZoneId == TIME_ZONE_ID_INVALID)
        return TIME_ZONE_ID_INVALID;

    pTimeZoneInformation->Bias = TimeZoneInformation.Bias;
    wcsncpy(pTimeZoneInformation->StandardName,
            TimeZoneInformation.StandardName,
            ARRAYSIZE(pTimeZoneInformation->StandardName));
    pTimeZoneInformation->StandardDate = TimeZoneInformation.StandardDate;
    pTimeZoneInformation->StandardBias = TimeZoneInformation.StandardBias;
    wcsncpy(pTimeZoneInformation->DaylightName,
            TimeZoneInformation.DaylightName,
            ARRAYSIZE(pTimeZoneInformation->DaylightName));
    pTimeZoneInformation->DaylightDate = TimeZoneInformation.DaylightDate;
    pTimeZoneInformation->DaylightBias = TimeZoneInformation.DaylightBias;
    pTimeZoneInformation->DynamicDaylightTimeDisabled = FALSE;

    /* The time zone registry key name is stored by SetDynamicTimeZoneInformation;
       fall back to the standard name, which matches the key name for the zones
       in our time zone database */
    wcsncpy(pTimeZoneInformation->TimeZoneKeyName,
            TimeZoneInformation.StandardName,
            ARRAYSIZE(TimeZoneInformation.StandardName));
    pTimeZoneInformation->TimeZoneKeyName[ARRAYSIZE(TimeZoneInformation.StandardName)] = UNICODE_NULL;

    RtlInitUnicodeString(&KeyName, TzInfoKeyName);
    InitializeObjectAttributes(&ObjectAttributes,
                               &KeyName,
                               OBJ_CASE_INSENSITIVE,
                               NULL,
                               NULL);
    Status = NtOpenKey(&KeyHandle, KEY_QUERY_VALUE, &ObjectAttributes);
    if (NT_SUCCESS(Status))
    {
        ValueInfo = (KEY_VALUE_PARTIAL_INFORMATION *)Buffer;

        RtlInitUnicodeString(&ValueName, L"TimeZoneKeyName");
        Status = NtQueryValueKey(KeyHandle,
                                 &ValueName,
                                 KeyValuePartialInformation,
                                 ValueInfo,
                                 sizeof(Buffer),
                                 &ResultLength);
        if (NT_SUCCESS(Status) && (ValueInfo->Type == REG_SZ))
        {
            ULONG Length = min(ValueInfo->DataLength / sizeof(WCHAR),
                               ARRAYSIZE(pTimeZoneInformation->TimeZoneKeyName) - 1);
            wcsncpy(pTimeZoneInformation->TimeZoneKeyName,
                    (PCWSTR)ValueInfo->Data,
                    Length);
            pTimeZoneInformation->TimeZoneKeyName[Length] = UNICODE_NULL;
        }

        RtlInitUnicodeString(&ValueName, L"DynamicDaylightTimeDisabled");
        Status = NtQueryValueKey(KeyHandle,
                                 &ValueName,
                                 KeyValuePartialInformation,
                                 ValueInfo,
                                 sizeof(Buffer),
                                 &ResultLength);
        if (NT_SUCCESS(Status) &&
            (ValueInfo->Type == REG_DWORD) &&
            (ValueInfo->DataLength == sizeof(DWORD)))
        {
            pTimeZoneInformation->DynamicDaylightTimeDisabled =
                (*(PDWORD)ValueInfo->Data != 0);
        }

        NtClose(KeyHandle);
    }

    return TimeZoneId;
}

/* The TZI value of a time zone key, and the per-year values of its
 * "Dynamic DST" subkey */
typedef struct _REG_TZI_FORMAT
{
    LONG Bias;
    LONG StandardBias;
    LONG DaylightBias;
    SYSTEMTIME StandardDate;
    SYSTEMTIME DaylightDate;
} REG_TZI_FORMAT, *PREG_TZI_FORMAT;

static NTSTATUS
TIME_QueryValue(HANDLE KeyHandle, PCWSTR Name, ULONG Type, PVOID Data, ULONG DataSize, PULONG Returned)
{
    UCHAR Buffer[FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) + 64 * sizeof(WCHAR)];
    KEY_VALUE_PARTIAL_INFORMATION *ValueInfo = (KEY_VALUE_PARTIAL_INFORMATION *)Buffer;
    UNICODE_STRING ValueName;
    ULONG ResultLength;
    NTSTATUS Status;

    RtlInitUnicodeString(&ValueName, Name);
    Status = NtQueryValueKey(KeyHandle, &ValueName, KeyValuePartialInformation,
                             ValueInfo, sizeof(Buffer), &ResultLength);
    if (!NT_SUCCESS(Status))
        return Status;
    if (ValueInfo->Type != Type || ValueInfo->DataLength > DataSize)
        return STATUS_OBJECT_TYPE_MISMATCH;

    RtlCopyMemory(Data, ValueInfo->Data, ValueInfo->DataLength);
    if (Returned)
        *Returned = ValueInfo->DataLength;
    return STATUS_SUCCESS;
}

static VOID
TIME_CopyName(PWCHAR Destination, PCWSTR Source, ULONG SourceBytes)
{
    ULONG Length = min(SourceBytes / sizeof(WCHAR), 31);

    RtlCopyMemory(Destination, Source, Length * sizeof(WCHAR));
    Destination[Length] = UNICODE_NULL;
}

/*
 * @implemented
 */
BOOL
WINAPI
GetTimeZoneInformationForYear(USHORT wYear,
                              PDYNAMIC_TIME_ZONE_INFORMATION pdtzi,
                              LPTIME_ZONE_INFORMATION ptzi)
{
    static const WCHAR TimeZonesKeyName[] =
        L"\\Registry\\Machine\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Time Zones\\";
    DYNAMIC_TIME_ZONE_INFORMATION Current;
    WCHAR KeyPath[ARRAYSIZE(TimeZonesKeyName) + ARRAYSIZE(Current.TimeZoneKeyName)];
    WCHAR Name[32];
    OBJECT_ATTRIBUTES ObjectAttributes;
    UNICODE_STRING KeyName, YearName;
    HANDLE KeyHandle, DstKeyHandle;
    REG_TZI_FORMAT Tzi;
    BOOLEAN UseCurrent = FALSE;
    ULONG Length, FirstEntry, LastEntry, Year;
    NTSTATUS Status;

    if (!ptzi)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    if (!pdtzi)
    {
        if (GetDynamicTimeZoneInformation(&Current) == TIME_ZONE_ID_INVALID)
            return FALSE;
        pdtzi = &Current;
        UseCurrent = TRUE;
    }

    wcscpy(KeyPath, TimeZonesKeyName);
    Length = wcslen(KeyPath);
    wcsncpy(KeyPath + Length, pdtzi->TimeZoneKeyName, ARRAYSIZE(Current.TimeZoneKeyName));
    KeyPath[Length + ARRAYSIZE(Current.TimeZoneKeyName) - 1] = UNICODE_NULL;

    RtlInitUnicodeString(&KeyName, KeyPath);
    InitializeObjectAttributes(&ObjectAttributes, &KeyName, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtOpenKey(&KeyHandle, KEY_READ, &ObjectAttributes);
    if (!NT_SUCCESS(Status))
    {
        if (UseCurrent)
        {
            /* The current zone has no database entry: its rules are the
               ones the system is running with */
            ptzi->Bias = Current.Bias;
            RtlCopyMemory(ptzi->StandardName, Current.StandardName, sizeof(ptzi->StandardName));
            ptzi->StandardDate = Current.StandardDate;
            ptzi->StandardBias = Current.StandardBias;
            RtlCopyMemory(ptzi->DaylightName, Current.DaylightName, sizeof(ptzi->DaylightName));
            ptzi->DaylightDate = Current.DaylightDate;
            ptzi->DaylightBias = Current.DaylightBias;
            return TRUE;
        }
        BaseSetLastNTError(Status);
        return FALSE;
    }

    Status = STATUS_OBJECT_NAME_NOT_FOUND;
    if (!pdtzi->DynamicDaylightTimeDisabled)
    {
        RtlInitUnicodeString(&KeyName, L"Dynamic DST");
        InitializeObjectAttributes(&ObjectAttributes, &KeyName, OBJ_CASE_INSENSITIVE, KeyHandle, NULL);
        if (NT_SUCCESS(NtOpenKey(&DstKeyHandle, KEY_READ, &ObjectAttributes)))
        {
            /* Years outside the table use its first or last entry */
            Year = wYear;
            if (NT_SUCCESS(TIME_QueryValue(DstKeyHandle, L"FirstEntry", REG_DWORD, &FirstEntry, sizeof(FirstEntry), NULL)) &&
                NT_SUCCESS(TIME_QueryValue(DstKeyHandle, L"LastEntry", REG_DWORD, &LastEntry, sizeof(LastEntry), NULL)))
            {
                if (Year < FirstEntry) Year = FirstEntry;
                if (Year > LastEntry) Year = LastEntry;
            }
            RtlInitEmptyUnicodeString(&YearName, Name, sizeof(Name));
            Status = RtlIntegerToUnicodeString(Year, 10, &YearName);
            if (NT_SUCCESS(Status))
                Status = TIME_QueryValue(DstKeyHandle, Name, REG_BINARY, &Tzi, sizeof(Tzi), &Length);
            if (NT_SUCCESS(Status) && Length != sizeof(Tzi))
                Status = STATUS_OBJECT_TYPE_MISMATCH;
            NtClose(DstKeyHandle);
        }
    }

    if (!NT_SUCCESS(Status))
    {
        Status = TIME_QueryValue(KeyHandle, L"TZI", REG_BINARY, &Tzi, sizeof(Tzi), &Length);
        if (NT_SUCCESS(Status) && Length != sizeof(Tzi))
            Status = STATUS_OBJECT_TYPE_MISMATCH;
    }

    if (!NT_SUCCESS(Status))
    {
        NtClose(KeyHandle);
        BaseSetLastNTError(Status);
        return FALSE;
    }

    ptzi->Bias = Tzi.Bias;
    ptzi->StandardBias = Tzi.StandardBias;
    ptzi->DaylightBias = Tzi.DaylightBias;
    ptzi->StandardDate = Tzi.StandardDate;
    ptzi->DaylightDate = Tzi.DaylightDate;

    if (NT_SUCCESS(TIME_QueryValue(KeyHandle, L"Std", REG_SZ, Name, sizeof(Name), &Length)))
        TIME_CopyName(ptzi->StandardName, Name, Length);
    else
        RtlCopyMemory(ptzi->StandardName, pdtzi->StandardName, sizeof(ptzi->StandardName));

    if (NT_SUCCESS(TIME_QueryValue(KeyHandle, L"Dlt", REG_SZ, Name, sizeof(Name), &Length)))
        TIME_CopyName(ptzi->DaylightName, Name, Length);
    else
        RtlCopyMemory(ptzi->DaylightName, pdtzi->DaylightName, sizeof(ptzi->DaylightName));

    NtClose(KeyHandle);
    return TRUE;
}
#endif /* _WIN32_WINNT >= _WIN32_WINNT_VISTA */


/*
 * @implemented
 */
BOOL
WINAPI
SetTimeZoneInformation(CONST TIME_ZONE_INFORMATION *lpTimeZoneInformation)
{
    RTL_TIME_ZONE_INFORMATION TimeZoneInformation;
    NTSTATUS Status;

    DPRINT("SetTimeZoneInformation()\n");

    TimeZoneInformation.Bias = lpTimeZoneInformation->Bias;

    wcsncpy(TimeZoneInformation.StandardName,
            lpTimeZoneInformation->StandardName,
            ARRAYSIZE(TimeZoneInformation.StandardName));
    TimeZoneInformation.StandardDate.Year = lpTimeZoneInformation->StandardDate.wYear;
    TimeZoneInformation.StandardDate.Month = lpTimeZoneInformation->StandardDate.wMonth;
    TimeZoneInformation.StandardDate.Day = lpTimeZoneInformation->StandardDate.wDay;
    TimeZoneInformation.StandardDate.Hour = lpTimeZoneInformation->StandardDate.wHour;
    TimeZoneInformation.StandardDate.Minute = lpTimeZoneInformation->StandardDate.wMinute;
    TimeZoneInformation.StandardDate.Second = lpTimeZoneInformation->StandardDate.wSecond;
    TimeZoneInformation.StandardDate.Milliseconds = lpTimeZoneInformation->StandardDate.wMilliseconds;
    TimeZoneInformation.StandardDate.Weekday = lpTimeZoneInformation->StandardDate.wDayOfWeek;
    TimeZoneInformation.StandardBias = lpTimeZoneInformation->StandardBias;

    wcsncpy(TimeZoneInformation.DaylightName,
            lpTimeZoneInformation->DaylightName,
            ARRAYSIZE(TimeZoneInformation.DaylightName));
    TimeZoneInformation.DaylightDate.Year = lpTimeZoneInformation->DaylightDate.wYear;
    TimeZoneInformation.DaylightDate.Month = lpTimeZoneInformation->DaylightDate.wMonth;
    TimeZoneInformation.DaylightDate.Day = lpTimeZoneInformation->DaylightDate.wDay;
    TimeZoneInformation.DaylightDate.Hour = lpTimeZoneInformation->DaylightDate.wHour;
    TimeZoneInformation.DaylightDate.Minute = lpTimeZoneInformation->DaylightDate.wMinute;
    TimeZoneInformation.DaylightDate.Second = lpTimeZoneInformation->DaylightDate.wSecond;
    TimeZoneInformation.DaylightDate.Milliseconds = lpTimeZoneInformation->DaylightDate.wMilliseconds;
    TimeZoneInformation.DaylightDate.Weekday = lpTimeZoneInformation->DaylightDate.wDayOfWeek;
    TimeZoneInformation.DaylightBias = lpTimeZoneInformation->DaylightBias;

    Status = RtlSetTimeZoneInformation(&TimeZoneInformation);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("RtlSetTimeZoneInformation() failed (Status %lx)\n", Status);
        BaseSetLastNTError(Status);
        return FALSE;
    }

    Status = NtSetSystemInformation(SystemCurrentTimeZoneInformation,
                                    (PVOID)&TimeZoneInformation,
                                    sizeof(RTL_TIME_ZONE_INFORMATION));
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("NtSetSystemInformation() failed (Status %lx)\n", Status);
        BaseSetLastNTError(Status);
        return FALSE;
    }

    return TRUE;
}

#if (_WIN32_WINNT >= _WIN32_WINNT_VISTA)
/*
 * @implemented
 */
BOOL
WINAPI
SetDynamicTimeZoneInformation(CONST DYNAMIC_TIME_ZONE_INFORMATION *lpTimeZoneInformation)
{
    static const WCHAR TzInfoKeyName[] =
        L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Control\\TimeZoneInformation";
    TIME_ZONE_INFORMATION TimeZoneInformation;
    OBJECT_ATTRIBUTES ObjectAttributes;
    UNICODE_STRING KeyName, ValueName;
    HANDLE KeyHandle;
    DWORD Disabled;
    SIZE_T Length;
    NTSTATUS Status;

    /* The leading members are a TIME_ZONE_INFORMATION */
    RtlCopyMemory(&TimeZoneInformation, lpTimeZoneInformation, sizeof(TimeZoneInformation));
    if (!SetTimeZoneInformation(&TimeZoneInformation))
        return FALSE;

    /* Remember which zone this is, for GetDynamicTimeZoneInformation */
    RtlInitUnicodeString(&KeyName, TzInfoKeyName);
    InitializeObjectAttributes(&ObjectAttributes,
                               &KeyName,
                               OBJ_CASE_INSENSITIVE,
                               NULL,
                               NULL);
    Status = NtOpenKey(&KeyHandle, KEY_SET_VALUE, &ObjectAttributes);
    if (!NT_SUCCESS(Status))
    {
        BaseSetLastNTError(Status);
        return FALSE;
    }

    for (Length = 0;
         Length < ARRAYSIZE(lpTimeZoneInformation->TimeZoneKeyName) - 1 &&
         lpTimeZoneInformation->TimeZoneKeyName[Length];
         ++Length);
    {
        WCHAR Name[ARRAYSIZE(lpTimeZoneInformation->TimeZoneKeyName)];
        RtlCopyMemory(Name, lpTimeZoneInformation->TimeZoneKeyName, Length * sizeof(WCHAR));
        Name[Length] = UNICODE_NULL;
        RtlInitUnicodeString(&ValueName, L"TimeZoneKeyName");
        Status = NtSetValueKey(KeyHandle, &ValueName, 0, REG_SZ, Name,
                               (ULONG)(Length + 1) * sizeof(WCHAR));
    }
    if (NT_SUCCESS(Status))
    {
        Disabled = lpTimeZoneInformation->DynamicDaylightTimeDisabled ? 1 : 0;
        RtlInitUnicodeString(&ValueName, L"DynamicDaylightTimeDisabled");
        Status = NtSetValueKey(KeyHandle, &ValueName, 0, REG_DWORD, &Disabled, sizeof(Disabled));
    }
    NtClose(KeyHandle);
    if (!NT_SUCCESS(Status))
    {
        BaseSetLastNTError(Status);
        return FALSE;
    }
    return TRUE;
}
#endif /* _WIN32_WINNT >= _WIN32_WINNT_VISTA */

/*
 * @implemented
 */
BOOL
WINAPI
SystemTimeToTzSpecificLocalTime(CONST TIME_ZONE_INFORMATION *lpTimeZoneInformation,
                                CONST SYSTEMTIME *lpUniversalTime,
                                LPSYSTEMTIME lpLocalTime)
{
    TIME_ZONE_INFORMATION TzInfo;
    FILETIME FileTime;
    LONGLONG llTime;
    LONG lBias;

    if (lpTimeZoneInformation != NULL)
    {
        TzInfo = *lpTimeZoneInformation;
    }
    else
    {
        if (GetTimeZoneInformation(&TzInfo) == TIME_ZONE_ID_INVALID)
            return FALSE;
    }

    if (!lpUniversalTime || !lpLocalTime)
        return FALSE;

    if (!SystemTimeToFileTime(lpUniversalTime, &FileTime))
        return FALSE;

    FILETIME2LL(&FileTime, llTime)

    if (!TIME_GetTimezoneBias(&TzInfo, &FileTime, FALSE, &lBias))
        return FALSE;

    /* convert minutes to 100-nanoseconds-ticks */
    llTime -= (LONGLONG)lBias * TICKSPERMIN;

    LL2FILETIME( llTime, &FileTime)

    return FileTimeToSystemTime(&FileTime, lpLocalTime);
}


/*
 * @implemented (Wine 13 sep 2008)
 */
BOOL
WINAPI
TzSpecificLocalTimeToSystemTime(CONST TIME_ZONE_INFORMATION *lpTimeZoneInformation,
                                CONST SYSTEMTIME *lpLocalTime,
                                LPSYSTEMTIME lpUniversalTime)
{
    FILETIME ft;
    LONG lBias;
    LONGLONG t;
    TIME_ZONE_INFORMATION tzinfo;

    if (lpTimeZoneInformation != NULL)
    {
        tzinfo = *lpTimeZoneInformation;
    }
    else
    {
        if (GetTimeZoneInformation(&tzinfo) == TIME_ZONE_ID_INVALID)
            return FALSE;
    }

    if (!SystemTimeToFileTime(lpLocalTime, &ft))
        return FALSE;
    FILETIME2LL( &ft, t)
    if (!TIME_GetTimezoneBias(&tzinfo, &ft, TRUE, &lBias))
        return FALSE;
    /* convert minutes to 100-nanoseconds-ticks */
    t += (LONGLONG)lBias * TICKSPERMIN;
    LL2FILETIME( t, &ft)
    return FileTimeToSystemTime(&ft, lpUniversalTime);
}

/* EOF */
