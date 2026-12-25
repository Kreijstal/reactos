/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for font families that programs expect in the DirectWrite system collection
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#define COBJMACROS
#include <apitest.h>
#include <initguid.h>
#include <dwrite.h>

START_TEST(families)
{
    /* The user interface font since Windows Vista, the icon fonts of Windows 10 and 11
     * (0xe710 is the plus sign), and a family that never exists */
    static const struct
    {
        const WCHAR *name;
        BOOL exists;
        BOOL icons;
        UINT32 ch;
    }
    families[] =
    {
        {L"Segoe UI", TRUE, FALSE, 'A'},
        {L"Segoe MDL2 Assets", TRUE, TRUE, 0xe710},
        {L"Segoe Fluent Icons", TRUE, TRUE, 0xe710},
        {L"No Such Family", FALSE, FALSE, 0},
    };
    WCHAR path[MAX_PATH];
    BOOL have_icons;
    IDWriteFontCollection *collection;
    IDWriteFactory *factory;
    IDWriteFontFamily *family;
    IDWriteFontFace *face;
    IDWriteFont *font;
    UINT32 index, i;
    UINT16 glyph;
    BOOL exists;
    HRESULT hr;

    /* ReactOS downloads its icon font when it is built */
    GetWindowsDirectoryW(path, ARRAYSIZE(path));
    lstrcatW(path, L"\\Fonts\\uno-fluentui-assets.ttf");
    have_icons = GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;

    hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, &IID_IDWriteFactory, (IUnknown **)&factory);
    ok(hr == S_OK, "DWriteCreateFactory failed, hr 0x%08lx\n", hr);
    hr = IDWriteFactory_GetSystemFontCollection(factory, &collection, FALSE);
    ok(hr == S_OK, "GetSystemFontCollection failed, hr 0x%08lx\n", hr);

    for (i = 0; i < ARRAYSIZE(families); ++i)
    {
        if (families[i].icons && !have_icons)
        {
            skip("No icon font for %S\n", families[i].name);
            continue;
        }

        exists = !families[i].exists;
        hr = IDWriteFontCollection_FindFamilyName(collection, families[i].name, &index, &exists);
        ok(hr == S_OK, "FindFamilyName failed, hr 0x%08lx\n", hr);
        ok(exists == families[i].exists, "%S: exists %d\n", families[i].name, exists);
        if (!exists)
            continue;

        hr = IDWriteFontCollection_GetFontFamily(collection, index, &family);
        ok(hr == S_OK, "GetFontFamily failed, hr 0x%08lx\n", hr);
        hr = IDWriteFontFamily_GetFirstMatchingFont(family, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                                    DWRITE_FONT_STYLE_NORMAL, &font);
        ok(hr == S_OK, "GetFirstMatchingFont failed, hr 0x%08lx\n", hr);
        hr = IDWriteFont_CreateFontFace(font, &face);
        ok(hr == S_OK, "CreateFontFace failed, hr 0x%08lx\n", hr);
        glyph = 0;
        hr = IDWriteFontFace_GetGlyphIndices(face, &families[i].ch, 1, &glyph);
        ok(hr == S_OK, "GetGlyphIndices failed, hr 0x%08lx\n", hr);
        ok(glyph != 0, "%S has no glyph for 0x%x\n", families[i].name, families[i].ch);
        IDWriteFontFace_Release(face);
        IDWriteFont_Release(font);
        IDWriteFontFamily_Release(family);
    }

    IDWriteFontCollection_Release(collection);
    IDWriteFactory_Release(factory);
}
