/*
 * Copyright (c) 2022 Winsider Seminars & Solutions, Inc.  All rights reserved.
 *
 * This file is part of System Informer.
 *
 * Task Manager-style grouped Applications tab (Apps / Background processes / Windows processes)
 * with live aggregated physical RAM (Private WS, Working set), Private bytes, CPU, and I/O.
 */

#include <phapp.h>
#include <apptab.h>

#include <cpysave.h>
#include <emenu.h>
#include <mapldr.h>
#include <settings.h>

#include <actions.h>
#include <colmgr.h>
#include <mainwnd.h>
#include <mainwndp.h>
#include <phplug.h>
#include <phsettings.h>
#include <procprv.h>
#include <proctree.h>

// Local context menu command IDs (handled directly inside PhShowAppContextMenu)
enum
{
    PH_APP_MENU_EXPAND_COLLAPSE = 1,
    PH_APP_MENU_PROPERTIES,
    PH_APP_MENU_GOTOPROCESS,
    PH_APP_MENU_OPENFILELOCATION,
    PH_APP_MENU_TERMINATE,
    PH_APP_MENU_EXPANDALL,
    PH_APP_MENU_COLLAPSEALL,
    PH_APP_MENU_COPY
};

#ifndef DWMWA_CLOAKED
#define DWMWA_CLOAKED 14
#endif

#ifndef DWM_CLOAKED_SHELL
#define DWM_CLOAKED_SHELL 0x00000002
#endif

typedef HRESULT (WINAPI *PFN_DWM_GET_WINDOW_ATTRIBUTE)(
    _In_ HWND hwnd,
    _In_ DWORD dwAttribute,
    _Out_writes_bytes_(cbAttribute) PVOID pvAttribute,
    _In_ DWORD cbAttribute
    );

PPH_MAIN_TAB_PAGE PhMwpAppsPage = NULL;
HWND PhMwpAppTreeNewHandle = NULL;

static HWND AppTreeListHandle = NULL;
static ULONG AppTreeListSortColumn = PHAPPLC_PRIVATEWS;
static PH_SORT_ORDER AppTreeListSortOrder = DescendingSortOrder;
static PH_CM_MANAGER AppTreeListCm;
static PH_TN_FILTER_SUPPORT AppFilterSupport;
static BOOLEAN AppTreeListLoaded = FALSE;
static HFONT AppBoldFont = NULL;

static PPH_APP_TREE_NODE CategoryNodes[PhAppCategoryMaximum] = { 0 };
static PPH_HASHTABLE AppGroupHashtable = NULL;   // key: GroupKey (PPH_APP_TREE_NODE*)
static PPH_LIST AppGroupList = NULL;             // all active group nodes
static PPH_HASHTABLE AppProcessHashtable = NULL; // key: ProcessId (PPH_APP_TREE_NODE*)
static PPH_LIST AppProcessList = NULL;           // all active process nodes

static PPH_STRING CachedWindowsDirPrefix = NULL;
static PFN_DWM_GET_WINDOW_ATTRIBUTE CachedDwmGetWindowAttribute = NULL;
static BOOLEAN DwmLookupDone = FALSE;

static ULONG AppTreeColumnHeaderCacheLength = 0;
static PVOID AppTreeColumnHeaderCache = NULL;
static ULONG AppTreeColumnHeaderTextCacheLength = 0;
static PVOID AppTreeColumnHeaderTextCache = NULL;

static CONST PH_STRINGREF CategoryTitles[PhAppCategoryMaximum] =
{
    PH_STRINGREF_INIT(L"Apps"),
    PH_STRINGREF_INIT(L"Background processes"),
    PH_STRINGREF_INIT(L"Windows processes")
};

// Forward declarations

_Function_class_(PH_HASHTABLE_EQUAL_FUNCTION)
static BOOLEAN PhpAppGroupHashtableEqualFunction(
    _In_ PVOID Entry1,
    _In_ PVOID Entry2
    );

_Function_class_(PH_HASHTABLE_HASH_FUNCTION)
static ULONG PhpAppGroupHashtableHashFunction(
    _In_ PVOID Entry
    );

_Function_class_(PH_HASHTABLE_EQUAL_FUNCTION)
static BOOLEAN PhpAppProcessHashtableEqualFunction(
    _In_ PVOID Entry1,
    _In_ PVOID Entry2
    );

_Function_class_(PH_HASHTABLE_HASH_FUNCTION)
static ULONG PhpAppProcessHashtableHashFunction(
    _In_ PVOID Entry
    );

_Function_class_(PH_HASHTABLE_EQUAL_FUNCTION)
static BOOLEAN PhpPidSetEqualFunction(
    _In_ PVOID Entry1,
    _In_ PVOID Entry2
    );

_Function_class_(PH_HASHTABLE_HASH_FUNCTION)
static ULONG PhpPidSetHashFunction(
    _In_ PVOID Entry
    );

_Function_class_(PH_CM_POST_SORT_FUNCTION)
static LONG PhpAppTreeNewPostSortFunction(
    _In_ LONG Result,
    _In_ PVOID Node1,
    _In_ PVOID Node2,
    _In_ PH_SORT_ORDER SortOrder
    );

static BOOLEAN NTAPI PhpAppTreeNewCallback(
    _In_ HWND WindowHandle,
    _In_ PH_TREENEW_MESSAGE Message,
    _In_opt_ PVOID Parameter1,
    _In_opt_ PVOID Parameter2,
    _In_opt_ PVOID Context
    );

static VOID PhpShowAppContextMenu(
    _In_ PPH_TREENEW_CONTEXT_MENU ContextMenu
    );

// Hashtables

_Function_class_(PH_HASHTABLE_EQUAL_FUNCTION)
static BOOLEAN PhpAppGroupHashtableEqualFunction(
    _In_ PVOID Entry1,
    _In_ PVOID Entry2
    )
{
    PPH_APP_TREE_NODE node1 = *(PPH_APP_TREE_NODE *)Entry1;
    PPH_APP_TREE_NODE node2 = *(PPH_APP_TREE_NODE *)Entry2;

    return PhEqualString(node1->GroupKey, node2->GroupKey, TRUE);
}

_Function_class_(PH_HASHTABLE_HASH_FUNCTION)
static ULONG PhpAppGroupHashtableHashFunction(
    _In_ PVOID Entry
    )
{
    PPH_APP_TREE_NODE node = *(PPH_APP_TREE_NODE *)Entry;

    return PhHashStringRefEx(&node->GroupKey->sr, TRUE, PH_STRING_HASH_X65599);
}

_Function_class_(PH_HASHTABLE_EQUAL_FUNCTION)
static BOOLEAN PhpAppProcessHashtableEqualFunction(
    _In_ PVOID Entry1,
    _In_ PVOID Entry2
    )
{
    PPH_APP_TREE_NODE node1 = *(PPH_APP_TREE_NODE *)Entry1;
    PPH_APP_TREE_NODE node2 = *(PPH_APP_TREE_NODE *)Entry2;

    return node1->ProcessId == node2->ProcessId;
}

_Function_class_(PH_HASHTABLE_HASH_FUNCTION)
static ULONG PhpAppProcessHashtableHashFunction(
    _In_ PVOID Entry
    )
{
    PPH_APP_TREE_NODE node = *(PPH_APP_TREE_NODE *)Entry;

    return PhHashIntPtr((ULONG_PTR)node->ProcessId);
}

_Function_class_(PH_HASHTABLE_EQUAL_FUNCTION)
static BOOLEAN PhpPidSetEqualFunction(
    _In_ PVOID Entry1,
    _In_ PVOID Entry2
    )
{
    return *(PULONG)Entry1 == *(PULONG)Entry2;
}

_Function_class_(PH_HASHTABLE_HASH_FUNCTION)
static ULONG PhpPidSetHashFunction(
    _In_ PVOID Entry
    )
{
    return PhHashInt32(*(PULONG)Entry);
}

// Node lifecycle helpers

static VOID PhpFreeAppTreeNode(
    _In_ _Post_invalid_ PPH_APP_TREE_NODE Node
    )
{
    if (Node->Children)
        PhDereferenceObject(Node->Children);
    if (Node->ProcessItem)
        PhDereferenceObject(Node->ProcessItem);

    PhClearReference(&Node->GroupKey);
    PhClearReference(&Node->DisplayName);
    PhClearReference(&Node->FileName);
    PhClearReference(&Node->UserName);
    PhClearReference(&Node->FileNameWin32);
    PhClearReference(&Node->NameText);
    PhClearReference(&Node->CountText);
    PhClearReference(&Node->PrivateWsText);
    PhClearReference(&Node->WorkingSetText);
    PhClearReference(&Node->PrivateBytesText);
    PhClearReference(&Node->CpuText);
    PhClearReference(&Node->IoTotalRateText);
    PhClearReference(&Node->GpuText);
    PhClearReference(&Node->GpuDedicatedText);
    PhClearReference(&Node->GpuSharedText);

    PhFree(Node);
}

static PPH_APP_TREE_NODE PhpCreateCategoryNode(
    _In_ PH_APP_CATEGORY Category
    )
{
    PPH_APP_TREE_NODE node;

    node = PhAllocateZero(sizeof(PH_APP_TREE_NODE));
    PhInitializeTreeNewNode(&node->Node);
    node->Node.Expanded = TRUE;
    node->Node.TextCache = node->TextCache;
    node->Node.TextCacheSize = PHAPPLC_MAXIMUM;

    node->NodeType = PhAppNodeTypeCategory;
    node->Category = Category;
    node->Children = PhCreateList(32);

    return node;
}

static PPH_APP_TREE_NODE PhpCreateGroupNode(
    _In_ PPH_STRING GroupKey,
    _In_ PH_APP_CATEGORY Category
    )
{
    PPH_APP_TREE_NODE node;

    node = PhAllocateZero(sizeof(PH_APP_TREE_NODE));
    PhInitializeTreeNewNode(&node->Node);
    node->Node.Expanded = FALSE;
    node->Node.TextCache = node->TextCache;
    node->Node.TextCacheSize = PHAPPLC_MAXIMUM;

    node->NodeType = PhAppNodeTypeGroup;
    node->Category = Category;
    PhSetReference(&node->GroupKey, GroupKey);
    node->Children = PhCreateList(8);

    return node;
}

static PPH_APP_TREE_NODE PhpCreateProcessChildNode(
    _In_ PPH_PROCESS_ITEM ProcessItem
    )
{
    PPH_APP_TREE_NODE node;

    node = PhAllocateZero(sizeof(PH_APP_TREE_NODE));
    PhInitializeTreeNewNode(&node->Node);
    node->Node.TextCache = node->TextCache;
    node->Node.TextCacheSize = PHAPPLC_MAXIMUM;

    node->NodeType = PhAppNodeTypeProcess;
    PhSetReference(&node->ProcessItem, ProcessItem);
    node->ProcessId = ProcessItem->ProcessId;

    return node;
}

