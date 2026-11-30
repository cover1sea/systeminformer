/*
 * Copyright (c) 2022 Winsider Seminars & Solutions, Inc.  All rights reserved.
 *
 * This file is part of System Informer.
 *
 * Task Manager-style grouped Applications tab (Apps / Background processes / Windows processes)
 * with live aggregated physical RAM (Private WS, Working set), Private bytes, CPU, I/O, GPU and VRAM.
 */

#ifndef PH_APPTAB_H
#define PH_APPTAB_H

#include <phuisup.h>

// Columns
#define PHAPPLC_NAME         0
#define PHAPPLC_COUNT        1
#define PHAPPLC_PRIVATEWS    2
#define PHAPPLC_WORKINGSET   3
#define PHAPPLC_PRIVATEBYTES 4
#define PHAPPLC_CPU          5
#define PHAPPLC_IOTOTALRATE  6
#define PHAPPLC_USERNAME     7
#define PHAPPLC_FILENAME     8
#define PHAPPLC_GPU          9
#define PHAPPLC_GPUDEDICATED 10
#define PHAPPLC_GPUSHARED    11
#define PHAPPLC_MAXIMUM      12

typedef enum _PH_APP_NODE_TYPE
{
    PhAppNodeTypeCategory = 0,
    PhAppNodeTypeGroup = 1,
    PhAppNodeTypeProcess = 2
} PH_APP_NODE_TYPE;

typedef enum _PH_APP_CATEGORY
{
    PhAppCategoryApps = 0,
    PhAppCategoryBackground = 1,
    PhAppCategoryWindows = 2,
    PhAppCategoryMaximum = 3
} PH_APP_CATEGORY;

typedef struct _PH_APP_TREE_NODE
{
    PH_TREENEW_NODE Node;
    PH_APP_NODE_TYPE NodeType;

    // Category node fields
    PH_APP_CATEGORY Category;

    // Group node fields
    PPH_STRING GroupKey;
    PPH_STRING DisplayName;
    PPH_STRING FileName;
    PPH_STRING UserName;
    ULONG_PTR SmallIconIndex;
    ULONG ProcessCount;
    BOOLEAN SeenThisTick;

    // Process node fields
    struct _PH_APP_TREE_NODE *Parent;
    PPH_PROCESS_ITEM ProcessItem;
    HANDLE ProcessId;
    PPH_STRING FileNameWin32;

    // Children list (used by Category and Group nodes)
    PPH_LIST Children;

    // Aggregated or per-process metrics
    ULONGLONG PrivateWs;
    SIZE_T WorkingSet;
    SIZE_T PrivateBytes;
    FLOAT CpuUsage;
    ULONG64 IoTotalRate;
    FLOAT GpuUsage;
    ULONG64 GpuDedicated;
    ULONG64 GpuShared;

    // Cached display strings
    PPH_STRING NameText;
    PPH_STRING CountText;
    PPH_STRING PrivateWsText;
    PPH_STRING WorkingSetText;
    PPH_STRING PrivateBytesText;
    PPH_STRING CpuText;
    PPH_STRING IoTotalRateText;
    PPH_STRING GpuText;
    PPH_STRING GpuDedicatedText;
    PPH_STRING GpuSharedText;

    PH_STRINGREF TextCache[PHAPPLC_MAXIMUM];
} PH_APP_TREE_NODE, *PPH_APP_TREE_NODE;

VOID PhAppTreeListInitialization(
    VOID
    );

VOID PhInitializeAppTreeList(
    _In_ HWND WindowHandle
    );

VOID PhLoadSettingsAppTreeList(
    VOID
    );

VOID PhSaveSettingsAppTreeList(
    VOID
    );

VOID PhReloadSettingsAppTreeList(
    VOID
    );

PPH_TN_FILTER_SUPPORT PhGetFilterSupportAppTreeList(
    VOID
    );

VOID PhUpdateAppTreeList(
    VOID
    );

VOID PhExpandAllAppGroupNodes(
    _In_ BOOLEAN Expand
    );

VOID PhCopyAppTreeList(
    VOID
    );

VOID PhWriteAppTreeList(
    _Inout_ PPH_FILE_STREAM FileStream,
    _In_ ULONG Mode
    );

VOID PhOnAppsProcessesUpdated(
    VOID
    );

#endif
