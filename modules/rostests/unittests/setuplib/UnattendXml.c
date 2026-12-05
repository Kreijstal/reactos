/*
 * PROJECT:     ReactOS Setup Library - Unit-tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests for the answer file (unattend.xml) support
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"
#include <unattxml.h>

static PXML_NODE
ParseW(
    _In_ PCWSTR Text)
{
    PXML_NODE Root = NULL;
    NTSTATUS Status;

    /* UTF-16LE without BOM */
    Status = XmlParseDocument(Text, wcslen(Text) * sizeof(WCHAR), &Root);
    ok(NT_SUCCESS(Status), "XmlParseDocument failed: 0x%08lx\n", Status);
    return Root;
}

static PXML_NODE
ParseA(
    _In_ PCSTR Text)
{
    PXML_NODE Root = NULL;
    NTSTATUS Status;

    Status = XmlParseDocument(Text, strlen(Text), &Root);
    ok(NT_SUCCESS(Status), "XmlParseDocument failed: 0x%08lx\n", Status);
    return Root;
}

static VOID
TestXmlParser(VOID)
{
    static const PCSTR Malformed[] =
    {
        "",
        "   ",
        "<a>",
        "<a></b>",
        "<a/><b/>",
        "<a>text</a>trailing",
        "<a x=1/>",
        "<a x='1'y='2'/>",
        "<a>&bogus;</a>",
        "<a>&#xD800;</a>",
        "<a><!-- unterminated </a>",
        "<a><![CDATA[ unterminated </a>",
        "text<a/>",
    };
    PXML_NODE Root, Node;
    ULONG i;

    for (i = 0; i < _countof(Malformed); i++)
    {
        Root = (PXML_NODE)(ULONG_PTR)0xdeadbeef;
        ok(!NT_SUCCESS(XmlParseDocument(Malformed[i], strlen(Malformed[i]), &Root)),
           "'%s' should not parse\n", Malformed[i]);
        ok(Root == NULL, "Root should be NULL for '%s'\n", Malformed[i]);
    }

    /* UTF-8 with BOM, declaration, DOCTYPE, comments, PI, namespaces, entities, CDATA */
    Root = ParseA("\xEF\xBB\xBF<?xml version=\"1.0\" encoding=\"utf-8\"?>\r\n"
                  "<!DOCTYPE u [ <!ENTITY x \"y\"> ]>\n"
                  "<!-- comment -->\n"
                  "<u:unattend xmlns:u=\"urn:x\" a='1' b=\"&lt;&amp;&#65;&#x42;\">\n"
                  "  <?pi data?>\n"
                  "  <item wcm:action=\"add\">  A &gt; B <![CDATA[<raw&>]]> \xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80 </item>\n"
                  "  <empty/>\n"
                  "  <item>second</item>\n"
                  "</u:unattend>\n");
    ok(Root != NULL, "Root is NULL\n");
    if (!Root)
        return;

    ok(wcscmp(Root->Name, L"u:unattend") == 0, "Name is '%S'\n", Root->Name);
    ok(wcscmp(Root->LocalName, L"unattend") == 0, "LocalName is '%S'\n", Root->LocalName);
    ok(wcscmp(XmlGetAttribute(Root, L"a"), L"1") == 0, "Wrong attribute a\n");
    ok(wcscmp(XmlGetAttribute(Root, L"b"), L"<&AB") == 0, "Wrong attribute b '%S'\n",
       XmlGetAttribute(Root, L"b"));
    ok(XmlGetAttribute(Root, L"missing") == NULL, "Unexpected attribute\n");

    Node = XmlGetChild(Root, L"item");
    ok(Node != NULL, "No item\n");
    ok(wcscmp(XmlGetAttribute(Node, L"action"), L"add") == 0, "Prefixed attribute not found\n");
    ok(wcscmp(Node->Text, L"A > B <raw&> \x00E9\x20AC\xD83D\xDE00") == 0,
       "Wrong text '%S'\n", Node->Text);

    Node = XmlGetNextSibling(Node, L"item");
    ok(Node != NULL && wcscmp(Node->Text, L"second") == 0, "Wrong second item\n");
    ok(XmlGetNextSibling(Node, L"item") == NULL, "Unexpected third item\n");

    Node = XmlGetChild(Root, L"empty");
    ok(Node != NULL && Node->Text && *Node->Text == UNICODE_NULL, "Wrong empty element\n");
    ok(XmlGetChildText(Root, L"nothing") == NULL, "Unexpected element\n");
    ok(wcscmp(XmlGetChildText(Root, L"item"), L"A > B <raw&> \x00E9\x20AC\xD83D\xDE00") == 0,
       "XmlGetChildText failed\n");

    XmlFreeDocument(Root);

    /* UTF-16LE and UTF-16BE with BOM */
    {
        static const UCHAR Utf16Le[] = { 0xFF, 0xFE, '<', 0, 'a', 0, '>', 0, 'x', 0, '<', 0, '/', 0, 'a', 0, '>', 0 };
        static const UCHAR Utf16Be[] = { 0xFE, 0xFF, 0, '<', 0, 'a', 0, '>', 0, 'y', 0, '<', 0, '/', 0, 'a', 0, '>' };

        ok(NT_SUCCESS(XmlParseDocument(Utf16Le, sizeof(Utf16Le), &Root)), "UTF-16LE failed\n");
        ok(Root && wcscmp(Root->Text, L"x") == 0, "Wrong UTF-16LE text\n");
        XmlFreeDocument(Root);
        ok(NT_SUCCESS(XmlParseDocument(Utf16Be, sizeof(Utf16Be), &Root)), "UTF-16BE failed\n");
        ok(Root && wcscmp(Root->Text, L"y") == 0, "Wrong UTF-16BE text\n");
        XmlFreeDocument(Root);
    }

    /* Deep nesting must not overflow the stack */
    {
        enum { Depth = 20000 };
        PSTR Deep = HeapAlloc(GetProcessHeap(), 0, Depth * 7 + 1);
        PSTR p = Deep;

        for (i = 0; i < Depth; i++, p += 3)
            memcpy(p, "<a>", 3);
        for (i = 0; i < Depth; i++, p += 4)
            memcpy(p, "</a>", 4);
        *p = 0;
        ok(NT_SUCCESS(XmlParseDocument(Deep, p - Deep, &Root)), "Deep document failed\n");
        XmlFreeDocument(Root);
        HeapFree(GetProcessHeap(), 0, Deep);
    }
}