static PPH_APP_TREE_NODE PhpFindGroupNode(
    _In_ PPH_STRING GroupKey
    )
{
    PH_APP_TREE_NODE lookup;
    PPH_APP_TREE_NODE lookupPtr = &lookup;
    PPH_APP_TREE_NODE *found;

    lookup.GroupKey = GroupKey;
    found = PhFindEntryHashtable(AppGroupHashtable, &lookupPtr);

    return found ? *found : NULL;
}

static PPH_APP_TREE_NODE PhpFindAppProcessNode(
    _In_ HANDLE ProcessId
    )
{
    PH_APP_TREE_NODE lookup;
    PPH_APP_TREE_NODE lookupPtr = &lookup;
    PPH_APP_TREE_NODE *found;

    lookup.ProcessId = ProcessId;
    found = PhFindEntryHashtable(AppProcessHashtable, &lookupPtr);

    return found ? *found : NULL;
}

// Task Manager-style window & category classification

static BOOLEAN PhpIsWindowCloakedByShell(
    _In_ HWND WindowHandle
    )
{
    DWORD cloaked = 0;

    if (!DwmLookupDone)
    {
        CachedDwmGetWindowAttribute = PhGetDllProcedureAddressZ(L"dwmapi.dll", "DwmGetWindowAttribute", 0);
        DwmLookupDone = TRUE;
    }

    if (CachedDwmGetWindowAttribute &&
        HR_SUCCESS(CachedDwmGetWindowAttribute(WindowHandle, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))))
    {
        // Exclude suspended/hidden shell-cloaked UWP hosts while keeping apps on other virtual desktops.
        if (FlagOn(cloaked, DWM_CLOAKED_SHELL))
            return TRUE;
    }

    return FALSE;
}

static BOOL CALLBACK PhpEnumUwpChildWindowProc(
    _In_ HWND WindowHandle,
    _In_ LPARAM Param
    )
{
    PPH_HASHTABLE pidSet = (PPH_HASHTABLE)Param;
    WCHAR className[64];

    if (GetClassNameW(WindowHandle, className, RTL_NUMBER_OF(className)) > 0 &&
        PhEqualStringZ(className, L"Windows.UI.Core.CoreWindow", FALSE))
    {
        ULONG childPid = 0;

        GetWindowThreadProcessId(WindowHandle, &childPid);
        if (childPid != 0)
            PhAddEntryHashtable(pidSet, &childPid);
    }

    return TRUE;
}

static BOOL CALLBACK PhpEnumVisibleAppWindowsProc(
    _In_ HWND WindowHandle,
    _In_ LPARAM Param
    )
{
    PPH_HASHTABLE pidSet = (PPH_HASHTABLE)Param;
    LONG_PTR exStyle;
    ULONG pid = 0;
    WCHAR className[64];

    if (!IsWindowVisible(WindowHandle))
        return TRUE;

    if (GetWindow(WindowHandle, GW_OWNER) != NULL)
        return TRUE;

    exStyle = GetWindowLongPtrW(WindowHandle, GWL_EXSTYLE);
    if (FlagOn(exStyle, WS_EX_TOOLWINDOW) && !FlagOn(exStyle, WS_EX_APPWINDOW))
        return TRUE;

    if (GetWindowTextLengthW(WindowHandle) == 0 && !FlagOn(exStyle, WS_EX_APPWINDOW))
        return TRUE;

    if (PhpIsWindowCloakedByShell(WindowHandle))
        return TRUE;

    GetWindowThreadProcessId(WindowHandle, &pid);
    if (pid != 0)
    {
        PhAddEntryHashtable(pidSet, &pid);
    }

    // For UWP apps hosted inside ApplicationFrameWindow, attribute the hosted CoreWindow's PID as well.
    if (GetClassNameW(WindowHandle, className, RTL_NUMBER_OF(className)) > 0 &&
        PhEqualStringZ(className, L"ApplicationFrameWindow", FALSE))
    {
        EnumChildWindows(WindowHandle, PhpEnumUwpChildWindowProc, Param);
    }

    return TRUE;
}

static PPH_HASHTABLE PhpBuildVisibleWindowPidSet(
    VOID
    )
{
    PPH_HASHTABLE pidSet;

    pidSet = PhCreateHashtable(
        sizeof(ULONG),
        PhpPidSetEqualFunction,
        PhpPidSetHashFunction,
        64
        );

    EnumWindows(PhpEnumVisibleAppWindowsProc, (LPARAM)pidSet);

    return pidSet;
}

static PPH_STRING PhpGetWindowsDirPrefix(
    VOID
    )
{
    if (!CachedWindowsDirPrefix)
    {
        PPH_STRING systemDir;

        if (systemDir = PhGetSystemDirectoryWin32(NULL))
        {
            ULONG_PTR lastSep = PhFindLastCharInString(systemDir, 0, OBJ_NAME_PATH_SEPARATOR);

            if (lastSep != SIZE_MAX)
            {
                // e.g. "C:\Windows\system32" -> "C:\Windows\"
                CachedWindowsDirPrefix = PhSubstring(systemDir, 0, lastSep + 1);
            }
            else
            {
                PhSetReference(&CachedWindowsDirPrefix, systemDir);
            }

            PhDereferenceObject(systemDir);
        }
    }

    return CachedWindowsDirPrefix;
}

static BOOLEAN PhpIsWindowsSystemProcess(
    _In_ PPH_PROCESS_ITEM ProcessItem,
    _In_opt_ PPH_STRING FileNameWin32
    )
{
    static CONST PH_STRINGREF systemPseudoNames[] =
    {
        PH_STRINGREF_INIT(L"System Idle Process"),
        PH_STRINGREF_INIT(L"System"),
        PH_STRINGREF_INIT(L"Registry"),
        PH_STRINGREF_INIT(L"Memory Compression"),
        PH_STRINGREF_INIT(L"MemCompression"),
        PH_STRINGREF_INIT(L"Secure System"),
        PH_STRINGREF_INIT(L"Interrupts"),
        PH_STRINGREF_INIT(L"DPCs")
    };
    static CONST PH_STRINGREF windowsAppsSegment = PH_STRINGREF_INIT(L"\\WindowsApps\\");
    PPH_STRING winDir;
    ULONG i;

    if (!PH_IS_REAL_PROCESS_ID(ProcessItem->ProcessId) ||
        ProcessItem->ProcessId == SYSTEM_IDLE_PROCESS_ID ||
        ProcessItem->ProcessId == SYSTEM_PROCESS_ID)
    {
        return TRUE;
    }

    if (!PhIsNullOrEmptyString(ProcessItem->ProcessName))
    {
        for (i = 0; i < RTL_NUMBER_OF(systemPseudoNames); i++)
        {
            if (PhEqualStringRef(&ProcessItem->ProcessName->sr, &systemPseudoNames[i], TRUE))
                return TRUE;
        }
    }

    winDir = PhpGetWindowsDirPrefix();

    if (winDir && !PhIsNullOrEmptyString(FileNameWin32))
    {
        if (PhStartsWithString(FileNameWin32, winDir, TRUE))
        {
            // Processes inside C:\Windows\ (System32, SysWOW64, SystemApps, explorer.exe, etc.)
            // without a visible top-level window belong in Windows processes, matching Task Manager.
            return TRUE;
        }
    }

    // Store / UWP apps live under Program Files\WindowsApps -> Background processes when no visible window.
    if (!PhIsNullOrEmptyString(FileNameWin32) &&
        PhFindStringInStringRef(&FileNameWin32->sr, &windowsAppsSegment, TRUE) != SIZE_MAX)
    {
        return FALSE;
    }

    // Session 0 protected OS processes without a readable Win32 path (e.g., csrss, smss, lsass when non-admin).
    if (ProcessItem->SessionId == 0 && PhIsNullOrEmptyString(FileNameWin32))
    {
        return TRUE;
    }

    return FALSE;
}

static PPH_STRING PhpBuildAppGroupKey(
    _In_ PPH_PROCESS_ITEM ProcessItem,
    _In_opt_ PPH_STRING FileNameWin32
    )
{
    static CONST PH_STRINGREF pkgPrefix = PH_STRINGREF_INIT(L"pkg:");
    static CONST PH_STRINGREF filePrefix = PH_STRINGREF_INIT(L"file:");
    static CONST PH_STRINGREF namePrefix = PH_STRINGREF_INIT(L"name:");

    if (!PhIsNullOrEmptyString(ProcessItem->PackageFullName))
    {
        return PhConcatStringRef2(&pkgPrefix, &ProcessItem->PackageFullName->sr);
    }

    if (!PhIsNullOrEmptyString(FileNameWin32))
    {
        return PhConcatStringRef2(&filePrefix, &FileNameWin32->sr);
    }

    if (!PhIsNullOrEmptyString(ProcessItem->FileName))
    {
        return PhConcatStringRef2(&filePrefix, &ProcessItem->FileName->sr);
    }

    if (!PhIsNullOrEmptyString(ProcessItem->ProcessName))
    {
        return PhConcatStringRef2(&namePrefix, &ProcessItem->ProcessName->sr);
    }

    return PhCreateString(L"name:unknown");
}

static BOOLEAN PhpIsNonBlankString(
    _In_opt_ PPH_STRING String
    )
{
    SIZE_T i;

    if (PhIsNullOrEmptyString(String))
        return FALSE;

    for (i = 0; i < String->Length / sizeof(WCHAR); i++)
    {
        if (String->Buffer[i] != L' ' && String->Buffer[i] != L'\t')
            return TRUE;
    }

    return FALSE;
}

static PPH_STRING PhpSelectDisplayName(
    _In_ PPH_PROCESS_ITEM ProcessItem
    )
{
    if (PhpIsNonBlankString(ProcessItem->VersionInfo.FileDescription))
    {
        PhReferenceObject(ProcessItem->VersionInfo.FileDescription);
        return ProcessItem->VersionInfo.FileDescription;
    }

    if (PhpIsNonBlankString(ProcessItem->VersionInfo.ProductName))
    {
        PhReferenceObject(ProcessItem->VersionInfo.ProductName);
        return ProcessItem->VersionInfo.ProductName;
    }

    if (!PhIsNullOrEmptyString(ProcessItem->ProcessName))
    {
        PhReferenceObject(ProcessItem->ProcessName);
        return ProcessItem->ProcessName;
    }

    return PhCreateString(L"Unknown");
}

static ULONG64 PhpComputeProcessIoRate(
    _In_ PPH_PROCESS_ITEM ProcessItem
    )
{
    ULONG64 total = 0;
    ULONG elapsed;

    if (ProcessItem->IoReadDelta.Delta != ProcessItem->IoReadDelta.Value)
    {
        total = ProcessItem->IoReadDelta.Delta +
            ProcessItem->IoWriteDelta.Delta +
            ProcessItem->IoOtherDelta.Delta;

        elapsed = PhProcessProviderElapsedMilliseconds;
        if (elapsed == 0)
            elapsed = 1000;

        total = (total * 1000) / elapsed;
    }

    return total;
}

// Formatting helpers

