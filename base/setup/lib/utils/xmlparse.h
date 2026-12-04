/*
 * PROJECT:     ReactOS Setup Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Minimal XML DOM parser for answer files
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#pragma once

/*
 * This is a small non-validating XML 1.0 parser that builds an element
 * tree. It is meant for configuration files such as unattend.xml and only
 * depends on NTDLL, so that it can be used both by the native text-mode
 * setup and by Win32 components.
 *
 * Supported: UTF-8 (default) and UTF-16 (LE/BE, with BOM) documents, the
 * XML declaration and processing instructions (skipped), comments, DOCTYPE
 * (skipped, internal subset included), CDATA sections, attributes with
 * single or double quotes, the five predefined entities and numeric
 * character references. Element text is the concatenation of all the
 * character data directly inside the element, trimmed of leading and
 * trailing white space.
 */

typedef struct _XML_ATTRIBUTE
{
    struct _XML_ATTRIBUTE* Next;
    PWSTR Name;         ///< Qualified name, e.g. "wcm:action"
    PCWSTR LocalName;   ///< Name without its namespace prefix, e.g. "action"
    PWSTR Value;
} XML_ATTRIBUTE, *PXML_ATTRIBUTE;

typedef struct _XML_NODE
{
    struct _XML_NODE* Parent;
    struct _XML_NODE* FirstChild;
    struct _XML_NODE* LastChild;
    struct _XML_NODE* Next;
    PWSTR Name;         ///< Qualified element name
    PCWSTR LocalName;   ///< Element name without its namespace prefix
    PXML_ATTRIBUTE Attributes;
    PWSTR Text;         ///< Trimmed character data; never NULL once parsed
    SIZE_T TextLength;  ///< In characters, excluding the terminator
    SIZE_T TextMax;     ///< Allocated size of Text, in characters
} XML_NODE, *PXML_NODE;

/**
 * @brief
 * Parse an XML document held in memory.
 *
 * @param[out]  Root
 * Receives the document element. Free it with XmlFreeDocument().
 *
 * @return
 * STATUS_SUCCESS, STATUS_NO_MEMORY, or STATUS_INVALID_PARAMETER
 * if the document is not well-formed.
 **/
NTSTATUS
XmlParseDocument(
    _In_reads_bytes_(Size) const VOID* Buffer,
    _In_ SIZE_T Size,
    _Out_ PXML_NODE* Root);

VOID
XmlFreeDocument(
    _In_opt_ PXML_NODE Root);

/* Returns the first child element with the given local name (any if NULL) */
PXML_NODE
XmlGetChild(
    _In_opt_ PXML_NODE Parent,
    _In_opt_ PCWSTR LocalName);

/* Returns the next sibling element with the given local name (any if NULL) */
PXML_NODE
XmlGetNextSibling(
    _In_opt_ PXML_NODE Node,
    _In_opt_ PCWSTR LocalName);

/* Returns the value of the attribute with the given local name, or NULL */
PCWSTR
XmlGetAttribute(
    _In_opt_ PXML_NODE Node,
    _In_ PCWSTR LocalName);

/* Returns the text of the first child element with the given local name,
 * or NULL if there is no such element */
PCWSTR
XmlGetChildText(
    _In_opt_ PXML_NODE Parent,
    _In_ PCWSTR LocalName);

/* EOF */
