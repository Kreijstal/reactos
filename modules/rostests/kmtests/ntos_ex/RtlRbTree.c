/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Kernel-Mode Test Suite RtlRbInsertNodeEx/RtlRbRemoveNode test
 */

#include <kmt_test.h>

#define NDEBUG
#include <debug.h>

/* RTL_BALANCED_NODE and RTL_RB_TREE as Windows 8 lays them out; the SDK
   only has them for NT 6.2+ targets. Red is bit 0 of ParentValue. */
typedef struct _KMT_RB_NODE
{
    struct _KMT_RB_NODE *Children[2];
    ULONG_PTR ParentValue;
} KMT_RB_NODE, *PKMT_RB_NODE;

typedef struct _KMT_RB_TREE
{
    PKMT_RB_NODE Root;
    PKMT_RB_NODE Min;
} KMT_RB_TREE, *PKMT_RB_TREE;

#define RB_LEFT(n) ((n)->Children[0])
#define RB_RIGHT(n) ((n)->Children[1])
#define RB_RED(n) ((BOOLEAN)((n)->ParentValue & 1))

typedef VOID (NTAPI *PFN_RTL_RB_INSERT_NODE_EX)(PKMT_RB_TREE, PKMT_RB_NODE, BOOLEAN, PKMT_RB_NODE);
typedef VOID (NTAPI *PFN_RTL_RB_REMOVE_NODE)(PKMT_RB_TREE, PKMT_RB_NODE);

static PFN_RTL_RB_INSERT_NODE_EX pRtlRbInsertNodeEx;
static PFN_RTL_RB_REMOVE_NODE pRtlRbRemoveNode;

#define NODE_COUNT 200

typedef struct _TEST_NODE
{
    KMT_RB_NODE Node;
    ULONG Key;
    BOOLEAN InTree;
} TEST_NODE, *PTEST_NODE;

static TEST_NODE Nodes[NODE_COUNT];

#define KEY(n) (CONTAINING_RECORD((n), TEST_NODE, Node)->Key)
#define PARENT(n) ((PKMT_RB_NODE)((n)->ParentValue & ~(ULONG_PTR)3))

static
VOID
Insert(
    _Inout_ PKMT_RB_TREE Tree,
    _Inout_ PTEST_NODE New)
{
    PKMT_RB_NODE Parent = NULL, Cursor = Tree->Root;
    BOOLEAN Right = FALSE;

    while (Cursor != NULL)
    {
        Parent = Cursor;
        Right = (New->Key > KEY(Cursor));
        Cursor = Cursor->Children[Right];
    }
    pRtlRbInsertNodeEx(Tree, Parent, Right, &New->Node);
    New->InTree = TRUE;
}

/* Returns the black height, or -1 when a red-black property is broken */
static
LONG
Check(
    _In_opt_ PKMT_RB_NODE Node,
    _In_opt_ PKMT_RB_NODE Parent,
    _Inout_ PULONG Count,
    _Inout_ PULONG Last)
{
    LONG Left, Right;

    if (Node == NULL)
        return 1;
    if (PARENT(Node) != Parent)
        return -1;
    if (RB_RED(Node) && ((RB_LEFT(Node) && RB_RED(RB_LEFT(Node))) || (RB_RIGHT(Node) && RB_RED(RB_RIGHT(Node)))))
        return -1;

    Left = Check(RB_LEFT(Node), Node, Count, Last);
    if (Left < 0)
        return -1;
    /* In-order walk: keys strictly increase */
    if ((*Count != 0) && (KEY(Node) <= *Last))
        return -1;
    *Last = KEY(Node);
    (*Count)++;
    Right = Check(RB_RIGHT(Node), Node, Count, Last);
    if (Right < 0 || Right != Left)
        return -1;
    return Left + (RB_RED(Node) ? 0 : 1);
}

static
VOID
Validate(
    _In_ PKMT_RB_TREE Tree,
    _In_ ULONG Expected)
{
    PKMT_RB_NODE Min;
    ULONG Count = 0, Last = 0;
    LONG Height;

    Height = Check(Tree->Root, NULL, &Count, &Last);
    ok(Height > 0, "red-black properties broken\n");
    ok_eq_ulong(Count, Expected);
    if (Tree->Root != NULL)
        ok_bool_false(RB_RED(Tree->Root), "root is red");

    for (Min = Tree->Root; Min != NULL && RB_LEFT(Min) != NULL; Min = RB_LEFT(Min))
        ;
    ok_eq_pointer(Tree->Min, Min);
}

START_TEST(RtlRbTree)
{
    KMT_RB_TREE Tree = { NULL, NULL };
    ULONG Index, Remaining;

    pRtlRbInsertNodeEx = (PFN_RTL_RB_INSERT_NODE_EX)KmtGetSystemRoutineAddress(L"RtlRbInsertNodeEx");
    pRtlRbRemoveNode = (PFN_RTL_RB_REMOVE_NODE)KmtGetSystemRoutineAddress(L"RtlRbRemoveNode");

    if (GetNTVersion() < _WIN32_WINNT_WIN8)
    {
        ok(pRtlRbInsertNodeEx == NULL, "RtlRbInsertNodeEx is exported before Windows 8\n");
        return;
    }
    ok(pRtlRbInsertNodeEx != NULL, "RtlRbInsertNodeEx is not exported\n");
    ok(pRtlRbRemoveNode != NULL, "RtlRbRemoveNode is not exported\n");
    if (!pRtlRbInsertNodeEx || !pRtlRbRemoveNode)
        return;

    /* Keys in a scrambled order: 37 is coprime with NODE_COUNT */
    for (Index = 0; Index < NODE_COUNT; Index++)
    {
        Nodes[Index].Key = (Index * 37) % NODE_COUNT;
        Nodes[Index].InTree = FALSE;
        Insert(&Tree, &Nodes[Index]);
    }
    Validate(&Tree, NODE_COUNT);
    ok_eq_ulong(KEY(Tree.Min), 0UL);

    /* Remove every third node, the minimum among them */
    Remaining = NODE_COUNT;
    for (Index = 0; Index < NODE_COUNT; Index++)
    {
        if (Nodes[Index].Key % 3 == 0)
        {
            pRtlRbRemoveNode(&Tree, &Nodes[Index].Node);
            Nodes[Index].InTree = FALSE;
            Remaining--;
        }
    }
    Validate(&Tree, Remaining);
    ok_eq_ulong(KEY(Tree.Min), 1UL);

    /* Then the rest, smallest first */
    while (Tree.Root != NULL)
    {
        pRtlRbRemoveNode(&Tree, Tree.Min);
        Remaining--;
        Validate(&Tree, Remaining);
    }
    ok_eq_ulong(Remaining, 0UL);
    ok_eq_pointer(Tree.Min, NULL);
}