static VOID PhpFormatCpuString(
    _In_ FLOAT CpuUsage,
    _Inout_ PPH_STRING *Target
    )
{
    FLOAT percent = CpuUsage * 100.0f;

    if (percent >= PhMaxPrecisionLimit)
    {
        PH_FORMAT format[2];

        PhInitFormatF(&format[0], percent, PhMaxPrecisionUnit);
        PhInitFormatC(&format[1], L'%');
        PhMoveReference(Target, PhFormat(format, RTL_NUMBER_OF(format), 16));
    }
    else if (percent != 0.0f && PhCsShowCpuBelow001)
    {
        PhMoveReference(Target, PhCreateString(L"< 0.01%"));
    }
    else
    {
        PhClearReference(Target);
    }
}

// GPU statistics are collected by the ExtendedTools plugin and exposed through
// GeneralCallbackQueryProcessGpuStatistics. Without that plugin every value stays zero.

static BOOLEAN PhpQueryGpuStatistics(
    _In_opt_ PPH_PROCESS_ITEM ProcessItem,
    _Out_ PPH_PLUGIN_PROCESS_GPU_STATISTICS Statistics
    )
{
    memset(Statistics, 0, sizeof(PH_PLUGIN_PROCESS_GPU_STATISTICS));
    Statistics->ProcessItem = ProcessItem;

    if (PhPluginsEnabled)
    {
        PhInvokeCallback(PhGetGeneralCallback(GeneralCallbackQueryProcessGpuStatistics), Statistics);
    }

    return Statistics->Valid;
}

static VOID PhpFormatGpuString(
    _In_ FLOAT GpuUsage,
    _Inout_ PPH_STRING *Target
    )
{
    FLOAT percent = GpuUsage * 100.0f;

    if (percent >= 0.005f)
    {
        PH_FORMAT format[2];

        PhInitFormatF(&format[0], percent, 2);
        PhInitFormatC(&format[1], L'%');
        PhMoveReference(Target, PhFormat(format, RTL_NUMBER_OF(format), 16));
    }
    else
    {
        PhClearReference(Target);
    }
}

static VOID PhpFormatIoRateString(
    _In_ ULONG64 IoRate,
    _Inout_ PPH_STRING *Target
    )
{
    if (IoRate != 0)
    {
        PH_FORMAT format[2];

        PhInitFormatSize(&format[0], IoRate);
        PhInitFormatS(&format[1], L"/s");
        PhMoveReference(Target, PhFormat(format, RTL_NUMBER_OF(format), 24));
    }
    else
    {
        PhClearReference(Target);
    }
}

// Sorting

#define APP_SORT_FUNCTION(Column) PhpAppTreeNewCompare##Column
#define BEGIN_APP_SORT_FUNCTION(Column) static int __cdecl PhpAppTreeNewCompare##Column( \
    _In_ const void *_elem1, \
    _In_ const void *_elem2 \
    ) \
{ \
    PPH_APP_TREE_NODE node1 = *(PPH_APP_TREE_NODE *)_elem1; \
    PPH_APP_TREE_NODE node2 = *(PPH_APP_TREE_NODE *)_elem2; \
    int sortResult = 0;

#define END_APP_SORT_FUNCTION \
    return PhpAppTreeNewPostSortFunction(sortResult, node1, node2, AppTreeListSortOrder); \
}

_Function_class_(PH_CM_POST_SORT_FUNCTION)
static LONG PhpAppTreeNewPostSortFunction(
    _In_ LONG Result,
    _In_ PVOID Node1,
    _In_ PVOID Node2,
    _In_ PH_SORT_ORDER SortOrder
    )
{
    PPH_APP_TREE_NODE node1 = Node1;
    PPH_APP_TREE_NODE node2 = Node2;

    if (Result == 0)
    {
        if (node1->NodeType == PhAppNodeTypeGroup && node2->NodeType == PhAppNodeTypeGroup)
            Result = PhCompareStringWithNullSortOrder(node1->DisplayName, node2->DisplayName, AscendingSortOrder, TRUE);
        else if (node1->NodeType == PhAppNodeTypeProcess && node2->NodeType == PhAppNodeTypeProcess)
            Result = uintptrcmp((ULONG_PTR)node1->ProcessId, (ULONG_PTR)node2->ProcessId);
    }

    return PhModifySort(Result, SortOrder);
}

BEGIN_APP_SORT_FUNCTION(Name)
{
    PPH_STRING name1 = (node1->NodeType == PhAppNodeTypeProcess && node1->ProcessItem) ? node1->ProcessItem->ProcessName : node1->DisplayName;
    PPH_STRING name2 = (node2->NodeType == PhAppNodeTypeProcess && node2->ProcessItem) ? node2->ProcessItem->ProcessName : node2->DisplayName;
    sortResult = PhCompareStringWithNullSortOrder(name1, name2, AppTreeListSortOrder, TRUE);
}
END_APP_SORT_FUNCTION

BEGIN_APP_SORT_FUNCTION(Count)
{
    ULONG64 v1 = (node1->NodeType == PhAppNodeTypeProcess) ? (ULONG64)(ULONG_PTR)node1->ProcessId : (ULONG64)node1->ProcessCount;
    ULONG64 v2 = (node2->NodeType == PhAppNodeTypeProcess) ? (ULONG64)(ULONG_PTR)node2->ProcessId : (ULONG64)node2->ProcessCount;
    sortResult = uint64cmp(v1, v2);
}
END_APP_SORT_FUNCTION

BEGIN_APP_SORT_FUNCTION(PrivateWs)
{
    sortResult = uint64cmp(node1->PrivateWs, node2->PrivateWs);
}
END_APP_SORT_FUNCTION

BEGIN_APP_SORT_FUNCTION(WorkingSet)
{
    sortResult = uintptrcmp(node1->WorkingSet, node2->WorkingSet);
}
END_APP_SORT_FUNCTION

BEGIN_APP_SORT_FUNCTION(PrivateBytes)
{
    sortResult = uintptrcmp(node1->PrivateBytes, node2->PrivateBytes);
}
END_APP_SORT_FUNCTION

BEGIN_APP_SORT_FUNCTION(Cpu)
{
    sortResult = singlecmp(node1->CpuUsage, node2->CpuUsage);
}
END_APP_SORT_FUNCTION

BEGIN_APP_SORT_FUNCTION(IoTotalRate)
{
    sortResult = uint64cmp(node1->IoTotalRate, node2->IoTotalRate);
}
END_APP_SORT_FUNCTION

BEGIN_APP_SORT_FUNCTION(Gpu)
{
    sortResult = singlecmp(node1->GpuUsage, node2->GpuUsage);
}
END_APP_SORT_FUNCTION

BEGIN_APP_SORT_FUNCTION(GpuDedicated)
{
    sortResult = uint64cmp(node1->GpuDedicated, node2->GpuDedicated);
}
END_APP_SORT_FUNCTION

BEGIN_APP_SORT_FUNCTION(GpuShared)
{
    sortResult = uint64cmp(node1->GpuShared, node2->GpuShared);
}
END_APP_SORT_FUNCTION

BEGIN_APP_SORT_FUNCTION(UserName)
{
    PPH_STRING u1 = (node1->NodeType == PhAppNodeTypeProcess && node1->ProcessItem) ? node1->ProcessItem->UserName : node1->UserName;
    PPH_STRING u2 = (node2->NodeType == PhAppNodeTypeProcess && node2->ProcessItem) ? node2->ProcessItem->UserName : node2->UserName;
    sortResult = PhCompareStringWithNullSortOrder(u1, u2, AppTreeListSortOrder, TRUE);
}
END_APP_SORT_FUNCTION

BEGIN_APP_SORT_FUNCTION(FileName)
{
    PPH_STRING f1 = (node1->NodeType == PhAppNodeTypeProcess && node1->ProcessItem) ? node1->ProcessItem->CommandLine : node1->FileName;
    PPH_STRING f2 = (node2->NodeType == PhAppNodeTypeProcess && node2->ProcessItem) ? node2->ProcessItem->CommandLine : node2->FileName;
    sortResult = PhCompareStringWithNullSortOrder(f1, f2, AppTreeListSortOrder, TRUE);
}
END_APP_SORT_FUNCTION

static VOID PhpSortAppNodeList(
    _In_ PPH_LIST List
    )
{
    static CONST _CoreCrtNonSecureSearchSortCompareFunction sortFunctions[] =
    {
        APP_SORT_FUNCTION(Name),
        APP_SORT_FUNCTION(Count),
        APP_SORT_FUNCTION(PrivateWs),
        APP_SORT_FUNCTION(WorkingSet),
        APP_SORT_FUNCTION(PrivateBytes),
        APP_SORT_FUNCTION(Cpu),
        APP_SORT_FUNCTION(IoTotalRate),
        APP_SORT_FUNCTION(UserName),
        APP_SORT_FUNCTION(FileName),
        APP_SORT_FUNCTION(Gpu),
        APP_SORT_FUNCTION(GpuDedicated),
        APP_SORT_FUNCTION(GpuShared)
    };
    _CoreCrtNonSecureSearchSortCompareFunction sortFunction;

    static_assert(RTL_NUMBER_OF(sortFunctions) == PHAPPLC_MAXIMUM, "App sort functions must match PHAPPLC_MAXIMUM.");

    if (List->Count <= 1 || AppTreeListSortOrder == NoSortOrder)
        return;

    if (AppTreeListSortColumn < PHAPPLC_MAXIMUM)
        sortFunction = sortFunctions[AppTreeListSortColumn];
    else
        sortFunction = APP_SORT_FUNCTION(PrivateWs);

    qsort(List->Items, List->Count, sizeof(PVOID), sortFunction);
}

// Initialization & settings

VOID PhAppTreeListInitialization(
    VOID
    )
{
    ULONG i;

    AppGroupHashtable = PhCreateHashtable(
        sizeof(PPH_APP_TREE_NODE),
        PhpAppGroupHashtableEqualFunction,
        PhpAppGroupHashtableHashFunction,
        64
        );
    AppGroupList = PhCreateList(64);

    AppProcessHashtable = PhCreateHashtable(
        sizeof(PPH_APP_TREE_NODE),
        PhpAppProcessHashtableEqualFunction,
        PhpAppProcessHashtableHashFunction,
        256
        );
    AppProcessList = PhCreateList(256);

    for (i = 0; i < PhAppCategoryMaximum; i++)
    {
        CategoryNodes[i] = PhpCreateCategoryNode((PH_APP_CATEGORY)i);
    }
}

static VOID PhpInitializeAppTreeColumnHeaderCache(
    VOID
    )
{
    PH_TREENEW_SET_HEADER_CACHE headerCache;
    ULONG columnCount = TreeNew_GetColumnCount(AppTreeListHandle);

    if (columnCount == 0 || AppTreeColumnHeaderCache)
        return;

    AppTreeColumnHeaderCacheLength = columnCount * sizeof(PH_STRINGREF);
    AppTreeColumnHeaderCache = PhAllocateZero(AppTreeColumnHeaderCacheLength);

    AppTreeColumnHeaderTextCacheLength = columnCount * (PH_TREENEW_HEADER_TEXT_SIZE_MAX * sizeof(WCHAR));
    AppTreeColumnHeaderTextCache = PhAllocateZero(AppTreeColumnHeaderTextCacheLength);

    headerCache.HeaderTreeColumnMax = columnCount;
    headerCache.HeaderTreeColumnStringCache = AppTreeColumnHeaderCache;
    headerCache.HeaderTreeColumnTextCache = AppTreeColumnHeaderTextCache;
    TreeNew_SetColumnTextCache(AppTreeListHandle, &headerCache);
}