static const WCHAR PassesXml[] =
    L"<?xml version=\"1.0\" encoding=\"utf-8\"?>"
    L"<unattend xmlns=\"urn:schemas-microsoft-com:unattend\" xmlns:wcm=\"http://schemas.microsoft.com/WMIConfig/2002/State\">"
    L" <settings pass=\"specialize\">"
    L"  <component name=\"Microsoft-Windows-Shell-Setup\" processorArchitecture=\"x86\" language=\"neutral\">"
    L"   <ComputerName>X86-PC</ComputerName>"
    L"  </component>"
    L"  <component name=\"Microsoft-Windows-Shell-Setup\" processorArchitecture=\"amd64\" language=\"neutral\">"
    L"   <ComputerName>AMD64-PC</ComputerName>"
    L"   <TimeZone>W. Europe Standard Time</TimeZone>"
    L"   <RegisteredOwner>Specialize Owner</RegisteredOwner>"
    L"   <Display><ColorDepth>32</ColorDepth><HorizontalResolution>1024</HorizontalResolution>"
    L"    <VerticalResolution>768</VerticalResolution><RefreshRate>60</RefreshRate></Display>"
    L"   <FirstLogonCommands><SynchronousCommand><Order>1</Order><CommandLine>wrong pass</CommandLine></SynchronousCommand></FirstLogonCommands>"
    L"   <LogonCommands><AsynchronousCommand><Order>1</Order><CommandLine>wrong pass</CommandLine></AsynchronousCommand></LogonCommands>"
    L"  </component>"
    L"  <component name=\"Microsoft-Windows-Shell-Setup\" processorArchitecture=\"arm64\" language=\"neutral\">"
    L"   <ComputerName>ARM64-PC</ComputerName>"
    L"  </component>"
    L"  <component name=\"Microsoft-Windows-Deployment\" processorArchitecture=\"amd64\">"
    L"   <RunSynchronous>"
    L"    <RunSynchronousCommand wcm:action=\"add\"><Order>2</Order><Path>second.exe</Path></RunSynchronousCommand>"
    L"    <RunSynchronousCommand wcm:action=\"add\"><Order>1</Order><Path>first.exe</Path></RunSynchronousCommand>"
    L"   </RunSynchronous>"
    L"  </component>"
    L"  <component name=\"Microsoft-Windows-Unknown-Component\" processorArchitecture=\"amd64\"><Whatever>1</Whatever></component>"
    L" </settings>"
    L" <settings pass=\"oobeSystem\">"
    L"  <component name=\"Microsoft-Windows-Shell-Setup\" processorArchitecture=\"amd64\">"
    L"   <ComputerName>IGNORED-IN-OOBE</ComputerName>"
    L"   <TimeZone>Tokyo Standard Time</TimeZone>"
    L"   <UserAccounts>"
    L"    <AdministratorPassword><Value>cwBlAGMAcgBlAHQAQQBkAG0AaQBuAGkAcwB0AHIAYQB0AG8AcgBQAGEAcwBzAHcAbwByAGQA</Value><PlainText>false</PlainText></AdministratorPassword>"
    L"    <LocalAccounts>"
    L"     <LocalAccount wcm:action=\"add\"><Password><Value>cAB3AFAAYQBzAHMAdwBvAHIAZAA</Value><PlainText>false</PlainText></Password>"
    L"      <Description>Test account</Description><DisplayName>Admin/Power User Account</DisplayName>"
    L"      <Group>Administrators;Power Users</Group><Name>Test1</Name></LocalAccount>"
    L"     <LocalAccount wcm:action=\"add\"><Password><Value>Plain&amp;Text</Value><PlainText>true</PlainText></Password><Name>Test2</Name></LocalAccount>"
    L"     <LocalAccount wcm:action=\"add\"><Password><Value>NoPlainTextElement</Value></Password><Name>Test3</Name></LocalAccount>"
    L"    </LocalAccounts>"
    L"   </UserAccounts>"
    L"   <AutoLogon><Password><Value>UABhACQAJAB3ADAAcgBkACEAUABhAHMAcwB3AG8AcgBkAA==</Value><PlainText>false</PlainText></Password>"
    L"    <Enabled>true</Enabled><LogonCount>2</LogonCount><Username>Test1</Username></AutoLogon>"
    L"   <FirstLogonCommands>"
    L"    <SynchronousCommand wcm:action=\"add\"><CommandLine>cmd /c three</CommandLine><Order>3</Order></SynchronousCommand>"
    L"    <SynchronousCommand wcm:action=\"add\"><CommandLine>cmd /c one</CommandLine><Order>1</Order></SynchronousCommand>"
    L"    <SynchronousCommand wcm:action=\"add\"><CommandLine>cmd /c two</CommandLine><Order>2</Order></SynchronousCommand>"
    L"   </FirstLogonCommands>"
    L"   <LogonCommands>"
    L"    <AsynchronousCommand wcm:action=\"add\"><CommandLine>async two</CommandLine><Description>2</Description><Order>2</Order></AsynchronousCommand>"
    L"    <AsynchronousCommand wcm:action=\"remove\"><CommandLine>removed</CommandLine><Order>3</Order></AsynchronousCommand>"
    L"    <AsynchronousCommand wcm:action=\"add\"><CommandLine>async one</CommandLine><Order>1</Order><RequiresUserInput>false</RequiresUserInput></AsynchronousCommand>"
    L"    <AsynchronousCommand wcm:action=\"add\"><Order>4</Order></AsynchronousCommand>"
    L"   </LogonCommands>"
    L"  </component>"
    L" </settings>"
    L"</unattend>";

