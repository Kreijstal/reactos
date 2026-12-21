/* SPDX-License-Identifier: GPL-2.0-or-later
 * Virtual terminal output for text screen buffers.
 */
#include <consrv.h>

#if DLL_EXPORT_VERSION >= 0x0A00

enum { VtText, VtEscape, VtCsi, VtIgnoreCsi, VtString, VtStringEscape, VtIntermediate };

/* CHAR_INFO stores a four-bit palette index per color. */
static UINT
VtNearestColor(PCONSRV_CONSOLE Console, INT R, INT G, INT B)
{
    UINT i, Best = 0;
    INT Distance = MAXLONG;
    for (i = 0; i < ARRAYSIZE(Console->Colors); ++i)
    {
        COLORREF Color = Console->Colors[i];
        INT Dr = R - GetRValue(Color), Dg = G - GetGValue(Color), Db = B - GetBValue(Color);
        INT D = Dr*Dr + Dg*Dg + Db*Db;
        if (D < Distance)
        {
            Distance = D;
            Best = i;
        }
    }
    return Best;
}

static UINT
VtPaletteColor(PCONSRV_CONSOLE Console, UINT Index)
{
    static const BYTE Levels[] = {0, 95, 135, 175, 215, 255};
    if (Index < 16)
        return (Index & 10) | ((Index & 1) << 2) | ((Index & 4) >> 2);
    if (Index < 232)
    {
        Index -= 16;
        return VtNearestColor(Console, Levels[Index / 36], Levels[Index / 6 % 6], Levels[Index % 6]);
    }
    Index = 8 + (Index - 232) * 10;
    return VtNearestColor(Console, Index, Index, Index);
}

static VOID
VtAttributes(PCONSRV_CONSOLE Console, PTEXTMODE_SCREEN_BUFFER Buff)
{
    CONSOLE_VT_STATE *Vt = &Buff->Vt;
    USHORT *Args = Vt->Params;
    UINT Attr = Buff->ScreenDefaultAttrib;
    UINT i, Code, Color, Shift;

    for (i = 0; i < Vt->Count; ++i)
    {
        Code = Args[i];
        if (Code == 0) Attr = Vt->DefaultAttr;
        else if (Code == 1) Attr |= FOREGROUND_INTENSITY;
        else if (Code == 22) Attr &= ~FOREGROUND_INTENSITY;
        else if (Code == 39) Attr = (Attr & ~15) | (Vt->DefaultAttr & 15);
        else if (Code == 49) Attr = (Attr & ~240) | (Vt->DefaultAttr & 240);
        else
        {
            if (Code == 38 || Code == 48)
            {
                if (++i >= Vt->Count) break;
                if (Args[i] == 5 && i + 1 < Vt->Count)
                {
                    ++i;
                    if (Args[i] > 255) continue;
                    Color = VtPaletteColor(Console, Args[i]);
                }
                else if (Args[i] == 2 && i + 3 < Vt->Count)
                {
                    i += 3;
                    if ((Args[i-2] | Args[i-1] | Args[i]) > 255) continue;
                    Color = VtNearestColor(Console, Args[i-2], Args[i-1], Args[i]);
                }
                else break;
                Shift = Code == 38 ? 0 : 4;
            }
            else if ((Code / 10 == 3 || Code / 10 == 4 ||
                      Code / 10 == 9 || Code / 10 == 10) && Code % 10 < 8)
            {
                Color = VtPaletteColor(Console, Code % 10 + (Code >= 90 ? 8 : 0));
                Shift = Code / 10 == 3 || Code / 10 == 9 ? 0 : 4;
            }
            else continue;
            Attr = (Attr & ~(15 << Shift)) | (Color << Shift);
        }
    }
    Buff->ScreenDefaultAttrib = (USHORT)Attr;
}

static VOID
VtMove(PTEXTMODE_SCREEN_BUFFER Buff, PSMALL_RECT Dirty, INT X, INT Y)
{
    COORD *Pos = &Buff->CursorPosition;
    Pos->X = min(max(X, 0), Buff->ScreenBufferSize.X - 1);
    Pos->Y = min(max(Y, 0), Buff->ScreenBufferSize.Y - 1);
    Buff->Vt.WrapPending = FALSE;
    Dirty->Left = min(Dirty->Left, Pos->X);
    Dirty->Right = max(Dirty->Right, Pos->X);
    Dirty->Top = min(Dirty->Top, Pos->Y);
    Dirty->Bottom = max(Dirty->Bottom, Pos->Y);
}