VOID PhInitializeAppTreeList(
    _In_ HWND WindowHandle
    )
{
    AppTreeListHandle = WindowHandle;

    TreeNew_SetRedraw(WindowHandle, FALSE);
    PhSetControlTheme(WindowHandle, L"explorer");
    TreeNew_SetCallback(WindowHandle, PhpAppTreeNewCallback, NULL);
    TreeNew_SetImageList(WindowHandle, PhProcessSmallImageList);

    // Default columns: Name, Procs/PID, Private WS (physical RAM), Working set, Private bytes, CPU, I/O, GPU, VRAM, File/Cmd
    PhAddTreeNewColumn(WindowHandle, PHAPPLC_NAME, TRUE, L"Name", 240, PH_ALIGN_LEFT, 0, 0);
    PhAddTreeNewColumnEx(WindowHandle, PHAPPLC_COUNT, TRUE, L"Procs / PID", 75, PH_ALIGN_RIGHT, 1, DT_RIGHT, TRUE);
    PhAddTreeNewColumnEx(WindowHandle, PHAPPLC_PRIVATEWS, TRUE, L"Private WS", 130, PH_ALIGN_RIGHT, 2, DT_RIGHT, TRUE);
    PhAddTreeNewColumnEx(WindowHandle, PHAPPLC_WORKINGSET, TRUE, L"Working set", 150, PH_ALIGN_RIGHT, 3, DT_RIGHT, TRUE);
    PhAddTreeNewColumnEx(WindowHandle, PHAPPLC_PRIVATEBYTES, TRUE, L"Private bytes", 150, PH_ALIGN_RIGHT, 4, DT_RIGHT, TRUE);
    PhAddTreeNewColumnEx(WindowHandle, PHAPPLC_CPU, TRUE, L"CPU", 70, PH_ALIGN_RIGHT, 5, DT_RIGHT, TRUE);
    PhAddTreeNewColumnEx(WindowHandle, PHAPPLC_IOTOTALRATE, TRUE, L"I/O total rate", 95, PH_ALIGN_RIGHT, 6, DT_RIGHT, TRUE);
    PhAddTreeNewColumn(WindowHandle, PHAPPLC_USERNAME, FALSE, L"User name", 130, PH_ALIGN_LEFT, ULONG_MAX, DT_PATH_ELLIPSIS);
    PhAddTreeNewColumn(WindowHandle, PHAPPLC_FILENAME, TRUE, L"File name / Command line", 240, PH_ALIGN_LEFT, 9, 0);
    PhAddTreeNewColumnEx(WindowHandle, PHAPPLC_GPU, TRUE, L"GPU", 70, PH_ALIGN_RIGHT, 7, DT_RIGHT, TRUE);
    PhAddTreeNewColumnEx(WindowHandle, PHAPPLC_GPUDEDICATED, TRUE, L"GPU dedicated (VRAM)", 150, PH_ALIGN_RIGHT, 8, DT_RIGHT, TRUE);
    PhAddTreeNewColumnEx(WindowHandle, PHAPPLC_GPUSHARED, FALSE, L"GPU shared", 150, PH_ALIGN_RIGHT, ULONG_MAX, DT_RIGHT, TRUE);

    PhCmInitializeManager(&AppTreeListCm, WindowHandle, PHAPPLC_MAXIMUM, PhpAppTreeNewPostSortFunction);
    PhInitializeTreeNewFilterSupport(&AppFilterSupport, WindowHandle, AppGroupList);
    PhpInitializeAppTreeColumnHeaderCache();

    TreeNew_SetSort(WindowHandle, PHAPPLC_PRIVATEWS, DescendingSortOrder);
    TreeNew_SetTriState(WindowHandle, TRUE);
    TreeNew_SetRedraw(WindowHandle, TRUE);
}

static VOID PhpShowNewAppGpuColumns(
    VOID
    )
{
    static CONST ULONG newColumns[] = { PHAPPLC_GPU, PHAPPLC_GPUDEDICATED };
    PH_TREENEW_COLUMN column;
    ULONG order[PHAPPLC_MAXIMUM];
    ULONG newOrder[PHAPPLC_MAXIMUM];
    ULONG count;
    ULONG newCount = 0;
    ULONG i;
    ULONG j;

    for (i = 0; i < RTL_NUMBER_OF(newColumns); i++)
    {
        if (TreeNew_GetColumn(AppTreeListHandle, newColumns[i], &column) && !column.Visible)
        {
            column.Visible = TRUE;
            TreeNew_SetColumn(AppTreeListHandle, TN_COLUMN_FLAG_VISIBLE, &column);
        }
    }

    // Move the new columns in front of "File name / Command line" (or to the end).
    count = TreeNew_GetVisibleColumnCount(AppTreeListHandle);

    if (count == 0 || count > PHAPPLC_MAXIMUM || !TreeNew_GetColumnOrderArray(AppTreeListHandle, count, order))
        return;

    for (i = 0; i < count; i++)
    {
        if (order[i] == PHAPPLC_GPU || order[i] == PHAPPLC_GPUDEDICATED)
            continue;

        if (order[i] == PHAPPLC_FILENAME)
        {
            for (j = 0; j < RTL_NUMBER_OF(newColumns); j++)
                newOrder[newCount++] = newColumns[j];
        }

        newOrder[newCount++] = order[i];
    }

    if (newCount < count)
    {
        for (j = 0; j < RTL_NUMBER_OF(newColumns); j++)
            newOrder[newCount++] = newColumns[j];
    }

    if (newCount == count)
        TreeNew_SetColumnOrderArray(AppTreeListHandle, count, newOrder);
}

VOID PhLoadSettingsAppTreeList(
    VOID
    )
{
    PPH_STRING settings;
    PPH_STRING sortSettings;

    settings = PhGetStringSetting(SETTING_APP_TREE_LIST_COLUMNS);
    sortSettings = PhGetStringSetting(SETTING_APP_TREE_LIST_SORT);
    PhCmLoadSettingsEx(AppTreeListHandle, &AppTreeListCm, 0, &settings->sr, &sortSettings->sr);

    // Saved layouts from before the GPU columns existed would hide them; show them once.
    if (PhGetIntegerSetting(SETTING_APP_TREE_LIST_COLUMNS_VERSION) < 1)
    {
        if (settings->Length != 0)
            PhpShowNewAppGpuColumns();

        PhSetIntegerSetting(SETTING_APP_TREE_LIST_COLUMNS_VERSION, 1);
    }

    PhDereferenceObject(settings);
    PhDereferenceObject(sortSettings);

    TreeNew_GetSort(AppTreeListHandle, &AppTreeListSortColumn, &AppTreeListSortOrder);

    if (PhGetIntegerSetting(SETTING_ENABLE_INSTANT_TOOLTIPS))
        SendMessage(TreeNew_GetTooltips(AppTreeListHandle), TTM_SETDELAYTIME, TTDT_INITIAL, 0);
    else
        SendMessage(TreeNew_GetTooltips(AppTreeListHandle), TTM_SETDELAYTIME, TTDT_AUTOPOP, MAXSHORT);
}

VOID PhSaveSettingsAppTreeList(
    VOID
    )
{
    PPH_STRING settings;
    PPH_STRING sortSettings;

    settings = PhCmSaveSettingsEx(AppTreeListHandle, &AppTreeListCm, 0, &sortSettings);
    PhSetStringSetting2(SETTING_APP_TREE_LIST_COLUMNS, &settings->sr);
    PhSetStringSetting2(SETTING_APP_TREE_LIST_SORT, &sortSettings->sr);
    PhDereferenceObject(settings);
    PhDereferenceObject(sortSettings);
}

VOID PhReloadSettingsAppTreeList(
    VOID
    )
{
    if (!AppTreeListHandle)
        return;

    if (PhGetIntegerSetting(SETTING_ENABLE_INSTANT_TOOLTIPS))
        SendMessage(TreeNew_GetTooltips(AppTreeListHandle), TTM_SETDELAYTIME, TTDT_INITIAL, 0);
    else
        SendMessage(TreeNew_GetTooltips(AppTreeListHandle), TTM_SETDELAYTIME, TTDT_AUTOPOP, MAXSHORT);
}

PPH_TN_FILTER_SUPPORT PhGetFilterSupportAppTreeList(
    VOID
    )
{
    return &AppFilterSupport;
}

// Live rebuild & aggregation (preserves group/category Expanded & Selected state)