static VOID
TestPassesAndArchitectures(VOID)
{
    UNATTEND_SETUP_SETTINGS Settings;
    PXML_NODE Root, Component;
    PCWSTR Arch[] = { L"x86", L"amd64", L"arm64" };
    PCWSTR Names[] = { L"X86-PC", L"AMD64-PC", L"ARM64-PC" };
    ULONG i;

    Root = ParseW(PassesXml);
    if (!Root)
        return;

    /* Only the component of the requested architecture applies */
    for (i = 0; i < _countof(Arch); i++)
    {
        Component = UnattendGetComponent(Root, UnattendPassSpecialize, Arch[i],
                                         L"Microsoft-Windows-Shell-Setup", NULL);
        ok(Component != NULL, "No component for %S\n", Arch[i]);
        ok(wcscmp(XmlGetChildText(Component, L"ComputerName"), Names[i]) == 0,
           "Wrong component for %S\n", Arch[i]);
        ok(UnattendGetComponent(Root, UnattendPassSpecialize, Arch[i],
                                L"Microsoft-Windows-Shell-Setup", Component) == NULL,
           "Second Shell-Setup component for %S\n", Arch[i]);
    }

    ok(UnattendHasPass(Root, UnattendPassSpecialize, L"x86"), "specialize x86\n");
    ok(UnattendHasPass(Root, UnattendPassOobeSystem, L"amd64"), "oobeSystem amd64\n");
    ok(!UnattendHasPass(Root, UnattendPassOobeSystem, L"x86"), "oobeSystem has no x86 component\n");
    ok(!UnattendHasPass(Root, UnattendPassWindowsPE, L"amd64"), "No windowsPE pass\n");
    ok(!UnattendHasPass(Root, UnattendPassSpecialize, L"ia64"), "No ia64 component\n");

    /* Merge the passes in the order they run: oobeSystem overrides specialize */
    RtlZeroMemory(&Settings, sizeof(Settings));
    ok(UnattendMergeSetupSettings(Root, L"amd64", UnattendPassWindowsPE, &Settings) == STATUS_NOT_FOUND,
       "windowsPE should not be found\n");
    ok(NT_SUCCESS(UnattendMergeSetupSettings(Root, L"amd64", UnattendPassSpecialize, &Settings)),
       "specialize failed\n");
    ok(NT_SUCCESS(UnattendMergeSetupSettings(Root, L"amd64", UnattendPassOobeSystem, &Settings)),
       "oobeSystem failed\n");

    ok(Settings.ComputerName && wcscmp(Settings.ComputerName, L"AMD64-PC") == 0,
       "ComputerName '%S' (only valid in specialize)\n", Settings.ComputerName);
    ok(Settings.TimeZone && wcscmp(Settings.TimeZone, L"Tokyo Standard Time") == 0,
       "TimeZone '%S'\n", Settings.TimeZone);
    ok(Settings.RegisteredOwner && wcscmp(Settings.RegisteredOwner, L"Specialize Owner") == 0,
       "RegisteredOwner '%S'\n", Settings.RegisteredOwner);
    ok(Settings.ColorDepth == 32 && Settings.HorizontalResolution == 1024 &&
       Settings.VerticalResolution == 768 && Settings.RefreshRate == 60, "Wrong display settings\n");

    ok(Settings.RunSynchronousCount == 2, "RunSynchronousCount %lu\n", Settings.RunSynchronousCount);
    if (Settings.RunSynchronousCount == 2)
    {
        ok(wcscmp(Settings.RunSynchronous[0].CommandLine, L"first.exe") == 0, "RunSynchronous not sorted\n");
        ok(wcscmp(Settings.RunSynchronous[1].CommandLine, L"second.exe") == 0, "RunSynchronous not sorted\n");
    }

    /* FirstLogonCommands of specialize are ignored; oobeSystem ones are sorted */
    ok(Settings.FirstLogonCommandCount == 3, "FirstLogonCommandCount %lu\n", Settings.FirstLogonCommandCount);
    if (Settings.FirstLogonCommandCount == 3)
    {
        ok(Settings.FirstLogonCommands[0].Order == 1 &&
           wcscmp(Settings.FirstLogonCommands[0].CommandLine, L"cmd /c one") == 0, "Wrong command 1\n");
        ok(Settings.FirstLogonCommands[1].Order == 2 &&
           wcscmp(Settings.FirstLogonCommands[1].CommandLine, L"cmd /c two") == 0, "Wrong command 2\n");
        ok(Settings.FirstLogonCommands[2].Order == 3 &&
           wcscmp(Settings.FirstLogonCommands[2].CommandLine, L"cmd /c three") == 0, "Wrong command 3\n");
    }

    /* LogonCommands of specialize are ignored; removed and empty items are
     * skipped and oobeSystem ones are sorted */
    ok(Settings.LogonCommandCount == 2, "LogonCommandCount %lu\n", Settings.LogonCommandCount);
    if (Settings.LogonCommandCount == 2)
    {
        ok(Settings.LogonCommands[0].Order == 1 &&
           wcscmp(Settings.LogonCommands[0].CommandLine, L"async one") == 0, "Wrong logon command 1\n");
        ok(Settings.LogonCommands[1].Order == 2 &&
           wcscmp(Settings.LogonCommands[1].CommandLine, L"async two") == 0, "Wrong logon command 2\n");
    }

    ok(Settings.AdministratorPassword && wcscmp(Settings.AdministratorPassword, L"secret") == 0,
       "AdministratorPassword '%S'\n", Settings.AdministratorPassword);

    ok(Settings.AccountCount == 3, "AccountCount %lu\n", Settings.AccountCount);
    if (Settings.AccountCount == 3)
    {
        ok(wcscmp(Settings.Accounts[0].Name, L"Test1") == 0, "Wrong account name\n");
        ok(Settings.Accounts[0].Password && wcscmp(Settings.Accounts[0].Password, L"pw") == 0,
           "Hidden password '%S'\n", Settings.Accounts[0].Password);
        ok(wcscmp(Settings.Accounts[0].Group, L"Administrators;Power Users") == 0, "Wrong group\n");
        ok(wcscmp(Settings.Accounts[0].DisplayName, L"Admin/Power User Account") == 0, "Wrong display name\n");
        ok(wcscmp(Settings.Accounts[0].Description, L"Test account") == 0, "Wrong description\n");
        ok(wcscmp(Settings.Accounts[1].Password, L"Plain&Text") == 0, "Plain password '%S'\n",
           Settings.Accounts[1].Password);
        /* PlainText defaults to true */
        ok(wcscmp(Settings.Accounts[2].Password, L"NoPlainTextElement") == 0, "Default PlainText\n");
        ok(Settings.Accounts[2].Group == NULL, "Unexpected group\n");
    }

    ok(Settings.AutoLogonSpecified && Settings.AutoLogonEnabled, "AutoLogon not enabled\n");
    ok(Settings.AutoLogonUsername && wcscmp(Settings.AutoLogonUsername, L"Test1") == 0, "AutoLogon user\n");
    ok(Settings.AutoLogonPassword && wcscmp(Settings.AutoLogonPassword, L"Pa$$w0rd!") == 0,
       "AutoLogon password '%S'\n", Settings.AutoLogonPassword);
    ok(Settings.LogonCountSpecified && Settings.LogonCount == 2, "LogonCount %lu\n", Settings.LogonCount);
    ok(Settings.AutoLogonDomain == NULL, "Unexpected domain\n");

    UnattendFreeSetupSettings(&Settings);
    ok(Settings.ComputerName == NULL && Settings.AccountCount == 0 &&
       Settings.LogonCommandCount == 0, "Settings not reset\n");

    /* Settings of another architecture are not merged */
    RtlZeroMemory(&Settings, sizeof(Settings));
    ok(NT_SUCCESS(UnattendMergeSetupSettings(Root, L"x86", UnattendPassSpecialize, &Settings)), "x86 failed\n");
    ok(Settings.ComputerName && wcscmp(Settings.ComputerName, L"X86-PC") == 0, "x86 ComputerName\n");
    ok(Settings.TimeZone == NULL && Settings.RunSynchronousCount == 0, "amd64 settings merged for x86\n");
    UnattendFreeSetupSettings(&Settings);

    XmlFreeDocument(Root);
}

