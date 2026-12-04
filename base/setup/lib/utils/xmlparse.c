/*
 * PROJECT:     ReactOS Setup Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Minimal XML DOM parser for answer files
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

/* INCLUDES *****************************************************************/

#define WIN32_NO_STATUS
#include <windef.h>
#include <winnt.h>

#define NTOS_MODE_USER
#include <ndk/rtlfuncs.h>

#include "xmlparse.h"

#define NDEBUG
#include <debug.h>

/* FUNCTIONS ****************************************************************/

static PVOID
XmlAlloc(
    _In_ SIZE_T Size)
{
    return RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, Size);
}

static VOID
XmlFree(
    _In_opt_ PVOID Pointer)
{
    if (Pointer)
        RtlFreeHeap(RtlGetProcessHeap(), 0, Pointer);
}

static BOOLEAN
XmlIsSpace(
    _In_ WCHAR Char)
{
    return (Char == L' ' || Char == L'\t' || Char == L'\r' || Char == L'\n');
}

static BOOLEAN
XmlIsNameChar(
    _In_ WCHAR Char)
{
    return !XmlIsSpace(Char) && Char != L'<' && Char != L'>' && Char != L'/' &&
           Char != L'=' && Char != L'"' && Char != L'\'' && Char != L'&' &&
           Char != UNICODE_NULL;
}

/*
 * Convert the raw document to a NUL-terminated UTF-16 string.
 * A byte order mark selects UTF-16LE, UTF-16BE or UTF-8; without one, a
 * document starting with "<" encoded on two bytes is UTF-16, and anything
 * else is decoded as UTF-8 (which covers ASCII).
 */
static NTSTATUS
XmlDecodeInput(
    _In_reads_bytes_(Size) const UCHAR* Bytes,
    _In_ SIZE_T Size,
    _Out_ PWSTR* Text,
    _Out_ PSIZE_T Length)
{
    PWSTR Out;
    SIZE_T i, n = 0;
    BOOLEAN Utf16 = FALSE, BigEndian = FALSE;

    if (Size >= 2 && Bytes[0] == 0xFF && Bytes[1] == 0xFE)
    {
        Utf16 = TRUE;
        Bytes += 2; Size -= 2;
    }
    else if (Size >= 2 && Bytes[0] == 0xFE && Bytes[1] == 0xFF)
    {
        Utf16 = TRUE; BigEndian = TRUE;
        Bytes += 2; Size -= 2;
    }
    else if (Size >= 3 && Bytes[0] == 0xEF && Bytes[1] == 0xBB && Bytes[2] == 0xBF)
    {
        Bytes += 3; Size -= 3;
    }
    else if (Size >= 2 && Bytes[0] == '<' && Bytes[1] == 0)
    {
        Utf16 = TRUE;
    }
    else if (Size >= 2 && Bytes[0] == 0 && Bytes[1] == '<')
    {
        Utf16 = TRUE; BigEndian = TRUE;
    }

    /* A UTF-8 byte never yields more than one UTF-16 code unit */
    Out = XmlAlloc((Size + 1) * sizeof(WCHAR));
    if (!Out)
        return STATUS_NO_MEMORY;

    if (Utf16)
    {
        for (i = 0; i + 1 < Size; i += 2)
        {
            Out[n++] = BigEndian ? (WCHAR)((Bytes[i] << 8) | Bytes[i + 1])
                                 : (WCHAR)((Bytes[i + 1] << 8) | Bytes[i]);
        }
    }
    else
    {
        for (i = 0; i < Size;)
        {
            UCHAR c = Bytes[i];
            ULONG CodePoint, Min;
            SIZE_T Extra, k;

            if (c < 0x80)
            {
                Out[n++] = c;
                i++;
                continue;
            }
            else if ((c & 0xE0) == 0xC0)
            {
                CodePoint = c & 0x1F; Extra = 1; Min = 0x80;
            }
            else if ((c & 0xF0) == 0xE0)
            {
                CodePoint = c & 0x0F; Extra = 2; Min = 0x800;
            }
            else if ((c & 0xF8) == 0xF0)
            {
                CodePoint = c & 0x07; Extra = 3; Min = 0x10000;
            }
            else
            {
                /* Stray continuation or invalid lead byte */
                Out[n++] = 0xFFFD;
                i++;
                continue;
            }

            if (i + Extra >= Size)
            {
                /* Truncated sequence at the end of the buffer */
                Out[n++] = 0xFFFD;
                break;
            }

            for (k = 1; k <= Extra; k++)
            {
                if ((Bytes[i + k] & 0xC0) != 0x80)
                    break;
                CodePoint = (CodePoint << 6) | (Bytes[i + k] & 0x3F);
            }
            if (k <= Extra || CodePoint < Min || CodePoint > 0x10FFFF ||
                (CodePoint >= 0xD800 && CodePoint <= 0xDFFF))
            {
                Out[n++] = 0xFFFD;
                i += k;
                continue;
            }
            i += Extra + 1;

            if (CodePoint >= 0x10000)
            {
                CodePoint -= 0x10000;
                Out[n++] = (WCHAR)(0xD800 + (CodePoint >> 10));
                Out[n++] = (WCHAR)(0xDC00 + (CodePoint & 0x3FF));
            }
            else
            {
                Out[n++] = (WCHAR)CodePoint;
            }
        }
    }

    Out[n] = UNICODE_NULL;
    *Text = Out;
    *Length = n;
    return STATUS_SUCCESS;
}