static VOID
VtErase(PTEXTMODE_SCREEN_BUFFER Buff, PSMALL_RECT Dirty, WCHAR Command, UINT Mode)
{
    COORD Pos = Buff->CursorPosition;
    INT First = Pos.Y, Last = Pos.Y, Y;
    if (Mode > 2) return;
    if (Command == L'J')
    {
        if (Mode != 0) First = min(Pos.Y, Buff->ViewOrigin.Y);
        if (Mode != 1) Last = min(Buff->ScreenBufferSize.Y - 1,
                                max(Pos.Y, Buff->ViewOrigin.Y + Buff->ViewSize.Y - 1));
    }
    for (Y = First; Y <= Last; ++Y)
    {
        INT X = (Y == Pos.Y && Mode == 0) ? Pos.X : 0;
        INT End = (Y == Pos.Y && Mode == 1) ? Pos.X : Buff->ScreenBufferSize.X - 1;
        PCHAR_INFO Cell = ConioCoordToPointer(Buff, X, Y);
        for (; X <= End; ++X, ++Cell)
        {
            Cell->Char.UnicodeChar = L' ';
            Cell->Attributes = Buff->ScreenDefaultAttrib;
        }
    }
    Dirty->Top = min(Dirty->Top, First);
    Dirty->Bottom = max(Dirty->Bottom, Last);
    Dirty->Left = 0;
    Dirty->Right = Buff->ScreenBufferSize.X - 1;
    Buff->Vt.WrapPending = FALSE;
}

static VOID
VtDispatch(PCONSRV_CONSOLE Console, PTEXTMODE_SCREEN_BUFFER Buff, WCHAR Ch, PSMALL_RECT Dirty)
{
    CONSOLE_VT_STATE *Vt = &Buff->Vt;
    USHORT *Args = Vt->Params;
    INT X = Buff->CursorPosition.X, Y = Buff->CursorPosition.Y;
    INT N = max(1, Args[0]);
    if (Vt->Private)
    {
        UINT i;
        if (Ch != L'h' && Ch != L'l') return;
        for (i = 0; i < Vt->Count; ++i)
        {
            if (Args[i] == 25)
                Buff->CursorInfo.bVisible = Ch == L'h';
            else if (Args[i] == 7)
                Vt->NoWrap = Ch == L'l';
        }
    }
    else switch (Ch)
    {
        case L'A': Y -= N; break;
        case L'B': Y += N; break;
        case L'C': X += N; break;
        case L'D': X -= N; break;
        case L'E': Y += N; X = 0; break;
        case L'F': Y -= N; X = 0; break;
        case L'G': X = N - 1; break;
        case L'd': Y = Buff->ViewOrigin.Y + N - 1; break;
        case L'H':
        case L'f':
            X = Vt->Count > 1 ? max(1, Args[1]) - 1 : 0;
            Y = Buff->ViewOrigin.Y + N - 1;
            break;
        case L's': Vt->SavedCursor = Buff->CursorPosition; return;
        case L'u': X = Vt->SavedCursor.X; Y = Vt->SavedCursor.Y; break;
        case L'J':
        case L'K': VtErase(Buff, Dirty, Ch, Args[0]); return;
        case L'm': VtAttributes(Console, Buff); return;
        default: return;
    }
    VtMove(Buff, Dirty, X, Y);
}

/* TRUE means the character belongs to a control sequence. Consume unsupported
 * strings through ST without buffering their payload or displaying it. */
BOOLEAN
ConioVtProcess(PCONSRV_CONSOLE Console, PTEXTMODE_SCREEN_BUFFER Buff,
               WCHAR Ch, PSMALL_RECT Dirty)
{
    CONSOLE_VT_STATE *Vt = &Buff->Vt;
    if (Ch == 0x18 || Ch == 0x1a)
        Vt->State = VtText;
    else if (Vt->State == VtString || Vt->State == VtStringEscape)
    {
        if (Ch == L'\a' || (Vt->State == VtStringEscape && Ch == L'\\'))
            Vt->State = VtText;
        else
            Vt->State = Ch == 0x1b ? VtStringEscape : VtString;
    }
    else if (Ch == 0x1b)
        Vt->State = VtEscape;
    else if (Vt->State == VtText)
        return FALSE;
    else if (Vt->State == VtEscape)
    {
        Vt->State = VtText;
        switch (Ch)
        {
            case L'[':
                Vt->State = VtCsi;
                Vt->Count = 1;
                Vt->Params[0] = 0;
                Vt->Private = FALSE;
                break;
            case L']': case L'P': case L'X': case L'^': case L'_':
                Vt->State = VtString;
                break;
            case L'7': Vt->SavedCursor = Buff->CursorPosition; break;
            case L'8': VtMove(Buff, Dirty, Vt->SavedCursor.X, Vt->SavedCursor.Y); break;
            default:
                if (Ch >= 0x20 && Ch <= 0x2f) Vt->State = VtIntermediate;
                break;
        }
    }
    else if (Vt->State == VtIntermediate)
    {
        if (Ch < 0x20 || Ch > 0x2f) Vt->State = VtText;
    }
    else if (Ch >= 0x40 && Ch <= 0x7e)
    {
        if (Vt->State == VtCsi) VtDispatch(Console, Buff, Ch, Dirty);
        Vt->State = VtText;
    }
    else if (Vt->State == VtCsi)
    {
        if (Ch >= L'0' && Ch <= L'9')
        {
            USHORT *Arg = &Vt->Params[Vt->Count - 1];
            *Arg = min(65535, *Arg * 10 + Ch - L'0');
        }
        else if (Ch == L';' && Vt->Count < ARRAYSIZE(Vt->Params))
            Vt->Params[Vt->Count++] = 0;
        else if (Ch == L'?' && Vt->Count == 1 && !Vt->Params[0])
            Vt->Private = TRUE;
        else
            Vt->State = VtIgnoreCsi;
    }
    return TRUE;
}
#endif