static VOID
TestPasswords(VOID)
{
    static const struct
    {
        PCWSTR Encoded;
        PCWSTR Suffix;
        BOOLEAN Success;
        PCWSTR Password;
    } Tests[] =
    {
        /* Examples of the Unattended Windows Setup Reference (LocalAccount) */
        { L"cAB3AFAAYQBzAHMAdwBvAHIAZAA",                  L"Password", TRUE, L"pw" },
        { L"cABhAHMAcwB3AG8AcgBkAFAAYQBzAHMAdwBvAHIAZAA=", L"Password", TRUE, L"password" },
        { L"cwBlAGMAcgBlAHQAQQBkAG0AaQBuAGkAcwB0AHIAYQB0AG8AcgBQAGEAcwBzAHcAbwByAGQA",
          L"AdministratorPassword", TRUE, L"secret" },
        /* The suffix is that of the element: no stripping for another one */
        { L"cAB3AFAAYQBzAHMAdwBvAHIAZAA",                  L"AdministratorPassword", TRUE, L"pwPassword" },
        /* An empty password is just the suffix */
        { L"UABhAHMAcwB3AG8AcgBkAA==",                      L"Password", TRUE, L"" },
        { L"",                                              L"Password", TRUE, L"" },
        /* White space in the encoding is ignored */
        { L"cAB3AFAA\r\nYQBzAHMAdwBvAHIAZAA=",               L"Password", TRUE, L"pw" },
        /* Invalid encodings */
        { L"cAB3AFAAYQBzAHMAdwBvAHIAZA",                   L"Password", FALSE, L"" }, /* odd byte count */
        { L"cAB3*FAAYQBzAHMAdwBvAHIAZAA",                  L"Password", FALSE, L"" },
        { L"cA==B3AF",                                      L"Password", FALSE, L"" },
    };
    WCHAR Buffer[64];
    ULONG i;

    for (i = 0; i < _countof(Tests); i++)
    {
        BOOLEAN Success = UnattendDecodeHiddenPassword(Tests[i].Encoded, Tests[i].Suffix,
                                                       Buffer, _countof(Buffer));
        ok(Success == Tests[i].Success, "%lu: got %d\n", i, Success);
        ok(wcscmp(Buffer, Tests[i].Password) == 0, "%lu: got '%S'\n", i, Buffer);
    }

    /* Too small an output buffer */
    ok(!UnattendDecodeHiddenPassword(L"cABhAHMAcwB3AG8AcgBkAFAAYQBzAHMAdwBvAHIAZAA=", L"Password",
                                     Buffer, 8), "Should not fit\n");
}