VOID PhUpdateAppTreeList(
    VOID
    )
{
    PPH_LIST processNodes;
    PPH_HASHTABLE visiblePidSet;
    ULONG i;

    if (!AppTreeListHandle)
        return;

    visiblePidSet = PhpBuildVisibleWindowPidSet();
    processNodes = PhDuplicateProcessNodeList();

    // Reset per-tick accumulators while keeping existing node instances intact.
    for (i = 0; i < PhAppCategoryMaximum; i++)
    {
        PPH_APP_TREE_NODE cat = CategoryNodes[i];
        PhClearList(cat->Children);
        cat->ProcessCount = 0;
        cat->PrivateWs = 0;
        cat->WorkingSet = 0;
        cat->PrivateBytes = 0;
        cat->CpuUsage = 0.0f;
        cat->IoTotalRate = 0;
        cat->GpuUsage = 0.0f;
        cat->GpuDedicated = 0;
        cat->GpuShared = 0;
        memset(cat->TextCache, 0, sizeof(PH_STRINGREF) * PHAPPLC_MAXIMUM);
        PhInvalidateTreeNewNode(&cat->Node, TN_CACHE_COLOR);
    }

    for (i = 0; i < AppGroupList->Count; i++)
    {
        PPH_APP_TREE_NODE group = AppGroupList->Items[i];
        PhClearList(group->Children);
        group->ProcessCount = 0;
        group->PrivateWs = 0;
        group->WorkingSet = 0;
        group->PrivateBytes = 0;
        group->CpuUsage = 0.0f;
        group->IoTotalRate = 0;
        group->GpuUsage = 0.0f;
        group->GpuDedicated = 0;
        group->GpuShared = 0;
        group->SeenThisTick = FALSE;
        group->Category = PhAppCategoryBackground;
        memset(group->TextCache, 0, sizeof(PH_STRINGREF) * PHAPPLC_MAXIMUM);
    }

    for (i = 0; i < AppProcessList->Count; i++)
    {
        PPH_APP_TREE_NODE proc = AppProcessList->Items[i];
        proc->SeenThisTick = FALSE;
        memset(proc->TextCache, 0, sizeof(PH_STRINGREF) * PHAPPLC_MAXIMUM);
    }

    // Group every live process node into its app group and classify per Task Manager rules.
    for (i = 0; i < processNodes->Count; i++)
    {
        PPH_PROCESS_NODE srcNode = processNodes->Items[i];
        PPH_PROCESS_ITEM item = srcNode->ProcessItem;
        PPH_APP_TREE_NODE procNode;
        PPH_APP_TREE_NODE groupNode;
        PPH_STRING fileNameWin32 = NULL;
        PPH_STRING groupKey;
        ULONG pid32;
        BOOLEAN hasVisibleWindow;
        BOOLEAN isWindowsProc;
        ULONG64 ioRate;
        PH_PLUGIN_PROCESS_GPU_STATISTICS gpuStatistics;

        if (!item)
            continue;

        // Reuse existing per-process node if already tracked.
        procNode = PhpFindAppProcessNode(item->ProcessId);

        if (!procNode)
        {
            procNode = PhpCreateProcessChildNode(item);
            PhAddEntryHashtable(AppProcessHashtable, &procNode);
            PhAddItemList(AppProcessList, procNode);
        }
        else if (procNode->ProcessItem != item)
        {
            PhSetReference(&procNode->ProcessItem, item);
            PhClearReference(&procNode->FileNameWin32);
        }

        procNode->SeenThisTick = TRUE;

        if (!procNode->FileNameWin32 && item->FileName)
        {
            procNode->FileNameWin32 = PhGetFileName(item->FileName);
        }

        fileNameWin32 = procNode->FileNameWin32;
        groupKey = PhpBuildAppGroupKey(item, fileNameWin32);
        groupNode = PhpFindGroupNode(groupKey);

        if (!groupNode)
        {
            groupNode = PhpCreateGroupNode(groupKey, PhAppCategoryBackground);
            PhAddEntryHashtable(AppGroupHashtable, &groupNode);
            PhAddItemList(AppGroupList, groupNode);
        }

        PhDereferenceObject(groupKey);

        // First process seen for this group this tick seeds display name / metadata / category.
        if (!groupNode->SeenThisTick)
        {
            groupNode->SeenThisTick = TRUE;
            PhMoveReference(&groupNode->DisplayName, PhpSelectDisplayName(item));
            PhSetReference(&groupNode->FileName, fileNameWin32 ? fileNameWin32 : item->FileName);
            PhSetReference(&groupNode->UserName, item->UserName);
            groupNode->SmallIconIndex = item->SmallIconIndex;
        }
        else
        {
            if (groupNode->SmallIconIndex == 0 && item->SmallIconIndex != 0)
                groupNode->SmallIconIndex = item->SmallIconIndex;

            if (PhpIsNonBlankString(item->VersionInfo.FileDescription) &&
                groupNode->DisplayName &&
                item->ProcessName &&
                PhEqualString(groupNode->DisplayName, item->ProcessName, TRUE))
            {
                PhSetReference(&groupNode->DisplayName, item->VersionInfo.FileDescription);
            }
        }

        // Update child node metrics
        ioRate = PhpComputeProcessIoRate(item);
        procNode->Parent = groupNode;
        procNode->PrivateWs = item->WorkingSetPrivateSize;
        procNode->WorkingSet = item->VmCounters.WorkingSetSize;
        procNode->PrivateBytes = item->VmCounters.PagefileUsage;
        procNode->CpuUsage = item->CpuUsage;
        procNode->IoTotalRate = ioRate;

        if (PhpQueryGpuStatistics(item, &gpuStatistics))
        {
            procNode->GpuUsage = gpuStatistics.Utilization;
            procNode->GpuDedicated = gpuStatistics.DedicatedUsage;
            procNode->GpuShared = gpuStatistics.SharedUsage;
        }
        else
        {
            procNode->GpuUsage = 0.0f;
            procNode->GpuDedicated = 0;
            procNode->GpuShared = 0;
        }

        PhInvalidateTreeNewNode(&procNode->Node, 0);

        PhAddItemList(groupNode->Children, procNode);

        // Accumulate into group totals (always summed even while group is expanded)
        groupNode->ProcessCount++;
        groupNode->PrivateWs += procNode->PrivateWs;
        groupNode->WorkingSet += procNode->WorkingSet;
        groupNode->PrivateBytes += procNode->PrivateBytes;
        if (item->ProcessId != SYSTEM_IDLE_PROCESS_ID)
            groupNode->CpuUsage += procNode->CpuUsage;
        groupNode->IoTotalRate += ioRate;
        groupNode->GpuUsage += procNode->GpuUsage;
        groupNode->GpuDedicated += procNode->GpuDedicated;
        groupNode->GpuShared += procNode->GpuShared;

        // Task Manager category elevation:
        // 1. Any process in the group has a visible top-level window -> Apps
        // 2. Otherwise, if Windows system process -> Windows processes
        // 3. Otherwise -> Background processes
        pid32 = HandleToUlong(item->ProcessId);
        hasVisibleWindow = (pid32 != 0 && PhFindEntryHashtable(visiblePidSet, &pid32) != NULL);

        if (hasVisibleWindow)
        {
            groupNode->Category = PhAppCategoryApps;
        }
        else if (groupNode->Category != PhAppCategoryApps)
        {
            isWindowsProc = PhpIsWindowsSystemProcess(item, fileNameWin32);
            if (isWindowsProc)
                groupNode->Category = PhAppCategoryWindows;
        }
    }

    PhDereferenceObject(processNodes);
    PhDereferenceObject(visiblePidSet);

    // Prune exited process nodes.
    for (i = AppProcessList->Count; i > 0; i--)
    {
        PPH_APP_TREE_NODE proc = AppProcessList->Items[i - 1];

        if (!proc->SeenThisTick)
        {
            PhRemoveEntryHashtable(AppProcessHashtable, &proc);
            PhRemoveItemList(AppProcessList, i - 1);
            PhpFreeAppTreeNode(proc);
        }
    }

    // Prune empty group nodes and attach live groups to their category.
    for (i = AppGroupList->Count; i > 0; i--)
    {
        PPH_APP_TREE_NODE group = AppGroupList->Items[i - 1];

        if (!group->SeenThisTick || group->ProcessCount == 0)
        {
            PhRemoveEntryHashtable(AppGroupHashtable, &group);
            PhRemoveItemList(AppGroupList, i - 1);
            PhpFreeAppTreeNode(group);
        }
        else
        {
            PPH_APP_TREE_NODE cat = CategoryNodes[group->Category];

            PhAddItemList(cat->Children, group);
            cat->ProcessCount += group->ProcessCount;
            cat->PrivateWs += group->PrivateWs;
            cat->WorkingSet += group->WorkingSet;
            cat->PrivateBytes += group->PrivateBytes;
            cat->CpuUsage += group->CpuUsage;
            cat->IoTotalRate += group->IoTotalRate;
            cat->GpuDedicated += group->GpuDedicated;
            cat->GpuShared += group->GpuShared;

            // Engine utilization of several processes can overlap; cap the sums at 100%.
            if (group->GpuUsage > 1.0f)
                group->GpuUsage = 1.0f;

            cat->GpuUsage += group->GpuUsage;

            if (cat->GpuUsage > 1.0f)
                cat->GpuUsage = 1.0f;

            if (group->ProcessCount > 1)
            {
                PH_FORMAT format[4];
                PhInitFormatSR(&format[0], group->DisplayName->sr);
                PhInitFormatS(&format[1], L" (");
                PhInitFormatU(&format[2], group->ProcessCount);
                PhInitFormatC(&format[3], L')');
                PhMoveReference(&group->NameText, PhFormat(format, RTL_NUMBER_OF(format), 64));
            }
            else
            {
                PhSetReference(&group->NameText, group->DisplayName);
            }

            PhInvalidateTreeNewNode(&group->Node, 0);
        }
    }

    // Format category header labels: "Apps (12)", "Background processes (45)", "Windows processes (32)"
    for (i = 0; i < PhAppCategoryMaximum; i++)
    {
        PPH_APP_TREE_NODE cat = CategoryNodes[i];
        PH_FORMAT format[4];

        PhInitFormatSR(&format[0], CategoryTitles[i]);
        PhInitFormatS(&format[1], L" (");
        PhInitFormatU(&format[2], cat->Children->Count);
        PhInitFormatC(&format[3], L')');
        PhMoveReference(&cat->NameText, PhFormat(format, RTL_NUMBER_OF(format), 48));
    }

    if (AppTreeColumnHeaderCache)
    {
        memset(AppTreeColumnHeaderCache, 0, AppTreeColumnHeaderCacheLength);
    }

    TreeNew_NodesStructured(AppTreeListHandle);

    {
        HWND headerHandle = TreeNew_GetHeader(AppTreeListHandle);
        if (headerHandle)
            InvalidateRect(headerHandle, NULL, FALSE);
    }
}

VOID PhOnAppsProcessesUpdated(
    VOID
    )
{
    if (PhMwpAppsPage && PhMwpAppsPage->Selected)
    {
        PhUpdateAppTreeList();
    }
}

VOID PhExpandAllAppGroupNodes(
    _In_ BOOLEAN Expand
    )
{
    ULONG i;

    if (!AppTreeListHandle)
        return;

    // Keep top-level categories expanded so apps remain visible.
    for (i = 0; i < PhAppCategoryMaximum; i++)
    {
        CategoryNodes[i]->Node.Expanded = TRUE;
    }

    for (i = 0; i < AppGroupList->Count; i++)
    {
        PPH_APP_TREE_NODE group = AppGroupList->Items[i];
        group->Node.Expanded = Expand;
    }

    TreeNew_NodesStructured(AppTreeListHandle);
}

VOID PhCopyAppTreeList(
    VOID
    )
{
    PPH_STRING text;

    if (!AppTreeListHandle)
        return;

    text = PhGetTreeNewText(AppTreeListHandle, 0);
    PhSetClipboardString(AppTreeListHandle, &text->sr);
    PhDereferenceObject(text);
}

VOID PhWriteAppTreeList(
    _Inout_ PPH_FILE_STREAM FileStream,
    _In_ ULONG Mode
    )
{
    PPH_LIST lines;
    ULONG i;

    if (!AppTreeListHandle)
        return;

    lines = PhGetGenericTreeNewLines(AppTreeListHandle, Mode);

    for (i = 0; i < lines->Count; i++)
    {
        PPH_STRING line = lines->Items[i];

        PhWriteStringAsUtf8FileStream(FileStream, &line->sr);
        PhDereferenceObject(line);
        PhWriteStringAsUtf8FileStream2(FileStream, L"\r\n");
    }

    PhDereferenceObject(lines);
}

// Selection & actions

static PPH_APP_TREE_NODE PhpGetSelectedAppTreeNode(
    VOID
    )
{
    ULONG i;

    for (i = 0; i < PhAppCategoryMaximum; i++)
    {
        if (CategoryNodes[i]->Node.Selected)
            return CategoryNodes[i];
    }

    for (i = 0; i < AppGroupList->Count; i++)
    {
        PPH_APP_TREE_NODE group = AppGroupList->Items[i];
        if (group->Node.Selected)
            return group;
    }

    for (i = 0; i < AppProcessList->Count; i++)
    {
        PPH_APP_TREE_NODE proc = AppProcessList->Items[i];
        if (proc->Node.Selected)
            return proc;
    }

    return NULL;
}