/*
 * Decode the entity or character reference starting at *Pos (pointing to
 * the '&'). On success, store up to two UTF-16 code units in Out, set
 * *Count to their number and advance *Pos past the ';'.
 */
static BOOLEAN
XmlDecodeReference(
    _Inout_ PCWSTR* Pos,
    _In_ PCWSTR End,
    _Out_writes_(2) PWCHAR Out,
    _Out_ PULONG Count)
{
    PCWSTR p = *Pos + 1;
    PCWSTR Semi;
    SIZE_T Len;

    for (Semi = p; Semi < End && *Semi != L';' && (Semi - p) < 12; Semi++);
    if (Semi >= End || *Semi != L';')
        return FALSE;
    Len = Semi - p;

    if (Len >= 2 && p[0] == L'#')
    {
        ULONG CodePoint = 0;
        SIZE_T i = 1;
        BOOLEAN Hex = (p[1] == L'x');

        if (Hex)
            i++;
        if (i >= Len)
            return FALSE;
        for (; i < Len; i++)
        {
            WCHAR c = p[i];
            ULONG Digit;

            if (c >= L'0' && c <= L'9')
                Digit = c - L'0';
            else if (Hex && c >= L'a' && c <= L'f')
                Digit = c - L'a' + 10;
            else if (Hex && c >= L'A' && c <= L'F')
                Digit = c - L'A' + 10;
            else
                return FALSE;

            CodePoint = CodePoint * (Hex ? 16 : 10) + Digit;
            if (CodePoint > 0x10FFFF)
                return FALSE;
        }
        if (CodePoint == 0 || (CodePoint >= 0xD800 && CodePoint <= 0xDFFF))
            return FALSE;

        if (CodePoint >= 0x10000)
        {
            CodePoint -= 0x10000;
            Out[0] = (WCHAR)(0xD800 + (CodePoint >> 10));
            Out[1] = (WCHAR)(0xDC00 + (CodePoint & 0x3FF));
            *Count = 2;
        }
        else
        {
            Out[0] = (WCHAR)CodePoint;
            *Count = 1;
        }
    }
    else if (Len == 2 && p[0] == L'l' && p[1] == L't')
    {
        Out[0] = L'<'; *Count = 1;
    }
    else if (Len == 2 && p[0] == L'g' && p[1] == L't')
    {
        Out[0] = L'>'; *Count = 1;
    }
    else if (Len == 3 && p[0] == L'a' && p[1] == L'm' && p[2] == L'p')
    {
        Out[0] = L'&'; *Count = 1;
    }
    else if (Len == 4 && p[0] == L'q' && p[1] == L'u' && p[2] == L'o' && p[3] == L't')
    {
        Out[0] = L'"'; *Count = 1;
    }
    else if (Len == 4 && p[0] == L'a' && p[1] == L'p' && p[2] == L'o' && p[3] == L's')
    {
        Out[0] = L'\''; *Count = 1;
    }
    else
    {
        return FALSE;
    }

    *Pos = Semi + 1;
    return TRUE;
}