static const WCHAR WinPEXml[] =
    L"<unattend xmlns=\"urn:schemas-microsoft-com:unattend\">"
    L" <settings pass=\"windowsPE\">"
    L"  <component name=\"Microsoft-Windows-International-Core-WinPE\" processorArchitecture=\"amd64\">"
    L"   <SetupUILanguage><UILanguage>de-DE</UILanguage></SetupUILanguage>"
    L"   <InputLocale>0407:00000407;0409:00000409</InputLocale>"
    L"   <SystemLocale>de-DE</SystemLocale><UILanguage>en-US</UILanguage><UserLocale>fr-FR</UserLocale>"
    L"  </component>"
    L"  <component name=\"Microsoft-Windows-Setup\" processorArchitecture=\"amd64\">"
    L"   <DiskConfiguration>"
    L"    <Disk wcm:action=\"add\"><DiskID>1</DiskID><WillWipeDisk>false</WillWipeDisk>"
    L"     <ModifyPartitions><ModifyPartition><Order>1</Order><PartitionID>1</PartitionID><Format>FAT32</Format><Label>Data</Label><Letter>e</Letter></ModifyPartition></ModifyPartitions>"
    L"    </Disk>"
    L"    <Disk wcm:action=\"add\"><DiskID>0</DiskID><WillWipeDisk>true</WillWipeDisk>"
    L"     <CreatePartitions>"
    L"      <CreatePartition><Order>3</Order><Type>Logical</Type><Size>15000</Size></CreatePartition>"
    L"      <CreatePartition><Order>1</Order><Type>Primary</Type><Size>300</Size></CreatePartition>"
    L"      <CreatePartition><Order>2</Order><Type>Extended</Type><Extend>true</Extend></CreatePartition>"
    L"      <CreatePartition><Order>4</Order><Type>Bogus</Type><Size>1</Size></CreatePartition>"
    L"     </CreatePartitions>"
    L"     <ModifyPartitions>"
    L"      <ModifyPartition><Order>2</Order><PartitionID>2</PartitionID><Format>NTFS</Format><Label>Windows</Label><Letter>C</Letter></ModifyPartition>"
    L"      <ModifyPartition><Order>1</Order><PartitionID>1</PartitionID><Format>NTFS</Format><Label>System</Label><Active>true</Active></ModifyPartition>"
    L"      <ModifyPartition><Order>3</Order><Format>NTFS</Format></ModifyPartition>"
    L"     </ModifyPartitions>"
    L"    </Disk>"
    L"    <WillShowUI>OnError</WillShowUI>"
    L"   </DiskConfiguration>"
    L"   <ImageInstall><OSImage><InstallTo><DiskID>0</DiskID><PartitionID>2</PartitionID></InstallTo></OSImage></ImageInstall>"
    L"   <UserData><ProductKey><Key>XXXXX-XXXXX-XXXXX-XXXXX-XXXXX</Key></ProductKey><AcceptEula>true</AcceptEula>"
    L"    <FullName>Setup User</FullName><Organization>Setup Org</Organization></UserData>"
    L"  </component>"
    L"  <component name=\"Microsoft-Windows-Setup\" processorArchitecture=\"x86\">"
    L"   <ImageInstall><OSImage><InstallTo><DiskID>9</DiskID><PartitionID>9</PartitionID></InstallTo></OSImage></ImageInstall>"
    L"  </component>"
    L" </settings>"
    L"</unattend>";