static PPH_PROCESS_ITEM PhpGetPrimaryProcessForGroup(
    _In_ PPH_APP_TREE_NODE GroupNode
    )
{
    PPH_APP_TREE_NODE best = NULL;
    ULONG i;

    for (i = 0; i < GroupNode->Children->Count; i++)
    {
        PPH_APP_TREE_NODE child = GroupNode->Children->Items[i];
        if (!best || child->PrivateWs > best->PrivateWs)
            best = child;
    }

    return best ? best->ProcessItem : NULL;
}

static VOID PhpJumpToProcessInProcessesTab(
    _In_ HANDLE ProcessId
    )
{
    PPH_PROCESS_NODE processNode;

    if (processNode = PhFindProcessNode(ProcessId))
    {
        SystemInformer_SelectTabPage(PhMwpProcessesPage->Index);
        PhSelectAndEnsureVisibleProcessNode(processNode);
    }
}

static VOID PhpTerminateGroupProcesses(
    _In_ PPH_APP_TREE_NODE GroupNode
    )
{
    PPH_PROCESS_ITEM *processes;
    ULONG count;
    ULONG i;

    count = GroupNode->Children->Count;
    if (count == 0)
        return;

    processes = PhAllocate(sizeof(PPH_PROCESS_ITEM) * count);

    for (i = 0; i < count; i++)
    {
        PPH_APP_TREE_NODE child = GroupNode->Children->Items[i];
        processes[i] = child->ProcessItem;
        PhReferenceObject(processes[i]);
    }

    PhUiTerminateProcesses(PhMainWndHandle, processes, count);

    PhDereferenceObjects(processes, count);
    PhFree(processes);
}

static VOID PhpShowAppContextMenu(
    _In_ PPH_TREENEW_CONTEXT_MENU ContextMenu
    )
{
    PPH_APP_TREE_NODE selectedNode;
    PPH_EMENU menu;
    PPH_EMENU_ITEM selectedItem;

    selectedNode = PhpGetSelectedAppTreeNode();
    if (!selectedNode)
        return;

    menu = PhCreateEMenu();

    if (selectedNode->NodeType == PhAppNodeTypeCategory)
    {
        PhInsertEMenuItem(menu, PhCreateEMenuItem(0, PH_APP_MENU_EXPANDALL, L"&Expand all groups", NULL, NULL), ULONG_MAX);
        PhInsertEMenuItem(menu, PhCreateEMenuItem(0, PH_APP_MENU_COLLAPSEALL, L"&Collapse all groups", NULL, NULL), ULONG_MAX);
        PhInsertEMenuItem(menu, PhCreateEMenuSeparator(), ULONG_MAX);
        PhInsertEMenuItem(menu, PhCreateEMenuItem(0, PH_APP_MENU_COPY, L"Cop&y\bCtrl+C", NULL, NULL), ULONG_MAX);
    }
    else if (selectedNode->NodeType == PhAppNodeTypeGroup)
    {
        PPH_EMENU_ITEM item;

        PhInsertEMenuItem(
            menu,
            PhCreateEMenuItem(0, PH_APP_MENU_EXPAND_COLLAPSE, selectedNode->Node.Expanded ? L"&Collapse" : L"&Expand", NULL, NULL),
            ULONG_MAX
            );
        PhInsertEMenuItem(menu, PhCreateEMenuSeparator(), ULONG_MAX);
        PhInsertEMenuItem(menu, PhCreateEMenuItem(0, PH_APP_MENU_GOTOPROCESS, L"&Go to process (largest RAM)", NULL, NULL), ULONG_MAX);
        PhInsertEMenuItem(menu, item = PhCreateEMenuItem(0, PH_APP_MENU_OPENFILELOCATION, L"Open &file location", NULL, NULL), ULONG_MAX);
        if (PhIsNullOrEmptyString(selectedNode->FileName))
            item->Flags |= PH_EMENU_DISABLED;
        PhInsertEMenuItem(menu, PhCreateEMenuSeparator(), ULONG_MAX);
        PhInsertEMenuItem(menu, PhCreateEMenuItem(0, PH_APP_MENU_TERMINATE, L"&Terminate all processes in group...", NULL, NULL), ULONG_MAX);
        PhInsertEMenuItem(menu, PhCreateEMenuSeparator(), ULONG_MAX);
        PhInsertEMenuItem(menu, PhCreateEMenuItem(0, PH_APP_MENU_COPY, L"Cop&y\bCtrl+C", NULL, NULL), ULONG_MAX);
    }
    else // PhAppNodeTypeProcess
    {
        PPH_EMENU_ITEM item;

        PhInsertEMenuItem(menu, PhCreateEMenuItem(0, PH_APP_MENU_PROPERTIES, L"&Properties\bEnter", NULL, NULL), ULONG_MAX);
        PhInsertEMenuItem(menu, PhCreateEMenuItem(0, PH_APP_MENU_GOTOPROCESS, L"&Go to process in Processes tab", NULL, NULL), ULONG_MAX);
        PhInsertEMenuItem(menu, item = PhCreateEMenuItem(0, PH_APP_MENU_OPENFILELOCATION, L"Open &file location", NULL, NULL), ULONG_MAX);
        if (PhIsNullOrEmptyString(selectedNode->FileNameWin32))
            item->Flags |= PH_EMENU_DISABLED;
        PhInsertEMenuItem(menu, PhCreateEMenuSeparator(), ULONG_MAX);
        PhInsertEMenuItem(menu, PhCreateEMenuItem(0, PH_APP_MENU_TERMINATE, L"&Terminate\bDel", NULL, NULL), ULONG_MAX);
        PhInsertEMenuItem(menu, PhCreateEMenuSeparator(), ULONG_MAX);
        PhInsertEMenuItem(menu, PhCreateEMenuItem(0, PH_APP_MENU_COPY, L"Cop&y\bCtrl+C", NULL, NULL), ULONG_MAX);
    }

    selectedItem = PhShowEMenu(
        menu,
        AppTreeListHandle,
        PH_EMENU_SHOW_LEFTRIGHT,
        PH_ALIGN_LEFT | PH_ALIGN_TOP,
        ContextMenu->Location.x,
        ContextMenu->Location.y
        );

    if (selectedItem)
    {
        switch (selectedItem->Id)
        {
        case PH_APP_MENU_EXPAND_COLLAPSE:
            selectedNode->Node.Expanded = !selectedNode->Node.Expanded;
            TreeNew_NodesStructured(AppTreeListHandle);
            break;
        case PH_APP_MENU_PROPERTIES:
            if (selectedNode->NodeType == PhAppNodeTypeProcess && selectedNode->ProcessItem)
                PhMwpShowProcessProperties(selectedNode->ProcessItem);
            break;
        case PH_APP_MENU_GOTOPROCESS:
            if (selectedNode->NodeType == PhAppNodeTypeProcess)
            {
                PhpJumpToProcessInProcessesTab(selectedNode->ProcessId);
            }
            else if (selectedNode->NodeType == PhAppNodeTypeGroup)
            {
                PPH_PROCESS_ITEM primary = PhpGetPrimaryProcessForGroup(selectedNode);
                if (primary)
                    PhpJumpToProcessInProcessesTab(primary->ProcessId);
            }
            break;
        case PH_APP_MENU_OPENFILELOCATION:
            {
                PPH_STRING path = (selectedNode->NodeType == PhAppNodeTypeProcess) ? selectedNode->FileNameWin32 : selectedNode->FileName;
                if (!PhIsNullOrEmptyString(path))
                    PhShellExploreFile(PhMainWndHandle, PhGetString(path));
            }
            break;
        case PH_APP_MENU_TERMINATE:
            if (selectedNode->NodeType == PhAppNodeTypeGroup)
            {
                PhpTerminateGroupProcesses(selectedNode);
            }
            else if (selectedNode->NodeType == PhAppNodeTypeProcess && selectedNode->ProcessItem)
            {
                PPH_PROCESS_ITEM item = selectedNode->ProcessItem;
                PhReferenceObject(item);
                PhUiTerminateProcesses(PhMainWndHandle, &item, 1);
                PhDereferenceObject(item);
            }
            break;
        case PH_APP_MENU_EXPANDALL:
            PhExpandAllAppGroupNodes(TRUE);
            break;
        case PH_APP_MENU_COLLAPSEALL:
            PhExpandAllAppGroupNodes(FALSE);
            break;
        case PH_APP_MENU_COPY:
            PhCopyAppTreeList();
            break;
        }
    }

    PhDestroyEMenu(menu);
}

// TreeNew callback