static NTSTATUS
XmlAppendText(
    _Inout_ PXML_NODE Node,
    _In_reads_(Length) PCWCH Text,
    _In_ SIZE_T Length)
{
    if (Length == 0)
        return STATUS_SUCCESS;

    if (Node->TextLength + Length + 1 > Node->TextMax)
    {
        SIZE_T NewMax = max(Node->TextMax * 2, Node->TextLength + Length + 1);
        PWSTR NewText = XmlAlloc(NewMax * sizeof(WCHAR));
        if (!NewText)
            return STATUS_NO_MEMORY;
        if (Node->Text)
        {
            RtlCopyMemory(NewText, Node->Text, Node->TextLength * sizeof(WCHAR));
            XmlFree(Node->Text);
        }
        Node->Text = NewText;
        Node->TextMax = NewMax;
    }

    RtlCopyMemory(Node->Text + Node->TextLength, Text, Length * sizeof(WCHAR));
    Node->TextLength += Length;
    Node->Text[Node->TextLength] = UNICODE_NULL;
    return STATUS_SUCCESS;
}

/* Append character data, decoding references; stops at '<' */
static NTSTATUS
XmlParseCharData(
    _Inout_ PCWSTR* Pos,
    _In_ PCWSTR End,
    _In_opt_ PXML_NODE Node)
{
    PCWSTR p = *Pos, Run = *Pos;
    NTSTATUS Status;

    while (p < End && *p != L'<')
    {
        if (*p == L'&')
        {
            WCHAR Decoded[2];
            ULONG Count;

            if (!Node)
                return STATUS_INVALID_PARAMETER;
            Status = XmlAppendText(Node, Run, p - Run);
            if (!NT_SUCCESS(Status))
                return Status;
            if (!XmlDecodeReference(&p, End, Decoded, &Count))
                return STATUS_INVALID_PARAMETER;
            Status = XmlAppendText(Node, Decoded, Count);
            if (!NT_SUCCESS(Status))
                return Status;
            Run = p;
            continue;
        }

        /* Outside of the document element, only white space is allowed */
        if (!Node && !XmlIsSpace(*p))
            return STATUS_INVALID_PARAMETER;
        p++;
    }

    if (Node)
    {
        Status = XmlAppendText(Node, Run, p - Run);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    *Pos = p;
    return STATUS_SUCCESS;
}

static PCWSTR
XmlFind(
    _In_ PCWSTR Pos,
    _In_ PCWSTR End,
    _In_ PCWSTR Token)
{
    SIZE_T Len = wcslen(Token);

    for (; Pos + Len <= End; Pos++)
    {
        if (RtlCompareMemory(Pos, Token, Len * sizeof(WCHAR)) == Len * sizeof(WCHAR))
            return Pos;
    }
    return NULL;
}

static BOOLEAN
XmlStartsWith(
    _In_ PCWSTR Pos,
    _In_ PCWSTR End,
    _In_ PCWSTR Token)
{
    SIZE_T Len = wcslen(Token);
    return (Pos + Len <= End) &&
           (RtlCompareMemory(Pos, Token, Len * sizeof(WCHAR)) == Len * sizeof(WCHAR));
}

static PWSTR
XmlParseName(
    _Inout_ PCWSTR* Pos,
    _In_ PCWSTR End,
    _Out_ PCWSTR* LocalName)
{
    PCWSTR Start = *Pos, p = *Pos;
    PWSTR Name;
    SIZE_T Len, i;

    while (p < End && XmlIsNameChar(*p))
        p++;
    Len = p - Start;
    if (Len == 0)
        return NULL;

    Name = XmlAlloc((Len + 1) * sizeof(WCHAR));
    if (!Name)
        return NULL;
    RtlCopyMemory(Name, Start, Len * sizeof(WCHAR));
    Name[Len] = UNICODE_NULL;

    *LocalName = Name;
    for (i = 0; i < Len; i++)
    {
        if (Name[i] == L':')
            *LocalName = &Name[i + 1];
    }

    *Pos = p;
    return Name;
}

static VOID
XmlSkipSpace(
    _Inout_ PCWSTR* Pos,
    _In_ PCWSTR End)
{
    while (*Pos < End && XmlIsSpace(**Pos))
        (*Pos)++;
}

static PWSTR
XmlParseAttributeValue(
    _Inout_ PCWSTR* Pos,
    _In_ PCWSTR End)
{
    PCWSTR p = *Pos;
    WCHAR Quote;
    PWSTR Value;
    SIZE_T n = 0;

    if (p >= End || (*p != L'"' && *p != L'\''))
        return NULL;
    Quote = *p++;

    /* The decoded value is never longer than the raw one */
    Value = XmlAlloc((End - p + 1) * sizeof(WCHAR));
    if (!Value)
        return NULL;

    while (p < End && *p != Quote)
    {
        if (*p == L'<')
            goto Fail;
        if (*p == L'&')
        {
            WCHAR Decoded[2];
            ULONG Count, k;

            if (!XmlDecodeReference(&p, End, Decoded, &Count))
                goto Fail;
            for (k = 0; k < Count; k++)
                Value[n++] = Decoded[k];
            continue;
        }
        Value[n++] = *p++;
    }
    if (p >= End)
        goto Fail;

    Value[n] = UNICODE_NULL;
    *Pos = p + 1;
    return Value;

Fail:
    XmlFree(Value);
    return NULL;
}

static VOID
XmlFreeNode(
    _In_ PXML_NODE Node)
{
    PXML_ATTRIBUTE Attribute, NextAttribute;

    for (Attribute = Node->Attributes; Attribute; Attribute = NextAttribute)
    {
        NextAttribute = Attribute->Next;
        XmlFree(Attribute->Name);
        XmlFree(Attribute->Value);
        XmlFree(Attribute);
    }
    XmlFree(Node->Name);
    XmlFree(Node->Text);
    XmlFree(Node);
}

VOID
XmlFreeDocument(
    _In_opt_ PXML_NODE Root)
{
    PXML_NODE Node = Root, Parent;

    /* Iterative post-order traversal, so deep documents can't overflow the stack */
    while (Node)
    {
        if (Node->FirstChild)
        {
            PXML_NODE Child = Node->FirstChild;
            Node->FirstChild = Child->Next;
            Node = Child;
            continue;
        }

        Parent = (Node == Root) ? NULL : Node->Parent;
        XmlFreeNode(Node);
        Node = Parent;
    }
}

static NTSTATUS
XmlFinalizeText(
    _In_ PXML_NODE Root)
{
    PXML_NODE Node = Root;

    /* Pre-order traversal; trim the text of every element */
    while (Node)
    {
        if (!Node->Text)
        {
            Node->Text = XmlAlloc(sizeof(WCHAR));
            if (!Node->Text)
                return STATUS_NO_MEMORY;
            Node->TextMax = 1;
        }
        else
        {
            SIZE_T Start = 0, Len = Node->TextLength;

            while (Start < Len && XmlIsSpace(Node->Text[Start]))
                Start++;
            while (Len > Start && XmlIsSpace(Node->Text[Len - 1]))
                Len--;
            Len -= Start;
            RtlMoveMemory(Node->Text, Node->Text + Start, Len * sizeof(WCHAR));
            Node->Text[Len] = UNICODE_NULL;
            Node->TextLength = Len;
        }

        if (Node->FirstChild)
        {
            Node = Node->FirstChild;
            continue;
        }
        while (Node && Node != Root && !Node->Next)
            Node = Node->Parent;
        if (!Node || Node == Root)
            break;
        Node = Node->Next;
    }

    return STATUS_SUCCESS;
}

NTSTATUS
XmlParseDocument(
    _In_reads_bytes_(Size) const VOID* Buffer,
    _In_ SIZE_T Size,
    _Out_ PXML_NODE* Root)
{
    NTSTATUS Status;
    PWSTR Text;
    SIZE_T Length;
    PCWSTR p, End;
    PXML_NODE Document = NULL, Current = NULL;

    *Root = NULL;

    Status = XmlDecodeInput(Buffer, Size, &Text, &Length);
    if (!NT_SUCCESS(Status))
        return Status;

    p = Text;
    End = Text + Length;
    Status = STATUS_INVALID_PARAMETER;

    while (p < End)
    {
        if (*p != L'<')
        {
            Status = XmlParseCharData(&p, End, Current);
            if (!NT_SUCCESS(Status))
                goto Quit;
            Status = STATUS_INVALID_PARAMETER;
            continue;
        }

        if (XmlStartsWith(p, End, L"<?"))
        {
            /* XML declaration or processing instruction: skip */
            p = XmlFind(p + 2, End, L"?>");
            if (!p)
                goto Quit;
            p += 2;
        }
        else if (XmlStartsWith(p, End, L"<!--"))
        {
            p = XmlFind(p + 4, End, L"-->");
            if (!p)
                goto Quit;
            p += 3;
        }
        else if (XmlStartsWith(p, End, L"<![CDATA["))
        {
            PCWSTR Data = p + 9;

            if (!Current)
                goto Quit;
            p = XmlFind(Data, End, L"]]>");
            if (!p)
                goto Quit;
            Status = XmlAppendText(Current, Data, p - Data);
            if (!NT_SUCCESS(Status))
                goto Quit;
            Status = STATUS_INVALID_PARAMETER;
            p += 3;
        }
        else if (XmlStartsWith(p, End, L"<!"))
        {
            /* DOCTYPE declaration, possibly with an internal subset: skip */
            ULONG Brackets = 0;
            WCHAR Quote = UNICODE_NULL;

            if (Document)
                goto Quit;
            for (p += 2; p < End; p++)
            {
                if (Quote)
                {
                    if (*p == Quote)
                        Quote = UNICODE_NULL;
                }
                else if (*p == L'"' || *p == L'\'')
                    Quote = *p;
                else if (*p == L'[')
                    Brackets++;
                else if (*p == L']' && Brackets)
                    Brackets--;
                else if (*p == L'>' && !Brackets)
                    break;
            }
            if (p >= End)
                goto Quit;
            p++;
        }
        else if (XmlStartsWith(p, End, L"</"))
        {
            PCWSTR LocalName;
            PWSTR Name;
            BOOLEAN Match;

            p += 2;
            if (!Current)
                goto Quit;
            Name = XmlParseName(&p, End, &LocalName);
            if (!Name)
                goto Quit;
            Match = (wcscmp(Name, Current->Name) == 0);
            XmlFree(Name);
            if (!Match)
                goto Quit;
            XmlSkipSpace(&p, End);
            if (p >= End || *p != L'>')
                goto Quit;
            p++;
            Current = Current->Parent;
        }
        else
        {
            PXML_NODE Node;
            PXML_ATTRIBUTE LastAttribute = NULL;

            /* Start tag; only one document element is allowed */
            p++;
            if (Document && !Current)
                goto Quit;

            Node = XmlAlloc(sizeof(*Node));
            if (!Node)
            {
                Status = STATUS_NO_MEMORY;
                goto Quit;
            }
            Node->Name = XmlParseName(&p, End, &Node->LocalName);
            if (!Node->Name)
            {
                XmlFreeNode(Node);
                goto Quit;
            }

            /* Link it now so that it gets freed on failure */
            Node->Parent = Current;
            if (!Document)
            {
                Document = Node;
            }
            else
            {
                if (Current->LastChild)
                    Current->LastChild->Next = Node;
                else
                    Current->FirstChild = Node;
                Current->LastChild = Node;
            }

            for (;;)
            {
                PXML_ATTRIBUTE Attribute;
                PCWSTR Before = p;

                XmlSkipSpace(&p, End);
                if (p >= End)
                    goto Quit;
                if (*p == L'>')
                {
                    p++;
                    Current = Node;
                    break;
                }
                if (*p == L'/')
                {
                    if (p + 1 >= End || p[1] != L'>')
                        goto Quit;
                    p += 2;
                    /* Empty element: Current is unchanged */
                    if (Node == Document)
                        Current = NULL;
                    break;
                }

                /* Attributes must be separated by white space */
                if (p == Before)
                    goto Quit;

                Attribute = XmlAlloc(sizeof(*Attribute));
                if (!Attribute)
                {
                    Status = STATUS_NO_MEMORY;
                    goto Quit;
                }
                if (LastAttribute)
                    LastAttribute->Next = Attribute;
                else
                    Node->Attributes = Attribute;
                LastAttribute = Attribute;

                Attribute->Name = XmlParseName(&p, End, &Attribute->LocalName);
                if (!Attribute->Name)
                    goto Quit;
                XmlSkipSpace(&p, End);
                if (p >= End || *p != L'=')
                    goto Quit;
                p++;
                XmlSkipSpace(&p, End);
                Attribute->Value = XmlParseAttributeValue(&p, End);
                if (!Attribute->Value)
                    goto Quit;
            }
        }
    }

    /* The document element must exist and be closed */
    if (!Document || Current)
        goto Quit;

    Status = XmlFinalizeText(Document);

Quit:
    XmlFree(Text);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("XML document is not well-formed (Status 0x%08lx)\n", Status);
        XmlFreeDocument(Document);
        return Status;
    }

    *Root = Document;
    return STATUS_SUCCESS;
}