static VOID
TestWindowsPESettings(VOID)
{
    PUNATTEND_WINPE_SETTINGS Settings;
    UNATTEND_SETUP_SETTINGS SetupSettings;
    PXML_NODE Root;
    PUNATTEND_DISK Disk;

    Root = ParseW(WinPEXml);
    if (!Root)
        return;

    Settings = HeapAlloc(GetProcessHeap(), 0, sizeof(*Settings));
    ok(NT_SUCCESS(UnattendGetWindowsPESettings(Root, L"amd64", Settings)), "windowsPE failed\n");

    ok(Settings->InstallToSpecified && Settings->InstallToDiskID == 0 &&
       Settings->InstallToPartitionID == 2, "Wrong InstallTo\n");
    ok(!Settings->InstallToAvailablePartition, "Unexpected InstallToAvailablePartition\n");
    ok(wcscmp(Settings->FullName, L"Setup User") == 0, "FullName '%S'\n", Settings->FullName);
    ok(wcscmp(Settings->Organization, L"Setup Org") == 0, "Organization '%S'\n", Settings->Organization);
    ok(wcscmp(Settings->SetupUILanguage, L"de-DE") == 0, "SetupUILanguage\n");
    ok(wcscmp(Settings->UILanguage, L"en-US") == 0, "UILanguage\n");
    ok(wcscmp(Settings->SystemLocale, L"de-DE") == 0, "SystemLocale\n");
    ok(wcscmp(Settings->UserLocale, L"fr-FR") == 0, "UserLocale\n");
    ok(wcscmp(Settings->InputLocale, L"0407:00000407;0409:00000409") == 0, "InputLocale\n");

    /* Disks keep the document order; partitions are sorted by Order */
    ok(Settings->DiskCount == 2, "DiskCount %lu\n", Settings->DiskCount);
    Disk = &Settings->Disks[0];
    ok(Disk->DiskID == 1 && !Disk->WillWipeDisk && Disk->CreateCount == 0 && Disk->ModifyCount == 1,
       "Wrong disk 1\n");
    ok(wcscmp(Disk->Modify[0].Format, L"FAT32") == 0 && wcscmp(Disk->Modify[0].Label, L"Data") == 0 &&
       Disk->Modify[0].Letter == L'E' && !Disk->Modify[0].ActiveSpecified, "Wrong disk 1 partition\n");

    Disk = &Settings->Disks[1];
    ok(Disk->DiskID == 0 && Disk->WillWipeDisk, "Wrong disk 0\n");
    ok(Disk->CreateCount == 3, "Unknown partition types are ignored, got %lu\n", Disk->CreateCount);
    if (Disk->CreateCount == 3)
    {
        ok(Disk->Create[0].Order == 1 && Disk->Create[0].Type == UnattendPartitionPrimary &&
           Disk->Create[0].SizeMB == 300 && !Disk->Create[0].Extend, "Wrong partition 1\n");
        ok(Disk->Create[1].Order == 2 && Disk->Create[1].Type == UnattendPartitionExtended &&
           Disk->Create[1].Extend, "Wrong partition 2\n");
        ok(Disk->Create[2].Order == 3 && Disk->Create[2].Type == UnattendPartitionLogical &&
           Disk->Create[2].SizeMB == 15000, "Wrong partition 3\n");
    }
    /* A ModifyPartition without PartitionID is ignored */
    ok(Disk->ModifyCount == 2, "ModifyCount %lu\n", Disk->ModifyCount);
    if (Disk->ModifyCount == 2)
    {
        ok(Disk->Modify[0].PartitionID == 1 && Disk->Modify[0].ActiveSpecified && Disk->Modify[0].Active &&
           wcscmp(Disk->Modify[0].Label, L"System") == 0, "Wrong modification 1\n");
        ok(Disk->Modify[1].PartitionID == 2 && wcscmp(Disk->Modify[1].Format, L"NTFS") == 0 &&
           Disk->Modify[1].Letter == L'C', "Wrong modification 2\n");
    }

    /* The x86 component selects another partition */
    ok(NT_SUCCESS(UnattendGetWindowsPESettings(Root, L"x86", Settings)), "x86 windowsPE failed\n");
    ok(Settings->InstallToDiskID == 9 && Settings->DiskCount == 0 && !*Settings->UILanguage,
       "amd64 settings used for x86\n");
    ok(UnattendGetWindowsPESettings(Root, L"arm64", Settings) == STATUS_NOT_FOUND,
       "No windowsPE settings for arm64\n");

    /* The windowsPE user data is the default registered owner */
    RtlZeroMemory(&SetupSettings, sizeof(SetupSettings));
    ok(NT_SUCCESS(UnattendMergeSetupSettings(Root, L"amd64", UnattendPassWindowsPE, &SetupSettings)),
       "Merge windowsPE failed\n");
    ok(SetupSettings.RegisteredOwner && wcscmp(SetupSettings.RegisteredOwner, L"Setup User") == 0,
       "RegisteredOwner from UserData\n");
    ok(SetupSettings.RegisteredOrganization && wcscmp(SetupSettings.RegisteredOrganization, L"Setup Org") == 0,
       "RegisteredOrganization from UserData\n");
    UnattendFreeSetupSettings(&SetupSettings);

    HeapFree(GetProcessHeap(), 0, Settings);
    XmlFreeDocument(Root);
}