static BOOLEAN NTAPI PhpAppTreeNewCallback(
    _In_ HWND WindowHandle,
    _In_ PH_TREENEW_MESSAGE Message,
    _In_opt_ PVOID Parameter1,
    _In_opt_ PVOID Parameter2,
    _In_opt_ PVOID Context
    )
{
    PPH_APP_TREE_NODE node;

    if (PhCmForwardMessage(WindowHandle, Message, Parameter1, Parameter2, &AppTreeListCm))
        return TRUE;

    switch (Message)
    {
    case TreeNewGetChildren:
        {
            PPH_TREENEW_GET_CHILDREN getChildren = Parameter1;

            node = (PPH_APP_TREE_NODE)getChildren->Node;

            if (!node)
            {
                // Root always displays categories in fixed Task Manager order:
                // Apps -> Background processes -> Windows processes
                getChildren->Children = (PPH_TREENEW_NODE *)CategoryNodes;
                getChildren->NumberOfChildren = PhAppCategoryMaximum;
            }
            else if (node->NodeType == PhAppNodeTypeCategory)
            {
                PhpSortAppNodeList(node->Children);
                getChildren->Children = (PPH_TREENEW_NODE *)node->Children->Items;
                getChildren->NumberOfChildren = node->Children->Count;
            }
            else if (node->NodeType == PhAppNodeTypeGroup)
            {
                PhpSortAppNodeList(node->Children);
                getChildren->Children = (PPH_TREENEW_NODE *)node->Children->Items;
                getChildren->NumberOfChildren = node->Children->Count;
            }
        }
        return TRUE;

    case TreeNewIsLeaf:
        {
            PPH_TREENEW_IS_LEAF isLeaf = Parameter1;

            node = (PPH_APP_TREE_NODE)isLeaf->Node;
            if (node->NodeType == PhAppNodeTypeCategory)
                isLeaf->IsLeaf = (node->Children->Count == 0);
            else if (node->NodeType == PhAppNodeTypeGroup)
                isLeaf->IsLeaf = (node->Children->Count == 0);
            else
                isLeaf->IsLeaf = TRUE;
        }
        return TRUE;

    case TreeNewGetCellText:
        {
            PPH_TREENEW_GET_CELL_TEXT getCellText = Parameter1;

            node = (PPH_APP_TREE_NODE)getCellText->Node;

            switch (getCellText->Id)
            {
            case PHAPPLC_NAME:
                if (node->NodeType == PhAppNodeTypeProcess)
                    getCellText->Text = PhGetStringRef(node->ProcessItem->ProcessName);
                else
                    getCellText->Text = PhGetStringRef(node->NameText);
                break;

            case PHAPPLC_COUNT:
                if (node->NodeType == PhAppNodeTypeProcess)
                {
                    if (PH_IS_REAL_PROCESS_ID(node->ProcessId))
                        PhInitializeStringRefLongHint(&getCellText->Text, node->ProcessItem->ProcessIdString);
                }
                else
                {
                    PhMoveReference(&node->CountText, PhFormatUInt64(node->ProcessCount, TRUE));
                    getCellText->Text = PhGetStringRef(node->CountText);
                }
                break;

            case PHAPPLC_PRIVATEWS:
                if (node->PrivateWs != 0)
                {
                    PhMoveReference(&node->PrivateWsText, PhFormatSize(node->PrivateWs, ULONG_MAX));
                    getCellText->Text = PhGetStringRef(node->PrivateWsText);
                }
                break;

            case PHAPPLC_WORKINGSET:
                if (node->WorkingSet != 0)
                {
                    PhMoveReference(&node->WorkingSetText, PhFormatSize(node->WorkingSet, ULONG_MAX));
                    getCellText->Text = PhGetStringRef(node->WorkingSetText);
                }
                break;

            case PHAPPLC_PRIVATEBYTES:
                if (node->PrivateBytes != 0)
                {
                    PhMoveReference(&node->PrivateBytesText, PhFormatSize(node->PrivateBytes, ULONG_MAX));
                    getCellText->Text = PhGetStringRef(node->PrivateBytesText);
                }
                break;

            case PHAPPLC_CPU:
                PhpFormatCpuString(node->CpuUsage, &node->CpuText);
                getCellText->Text = PhGetStringRef(node->CpuText);
                break;

            case PHAPPLC_IOTOTALRATE:
                PhpFormatIoRateString(node->IoTotalRate, &node->IoTotalRateText);
                getCellText->Text = PhGetStringRef(node->IoTotalRateText);
                break;

            case PHAPPLC_GPU:
                PhpFormatGpuString(node->GpuUsage, &node->GpuText);
                getCellText->Text = PhGetStringRef(node->GpuText);
                break;

            case PHAPPLC_GPUDEDICATED:
                if (node->GpuDedicated != 0)
                {
                    PhMoveReference(&node->GpuDedicatedText, PhFormatSize(node->GpuDedicated, ULONG_MAX));
                    getCellText->Text = PhGetStringRef(node->GpuDedicatedText);
                }
                break;

            case PHAPPLC_GPUSHARED:
                if (node->GpuShared != 0)
                {
                    PhMoveReference(&node->GpuSharedText, PhFormatSize(node->GpuShared, ULONG_MAX));
                    getCellText->Text = PhGetStringRef(node->GpuSharedText);
                }
                break;

            case PHAPPLC_USERNAME:
                if (node->NodeType == PhAppNodeTypeProcess)
                    getCellText->Text = PhGetStringRef(node->ProcessItem->UserName);
                else if (node->NodeType == PhAppNodeTypeGroup)
                    getCellText->Text = PhGetStringRef(node->UserName);
                break;

            case PHAPPLC_FILENAME:
                if (node->NodeType == PhAppNodeTypeProcess)
                {
                    if (!PhIsNullOrEmptyString(node->ProcessItem->CommandLine))
                    {
                        PH_STRINGREF cmdRef = PhGetStringRef(node->ProcessItem->CommandLine);
                        // Cap cell text length so huge command lines (e.g. >10k chars) never stall GDI DrawText.
                        if (cmdRef.Length > 512 * sizeof(WCHAR))
                            cmdRef.Length = 512 * sizeof(WCHAR);
                        getCellText->Text = cmdRef;
                    }
                    else
                    {
                        getCellText->Text = PhGetStringRef(node->FileNameWin32);
                    }
                }
                else if (node->NodeType == PhAppNodeTypeGroup)
                {
                    getCellText->Text = PhGetStringRef(node->FileName);
                }
                break;

            default:
                return FALSE;
            }

            getCellText->Flags = TN_CACHE;
        }
        return TRUE;

    case TreeNewGetNodeFont:
        {
            PPH_TREENEW_GET_NODE_FONT getNodeFont = Parameter1;

            node = (PPH_APP_TREE_NODE)getNodeFont->Node;

            if (node->NodeType == PhAppNodeTypeCategory && AppBoldFont)
            {
                getNodeFont->Font = AppBoldFont;
                getNodeFont->Flags = TN_CACHE;
                return TRUE;
            }
        }
        return FALSE;

    case TreeNewGetNodeIcon:
        {
            PPH_TREENEW_GET_NODE_ICON getNodeIcon = Parameter1;

            node = (PPH_APP_TREE_NODE)getNodeIcon->Node;

            if (node->NodeType == PhAppNodeTypeCategory)
            {
                // Out-of-range image list index skips icon rendering while preserving column alignment.
                getNodeIcon->Icon = (HICON)(ULONG_PTR)ULONG_MAX;
                return TRUE;
            }

            if (node->NodeType == PhAppNodeTypeGroup)
                getNodeIcon->Icon = (HICON)node->SmallIconIndex;
            else
                getNodeIcon->Icon = (HICON)node->ProcessItem->SmallIconIndex;
        }
        return TRUE;

    case TreeNewSortChanged:
        {
            PPH_TREENEW_SORT_CHANGED_EVENT sorting = Parameter1;

            AppTreeListSortColumn = sorting->SortColumn;
            AppTreeListSortOrder = sorting->SortOrder;

            TreeNew_NodesStructured(WindowHandle);
        }
        return TRUE;

    case TreeNewLeftDoubleClick:
        {
            PPH_TREENEW_MOUSE_EVENT mouseEvent = Parameter1;

            if (mouseEvent && mouseEvent->Node)
            {
                node = (PPH_APP_TREE_NODE)mouseEvent->Node;

                if (node->NodeType == PhAppNodeTypeProcess && node->ProcessItem)
                {
                    PhMwpShowProcessProperties(node->ProcessItem);
                }
                else
                {
                    node->Node.Expanded = !node->Node.Expanded;
                    TreeNew_NodesStructured(WindowHandle);
                }
            }
        }
        return TRUE;

    case TreeNewContextMenu:
        {
            PhpShowAppContextMenu(Parameter1);
        }
        return TRUE;

    case TreeNewHeaderRightClick:
        {
            PH_TN_COLUMN_MENU_DATA data;

            data.TreeNewHandle = WindowHandle;
            data.MouseEvent = Parameter1;
            data.DefaultSortColumn = PHAPPLC_PRIVATEWS;
            data.DefaultSortOrder = DescendingSortOrder;
            PhInitializeTreeNewColumnMenuEx(&data, PH_TN_COLUMN_MENU_SHOW_RESET_SORT);

            data.Selection = PhShowEMenu(
                data.Menu,
                WindowHandle,
                PH_EMENU_SHOW_LEFTRIGHT,
                PH_ALIGN_LEFT | PH_ALIGN_TOP,
                data.MouseEvent->ScreenLocation.x,
                data.MouseEvent->ScreenLocation.y
                );
            PhHandleTreeNewColumnMenu(&data);
            PhDeleteTreeNewColumnMenu(&data);
        }
        return TRUE;

    case TreeNewKeyDown:
        {
            PPH_TREENEW_KEY_EVENT keyEvent = Parameter1;

            switch (keyEvent->VirtualKey)
            {
            case 'C':
                if (GetKeyState(VK_CONTROL) < 0)
                    PhCopyAppTreeList();
                break;
            case VK_RETURN:
                {
                    PPH_APP_TREE_NODE sel = PhpGetSelectedAppTreeNode();

                    if (sel)
                    {
                        if (sel->NodeType == PhAppNodeTypeProcess && sel->ProcessItem)
                            PhMwpShowProcessProperties(sel->ProcessItem);
                        else
                        {
                            sel->Node.Expanded = !sel->Node.Expanded;
                            TreeNew_NodesStructured(WindowHandle);
                        }
                    }
                }
                break;
            case VK_DELETE:
                {
                    PPH_APP_TREE_NODE sel = PhpGetSelectedAppTreeNode();

                    if (sel)
                    {
                        if (sel->NodeType == PhAppNodeTypeGroup)
                            PhpTerminateGroupProcesses(sel);
                        else if (sel->NodeType == PhAppNodeTypeProcess && sel->ProcessItem)
                        {
                            PPH_PROCESS_ITEM item = sel->ProcessItem;
                            PhReferenceObject(item);
                            PhUiTerminateProcesses(PhMainWndHandle, &item, 1);
                            PhDereferenceObject(item);
                        }
                    }
                }
                break;
            }
        }
        return TRUE;

    case TreeNewIncrementalSearch:
        {
            PPH_TREENEW_SEARCH_EVENT searchEvent = Parameter1;
            ULONG i;

            for (i = 0; i < AppGroupList->Count; i++)
            {
                PPH_APP_TREE_NODE group = AppGroupList->Items[i];

                if (group->DisplayName &&
                    PhStartsWithStringRef(&group->DisplayName->sr, &searchEvent->String, TRUE))
                {
                    CategoryNodes[group->Category]->Node.Expanded = TRUE;
                    TreeNew_FocusMarkSelectNode(WindowHandle, &group->Node);
                    TreeNew_EnsureVisible(WindowHandle, &group->Node);
                    return TRUE;
                }
            }
        }
        return TRUE;

    case TreeNewGetHeaderText:
        {
            PPH_TREENEW_GET_HEADER_TEXT getHeaderText = Parameter1;
            PPH_TREENEW_COLUMN column = getHeaderText->Column;
            SIZE_T returnLength;

            getHeaderText->Flags = TN_CACHE;

            switch (column->Id)
            {
            case PHAPPLC_COUNT:
                {
                    ULONG64 totalProcs = 0;
                    PH_FORMAT format[1];
                    ULONG i;

                    for (i = 0; i < PhAppCategoryMaximum; i++)
                        totalProcs += CategoryNodes[i]->ProcessCount;

                    if (totalProcs == 0)
                        break;

                    PhInitFormatI64UGroupDigits(&format[0], totalProcs);

                    if (PhFormatToBuffer(format, RTL_NUMBER_OF(format), getHeaderText->TextCache, getHeaderText->TextCacheSize, &returnLength))
                    {
                        getHeaderText->Text.Buffer = getHeaderText->TextCache;
                        getHeaderText->Text.Length = returnLength - sizeof(UNICODE_NULL);
                    }
                }
                return TRUE;

            case PHAPPLC_PRIVATEWS:
                {
                    // System-wide physical RAM utilization (matches Task Manager Memory header)
                    ULONG64 totalPages = PhSystemBasicInformation.NumberOfPhysicalPages;
                    ULONG64 availPages = PhPerfInformation.AvailablePages;
                    ULONG64 usedPages = (totalPages > availPages) ? (totalPages - availPages) : 0;
                    ULONG64 usedBytes = UInt32x32To64((ULONG)usedPages, PAGE_SIZE);
                    FLOAT percent = totalPages ? ((FLOAT)usedPages * 100.0f / (FLOAT)totalPages) : 0.0f;
                    PH_FORMAT format[4];

                    if (totalPages == 0)
                        break;

                    PhInitFormatF(&format[0], percent, 0);
                    PhInitFormatS(&format[1], L"% (");
                    PhInitFormatSize(&format[2], usedBytes);
                    PhInitFormatC(&format[3], L')');

                    if (PhFormatToBuffer(format, RTL_NUMBER_OF(format), getHeaderText->TextCache, getHeaderText->TextCacheSize, &returnLength))
                    {
                        getHeaderText->Text.Buffer = getHeaderText->TextCache;
                        getHeaderText->Text.Length = returnLength - sizeof(UNICODE_NULL);
                    }
                }
                return TRUE;

            case PHAPPLC_WORKINGSET:
                {
                    // System-wide physical RAM used / total installed RAM
                    ULONG64 totalPages = PhSystemBasicInformation.NumberOfPhysicalPages;
                    ULONG64 availPages = PhPerfInformation.AvailablePages;
                    ULONG64 usedPages = (totalPages > availPages) ? (totalPages - availPages) : 0;
                    ULONG64 usedBytes = UInt32x32To64((ULONG)usedPages, PAGE_SIZE);
                    ULONG64 totalBytes = UInt32x32To64((ULONG)totalPages, PAGE_SIZE);
                    PH_FORMAT format[3];

                    if (totalPages == 0)
                        break;

                    PhInitFormatSize(&format[0], usedBytes);
                    PhInitFormatS(&format[1], L" / ");
                    PhInitFormatSize(&format[2], totalBytes);

                    if (PhFormatToBuffer(format, RTL_NUMBER_OF(format), getHeaderText->TextCache, getHeaderText->TextCacheSize, &returnLength))
                    {
                        getHeaderText->Text.Buffer = getHeaderText->TextCache;
                        getHeaderText->Text.Length = returnLength - sizeof(UNICODE_NULL);
                    }
                }
                return TRUE;

            case PHAPPLC_PRIVATEBYTES:
                {
                    // System-wide commit charge / commit limit
                    ULONG64 commitUsed = UInt32x32To64(PhPerfInformation.CommittedPages, PAGE_SIZE);
                    ULONG64 commitLimit = UInt32x32To64(PhPerfInformation.CommitLimit, PAGE_SIZE);
                    PH_FORMAT format[3];

                    if (commitLimit == 0)
                        break;

                    PhInitFormatSize(&format[0], commitUsed);
                    PhInitFormatS(&format[1], L" / ");
                    PhInitFormatSize(&format[2], commitLimit);

                    if (PhFormatToBuffer(format, RTL_NUMBER_OF(format), getHeaderText->TextCache, getHeaderText->TextCacheSize, &returnLength))
                    {
                        getHeaderText->Text.Buffer = getHeaderText->TextCache;
                        getHeaderText->Text.Length = returnLength - sizeof(UNICODE_NULL);
                    }
                }
                return TRUE;

            case PHAPPLC_CPU:
                {
                    // System-wide CPU usage (matches Task Manager CPU header)
                    FLOAT cpuPercent = (PhCpuKernelUsage + PhCpuUserUsage) * 100.0f;
                    PH_FORMAT format[2];

                    if (cpuPercent < 0.0f)
                        cpuPercent = 0.0f;
                    else if (cpuPercent > 100.0f)
                        cpuPercent = 100.0f;

                    PhInitFormatF(&format[0], cpuPercent, 1);
                    PhInitFormatC(&format[1], L'%');

                    if (PhFormatToBuffer(format, RTL_NUMBER_OF(format), getHeaderText->TextCache, getHeaderText->TextCacheSize, &returnLength))
                    {
                        getHeaderText->Text.Buffer = getHeaderText->TextCache;
                        getHeaderText->Text.Length = returnLength - sizeof(UNICODE_NULL);
                    }
                }
                return TRUE;

            case PHAPPLC_IOTOTALRATE:
                {
                    ULONG64 totalIo = 0;
                    PH_FORMAT format[2];
                    ULONG i;

                    for (i = 0; i < PhAppCategoryMaximum; i++)
                        totalIo += CategoryNodes[i]->IoTotalRate;

                    if (totalIo == 0)
                        break;

                    PhInitFormatSize(&format[0], totalIo);
                    PhInitFormatS(&format[1], L"/s");

                    if (PhFormatToBuffer(format, RTL_NUMBER_OF(format), getHeaderText->TextCache, getHeaderText->TextCacheSize, &returnLength))
                    {
                        getHeaderText->Text.Buffer = getHeaderText->TextCache;
                        getHeaderText->Text.Length = returnLength - sizeof(UNICODE_NULL);
                    }
                }
                return TRUE;

            case PHAPPLC_GPU:
                {
                    // System-wide GPU utilization (busiest engine, as in Task Manager)
                    PH_PLUGIN_PROCESS_GPU_STATISTICS gpuStatistics;
                    FLOAT gpuPercent;
                    PH_FORMAT format[2];

                    if (!PhpQueryGpuStatistics(NULL, &gpuStatistics))
                        break;

                    gpuPercent = gpuStatistics.Utilization * 100.0f;

                    if (gpuPercent < 0.0f)
                        gpuPercent = 0.0f;
                    else if (gpuPercent > 100.0f)
                        gpuPercent = 100.0f;

                    PhInitFormatF(&format[0], gpuPercent, 1);
                    PhInitFormatC(&format[1], L'%');

                    if (PhFormatToBuffer(format, RTL_NUMBER_OF(format), getHeaderText->TextCache, getHeaderText->TextCacheSize, &returnLength))
                    {
                        getHeaderText->Text.Buffer = getHeaderText->TextCache;
                        getHeaderText->Text.Length = returnLength - sizeof(UNICODE_NULL);
                    }
                }
                return TRUE;

            case PHAPPLC_GPUDEDICATED:
            case PHAPPLC_GPUSHARED:
                {
                    // System-wide dedicated (VRAM) / shared GPU memory: in use / limit
                    PH_PLUGIN_PROCESS_GPU_STATISTICS gpuStatistics;
                    ULONG64 used;
                    ULONG64 limit;
                    PH_FORMAT format[3];

                    if (!PhpQueryGpuStatistics(NULL, &gpuStatistics))
                        break;

                    if (column->Id == PHAPPLC_GPUDEDICATED)
                    {
                        used = gpuStatistics.DedicatedUsage;
                        limit = gpuStatistics.DedicatedLimit;
                    }
                    else
                    {
                        used = gpuStatistics.SharedUsage;
                        limit = gpuStatistics.SharedLimit;
                    }

                    if (limit == 0)
                        break;

                    PhInitFormatSize(&format[0], used);
                    PhInitFormatS(&format[1], L" / ");
                    PhInitFormatSize(&format[2], limit);

                    if (PhFormatToBuffer(format, RTL_NUMBER_OF(format), getHeaderText->TextCache, getHeaderText->TextCacheSize, &returnLength))
                    {
                        getHeaderText->Text.Buffer = getHeaderText->TextCache;
                        getHeaderText->Text.Length = returnLength - sizeof(UNICODE_NULL);
                    }
                }
                return TRUE;
            }
        }
        return FALSE;
    }

    return FALSE;
}

