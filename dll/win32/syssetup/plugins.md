# LiveCD plugins

A LiveCD plugin adds applications, settings and shortcuts to the ReactOS
LiveCD (the "Live" entries of the BootCD) without changing the source tree.
Like the plugins of BartPE and Hiren's BootCD PE, one plugin can be built
into the image or loaded from a medium at boot time. There is no plugin
format of our own: a plugin is a folder with a setupapi INF file, installed
the way the Windows shell "Install" verb installs an INF.

Without any plugin the LiveCD is unchanged.

## The format

```
<name>\
    plugin.inf      any *.inf at the top of the folder is installed
    app.exe         ...and the files that the INF refers to
```

When the LiveCD starts, after the answer file (`Autounattend.xml`) is
applied and before the shell starts, `syssetup.dll` installs the
`DefaultInstall` section of every INF (or its decorated variant, such as
`DefaultInstall.NTamd64`, chosen as `SetupDiGetActualSectionToInstall`
chooses it), with the plugin folder as the source of its files. Everything
the setupapi INF syntax offers can be used, among others:

| Directive | What it does on the LiveCD |
|---|---|
| `CopyFiles` | copies files out of the plugin folder (no `SourceDisksFiles` needed) |
| `AddReg`, `DelReg` | writes the registry; `HKCU` is the LiveCD user |
| `ProfileItems` | creates shortcuts and program groups in the Start menu, on the desktop or in any shell folder (`Name=<name>,0x8,<CSIDL>`) |
| `RegisterDlls`, `UpdateInis` | registers COM servers, edits INI files |
| `DefaultInstall.Services` | `AddService` installs and configures services and drivers |

To run a program when the shell starts, add it to the `Run` or `RunOnce`
key with `AddReg`, as Windows INFs do. An Advanced INF (one with an
`AdvancedINF=` line in its `[Version]` section) is installed through
`advpack.dll` instead, so it can also use `RunPreSetupCommands`,
`RunPostSetupCommands` and `RegisterOCXs`.

The boot medium is read-only. A program can run in place from its plugin
folder, or be copied to the writable RAM disk `R:` of the LiveCD, which the
plugin INF sees as the directory ID `32768`. Writable state, such as the
profile of a browser, belongs on `R:` as well. When there are plugins, the
Start menu folders and the desktops are moved to `R:` so that `ProfileItems`
can add to them.

Useful directory IDs:

| DIRID | Directory |
|---|---|
| `01` | the plugin folder itself (to run a program in place) |
| `32768` | `R:\`, the RAM disk of the LiveCD |
| `16400` | the desktop of the LiveCD user (`R:\Users\Default\Desktop`) |
| `16407` | the common Start menu `Programs` folder |

Example:

```ini
[Version]
Signature="$Windows NT$"

[DefaultInstall]
CopyFiles=Tool.Copy
AddReg=Tool.AddReg
ProfileItems=Tool.Desktop

[DestinationDirs]
Tool.Copy=32768,Tool

[Tool.Copy]
tool.exe

[Tool.AddReg]
HKLM,"SOFTWARE\Tool","Setting",0,"value"

[Tool.Desktop]
Name=Tool,0x8,0x10      ; FLG_PROFITEM_CSIDL, CSIDL_DESKTOPDIRECTORY
CmdLine=01,,tool.exe    ; in place, from the plugin folder
```

## Supplying plugins

### At build time

Pass plugin folders to CMake; each is staged on the image as
`\Plugins\<name>\`:

```
cmake -DROS_PLUGIN_DIRS="/path/to/MyTool;/path/to/more-plugins" ...
ninja bootcd
```

An entry is a plugin folder (it holds an INF) or a folder of plugin folders.
The folders can stay outside the source tree; the image is rebuilt with the
`bootcd` target.

### At boot time

Put the plugin folders in a `Plugins` folder at the root of a CD, a DVD or
a USB stick, then boot the LiveCD with it inserted, as a second drive or as
the boot medium itself:

```
<medium>\Plugins\MyTool\plugin.inf
<medium>\Plugins\MyTool\tool.exe
```

The plugins of the boot medium are installed first, then those of the other
CD-ROM and removable media in drive letter order. A plugin with the name of
one already found replaces it, so a medium can carry a newer version of a
plugin built into the image.

## Plugins in the source tree

`modules/plugins` holds optional plugins that come with ReactOS. None of
them is on the image unless it is passed to `ROS_PLUGIN_DIRS` or put on a
medium as above.

| Plugin | What it does |
|---|---|
| `MobileShell` | starts the mobile shell (`mobileshell.exe`) in place of Explorer and registers the phone, RIL adaptation and native time services; the INF can also be installed on an installed system, and its `DefaultUninstall` goes back to Explorer |

```
cmake -DROS_PLUGIN_DIRS=<source>/modules/plugins/MobileShell ...
```