static PPARTENTRY
AddPartition(
    _In_ PDISKENTRY Disk,
    _In_ PLIST_ENTRY Head,
    _In_ BOOLEAN IsPartitioned,
    _In_ UCHAR Type)
{
    PPARTENTRY Part = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Part));
    Part->DiskEntry = Disk;
    Part->IsPartitioned = IsPartitioned;
    Part->PartitionType = Type;
    Part->LogicalPartition = (Head == &Disk->LogicalPartListHead);
    InsertTailList(Head, &Part->ListEntry);
    return Part;
}

/* PartitionID numbering, as documented for ModifyPartition */
static VOID
TestPartitionIDs(VOID)
{
    DISKENTRY Disk;
    PPARTENTRY Parts[8];
    ULONG i;

    RtlZeroMemory(&Disk, sizeof(Disk));
    InitializeListHead(&Disk.PrimaryPartListHead);
    InitializeListHead(&Disk.LogicalPartListHead);

    /* Extended partition between primary partitions:
     * Primary (1) | Extended [Logical (2) | Logical (3)] | free | Primary (4) | Primary (5) */
    Parts[0] = AddPartition(&Disk, &Disk.PrimaryPartListHead, TRUE, PARTITION_IFS);
    Parts[1] = AddPartition(&Disk, &Disk.PrimaryPartListHead, TRUE, PARTITION_EXTENDED);
    Parts[2] = AddPartition(&Disk, &Disk.LogicalPartListHead, TRUE, PARTITION_IFS);
    Parts[3] = AddPartition(&Disk, &Disk.LogicalPartListHead, FALSE, 0);
    Parts[4] = AddPartition(&Disk, &Disk.LogicalPartListHead, TRUE, PARTITION_FAT32);
    Parts[5] = AddPartition(&Disk, &Disk.PrimaryPartListHead, FALSE, 0);
    Parts[6] = AddPartition(&Disk, &Disk.PrimaryPartListHead, TRUE, PARTITION_IFS);
    Parts[7] = AddPartition(&Disk, &Disk.PrimaryPartListHead, TRUE, PARTITION_IFS);

    ok(UnattendGetPartitionByID(&Disk, 0) == NULL, "PartitionID 0\n");
    ok(UnattendGetPartitionByID(&Disk, 1) == Parts[0], "PartitionID 1\n");
    ok(UnattendGetPartitionByID(&Disk, 2) == Parts[2], "PartitionID 2 is the first logical\n");
    ok(UnattendGetPartitionByID(&Disk, 3) == Parts[4], "PartitionID 3 is the second logical\n");
    ok(UnattendGetPartitionByID(&Disk, 4) == Parts[6], "PartitionID 4\n");
    ok(UnattendGetPartitionByID(&Disk, 5) == Parts[7], "PartitionID 5\n");
    ok(UnattendGetPartitionByID(&Disk, 6) == NULL, "PartitionID 6\n");

    ok(UnattendGetPartitionID(Parts[0]) == 1, "ID of partition 0\n");
    ok(UnattendGetPartitionID(Parts[1]) == 0, "Extended partitions have no ID\n");
    ok(UnattendGetPartitionID(Parts[3]) == 0, "Free space has no ID\n");
    ok(UnattendGetPartitionID(Parts[4]) == 3, "ID of partition 4\n");
    ok(UnattendGetPartitionID(Parts[7]) == 5, "ID of partition 7\n");

    for (i = 0; i < _countof(Parts); i++)
        HeapFree(GetProcessHeap(), 0, Parts[i]);
}