PXML_NODE
XmlGetNextSibling(
    _In_opt_ PXML_NODE Node,
    _In_opt_ PCWSTR LocalName)
{
    if (!Node)
        return NULL;

    for (Node = Node->Next; Node; Node = Node->Next)
    {
        if (!LocalName || wcscmp(Node->LocalName, LocalName) == 0)
            return Node;
    }
    return NULL;
}

PXML_NODE
XmlGetChild(
    _In_opt_ PXML_NODE Parent,
    _In_opt_ PCWSTR LocalName)
{
    PXML_NODE Node;

    if (!Parent)
        return NULL;

    Node = Parent->FirstChild;
    if (!Node || !LocalName || wcscmp(Node->LocalName, LocalName) == 0)
        return Node;
    return XmlGetNextSibling(Node, LocalName);
}

PCWSTR
XmlGetAttribute(
    _In_opt_ PXML_NODE Node,
    _In_ PCWSTR LocalName)
{
    PXML_ATTRIBUTE Attribute;

    if (!Node)
        return NULL;

    for (Attribute = Node->Attributes; Attribute; Attribute = Attribute->Next)
    {
        if (wcscmp(Attribute->LocalName, LocalName) == 0)
            return Attribute->Value;
    }
    return NULL;
}

PCWSTR
XmlGetChildText(
    _In_opt_ PXML_NODE Parent,
    _In_ PCWSTR LocalName)
{
    PXML_NODE Node = XmlGetChild(Parent, LocalName);
    return Node ? Node->Text : NULL;
}

/* EOF */