// Main tab page callback

static VOID PhpUpdateBoldFont(
    _In_opt_ HFONT BaseFont
    )
{
    LOGFONT logFont;

    if (AppBoldFont)
    {
        DeleteFont(AppBoldFont);
        AppBoldFont = NULL;
    }

    if (BaseFont && GetObject(BaseFont, sizeof(LOGFONT), &logFont))
    {
        logFont.lfWeight = FW_BOLD;
        AppBoldFont = CreateFontIndirect(&logFont);
    }
}

_Function_class_(PH_MAIN_TAB_PAGE_CALLBACK)
BOOLEAN PhMwpAppsPageCallback(
    _In_ PPH_MAIN_TAB_PAGE Page,
    _In_ PH_MAIN_TAB_PAGE_MESSAGE Message,
    _In_opt_ PVOID Parameter1,
    _In_opt_ PVOID Parameter2
    )
{
    switch (Message)
    {
    case MainTabPageCreate:
        {
            PhMwpAppsPage = Page;
        }
        break;

    case MainTabPageDestroy:
        {
            if (AppBoldFont)
            {
                DeleteFont(AppBoldFont);
                AppBoldFont = NULL;
            }
        }
        break;

    case MainTabPageCreateWindow:
        {
            if (Parameter1)
                *(HWND *)Parameter1 = PhMwpAppTreeNewHandle;
        }
        return TRUE;

    case MainTabPageSelected:
        {
            BOOLEAN selected = (BOOLEAN)PtrToUlong(Parameter1);

            if (selected)
            {
                if (!AppTreeListLoaded)
                {
                    AppTreeListLoaded = TRUE;
                    PhLoadSettingsAppTreeList();
                }

                PhUpdateAppTreeList();
            }
        }
        break;

    case MainTabPageInitializeSectionMenuItems:
        {
            PPH_MAIN_TAB_PAGE_MENU_INFORMATION menuInfo = Parameter1;
            PPH_EMENU menu;

            menu = PhCreateEMenuItem(0, 0, L"Apps", NULL, NULL);
            PhInsertEMenuItem(menuInfo->Menu, menu, menuInfo->StartIndex);

            PhInsertEMenuItem(menu, PhCreateEMenuItem(0, ID_VIEW_COLLAPSEALL, L"&Collapse all groups", NULL, NULL), ULONG_MAX);
            PhInsertEMenuItem(menu, PhCreateEMenuItem(0, ID_VIEW_EXPANDALL, L"&Expand all groups", NULL, NULL), ULONG_MAX);
        }
        return TRUE;

    case MainTabPageLoadSettings:
        {
            // Deferred to first tab selection via MainTabPageSelected (matches Services/Network tabs).
        }
        return TRUE;

    case MainTabPageSaveSettings:
        {
            if (AppTreeListLoaded)
                PhSaveSettingsAppTreeList();
        }
        return TRUE;

    case MainTabPageExportContent:
        {
            PPH_MAIN_TAB_PAGE_EXPORT_CONTENT exportContent = Parameter1;

            PhWriteAppTreeList(exportContent->FileStream, exportContent->Mode);
        }
        return TRUE;

    case MainTabPageFontChanged:
        {
            HFONT font = (HFONT)Parameter1;

            PhpUpdateBoldFont(font);
            if (PhMwpAppTreeNewHandle)
                SetWindowFont(PhMwpAppTreeNewHandle, font, TRUE);
        }
        break;
    }

    return FALSE;
}