static VOID
TestTimeZones(VOID)
{
    static const struct
    {
        PCWSTR Name;
        NTSTATUS Status;
        ULONG Index;
        BOOLEAN DstOff;
    } Tests[] =
    {
        { L"W. Europe Standard Time",       STATUS_SUCCESS, 110, FALSE },
        { L"GMT Standard Time",             STATUS_SUCCESS,  85, FALSE },
        { L"Pacific Standard Time",         STATUS_SUCCESS,   4, FALSE },
        { L"pacific standard time",         STATUS_SUCCESS,   4, FALSE },
        { L"Tokyo Standard Time",           STATUS_SUCCESS, 235, FALSE },
        { L"Pacific Standard Time_dstoff",  STATUS_SUCCESS,   4, TRUE  },
        { L"No Such Standard Time",         STATUS_OBJECT_NAME_NOT_FOUND, 0, FALSE },
        { L"_dstoff",                       STATUS_INVALID_PARAMETER, 0, FALSE },
        { L"",                              STATUS_INVALID_PARAMETER, 0, FALSE },
        { L"..\\Time Zones\\GMT Standard Time", STATUS_INVALID_PARAMETER, 0, FALSE },
    };
    ULONG i, Index;
    BOOLEAN DstOff;
    NTSTATUS Status;

    for (i = 0; i < _countof(Tests); i++)
    {
        Status = UnattendTimeZoneNameToIndex(Tests[i].Name, &Index, &DstOff);
        ok(Status == Tests[i].Status, "'%S': Status 0x%08lx\n", Tests[i].Name, Status);
        ok(Index == Tests[i].Index, "'%S': Index %lu\n", Tests[i].Name, Index);
        ok(DstOff == Tests[i].DstOff, "'%S': DstOff %d\n", Tests[i].Name, DstOff);
    }
}

static VOID
TestLocales(VOID)
{
    ULONG Lcid, Klid;
    NTSTATUS Status;

    ok(NT_SUCCESS(UnattendLocaleToLcid(L"0409", &Lcid)) && Lcid == 0x409, "Hex LCID\n");
    ok(NT_SUCCESS(UnattendLocaleToLcid(L"00000407", &Lcid)) && Lcid == 0x407, "Long hex LCID\n");
    ok(!NT_SUCCESS(UnattendLocaleToLcid(L"", &Lcid)), "Empty locale\n");

    Status = UnattendLocaleToLcid(L"de-DE", &Lcid);
    if (Status == STATUS_NOT_SUPPORTED)
    {
        skip("Locale names are not supported by this NTDLL\n");
    }
    else
    {
        ok(NT_SUCCESS(Status) && Lcid == 0x407, "de-DE: 0x%08lx, 0x%lx\n", Status, Lcid);
        ok(NT_SUCCESS(UnattendInputLocaleToLayout(L"fr-FR", &Klid)) && Klid == 0x40C, "fr-FR layout\n");
    }

    ok(NT_SUCCESS(UnattendInputLocaleToLayout(L"0407:00000407;0409:00000409", &Klid)) && Klid == 0x407,
       "First input locale: 0x%lx\n", Klid);
    ok(NT_SUCCESS(UnattendInputLocaleToLayout(L"0409:00010409", &Klid)) && Klid == 0x10409,
       "Layout variant: 0x%lx\n", Klid);
    ok(!NT_SUCCESS(UnattendInputLocaleToLayout(L"0804:{81D4E9C9-1D3B-41BC-9E6C-4B40BF79E35E}{FA550B04-5AD7-411F-A5AC-CA038EC515D7}", &Klid)),
       "Input methods are not supported\n");
}

START_TEST(UnattendXml)
{
    TestXmlParser();
    TestPassesAndArchitectures();
    TestPasswords();
    TestWindowsPESettings();
    TestPartitionIDs();
    TestTimeZones();
    TestLocales();
}
