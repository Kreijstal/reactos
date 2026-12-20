WinRT property values and in-memory streams
==========================================

The Windows.Foundation.PropertyValue factory is adapted from Wine's
dlls/wintypes/main.c at 1134f5fac4f. ReactOS registers it alongside the
stream classes. It boxes primitive values, strings and arrays. Array getters
return caller-owned copies allocated with CoTaskMemAlloc. The PropertyValue
API test exercises activation, typed references and data ownership.
Inspectable arrays and some metadata methods remain unimplemented.

The DataWriter and Buffer implementations are adapted from Wine's wintypes
module at commit 51103f6de49 (storage.c and buffer.c). Original LGPL copyright
notices are retained. The accompanying WinRT IDL declarations are from the same
Wine tree. ReactOS supplies class activation, build integration and registry
entries for Windows.Storage.Streams.DataWriter and Windows.Storage.Streams.Buffer.

This is partial WinRT support: unsupported writer methods still return explicit
errors. This module does not advertise UniversalApiContract support or register
unimplemented classes. The ReactOS changes also preserve accumulated bytes when
the writer grows and expose the unstored buffer length. The DataWriter API test
covers activation, growth, detached-buffer contents and subsequent independent
writes.
